/*
 * a740-many-cb-bench - the per-command-buffer cost for a client that submits
 * many small command buffers per frame.
 *
 * Why this exists: docs/a740-driver-optimization-backlog.md, "Per-frame work
 * census" open item 2.  Every earlier number in this project was taken on a
 * client that records one or five command buffers per frame (tests/a740-rp-bench.c),
 * so the per-command-buffer boundary work - the WFI census's `generic_clear_front`
 * wait, the end-of-CB CCU clean, the per-submit bookkeeping in
 * tu_queue.cc - was priced per frame and never per command buffer.  A DX12
 * client through vkd3d-proton submits one command buffer per D3D12 command list,
 * typically several to dozens per frame, and for that client the boundary cost is
 * multiplied, not amortised.
 *
 * The shape: N command buffers, each one render pass that clears a small area and
 * stores it (the work inside each is deliberately trivial and identical, so the
 * slope in N is the boundary, not the payload).  One timestamp-query command
 * buffer brackets them.  A cycle submits the bracket and the N buffers and waits,
 * and reports the GPU time of the whole cycle plus the CPU time of submit+wait.
 *
 * The quantity is the slope, not the level: cost per extra command buffer is
 * (gpu_ns(N2) - gpu_ns(N1)) / (N2 - N1).  MCB_COUNT sets N.
 *
 * Knobs (all optional):
 *   MCB_COUNT    command buffers per cycle               (default 16)
 *   MCB_W/MCB_H  attachment size in pixels               (default 256x256)
 *   MCB_AREA_W/MCB_AREA_H  cleared and stored area       (default = MCB_W x MCB_H)
 *   MCB_LAYER    array layers of the attachment          (default 1)
 *   MCB_SUBMITS  1 = one vkQueueSubmit carrying all N (the batch case)
 *                N = one vkQueueSubmit per command buffer (the DX12 case)
 *                                                             (default 1)
 *   MCB_EMPTY    1 = the N command buffers are recorded empty (begin/end only),
 *                so the slope in N is the submit machinery alone with no render
 *                pass in it                                     (default 0)
 *   MCB_ITERS / MCB_WARMUP                               (default 200 / 40)
 *
 * The render mode is whatever the autotuner picks for a pass this small; the
 * boundary work is the same either way, and TU_DEBUG=gmem / sysmem can pin it if
 * a measurement needs to separate the two.  Output format matches what
 * scripts/run-ab-bench.sh parses (a "gpu_ns median=" line).  This is a synthetic
 * command-stream benchmark, not an FPS measurement.
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <vulkan/vulkan.h>

#define CHECK(x)                                                            \
   do {                                                                     \
      VkResult r_ = (x);                                                    \
      if (r_ != VK_SUCCESS) {                                               \
         fprintf(stderr, "FATAL %s:%d %s -> %d\n", __FILE__, __LINE__,      \
                 #x, (int) r_);                                             \
         exit(1);                                                           \
      }                                                                     \
   } while (0)

static uint32_t
env_u32(const char *name, uint32_t dflt, uint32_t lo, uint32_t hi)
{
   const char *v = getenv(name);
   if (!v || !*v)
      return dflt;
   char *end = NULL;
   unsigned long x = strtoul(v, &end, 10);
   if (end == v || *end != '\0' || x < lo || x > hi) {
      fprintf(stderr, "%s=%s outside %u..%u, using %u\n", name, v, lo, hi, dflt);
      return dflt;
   }
   return (uint32_t) x;
}

static uint64_t
now_ns(void)
{
   struct timespec ts;
   clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
   return (uint64_t) ts.tv_sec * 1000000000ull + (uint64_t) ts.tv_nsec;
}

static int
cmp_u64(const void *a, const void *b)
{
   uint64_t x = *(const uint64_t *) a, y = *(const uint64_t *) b;
   return (x > y) - (x < y);
}

static uint64_t
percentile(uint64_t *sorted, uint32_t n, uint32_t pct)
{
   if (!n)
      return 0;
   uint64_t idx = (uint64_t) (n - 1) * pct / 100u;
   return sorted[idx];
}

int
main(void)
{
   const uint32_t n_cb    = env_u32("MCB_COUNT", 16, 1, 512);
   const uint32_t w       = env_u32("MCB_W", 256, 16, 8192);
   const uint32_t h       = env_u32("MCB_H", 256, 16, 8192);
   const uint32_t area_w  = env_u32("MCB_AREA_W", w, 1, w);
   const uint32_t area_h  = env_u32("MCB_AREA_H", h, 1, h);
   const uint32_t layers  = env_u32("MCB_LAYER", 1, 1, 8);
   const uint32_t submits = env_u32("MCB_SUBMITS", 1, 1, n_cb);
   const uint32_t empty   = env_u32("MCB_EMPTY", 0, 0, 1);
   const uint32_t iters   = env_u32("MCB_ITERS", 200, 10, 100000);
   const uint32_t warmup  = env_u32("MCB_WARMUP", 40, 1, 100000);

   /* MCB_SUBMITS may be smaller than n_cb, in which case the N buffers are
    * handed to the queue in that many groups, keeping the groups even. */
   if (submits > n_cb)
      return 1;
   uint32_t group_size[submits];
   {
      uint32_t base = n_cb / submits, rem = n_cb % submits;
      for (uint32_t s = 0; s < submits; s++)
         group_size[s] = base + (s < rem ? 1 : 0);
   }

   VkApplicationInfo ai = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "a740-many-cb-bench",
      .apiVersion = VK_API_VERSION_1_3,
   };
   VkInstanceCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .pApplicationInfo = &ai,
   };
   VkInstance inst;
   CHECK(vkCreateInstance(&ici, NULL, &inst));

   uint32_t nd = 0;
   CHECK(vkEnumeratePhysicalDevices(inst, &nd, NULL));
   if (!nd)
      return 1;
   VkPhysicalDevice devices[8];
   if (nd > 8)
      nd = 8;
   CHECK(vkEnumeratePhysicalDevices(inst, &nd, devices));
   VkPhysicalDevice pd = devices[0];

   VkPhysicalDeviceProperties props;
   vkGetPhysicalDeviceProperties(pd, &props);
   if (!(props.limits.timestampPeriod > 0.0f)) {
      fprintf(stderr, "timestamps unavailable\n");
      return 1;
   }

   uint32_t qf = 0;
   for (;;) {
      uint32_t nq = 0;
      vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, NULL);
      if (qf >= nq)
         return 1;
      VkQueueFamilyProperties qprops[8];
      if (nq > 8)
         nq = 8;
      vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qprops);
      if (qprops[qf].queueFlags & VK_QUEUE_GRAPHICS_BIT)
         break;
      qf++;
   }
   float prio = 1.0f;
   VkDeviceQueueCreateInfo qci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueFamilyIndex = qf,
      .queueCount = 1,
      .pQueuePriorities = &prio,
   };
   VkDevice dev;
   CHECK(vkCreateDevice(pd, &(VkDeviceCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .queueCreateInfoCount = 1,
      .pQueueCreateInfos = &qci,
   }, NULL, &dev));
   VkQueue queue;
   vkGetDeviceQueue(dev, qf, 0, &queue);

   VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                             VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                             VK_IMAGE_USAGE_TRANSFER_DST_BIT;
   VkImage image;
   CHECK(vkCreateImage(dev, &(VkImageCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = VK_FORMAT_B8G8R8A8_UNORM,
      .extent = { .width = w, .height = h, .depth = 1 },
      .mipLevels = 1,
      .arrayLayers = layers,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = usage,
   }, NULL, &image));
   VkMemoryRequirements mem_req;
   vkGetImageMemoryRequirements(dev, image, &mem_req);
   /* Device-local: this attachment is rendered into and never read by the CPU.
    * Chosen before allocating, because index 0 is not guaranteed to be a type
    * this image may use. */
   uint32_t mem_type = 0;
   {
      VkPhysicalDeviceMemoryProperties mp;
      vkGetPhysicalDeviceMemoryProperties(pd, &mp);
      bool found = false;
      for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
         if ((mem_req.memoryTypeBits & (1u << i)) &&
             (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
            mem_type = i;
            found = true;
            break;
         }
      }
      if (!found) {
         for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
            if (mem_req.memoryTypeBits & (1u << i)) {
               mem_type = i;
               break;
            }
         }
      }
   }
   VkDeviceMemory image_mem;
   CHECK(vkAllocateMemory(dev, &(VkMemoryAllocateInfo) {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = mem_req.size,
      .memoryTypeIndex = mem_type,
   }, NULL, &image_mem));
   CHECK(vkBindImageMemory(dev, image, image_mem, 0));

   VkImageView view;
   CHECK(vkCreateImageView(dev, &(VkImageViewCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .image = image,
      .viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY,
      .format = VK_FORMAT_B8G8R8A8_UNORM,
      .components = { VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
                      VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY },
      .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, layers },
   }, NULL, &view));

   /* A legacy render pass is fine here: this workload has no pipeline, and a
    * pipeline carrying a VkRenderPass handle is what this tree does not support
    * (tests/a740-nv12-bench.c carries the note). */
   VkAttachmentDescription attachment = {
      .format = VK_FORMAT_B8G8R8A8_UNORM,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
      .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
      .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
      .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
      .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
   };
   VkAttachmentReference color_ref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
   VkSubpassDescription subpass = {
      .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
      .colorAttachmentCount = 1,
      .pColorAttachments = &color_ref,
   };
   VkRenderPass render_pass;
   CHECK(vkCreateRenderPass(dev, &(VkRenderPassCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
      .attachmentCount = 1,
      .pAttachments = &attachment,
      .subpassCount = 1,
      .pSubpasses = &subpass,
   }, NULL, &render_pass));

   VkFramebuffer framebuffer;
   CHECK(vkCreateFramebuffer(dev, &(VkFramebufferCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
      .renderPass = render_pass,
      .attachmentCount = 1,
      .pAttachments = &view,
      .width = w,
      .height = h,
      .layers = layers,
   }, NULL, &framebuffer));

   VkQueryPool query;
   CHECK(vkCreateQueryPool(dev, &(VkQueryPoolCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
      .queryType = VK_QUERY_TYPE_TIMESTAMP,
      .queryCount = 2,
   }, NULL, &query));

   /* The bracket: two timestamps in a command buffer of their own.  It is
    * submitted around the N buffers, so the measured GPU interval is the N
    * buffers plus whatever the queue does between them; the bracket itself is one
    * command buffer more and is the same for every N, so it cancels in the slope. */
   VkCommandPool pool;
   CHECK(vkCreateCommandPool(dev, &(VkCommandPoolCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .queueFamilyIndex = qf,
   }, NULL, &pool));
   VkCommandBuffer cb[n_cb + 2];
   {
      VkCommandBufferAllocateInfo cb_ai = {
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
         .commandPool = pool,
         .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
         .commandBufferCount = n_cb + 2,
      };
      CHECK(vkAllocateCommandBuffers(dev, &cb_ai, cb));
   }

   CHECK(vkBeginCommandBuffer(cb[0], &(VkCommandBufferBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
   }));
   vkCmdWriteTimestamp(cb[0], VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, query, 0);
   CHECK(vkEndCommandBuffer(cb[0]));

   for (uint32_t i = 0; i < n_cb; i++) {
      CHECK(vkBeginCommandBuffer(cb[1 + i], &(VkCommandBufferBeginInfo) {
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      }));
      /* Distinct clear colour per buffer, so a driver that coalesces identical
       * adjacent clears cannot silently delete the workload. */
      float v = (float) ((i % 251) + 1) / 255.0f;
      VkClearValue clear_value = { .color = { .float32 = { v, 0.5f, 1.0f - v, 1.f } } };
      if (!empty) {
         vkCmdBeginRenderPass(cb[1 + i], &(VkRenderPassBeginInfo) {
            .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
            .renderPass = render_pass,
            .framebuffer = framebuffer,
            .renderArea = { { 0, 0 }, { area_w, area_h } },
            .clearValueCount = 1,
            .pClearValues = &clear_value,
         }, VK_SUBPASS_CONTENTS_INLINE);
         vkCmdEndRenderPass(cb[1 + i]);
      }
      CHECK(vkEndCommandBuffer(cb[1 + i]));
   }
   CHECK(vkBeginCommandBuffer(cb[n_cb + 1], &(VkCommandBufferBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
   }));
   /* The end timestamp gets a bracket buffer of its own rather than riding in the
    * last workload buffer: the workload buffers must stay identical to each
    * other, and the bracket is one buffer more on every arm, so it cancels in the
    * slope in N. */
   vkCmdWriteTimestamp(cb[n_cb + 1], VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, query, 1);
   CHECK(vkEndCommandBuffer(cb[n_cb + 1]));

   uint64_t *cpu = calloc(iters, sizeof(*cpu));
   uint64_t *gpu = calloc(iters, sizeof(*gpu));
   uint64_t *sub_t = calloc(iters, sizeof(*sub_t));
   uint64_t *wait_t = calloc(iters, sizeof(*wait_t));
   if (!cpu || !gpu || !sub_t || !wait_t)
      return 1;

   for (uint32_t it = 0; it < warmup + iters; it++) {
      vkResetQueryPool(dev, query, 0, 2);
      uint64_t t0 = now_ns();
      /* Group 0 carries the start bracket. */
      VkSubmitInfo start = {
         .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
         .commandBufferCount = 1,
         .pCommandBuffers = &cb[0],
      };
      CHECK(vkQueueSubmit(queue, 1, &start, VK_NULL_HANDLE));
      uint32_t first = 1;
      for (uint32_t s = 0; s < submits; s++) {
         VkSubmitInfo sub = {
            .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
            .commandBufferCount = group_size[s],
            .pCommandBuffers = &cb[first],
         };
         CHECK(vkQueueSubmit(queue, 1, &sub, VK_NULL_HANDLE));
         first += group_size[s];
      }
      VkSubmitInfo end = {
         .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
         .commandBufferCount = 1,
         .pCommandBuffers = &cb[n_cb + 1],
      };
      CHECK(vkQueueSubmit(queue, 1, &end, VK_NULL_HANDLE));
      uint64_t t_sub = now_ns();
      CHECK(vkQueueWaitIdle(queue));
      uint64_t t1 = now_ns();
      uint64_t ts[2] = { 0, 0 };
      CHECK(vkGetQueryPoolResults(dev, query, 0, 2, sizeof(ts), ts, sizeof(uint64_t),
                                  VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT));
      if (it >= warmup) {
         uint32_t k = it - warmup;
         cpu[k] = t1 - t0;
         sub_t[k] = t_sub - t0;
         wait_t[k] = t1 - t_sub;
         if (ts[1] >= ts[0])
            gpu[k] = (uint64_t) ((double) (ts[1] - ts[0]) * props.limits.timestampPeriod);
      }
   }

   qsort(cpu, iters, sizeof(*cpu), cmp_u64);
   qsort(gpu, iters, sizeof(*gpu), cmp_u64);
   qsort(sub_t, iters, sizeof(*sub_t), cmp_u64);
   qsort(wait_t, iters, sizeof(*wait_t), cmp_u64);

   printf("device=%s workload=many-cb cbs=%u submits=%u empty=%u image=%ux%u layers=%u "
          "area=%ux%u iters=%u warmup=%u timestamps=1\n",
          props.deviceName, n_cb, submits, empty, w, h, layers, area_w, area_h, iters,
          warmup);
   /* submit_ns is the CPU time of the vkQueueSubmit calls alone (it includes any
    * time the driver spends blocking on a full queue); wait_ns is the CPU time of
    * vkQueueWaitIdle, which is where the GPU completion shows up on the CPU side. */
   printf("submit_ns median=%" PRIu64 " p5=%" PRIu64 " p95=%" PRIu64 "\n",
          percentile(sub_t, iters, 50), percentile(sub_t, iters, 5),
          percentile(sub_t, iters, 95));
   printf("wait_ns median=%" PRIu64 " p5=%" PRIu64 " p95=%" PRIu64 "\n",
          percentile(wait_t, iters, 50), percentile(wait_t, iters, 5),
          percentile(wait_t, iters, 95));
   printf("cpu_ns median=%" PRIu64 " p5=%" PRIu64 " p95=%" PRIu64 "\n",
          percentile(cpu, iters, 50), percentile(cpu, iters, 5), percentile(cpu, iters, 95));
   printf("gpu_ns median=%" PRIu64 " p5=%" PRIu64 " p95=%" PRIu64 "\n",
          percentile(gpu, iters, 50), percentile(gpu, iters, 5), percentile(gpu, iters, 95));
   for (uint32_t i = 0; i < iters; i++)
      printf("iter=%u gpu_ns=%" PRIu64 " cpu_ns=%" PRIu64 "\n", i, gpu[i], cpu[i]);

   free(cpu);
   free(gpu);
   free(sub_t);
   free(wait_t);
   vkFreeCommandBuffers(dev, pool, n_cb + 2, cb);
   vkDestroyCommandPool(dev, pool, NULL);
   vkDestroyQueryPool(dev, query, NULL);
   vkDestroyFramebuffer(dev, framebuffer, NULL);
   vkDestroyRenderPass(dev, render_pass, NULL);
   vkDestroyImageView(dev, view, NULL);
   vkFreeMemory(dev, image_mem, NULL);
   vkDestroyImage(dev, image, NULL);
   vkDestroyDevice(dev, NULL);
   vkDestroyInstance(inst, NULL);
   return 0;
}

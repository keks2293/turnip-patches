/*
 * Deterministic 4-layer single-sample slow GMEM store microbenchmark.
 *
 * The cp-store shape of a740-msaa-store-bench: same 13x11 unaligned render
 * area and same four-layer store, but samples=1, which is what sends the
 * store through store_cp_blit (CP_BLIT per layer, each followed by its own
 * CCU clean) instead of the 3D-blit path the MSAA shape takes.  This is the
 * path candidate 0043 defers the CCU clean on.
 *
 * One command buffer per iteration clears the area with a distinct color on
 * each layer and stores all four layers.  There is no readback or resolve:
 * the timed region is the render pass store itself.  Run under
 * TU_DEBUG=gmem,unaligned_store like the MSAA bench.
 * Output is CLOCK_MONOTONIC_RAW submit+wait ns and core timestamp-query ns
 * with median/p5/p95 and raw per-iteration values.  This is a synthetic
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

#define W 64u
#define H 64u
#define LAYERS 4u
#define AREA_W 13u
#define AREA_H 11u
#define WARMUP 20u
#define ITERS 200u

/* One deferred CCU clean is a fraction of this workload, so the ABBA runner
 * raises the iteration count (CP_STORE_ITERS) and the shape (CP_STORE_LAYERS,
 * CP_STORE_W, CP_STORE_H, CP_STORE_AREA_W, CP_STORE_AREA_H): the clean's work
 * grows with the stored area and its count with the layers, so a ladder over
 * the shape shows whether the hoist costs or saves anything measurable. */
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

#define CHECK(x)                                                            \
   do {                                                                     \
      VkResult r_ = (x);                                                    \
      if (r_ != VK_SUCCESS) {                                               \
         fprintf(stderr, "FATAL %s:%d %s -> %d\n", __FILE__, __LINE__,      \
                 #x, (int) r_);                                             \
         exit(1);                                                           \
      }                                                                     \
   } while (0)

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
   VkApplicationInfo ai = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "a740-cp-store-bench",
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

   uint32_t nq = 0;
   vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, NULL);
   VkQueueFamilyProperties queues[16];
   if (nq > 16)
      nq = 16;
   vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, queues);
   uint32_t qf = UINT32_MAX;
   for (uint32_t i = 0; i < nq; i++) {
      if (queues[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
         qf = i;
         break;
      }
   }
   if (qf == UINT32_MAX)
      return 1;

   float prio = 1.0f;
   VkDeviceQueueCreateInfo qci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueFamilyIndex = qf,
      .queueCount = 1,
      .pQueuePriorities = &prio,
   };
   VkDeviceCreateInfo dci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .queueCreateInfoCount = 1,
      .pQueueCreateInfos = &qci,
   };
   VkDevice dev;
   CHECK(vkCreateDevice(pd, &dci, NULL, &dev));
   VkQueue queue;
   vkGetDeviceQueue(dev, qf, 0, &queue);

   VkPhysicalDeviceMemoryProperties mp;
   vkGetPhysicalDeviceMemoryProperties(pd, &mp);
   uint32_t device_mem = UINT32_MAX;
   for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
      if (device_mem == UINT32_MAX &&
          (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
         device_mem = i;
   }
   if (device_mem == UINT32_MAX)
      return 1;

   const uint32_t layers = env_u32("CP_STORE_LAYERS", LAYERS, 1, 32);
   const uint32_t w = env_u32("CP_STORE_W", W, 16, 4096);
   const uint32_t h = env_u32("CP_STORE_H", H, 16, 4096);
   const uint32_t area_w = env_u32("CP_STORE_AREA_W", AREA_W, 1, w);
   const uint32_t area_h = env_u32("CP_STORE_AREA_H", AREA_H, 1, h);

   VkImageCreateInfo image_ci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = VK_FORMAT_R8_UNORM,
      .extent = { w, h, 1 },
      .mipLevels = 1,
      .arrayLayers = layers,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   };
   VkImage image;
   CHECK(vkCreateImage(dev, &image_ci, NULL, &image));
   VkMemoryRequirements image_req;
   vkGetImageMemoryRequirements(dev, image, &image_req);
   VkMemoryAllocateInfo image_ai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = image_req.size,
      .memoryTypeIndex = device_mem,
   };
   VkDeviceMemory image_mem;
   CHECK(vkAllocateMemory(dev, &image_ai, NULL, &image_mem));
   CHECK(vkBindImageMemory(dev, image, image_mem, 0));

   VkImageViewCreateInfo view_ci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .image = image,
      .viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY,
      .format = VK_FORMAT_R8_UNORM,
      .subresourceRange = {
         .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
         .levelCount = 1,
         .layerCount = layers,
      },
   };
   VkImageView view;
   CHECK(vkCreateImageView(dev, &view_ci, NULL, &view));

   VkAttachmentDescription attachment = {
      .format = VK_FORMAT_R8_UNORM,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
      .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
      .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
      .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
      .finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
   };
   VkAttachmentReference color_ref = {
      .attachment = 0,
      .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
   };
   VkSubpassDescription subpass = {
      .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
      .colorAttachmentCount = 1,
      .pColorAttachments = &color_ref,
   };
   VkRenderPassCreateInfo rp_ci = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
      .attachmentCount = 1,
      .pAttachments = &attachment,
      .subpassCount = 1,
      .pSubpasses = &subpass,
   };
   VkRenderPass render_pass;
   CHECK(vkCreateRenderPass(dev, &rp_ci, NULL, &render_pass));

   VkFramebufferCreateInfo fb_ci = {
      .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
      .renderPass = render_pass,
      .attachmentCount = 1,
      .pAttachments = &view,
      .width = w,
      .height = h,
      .layers = layers,
   };
   VkFramebuffer framebuffer;
   CHECK(vkCreateFramebuffer(dev, &fb_ci, NULL, &framebuffer));

   VkQueryPoolCreateInfo qpci = {
      .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
      .queryType = VK_QUERY_TYPE_TIMESTAMP,
      .queryCount = 2,
   };
   VkQueryPool query;
   CHECK(vkCreateQueryPool(dev, &qpci, NULL, &query));

   VkCommandPoolCreateInfo pool_ci = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .queueFamilyIndex = qf,
   };
   VkCommandPool pool;
   CHECK(vkCreateCommandPool(dev, &pool_ci, NULL, &pool));
   VkCommandBufferAllocateInfo cb_ai = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   };
   VkCommandBuffer cb;
   CHECK(vkAllocateCommandBuffers(dev, &cb_ai, &cb));

   CHECK(vkBeginCommandBuffer(cb, &(VkCommandBufferBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
   }));
   vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, query, 0);
   VkClearValue clear_value = { .color = { .float32 = { 0.f, 0.f, 0.f, 1.f } } };
   vkCmdBeginRenderPass(cb, &(VkRenderPassBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
      .renderPass = render_pass,
      .framebuffer = framebuffer,
      .renderArea = { { 0, 0 }, { area_w, area_h } },
      .clearValueCount = 1,
      .pClearValues = &clear_value,
   }, VK_SUBPASS_CONTENTS_INLINE);
   for (uint32_t i = 0; i < layers; i++) {
      float value = (float) (32 * (i + 1)) / 255.0f;
      vkCmdClearAttachments(cb, 1, &(VkClearAttachment) {
         .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
         .colorAttachment = 0,
         .clearValue = { .color = { .float32 = { value, 0.f, 0.f, 1.f } } },
      }, 1, &(VkClearRect) {
         .rect = { { 0, 0 }, { area_w, area_h } },
         .baseArrayLayer = i,
         .layerCount = 1,
      });
   }
   vkCmdEndRenderPass(cb);
   vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, query, 1);
   CHECK(vkEndCommandBuffer(cb));

   const uint32_t iters = env_u32("CP_STORE_ITERS", ITERS, 10, 100000);
   const uint32_t warmup = env_u32("CP_STORE_WARMUP", WARMUP, 1, 100000);

   uint64_t *cpu = calloc(iters, sizeof(*cpu));
   uint64_t *gpu = calloc(iters, sizeof(*gpu));
   if (!cpu || !gpu)
      return 1;

   for (uint32_t i = 0; i < warmup + iters; i++) {
      vkResetQueryPool(dev, query, 0, 2);
      uint64_t t0 = now_ns();
      VkSubmitInfo submit = {
         .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
         .commandBufferCount = 1,
         .pCommandBuffers = &cb,
      };
      CHECK(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
      CHECK(vkQueueWaitIdle(queue));
      uint64_t t1 = now_ns();
      uint64_t ts[2] = { 0, 0 };
      CHECK(vkGetQueryPoolResults(dev, query, 0, 2, sizeof(ts), ts,
                                  sizeof(uint64_t),
                                  VK_QUERY_RESULT_64_BIT |
                                  VK_QUERY_RESULT_WAIT_BIT));
      if (i >= warmup) {
         uint32_t n = i - warmup;
         cpu[n] = t1 - t0;
         if (ts[1] >= ts[0])
            gpu[n] = (uint64_t) ((double) (ts[1] - ts[0]) *
                                 props.limits.timestampPeriod);
      }
   }

   qsort(cpu, iters, sizeof(*cpu), cmp_u64);
   qsort(gpu, iters, sizeof(*gpu), cmp_u64);

   printf("device=%s workload=cp-store layers=%u samples=1 area=%ux%u "
          "iters=%u warmup=%u timestamps=1\n",
          props.deviceName, layers, area_w, area_h, iters, warmup);
   printf("cpu_ns median=%" PRIu64 " p5=%" PRIu64 " p95=%" PRIu64 "\n",
          percentile(cpu, iters, 50), percentile(cpu, iters, 5),
          percentile(cpu, iters, 95));
   printf("gpu_ns median=%" PRIu64 " p5=%" PRIu64 " p95=%" PRIu64 "\n",
          percentile(gpu, iters, 50), percentile(gpu, iters, 5),
          percentile(gpu, iters, 95));
   for (uint32_t i = 0; i < iters; i++)
      printf("iter=%u gpu_ns=%" PRIu64 " cpu_ns=%" PRIu64 "\n", i, gpu[i], cpu[i]);

   free(cpu);
   free(gpu);
   vkFreeCommandBuffers(dev, pool, 1, &cb);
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

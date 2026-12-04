/*
 * Deterministic 4-layer 4x MSAA slow GMEM store microbenchmark.
 *
 * One command buffer per iteration clears a 13x11 unaligned render area with
 * a distinct color on each layer and stores all four layers.  There is no
 * readback or resolve: the timed region is the render pass store itself.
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
      .pApplicationName = "a740-msaa-store-bench",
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

   VkImageCreateInfo image_ci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = VK_FORMAT_R8_UNORM,
      .extent = { W, H, 1 },
      .mipLevels = 1,
      .arrayLayers = LAYERS,
      .samples = VK_SAMPLE_COUNT_4_BIT,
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
         .layerCount = LAYERS,
      },
   };
   VkImageView view;
   CHECK(vkCreateImageView(dev, &view_ci, NULL, &view));

   VkAttachmentDescription attachment = {
      .format = VK_FORMAT_R8_UNORM,
      .samples = VK_SAMPLE_COUNT_4_BIT,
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
      .width = W,
      .height = H,
      .layers = LAYERS,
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
      .renderArea = { { 0, 0 }, { AREA_W, AREA_H } },
      .clearValueCount = 1,
      .pClearValues = &clear_value,
   }, VK_SUBPASS_CONTENTS_INLINE);
   for (uint32_t i = 0; i < LAYERS; i++) {
      float value = (float) (32 * (i + 1)) / 255.0f;
      vkCmdClearAttachments(cb, 1, &(VkClearAttachment) {
         .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
         .colorAttachment = 0,
         .clearValue = { .color = { .float32 = { value, 0.f, 0.f, 1.f } } },
      }, 1, &(VkClearRect) {
         .rect = { { 0, 0 }, { AREA_W, AREA_H } },
         .baseArrayLayer = i,
         .layerCount = 1,
      });
   }
   vkCmdEndRenderPass(cb);
   vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, query, 1);
   CHECK(vkEndCommandBuffer(cb));

   uint64_t *cpu = calloc(ITERS, sizeof(*cpu));
   uint64_t *gpu = calloc(ITERS, sizeof(*gpu));
   if (!cpu || !gpu)
      return 1;

   for (uint32_t i = 0; i < WARMUP + ITERS; i++) {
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
      if (i >= WARMUP) {
         uint32_t n = i - WARMUP;
         cpu[n] = t1 - t0;
         if (ts[1] >= ts[0])
            gpu[n] = (uint64_t) ((double) (ts[1] - ts[0]) *
                                 props.limits.timestampPeriod);
      }
   }

   qsort(cpu, ITERS, sizeof(*cpu), cmp_u64);
   qsort(gpu, ITERS, sizeof(*gpu), cmp_u64);
   printf("device=%s workload=msaa-store layers=%u samples=4 area=%ux%u "
          "iters=%u warmup=%u timestamps=1\n",
          props.deviceName, LAYERS, AREA_W, AREA_H, ITERS, WARMUP);
   printf("cpu_ns median=%" PRIu64 " p5=%" PRIu64 " p95=%" PRIu64 "\n",
          percentile(cpu, ITERS, 50), percentile(cpu, ITERS, 5),
          percentile(cpu, ITERS, 95));
   printf("gpu_ns median=%" PRIu64 " p5=%" PRIu64 " p95=%" PRIu64 "\n",
          percentile(gpu, ITERS, 50), percentile(gpu, ITERS, 5),
          percentile(gpu, ITERS, 95));
   for (uint32_t i = 0; i < ITERS; i++)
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

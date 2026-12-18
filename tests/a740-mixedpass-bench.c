/*
 * Cost of the generic-clear ordering fix on mixed passes.  Three builds are
 * compared on the same binary:
 *   - upstream base      (generic clear everywhere, the racy fast path)
 *   - MR restrict        (generic clear off in passes with attachment loads)
 *   - WFI variant        (generic clear kept, WFI before the clear)
 *
 * Two workloads, each iteration is one render pass over 1024x1024 with zero
 * draws (no shader needed, begin/end without a pipeline is legal):
 *   clearall - colour CLEAR + depth CLEAR   (the shape the MR does not touch)
 *   mixed    - colour CLEAR + depth LOAD    (the shape the MR restricts)
 *
 * Depth content for the LOAD comes from a one-time vkCmdClearDepthStencilImage.
 * Timing: two timestamp queries around each submitted pass, WARMUP + ITERS
 * iterations, median/p5/p95 reported for GPU (timestamp) and CPU (submit +
 * wait) alike.  Method mirrors tests/a740-candidates-bench.c.
 *
 * Build (container, the device has no compiler):
 *   podman run --rm -v "$REPO/tests":/work:Z -v "$WORK":/out:Z $IMG bash -c \
 *     "dnf -y install gcc vulkan-headers vulkan-loader-devel && \
 *      gcc -O2 -Wall -o /out/a740-mixedpass-bench /work/a740-mixedpass-bench.c \
 *          -lvulkan"
 * Run: VK_DRIVER_FILES=<icd.json> ./a740-mixedpass-bench
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <vulkan/vulkan.h>

#define CHECK(x)                                                              \
   do {                                                                        \
      VkResult r_ = (x);                                                       \
      if (r_ != VK_SUCCESS) {                                                  \
         fprintf(stderr, "FATAL %s:%d %s -> %d\n", __FILE__, __LINE__, #x,     \
                 (int)r_);                                                     \
         exit(1);                                                              \
      }                                                                         \
   } while (0)

#define W 1024
#define H 1024
#define WARMUP 20
#define ITERS 200

static uint64_t
now_ns(void)
{
   struct timespec ts;
   clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
   return (uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec;
}

struct bench {
   VkDevice dev;
   VkQueue queue;
   VkCommandPool pool;
   VkCommandBuffer cb;
   VkImage color, depth;
   VkDeviceMemory color_mem, depth_mem;
   VkRenderPass rp_clearall, rp_mixed;
   VkFramebuffer fb;
   VkQueryPool query;
   double ts_period;
};

static void
run_workload(struct bench *b, bool mixed)
{
   VkRenderPass rp = mixed ? b->rp_mixed : b->rp_clearall;
   uint64_t cpu[ITERS], gpu[ITERS];
   unsigned recorded = 0;

   for (int i = 0; i < WARMUP + ITERS; i++) {
      vkResetQueryPool(b->dev, b->query, 0, 2);
      uint64_t t0 = now_ns();

      CHECK(vkResetCommandBuffer(b->cb, 0));
      CHECK(vkBeginCommandBuffer(b->cb, &(VkCommandBufferBeginInfo) {
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      }));
      vkCmdWriteTimestamp(b->cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, b->query,
                          0);
      const VkClearValue clears[2] = {
         { .color = { 0.0f, 0.5f, 0.0f, 1.0f } },
         { .depthStencil = { 1.0f, 0 } },
      };
      vkCmdBeginRenderPass(b->cb, &(VkRenderPassBeginInfo) {
         .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
         .renderPass = rp,
         .framebuffer = b->fb,
         .renderArea = { .offset = { 0, 0 }, .extent = { W, H } },
         .clearValueCount = 2,
         .pClearValues = clears,
      }, VK_SUBPASS_CONTENTS_INLINE);
      vkCmdEndRenderPass(b->cb);
      vkCmdWriteTimestamp(b->cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, b->query,
                          1);
      CHECK(vkEndCommandBuffer(b->cb));

      VkSubmitInfo si = {
         .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
         .commandBufferCount = 1,
         .pCommandBuffers = &b->cb,
      };
      CHECK(vkQueueSubmit(b->queue, 1, &si, VK_NULL_HANDLE));
      CHECK(vkQueueWaitIdle(b->queue));
      uint64_t t1 = now_ns();

      uint64_t ts[2] = { 0, 0 };
      CHECK(vkGetQueryPoolResults(b->dev, b->query, 0, 2, sizeof(ts), ts,
                                  sizeof(uint64_t),
                                  VK_QUERY_RESULT_64_BIT |
                                  VK_QUERY_RESULT_WAIT_BIT));
      if (i >= WARMUP) {
         cpu[recorded] = t1 - t0;
         if (ts[1] >= ts[0])
            gpu[recorded] = (uint64_t)((double)(ts[1] - ts[0]) *
                                       b->ts_period);
         recorded++;
      }
   }

   /* median/p5/p95 of each array */
   #define PCT(a, n, p)                                          \
      ({                                                         \
         uint64_t s[ITERS];                                      \
         memcpy(s, a, sizeof(uint64_t) * (n));                   \
         for (unsigned x = 1; x < (n); x++)                      \
            for (unsigned y = x; y && s[y - 1] > s[y]; y--) {    \
               uint64_t t = s[y];                                \
               s[y] = s[y - 1];                                  \
               s[y - 1] = t;                                     \
            }                                                     \
         s[(unsigned)((long)(p) * (n) / 100)];                   \
      })

   uint64_t gmed = PCT(gpu, recorded, 50), g5 = PCT(gpu, recorded, 5),
            g95 = PCT(gpu, recorded, 95);
   uint64_t cmed = PCT(cpu, recorded, 50), c5 = PCT(cpu, recorded, 5),
            c95 = PCT(cpu, recorded, 95);
   #undef PCT

   printf("%-9s gpu med=%8llu p5=%8llu p95=%8llu | cpu med=%8llu p5=%8llu "
          "p95=%8llu  (ns, n=%u)\n",
          mixed ? "mixed" : "clearall",
          (unsigned long long)gmed, (unsigned long long)g5,
          (unsigned long long)g95, (unsigned long long)cmed,
          (unsigned long long)c5, (unsigned long long)c95, recorded);
}

int
main(void)
{
   VkApplicationInfo ai = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "a740-mixedpass-bench",
      .apiVersion = VK_API_VERSION_1_3,
   };
   VkInstance inst;
   CHECK(vkCreateInstance(&(VkInstanceCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .pApplicationInfo = &ai,
   },
                          NULL, &inst));

   uint32_t nd = 1;
   VkPhysicalDevice pd;
   CHECK(vkEnumeratePhysicalDevices(inst, &nd, &pd));
   VkPhysicalDeviceProperties props;
   vkGetPhysicalDeviceProperties(pd, &props);
   printf("device: %s (chip_id 0x%08x) %ux%u\n", props.deviceName,
          props.deviceID, W, H);

   uint32_t nq = 16;
   VkQueueFamilyProperties queues[16];
   vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, queues);
   uint32_t qf = UINT32_MAX;
   for (uint32_t i = 0; i < nq; i++)
      if (queues[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
         qf = i;
         break;
      }
   if (qf == UINT32_MAX)
      return 1;

   float prio = 1.0f;
   VkDevice dev;
   CHECK(vkCreateDevice(pd, &(VkDeviceCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .queueCreateInfoCount = 1,
      .pQueueCreateInfos =
         &(VkDeviceQueueCreateInfo) {
            .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
            .queueFamilyIndex = qf,
            .queueCount = 1,
            .pQueuePriorities = &prio,
         },
   },
                        NULL, &dev));
   VkQueue queue;
   vkGetDeviceQueue(dev, qf, 0, &queue);

   VkPhysicalDeviceMemoryProperties mp;
   vkGetPhysicalDeviceMemoryProperties(pd, &mp);
   uint32_t device_mem = UINT32_MAX;
   for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
      if (mp.memoryTypes[i].propertyFlags &
          VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) {
         device_mem = i;
         break;
      }

   struct bench b = { .dev = dev, .queue = queue };
   CHECK(vkCreateCommandPool(dev, &(VkCommandPoolCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .queueFamilyIndex = qf,
   },
                             NULL, &b.pool));
   CHECK(vkAllocateCommandBuffers(dev, &(VkCommandBufferAllocateInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = b.pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   },
                                  &b.cb));

   #define MKIMAGE(out, mem, fmt, usg)                                       \
      do {                                                                     \
         VkImageCreateInfo ici = {                                              \
            .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,                      \
            .format = fmt,                                                     \
            .extent = { W, H, 1 },                                             \
            .usage = usg,                                                    \
            .samples = VK_SAMPLE_COUNT_1_BIT,                               \
            .arrayLayers = 1,                                              \
            .mipLevels = 1,                                                \
            .tiling = VK_IMAGE_TILING_OPTIMAL,                                 \
         };                                                                    \
         CHECK(vkCreateImage(dev, &ici, NULL, &(out)));                        \
         VkMemoryRequirements mr;                                              \
         vkGetImageMemoryRequirements(dev, out, &mr);                          \
         VkMemoryAllocateInfo mai = {                                           \
            .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,                   \
            .allocationSize = mr.size,                                         \
            .memoryTypeIndex = device_mem,                                     \
         };                                                                    \
         CHECK(vkAllocateMemory(dev, &mai, NULL, &(mem)));                     \
         CHECK(vkBindImageMemory(dev, out, mem, 0));                           \
      } while (0)

   MKIMAGE(b.color, b.color_mem, VK_FORMAT_B8G8R8A8_UNORM,
           VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
              VK_IMAGE_USAGE_TRANSFER_DST_BIT);
   MKIMAGE(b.depth, b.depth_mem, VK_FORMAT_D32_SFLOAT_S8_UINT,
           VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
              VK_IMAGE_USAGE_TRANSFER_DST_BIT);

   VkAttachmentDescription atts[2] = {
      {
         .format = VK_FORMAT_B8G8R8A8_UNORM,
         .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
         .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
         .initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
         .finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
      },
      {
         .format = VK_FORMAT_D32_SFLOAT_S8_UINT,
         .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
         .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
         .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
         .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
         .initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
         .finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
      },
   };
   VkSubpassDescription sp = {
      .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
   };
   VkSubpassDependency dep = {
      .srcSubpass = VK_SUBPASS_EXTERNAL,
      .dstSubpass = 0,
      .srcStageMask = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
      .dstStageMask = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
   };
   for (int i = 0; i < 2; i++) {
      atts[1].loadOp = i ? VK_ATTACHMENT_LOAD_OP_LOAD
                         : VK_ATTACHMENT_LOAD_OP_CLEAR;
      CHECK(vkCreateRenderPass(dev, &(VkRenderPassCreateInfo) {
         .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
         .attachmentCount = 2,
         .pAttachments = atts,
         .subpassCount = 1,
         .pSubpasses = &sp,
         .dependencyCount = 1,
         .pDependencies = &dep,
      },
                               NULL, i ? &b.rp_mixed : &b.rp_clearall));
   }

   VkImageView views[2];
   CHECK(vkCreateImageView(dev, &(VkImageViewCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .image = b.color,
      .viewType = VK_IMAGE_VIEW_TYPE_2D,
      .format = VK_FORMAT_B8G8R8A8_UNORM,
      .subresourceRange = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT },
   },
                           NULL, &views[0]));
   CHECK(vkCreateImageView(dev, &(VkImageViewCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .image = b.depth,
      .viewType = VK_IMAGE_VIEW_TYPE_2D,
      .format = VK_FORMAT_D32_SFLOAT_S8_UINT,
      .subresourceRange = { .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT |
                                       VK_IMAGE_ASPECT_STENCIL_BIT },
   },
                           NULL, &views[1]));
   CHECK(vkCreateFramebuffer(dev, &(VkFramebufferCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
      .renderPass = b.rp_mixed,
      .attachmentCount = 2,
      .pAttachments = views,
      .width = W,
      .height = H,
   },
                             NULL, &b.fb));

   CHECK(vkCreateQueryPool(dev, &(VkQueryPoolCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
      .queryType = VK_QUERY_TYPE_TIMESTAMP,
      .queryCount = 2,
   },
                           NULL, &b.query));
   b.ts_period = props.limits.timestampPeriod;

   /* Give the depth attachment real content once, so the LOAD in the mixed
    * workload loads something instead of nothing.
    */
   CHECK(vkResetCommandBuffer(b.cb, 0));
   CHECK(vkBeginCommandBuffer(b.cb, &(VkCommandBufferBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
   }));
   vkCmdPipelineBarrier(b.cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL,
                        1, (VkImageMemoryBarrier[]){
                           {
                              .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                              .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                              .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                              .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                              .image = b.depth,
                              .subresourceRange = { .aspectMask =
                                   VK_IMAGE_ASPECT_DEPTH_BIT |
                                   VK_IMAGE_ASPECT_STENCIL_BIT },
                           },
                        });
   vkCmdClearDepthStencilImage(b.cb, b.depth,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                               &(VkClearDepthStencilValue){ 1.0f, 0 }, 1,
                               &(VkImageSubresourceRange){
                                  .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT |
                                                VK_IMAGE_ASPECT_STENCIL_BIT,
                               });
   vkCmdPipelineBarrier(b.cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0,
                        NULL, 1,
                        (VkImageMemoryBarrier[]){
                           {
                              .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                              .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                              .dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                                           VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                              .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                              .newLayout =
                                 VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                              .image = b.depth,
                              .subresourceRange = { .aspectMask =
                                   VK_IMAGE_ASPECT_DEPTH_BIT |
                                   VK_IMAGE_ASPECT_STENCIL_BIT },
                           },
                        });
   CHECK(vkEndCommandBuffer(b.cb));
   VkSubmitInfo si = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &b.cb,
   };
   CHECK(vkQueueSubmit(b.queue, 1, &si, VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(b.queue));

   run_workload(&b, false);
   run_workload(&b, true);
   return 0;
}
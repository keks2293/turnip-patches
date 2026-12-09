/*
 * What does a multisample resolve cost, in RP and outside it (backlog P2).
 *
 * The row's hypothesis is that resolves which happen outside a render pass read
 * every sample from memory through a shader.  Both halves of that need a number
 * before any code changes, and on this chip the second half is already false:
 * r2d_can_resolve() returns true for everything except integer/depth formats on
 * a702 (tu_clear_blit.cc:4914-4924), so an out-of-renderpass resolve here is the
 * fixed-function path, not r3d.  What is left to price is the traffic the API
 * forces, which is where the modes below differ.  Everything is a clear - there
 * are no shaders - so the timed work is store and resolve traffic only, and the
 * content of the destination is not something this bench claims.
 *
 *   mode 0  MSAA CLEAR -> STORE, with a resolve attachment.
 *           The samples go to memory (samples x bytes) *and* the resolved image
 *           (1 x bytes).  This is the "app stores and resolves" shape.
 *   mode 1  MSAA CLEAR -> DONT_CARE, resolve attachment still declared.
 *           tu_pass.cc:683-700 deletes the resolve when the attachment is not
 *           stored and this is its last use, so nothing leaves the tile: floor.
 *   mode 2  MSAA CLEAR -> STORE, no resolve attachment.  samples x bytes only.
 *   mode 3  mode 0 plus a vkCmdResolveImage after the pass, in the same command
 *           buffer.  3 - 0 is the price of the out-of-renderpass resolve op on
 *           samples that were stored anyway.
 *   mode 4  vkCmdResolveImage alone, no render pass.  The source content is
 *           undefined and undefined is fine here: the op's cost is the point,
 *           and it is the shape a D3D11 ResolveSubresource lowers to when the
 *           driver did not fold the resolve into the pass.
 *   mode 5  one 1x attachment CLEAR -> STORE.  The non-MSAA store, 1 x bytes,
 *           so mode 0 / mode 5 is the MSAA store multiplier.
 *
 * MS_SAMPLES is the sample count, MS_W/MS_H the surface.  Output is
 * CLOCK_MONOTONIC_RAW submit+wait ns and core timestamp-query ns with
 * median/p5/p95 and raw per-iteration values.  This is a synthetic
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

#define CHECK(x)                                                               \
   do {                                                                       \
      VkResult r_ = (x);                                                      \
      if (r_ != VK_SUCCESS) {                                                 \
         fprintf(stderr, "%s:%d: %s -> %d\n", __FILE__, __LINE__, #x, r_);    \
         exit(1);                                                             \
      }                                                                       \
   } while (0)

static uint32_t
env_u32(const char *name, uint32_t dflt)
{
   const char *s = getenv(name);
   if (!s || !*s)
      return dflt;
   return (uint32_t) strtoul(s, NULL, 0);
}

static int64_t
now_ns(void)
{
   struct timespec ts;
   clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
   return (int64_t) ts.tv_sec * 1000000000ll + ts.tv_nsec;
}

static int
cmp_i64(const void *a, const void *b)
{
   int64_t x = *(const int64_t *) a, y = *(const int64_t *) b;
   return x < y ? -1 : (x > y ? 1 : 0);
}

static void
stats(const char *label, int64_t *v, size_t n)
{
   if (!n)
      return;
   qsort(v, n, sizeof(*v), cmp_i64);
   printf("%-12s median=%" PRId64 " p5=%" PRId64 " p95=%" PRId64 " max=%" PRId64 "\n",
          label, v[n / 2], v[(size_t) (n * 0.05)], v[(size_t) (n * 0.95)], v[n - 1]);
   printf("%-12s raw=", "");
   for (size_t i = 0; i < n; i++)
      printf("%" PRId64 ",", v[i]);
   printf("\n");
}

static uint32_t
find_memory(const VkPhysicalDeviceMemoryProperties *mp, uint32_t bits, uint32_t want)
{
   for (uint32_t i = 0; i < mp->memoryTypeCount; i++) {
      if ((bits & (1u << i)) &&
          (mp->memoryTypes[i].propertyFlags & want) == want)
         return i;
   }
   for (uint32_t i = 0; i < mp->memoryTypeCount; i++) {
      if (bits & (1u << i))
         return i;
   }
   fprintf(stderr, "no memory type\n");
   exit(1);
}

int
main(int argc, char **argv)
{
   const uint32_t W = env_u32("MS_W", 1280);
   const uint32_t H = env_u32("MS_H", 720);
   const uint32_t LAYERS = env_u32("MS_LAYERS", 1);
   const uint32_t mode = env_u32("MS_MODE", 0);
   const uint32_t iters = env_u32("MS_ITERS", 60);
   const uint32_t warmup = env_u32("MS_WARMUP", 10);
   const VkSampleCountFlagBits samples =
      (VkSampleCountFlagBits) env_u32("MS_SAMPLES", 4);

   if (mode > 5) {
      fprintf(stderr, "MS_MODE must be 0..5\n");
      return 1;
   }

   VkApplicationInfo ai = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "a740-msaa-resolve-bench",
      .apiVersion = VK_API_VERSION_1_1,
   };
   VkInstanceCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .pApplicationInfo = &ai,
   };
   VkInstance inst;
   CHECK(vkCreateInstance(&ici, NULL, &inst));

   uint32_t npd = 1;
   VkPhysicalDevice pd;
   CHECK(vkEnumeratePhysicalDevices(inst, &npd, &pd));

   const VkFormat fmt = VK_FORMAT_R8G8B8A8_UNORM;
   VkPhysicalDeviceMemoryProperties mp;
   vkGetPhysicalDeviceMemoryProperties(pd, &mp);

   uint32_t nq = 0;
   vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, NULL);
   VkQueueFamilyProperties *queues = calloc(nq, sizeof(*queues));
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

   /* The multisampled surface: rendered in every mode except 4, read as a
    * resolve source in 3 and 4.
    */
   VkImageCreateInfo msaa_ci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = fmt,
      .extent = { W, H, 1 },
      .mipLevels = 1,
      .arrayLayers = LAYERS,
      .samples = samples,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
               VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   };
   VkImage msaa;
   CHECK(vkCreateImage(dev, &msaa_ci, NULL, &msaa));
   VkMemoryRequirements msaa_req;
   vkGetImageMemoryRequirements(dev, msaa, &msaa_req);
   uint32_t mt = find_memory(&mp, msaa_req.memoryTypeBits,
                             VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
   VkMemoryAllocateInfo msaa_ai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = msaa_req.size,
      .memoryTypeIndex = mt,
   };
   VkDeviceMemory msaa_mem;
   CHECK(vkAllocateMemory(dev, &msaa_ai, NULL, &msaa_mem));
   CHECK(vkBindImageMemory(dev, msaa, msaa_mem, 0));

   /* The single-sample destination.  Also the whole workload of mode 5, which
    * is why it carries COLOR_ATTACHMENT too.
    */
   VkImageCreateInfo res_ci = msaa_ci;
   res_ci.samples = VK_SAMPLE_COUNT_1_BIT;
   res_ci.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                  VK_IMAGE_USAGE_TRANSFER_DST_BIT;
   VkImage resolved;
   CHECK(vkCreateImage(dev, &res_ci, NULL, &resolved));
   VkMemoryRequirements res_req;
   vkGetImageMemoryRequirements(dev, resolved, &res_req);
   mt = find_memory(&mp, res_req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
   VkMemoryAllocateInfo res_ai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = res_req.size,
      .memoryTypeIndex = mt,
   };
   VkDeviceMemory res_mem;
   CHECK(vkAllocateMemory(dev, &res_ai, NULL, &res_mem));
   CHECK(vkBindImageMemory(dev, resolved, res_mem, 0));

   VkImageViewCreateInfo view_ci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY,
      .format = fmt,
      .subresourceRange = {
         .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
         .levelCount = 1,
         .layerCount = LAYERS,
      },
   };
   view_ci.image = msaa;
   VkImageView msaa_view;
   CHECK(vkCreateImageView(dev, &view_ci, NULL, &msaa_view));
   view_ci.image = resolved;
   VkImageView res_view;
   CHECK(vkCreateImageView(dev, &view_ci, NULL, &res_view));

   /* Render pass: attachment 0 is the multisampled (or, for mode 5, single
    * sample) target, attachment 1 the resolve destination.  mode 2 and 5 have
    * one attachment; mode 5 has samples = 1 so the resolve slot is meaningless.
    */
   const bool has_res = (mode == 0 || mode == 1 || mode == 3);
   const VkSampleCountFlagBits rp_samples =
      (mode == 5) ? VK_SAMPLE_COUNT_1_BIT : samples;

   VkAttachmentDescription atts[2] = {
      [0] = {
         .format = fmt,
         .samples = rp_samples,
         .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
         .storeOp = (mode == 1) ? VK_ATTACHMENT_STORE_OP_DONT_CARE
                                : VK_ATTACHMENT_STORE_OP_STORE,
         .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
         .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
         .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
         .finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
      },
      [1] = {
         .format = fmt,
         .samples = VK_SAMPLE_COUNT_1_BIT,
         .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
         .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
         .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
         .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
         .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
         .finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
      },
   };
   VkAttachmentReference color_ref = {
      .attachment = 0,
      .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
   };
   VkAttachmentReference resolve_ref = {
      .attachment = 1,
      .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
   };
   VkSubpassDescription subpass = {
      .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
      .colorAttachmentCount = 1,
      .pColorAttachments = &color_ref,
      .pResolveAttachments = has_res ? &resolve_ref : NULL,
   };
   VkRenderPassCreateInfo rp_ci = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
      .attachmentCount = has_res ? 2 : 1,
      .pAttachments = atts,
      .subpassCount = 1,
      .pSubpasses = &subpass,
   };
   VkRenderPass render_pass;
   CHECK(vkCreateRenderPass(dev, &rp_ci, NULL, &render_pass));

   VkImageView fb_views[2] = { msaa_view, res_view };
   if (mode == 5)
      fb_views[0] = res_view;
   VkFramebufferCreateInfo fb_ci = {
      .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
      .renderPass = render_pass,
      .attachmentCount = has_res ? 2 : 1,
      .pAttachments = fb_views,
      .width = W,
      .height = H,
      .layers = LAYERS,
   };
   VkFramebuffer framebuffer;
   CHECK(vkCreateFramebuffer(dev, &fb_ci, NULL, &framebuffer));

   VkQueryPoolCreateInfo qpci = {
      .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
      .queryType = VK_QUERY_TYPE_TIMESTAMP,
      .queryCount = 2 * 64,
   };
   VkQueryPool query;
   CHECK(vkCreateQueryPool(dev, &qpci, NULL, &query));

   VkCommandPoolCreateInfo pool_ci = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .queueFamilyIndex = qf,
   };
   VkCommandPool pool;
   CHECK(vkCreateCommandPool(dev, &pool_ci, NULL, &pool));

   const VkClearValue clear = { .color = { { 0.25f, 0.5f, 0.75f, 1.0f } } };

   int64_t *wall = calloc(iters, sizeof(*wall));
   int64_t *gpu = calloc(iters, sizeof(*gpu));
   const double tick = 1000.0 / 19.2; /* placeholder, replaced below */
   (void) tick;

   /* Timestamps are core-clock ticks; the ratio to ns is read from the device
    * the same way every other bench here does it.
    */
   float period = 1.0f;
   {
      VkPhysicalDeviceProperties props;
      vkGetPhysicalDeviceProperties(pd, &props);
      period = props.limits.timestampPeriod;
   }

   uint32_t frame = 0;
   for (uint32_t i = 0; i < iters + warmup; i++) {
      VkCommandBuffer cb;
      VkCommandBufferAllocateInfo cbai = {
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
         .commandPool = pool,
         .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
         .commandBufferCount = 1,
      };
      CHECK(vkAllocateCommandBuffers(dev, &cbai, &cb));

      VkCommandBufferBeginInfo bi = {
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
         .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
      };
      CHECK(vkBeginCommandBuffer(cb, &bi));

      const uint32_t qi = (frame % 64) * 2;
      vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, query, qi);

      if (mode == 4) {
         /* No render pass at all: the resolve reads whatever the multisampled
          * image holds.  Layouts are set by the barrier the op needs.
          */
         VkImageMemoryBarrier bars[2] = {
            {
               .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
               .srcAccessMask = 0,
               .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
               .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
               .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
               .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
               .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
               .image = msaa,
               .subresourceRange = {
                  .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                  .levelCount = 1,
                  .layerCount = LAYERS,
               },
            },
            {
               .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
               .srcAccessMask = 0,
               .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
               .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
               .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
               .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
               .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
               .image = resolved,
               .subresourceRange = {
                  .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                  .levelCount = 1,
                  .layerCount = LAYERS,
               },
            },
         };
         vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                              VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0,
                              NULL, 2, bars);

         VkImageResolve res = {
            .srcSubresource = {
               .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
               .layerCount = LAYERS,
            },
            .dstSubresource = {
               .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
               .layerCount = LAYERS,
            },
            .extent = { W, H, 1 },
         };
         vkCmdResolveImage(cb, msaa, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           resolved, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                           &res);
      } else {
         VkRenderPassBeginInfo rpbi = {
            .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
            .renderPass = render_pass,
            .framebuffer = framebuffer,
            .renderArea = { { 0, 0 }, { W, H } },
            .clearValueCount = 1,
            .pClearValues = &clear,
         };
         vkCmdBeginRenderPass(cb, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
         vkCmdEndRenderPass(cb);

         if (mode == 3) {
            /* The samples are in memory now, so this is the D3D-style pattern:
             * the same data resolved again outside the pass.
             */
            VkImageMemoryBarrier bars[2] = {
               {
                  .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                  .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                  .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
                  .oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                  .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                  .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                  .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                  .image = msaa,
                  .subresourceRange = {
                     .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                     .levelCount = 1,
                     .layerCount = LAYERS,
                  },
               },
               {
                  .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                  .srcAccessMask = 0,
                  .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                  .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                  .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                  .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                  .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                  .image = resolved,
                  .subresourceRange = {
                     .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                     .levelCount = 1,
                     .layerCount = LAYERS,
                  },
               },
            };
            vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                 VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0,
                                 NULL, 2, bars);

            VkImageResolve r = {
               .srcSubresource = {
                  .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                  .layerCount = LAYERS,
               },
               .dstSubresource = {
                  .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                  .layerCount = LAYERS,
               },
               .extent = { W, H, 1 },
            };
            vkCmdResolveImage(cb, msaa, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                              resolved, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                              &r);
         }
      }

      vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, query, qi + 1);
      CHECK(vkEndCommandBuffer(cb));

      CHECK(vkQueueSubmit(queue, 1,
                          &(VkSubmitInfo){
                             .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                             .commandBufferCount = 1,
                             .pCommandBuffers = &cb,
                          },
                          VK_NULL_HANDLE));

      const int64_t t0 = now_ns();
      CHECK(vkQueueWaitIdle(queue));
      const int64_t t1 = now_ns();

      uint64_t ts[2];
      CHECK(vkGetQueryPoolResults(dev, query, qi, 2, sizeof(ts), ts,
                                  sizeof(ts[0]),
                                  VK_QUERY_RESULT_64_BIT));

      if (i >= warmup) {
         const size_t k = i - warmup;
         wall[k] = t1 - t0;
         gpu[k] = (int64_t) ((double) (ts[1] - ts[0]) * period);
      }
      frame++;
      vkFreeCommandBuffers(dev, pool, 1, &cb);
   }

   const uint64_t pixel_bytes = (uint64_t) W * H * 4u * LAYERS;
   printf("device-query work=msaa-resolve mode=%" PRIu32 " samples=%" PRIu32
          " area=%" PRIu32 "x%" PRIu32 " layers=%" PRIu32
          " resolve=%s store_samples=%s surface=%" PRIu64 "KiB samples_kib=%" PRIu64
          " iters=%" PRIu32 "\n",
          mode, (uint32_t) samples, W, H, LAYERS,
          (mode == 0 || mode == 1 || mode == 3 || mode == 4) ? "yes" : "no",
          (mode == 0 || mode == 2 || mode == 3) ? "yes" : "no",
          pixel_bytes / 1024, pixel_bytes * samples / 1024, iters);
   stats("submit_wait", wall, iters);
   stats("gpu_ns", gpu, iters);

   free(wall);
   free(gpu);
   free(queues);

   vkDestroyQueryPool(dev, query, NULL);
   vkDestroyFramebuffer(dev, framebuffer, NULL);
   vkDestroyRenderPass(dev, render_pass, NULL);
   vkDestroyImageView(dev, msaa_view, NULL);
   vkDestroyImageView(dev, res_view, NULL);
   vkDestroyImage(dev, msaa, NULL);
   vkDestroyImage(dev, resolved, NULL);
   vkFreeMemory(dev, msaa_mem, NULL);
   vkFreeMemory(dev, res_mem, NULL);
   vkDestroyCommandPool(dev, pool, NULL);
   vkDestroyDevice(dev, NULL);
   vkDestroyInstance(inst, NULL);
   return 0;
}

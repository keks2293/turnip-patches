/*
 * Is QCTDD12766770 needed?  The quirk (upstream: a7xx gen3 only) sends every
 * VK_FORMAT_R8G8_* vkCmdClearColorImage() to cp_blit instead of the generic
 * clear, because of a Qualcomm TDD fault: "Clearing VK_FORMAT_R8G8_* with
 * fast-clear value, certain dimensions (e.g. 960x540), and having GMEM
 * renderpass afterwards".  The full faulty set is unknown, so this probe
 * sweeps a grid around the documented shape and checks for a GPU fault, a
 * hang, or wrong pixels.
 *
 * Per case (format x extent x clear colour, RS_ITERS iterations):
 *   vkCmdClearColorImage() of a whole R8G8 image with a uniform colour
 *   (every uniform colour is a fast-clear value for the event-write path),
 *   then a GMEM renderpass over the same image (LOAD, a scissored full-
 *   screen draw as a marker, STORE), then a copy to host and a full
 *   readback check: every texel outside the marker must hold the clear
 *   colour's R|G, every texel inside must hold the marker's.
 *
 * The A/B is the driver flag alone: the same binary on a build with
 * QCTDD12766770 = True on a7xx gen2 (generic clear kept away from R8G8)
 * and on one without it (R8G8 goes through the generic clear).  A fault
 * shows as a device loss or a hang here and as a "*** gpu fault" line in
 * dmesg; wrong pixels show as a readback mismatch.
 *
 * Build (the device has no compiler; use a container):
 *   podman run --rm -v "$REPO/tests":/work:Z -v "$WORK":/out:Z $IMG bash -c \
 *     "dnf -y install gcc vulkan-headers vulkan-loader-devel && \
 *      gcc -O2 -Wall -o /out/a740-r8g8-fastclear-stress \
 *          -I/work /work/a740-r8g8-fastclear-stress.c -lvulkan"
 * Run:
 *   VK_DRIVER_FILES=<icd.json> ./a740-r8g8-fastclear-stress
 * Exit 0 = no fault, no hang, every readback exact.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>
#include <vulkan/vulkan.h>

#include "a740-lrz-tile-frag-spv.h"
#include "a740-lrz-tile-vert-spv.h"

#define CHECK(x)                                                              \
   do {                                                                        \
      VkResult r_ = (x);                                                       \
      if (r_ != VK_SUCCESS) {                                                  \
         fprintf(stderr, "FATAL %s:%d %s -> %d\n", __FILE__, __LINE__, #x,     \
                 (int)r_);                                                     \
         exit(1);                                                              \
      }                                                                         \
   } while (0)

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

/* The scissored marker rectangle inside every renderpass. */
#define MARKER 32

struct fixture {
   VkDevice dev;
   VkQueue queue;
   uint32_t device_mem;
   uint32_t host_mem;
   VkCommandPool pool;
   VkPipelineLayout layout;
   VkPipeline pipeline;
   VkBuffer staging;
   void *staging_map;
};

struct case_desc {
   const char *tag;
   VkFormat format;
   uint32_t width;
   uint32_t height;
   uint32_t clear_color; /* packed R in byte0 like the driver reads it */
};

/* The stored byte a normalised float lands as in an 8-bit SNORM channel:
 * round(f * 127) clamped to [-127, 127], two's-complement byte.
 */
static uint8_t
snorm_byte(float f)
{
   int v = (int)lrintf(f * 127.0f);
   if (v > 127)
      v = 127;
   if (v < -127)
      v = -127;
   return (uint8_t)(v < 0 ? v + 256 : v);
}

/* What the clear colour's R and G components land as, per format.  The clear
 * value reaches the driver per VkClearColorValue: normalised floats for
 * UNORM/SNORM (so the byte is the SNORM encoding of c/255), the component
 * itself for UINT/SINT.
 */
static void
expected_clear_bytes(const struct case_desc *c, uint8_t *r, uint8_t *g)
{
   uint8_t cr = c->clear_color & 0xff, cg = (c->clear_color >> 8) & 0xff;
   if (c->format == VK_FORMAT_R8G8_SNORM) {
      *r = snorm_byte(cr / 255.0f);
      *g = snorm_byte(cg / 255.0f);
   } else {
      *r = cr;
      *g = cg;
   }
}

/* The marker draw writes normalised floats; what they land as.  UINT/SINT
 * packing of a float is not something this probe predicts, so those formats
 * get mr = mg = UINT8_MAX as "do not check the marker, only the clear".
 */
static void
expected_marker_bytes(VkFormat format, uint8_t *r, uint8_t *g)
{
   switch (format) {
   case VK_FORMAT_R8G8_UNORM:
      *r = 102; /* round(0.4 * 255) */
      *g = 153; /* round(0.6 * 255) */
      break;
   case VK_FORMAT_R8G8_SNORM:
      *r = snorm_byte(0.4f);
      *g = snorm_byte(0.6f);
      break;
   default:
      *r = *g = UINT8_MAX;
      break;
   }
}

static uint32_t
bad_pixels(const struct case_desc *c, const void *map, uint8_t mr, uint8_t mg)
{
   /* R8G8 readback is two bytes per texel; bufferRowLength is w texels. */
   const uint16_t *px = map;
   uint32_t bad = 0;
   bool printed = false;
   uint8_t cr, cg;
   expected_clear_bytes(c, &cr, &cg);

   for (uint32_t y = 0; y < c->height; y++) {
      for (uint32_t x = 0; x < c->width; x++) {
         bool in_marker = x < MARKER && y < MARKER;
         /* The marker draw still runs for UINT/SINT - it forces real fragment
          * work through GMEM - but what a normalised float lands as in an
          * integer channel is not what this probe predicts, so the marker
          * rectangle is only checked for the normalised formats.
          */
         if (in_marker && (c->format == VK_FORMAT_R8G8_UINT ||
                           c->format == VK_FORMAT_R8G8_SINT))
            continue;
         uint8_t wr = in_marker ? mr : cr;
         uint8_t wg = in_marker ? mg : cg;
         uint16_t v = px[(size_t)y * c->width + x];
         if ((v & 0xff) != wr || ((v >> 8) & 0xff) != wg) {
            if (!printed) {
               printf("  first bad (%u,%u) want %02x%02x got %02x%02x\n", x,
                      y, wg, wr, (v >> 8) & 0xff, v & 0xff);
               printed = true;
            }
            bad++;
         }
      }
   }
   return bad;
}

static uint32_t
run_case(struct fixture *fx, const struct case_desc *c, uint32_t iter)
{
   VkImageCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = c->format,
      .extent = { c->width, c->height, 1 },
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
               VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
               VK_IMAGE_USAGE_TRANSFER_DST_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   };
   VkImage image;
   CHECK(vkCreateImage(fx->dev, &ici, NULL, &image));

   VkMemoryRequirements mr;
   vkGetImageMemoryRequirements(fx->dev, image, &mr);
   VkMemoryAllocateInfo ai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = mr.size,
      .memoryTypeIndex = fx->device_mem,
   };
   VkDeviceMemory mem;
   CHECK(vkAllocateMemory(fx->dev, &ai, NULL, &mem));
   CHECK(vkBindImageMemory(fx->dev, image, mem, 0));

   VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
   VkRenderPassCreateInfo rpci = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
      .attachmentCount = 1,
      .pAttachments =
         &(VkAttachmentDescription){
            .format = c->format,
            .samples = VK_SAMPLE_COUNT_1_BIT,
            .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
            .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
            .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
            .initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            .finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
         },
      .subpassCount = 1,
      .pSubpasses =
         &(VkSubpassDescription){
            .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
            .colorAttachmentCount = 1,
            .pColorAttachments =
               &(VkAttachmentReference){
                  .attachment = 0,
                  .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
               },
         },
      .dependencyCount = 1,
      .pDependencies =
         &(VkSubpassDependency){
            .srcSubpass = VK_SUBPASS_EXTERNAL,
            .dstSubpass = 0,
            .srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            .dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT,
         },
   };
   VkRenderPass rp;
   CHECK(vkCreateRenderPass(fx->dev, &rpci, NULL, &rp));

   VkImageViewCreateInfo vi = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .image = image,
      .viewType = VK_IMAGE_VIEW_TYPE_2D,
      .format = c->format,
      .subresourceRange = { .aspectMask = aspect,
                            .levelCount = 1,
                            .layerCount = 1 },
   };
   VkImageView view;
   CHECK(vkCreateImageView(fx->dev, &vi, NULL, &view));

   VkFramebufferCreateInfo fci = {
      .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
      .renderPass = rp,
      .attachmentCount = 1,
      .pAttachments = &view,
      .width = c->width,
      .height = c->height,
      .layers = 1,
   };
   VkFramebuffer fb;
   CHECK(vkCreateFramebuffer(fx->dev, &fci, NULL, &fb));

   VkCommandBuffer cb;
   VkCommandBufferAllocateInfo cbai = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = fx->pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   };
   CHECK(vkAllocateCommandBuffers(fx->dev, &cbai, &cb));
   CHECK(vkBeginCommandBuffer(cb, &(VkCommandBufferBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
   }));

   const VkImageSubresourceRange range = {
      .aspectMask = aspect,
      .levelCount = 1,
      .layerCount = 1,
   };
   vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1,
                        &(VkImageMemoryBarrier) {
                           .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                           .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                           .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                           .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                           .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                           .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                           .image = image,
                           .subresourceRange = range,
                        });
   /* The clear color array elements map to R, G, B, A in order, and the
    * member matches the format's numeric type: normalised floats for
    * UNORM/SNORM, the integer members for UINT/SINT (VkClearColorValue).
    */
   VkClearColorValue clr = {};
   uint8_t cr = c->clear_color & 0xff, cg = (c->clear_color >> 8) & 0xff;
   if (c->format == VK_FORMAT_R8G8_UNORM || c->format == VK_FORMAT_R8G8_SNORM) {
      clr.float32[0] = cr / 255.0f;
      clr.float32[1] = cg / 255.0f;
   } else if (c->format == VK_FORMAT_R8G8_UINT) {
      clr.uint32[0] = cr;
      clr.uint32[1] = cg;
   } else {
      clr.int32[0] = (int8_t)cr;
      clr.int32[1] = (int8_t)cg;
   }
   vkCmdClearColorImage(cb, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &clr,
                        1, &range);
   vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0,
                        NULL, 0, NULL, 1,
                        &(VkImageMemoryBarrier) {
                           .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                           .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                           .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                                            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                           .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                           .newLayout =
                              VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                           .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                           .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                           .image = image,
                           .subresourceRange = range,
                        });

   VkRenderPassBeginInfo bi = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
      .renderPass = rp,
      .framebuffer = fb,
      .renderArea = { .offset = { 0, 0 },
                      .extent = { c->width, c->height } },
   };
   vkCmdBeginRenderPass(cb, &bi, VK_SUBPASS_CONTENTS_INLINE);
   vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, fx->pipeline);
   vkCmdSetViewport(cb, 0, 1,
                    &(VkViewport){ .x = 0,
                                   .y = 0,
                                   .width = (float)c->width,
                                   .height = (float)c->height,
                                   .minDepth = 0,
                                   .maxDepth = 1 });
   vkCmdSetScissor(cb, 0, 1,
                   &(VkRect2D){ .offset = { 0, 0 },
                                .extent = { MARKER, MARKER } });
   /* The PC block is { float z; vec4 color; }: z at 0, color at 16. */
   const float pcdata[8] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.4f, 0.6f, 0.0f, 1.0f };
   vkCmdPushConstants(cb, fx->layout,
                      VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                      0, sizeof(pcdata), pcdata);
   vkCmdDraw(cb, 3, 1, 0, 0);
   vkCmdEndRenderPass(cb);

   vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1,
                        &(VkImageMemoryBarrier) {
                           .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                           .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                           .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
                           .oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                           .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                           .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                           .image = image,
                           .subresourceRange = range,
                        });
   vkCmdCopyImageToBuffer(cb, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          fx->staging, 1,
                          &(VkBufferImageCopy) {
                             .bufferOffset = 0,
                             .bufferRowLength = c->width,
                             .bufferImageHeight = c->height,
                             .imageSubresource = {
                                .aspectMask = aspect,
                                .mipLevel = 0,
                                .baseArrayLayer = 0,
                                .layerCount = 1,
                             },
                             .imageOffset = { 0, 0, 0 },
                             .imageExtent = { c->width, c->height, 1 },
                          });
   CHECK(vkEndCommandBuffer(cb));

   VkSubmitInfo si = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &cb,
   };
   CHECK(vkQueueSubmit(fx->queue, 1, &si, VK_NULL_HANDLE));
   VkResult wait = vkQueueWaitIdle(fx->queue);
   if (wait != VK_SUCCESS) {
      printf("case=%s iter=%u WAIT-FAILED -> %d (device loss or hang)\n",
             c->tag, iter, (int)wait);
      exit(1);
   }

   uint8_t exp_mr, exp_mg;
   expected_marker_bytes(c->format, &exp_mr, &exp_mg);
   uint32_t bad = bad_pixels(c, fx->staging_map, exp_mr, exp_mg);
   if (bad)
      printf("case=%s iter=%u bad=%u of %u\n", c->tag, iter, bad,
             c->width * c->height);

   vkFreeCommandBuffers(fx->dev, fx->pool, 1, &cb);
   vkDestroyFramebuffer(fx->dev, fb, NULL);
   vkDestroyImageView(fx->dev, view, NULL);
   vkDestroyRenderPass(fx->dev, rp, NULL);
   vkDestroyImage(fx->dev, image, NULL);
   vkFreeMemory(fx->dev, mem, NULL);
   return bad;
}

int
main(void)
{
   static const VkFormat formats[] = {
      VK_FORMAT_R8G8_UNORM, VK_FORMAT_R8G8_SNORM,
      VK_FORMAT_R8G8_UINT,  VK_FORMAT_R8G8_SINT,
   };
   /* Around the documented faulty shape (960x540) plus ordinary sizes. */
   static const uint32_t extents[][2] = {
      { 960, 540 }, { 956, 540 }, { 964, 540 }, { 960, 536 }, { 960, 544 },
      { 952, 532 }, { 968, 548 }, { 944, 528 }, { 640, 480 }, { 1280, 720 },
      { 512, 512 }, { 16, 16 },
   };
   static const uint32_t colors[] = {
      0x00000000u, 0xff808080u, 0xffffffffu, 0xff4080c0u,
   };
   uint32_t iters = 4;
   const char *e = getenv("RS_ITERS");
   if (e)
      iters = strtoul(e, NULL, 0);

   VkApplicationInfo ai = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "a740-r8g8-fastclear-stress",
      .apiVersion = VK_API_VERSION_1_1,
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
   printf("device: %s (chip_id 0x%08x), iters=%u\n", props.deviceName,
          props.deviceID, iters);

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
   VkDeviceCreateInfo dci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .queueCreateInfoCount = 1,
      .pQueueCreateInfos =
         &(VkDeviceQueueCreateInfo) {
            .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
            .queueFamilyIndex = qf,
            .queueCount = 1,
            .pQueuePriorities = &prio,
         },
   };
   VkDevice dev;
   CHECK(vkCreateDevice(pd, &dci, NULL, &dev));
   VkQueue queue;
   vkGetDeviceQueue(dev, qf, 0, &queue);

   VkPhysicalDeviceMemoryProperties mp;
   vkGetPhysicalDeviceMemoryProperties(pd, &mp);
   uint32_t device_mem = UINT32_MAX, host_mem = UINT32_MAX;
   for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
      VkMemoryPropertyFlags f = mp.memoryTypes[i].propertyFlags;
      if (device_mem == UINT32_MAX && (f & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
         device_mem = i;
      if (host_mem == UINT32_MAX && (f & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) &&
          (f & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))
         host_mem = i;
   }

   VkCommandPoolCreateInfo pci = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .queueFamilyIndex = qf,
   };
   VkCommandPool pool;
   CHECK(vkCreateCommandPool(dev, &pci, NULL, &pool));

   VkPushConstantRange pcr = {
      .stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
      .offset = 0,
      .size = 32,
   };
   VkPipelineLayoutCreateInfo plci = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .pushConstantRangeCount = 1,
      .pPushConstantRanges = &pcr,
   };
   VkPipelineLayout layout;
   CHECK(vkCreatePipelineLayout(dev, &plci, NULL, &layout));

   /* Pipeline: same two stages as the other probes, no depth attachment in
    * the renderpass here, so the depth test must be off. */
   VkShaderModule vert, frag;
   CHECK(vkCreateShaderModule(dev, &(VkShaderModuleCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = sizeof(a740_lrz_tile_vert_spv),
      .pCode = a740_lrz_tile_vert_spv,
   },
                              NULL, &vert));
   CHECK(vkCreateShaderModule(dev, &(VkShaderModuleCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = sizeof(a740_lrz_tile_frag_spv),
      .pCode = a740_lrz_tile_frag_spv,
   },
                              NULL, &frag));
   VkPipelineShaderStageCreateInfo stages[2] = {
      {
         .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
         .stage = VK_SHADER_STAGE_VERTEX_BIT,
         .module = vert,
         .pName = "main",
      },
      {
         .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
         .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
         .module = frag,
         .pName = "main",
      },
   };
   VkPipelineVertexInputStateCreateInfo vis = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
   };
   VkPipelineInputAssemblyStateCreateInfo ias = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
   };
   VkPipelineViewportStateCreateInfo vps = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
      .viewportCount = 1,
      .scissorCount = 1,
   };
   VkPipelineRasterizationStateCreateInfo rs = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
      .polygonMode = VK_POLYGON_MODE_FILL,
      .cullMode = VK_CULL_MODE_NONE,
      .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
      .lineWidth = 1.0f,
   };
   VkPipelineMultisampleStateCreateInfo mss = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
      .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
   };
   VkPipelineDepthStencilStateCreateInfo dss = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
      .depthTestEnable = VK_FALSE,
      .depthWriteEnable = VK_FALSE,
   };
   VkPipelineColorBlendAttachmentState blend = {
      .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                        VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT,
   };
   VkPipelineColorBlendStateCreateInfo cbs = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
      .attachmentCount = 1,
      .pAttachments = &blend,
   };
   VkDynamicState dynamics[] = { VK_DYNAMIC_STATE_VIEWPORT,
                                 VK_DYNAMIC_STATE_SCISSOR };
   VkPipelineDynamicStateCreateInfo dsi = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
      .dynamicStateCount = ARRAY_SIZE(dynamics),
      .pDynamicStates = dynamics,
   };
   VkGraphicsPipelineCreateInfo gpi = {
      .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
      .stageCount = 2,
      .pStages = stages,
      .pVertexInputState = &vis,
      .pInputAssemblyState = &ias,
      .pViewportState = &vps,
      .pRasterizationState = &rs,
      .pMultisampleState = &mss,
      .pDepthStencilState = &dss,
      .pColorBlendState = &cbs,
      .pDynamicState = &dsi,
      .layout = layout,
   };
   VkPipeline pipeline;
   CHECK(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gpi, NULL,
                                   &pipeline));

   VkDeviceSize max_size = 0;
   for (unsigned i = 0; i < ARRAY_SIZE(extents); i++) {
      VkDeviceSize s = (VkDeviceSize)extents[i][0] * extents[i][1] * 2;
      if (s > max_size)
         max_size = s;
   }
   VkBufferCreateInfo bci = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = max_size,
      .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
   };
   VkBuffer staging;
   CHECK(vkCreateBuffer(dev, &bci, NULL, &staging));
   VkMemoryRequirements br;
   vkGetBufferMemoryRequirements(dev, staging, &br);
   VkMemoryAllocateInfo bai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = br.size,
      .memoryTypeIndex = host_mem,
   };
   VkDeviceMemory staging_mem;
   CHECK(vkAllocateMemory(dev, &bai, NULL, &staging_mem));
   CHECK(vkBindBufferMemory(dev, staging, staging_mem, 0));
   void *staging_map;
   CHECK(vkMapMemory(dev, staging_mem, 0, VK_WHOLE_SIZE, 0, &staging_map));

   struct fixture fx = {
      .dev = dev,
      .queue = queue,
      .device_mem = device_mem,
      .host_mem = host_mem,
      .pool = pool,
      .layout = layout,
      .pipeline = pipeline,
      .staging = staging,
      .staging_map = staging_map,
   };

   uint32_t cases = 0, iters_total = 0, bad_cases = 0;
   for (unsigned fi = 0; fi < ARRAY_SIZE(formats); fi++) {
      for (unsigned ei = 0; ei < ARRAY_SIZE(extents); ei++) {
         for (unsigned ci = 0; ci < ARRAY_SIZE(colors); ci++) {
            static const char *const fmt_names[] = {
               "r8g8unorm", "r8g8snorm", "r8g8uint", "r8g8sint",
            };
            char tag[64];
            snprintf(tag, sizeof(tag), "%s_%ux%u_c%08x",
                     fmt_names[fi], extents[ei][0], extents[ei][1], colors[ci]);
            struct case_desc c = {
               .tag = tag,
               .format = formats[fi],
               .width = extents[ei][0],
               .height = extents[ei][1],
               .clear_color = colors[ci],
            };
            uint32_t bad_iter = 0;
            printf("case %s\n", tag);
            fflush(stdout);
            for (uint32_t it = 0; it < iters; it++) {
               uint32_t bad = run_case(&fx, &c, it);
               bad_iter += bad != 0;
               iters_total++;
            }
            bad_cases += bad_iter;
            cases++;
         }
      }
   }

   printf("DONE cases=%u iters=%u bad_cases=%u\n", cases, iters_total,
          bad_cases);
   return bad_cases ? 1 : 0;
}
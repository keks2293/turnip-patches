/*
 * Does an out-of-renderpass resolve average the samples, or read one per pixel?
 *
 * The question comes from the r2d resolve path: `tu_CmdResolveImage2` calls
 * `ops->setup()` with `VK_SAMPLE_COUNT_1_BIT` on the r2d side
 * (`tu_clear_blit.cc:4950-4953`), so nothing in the 2D state says the source has
 * four samples. `results/msaa-resolve-price.log` priced that path at 1.5-1.6x an
 * in-renderpass resolve and could not say whether the answer is even right,
 * because that bench clears and never draws: a clear writes every sample of a
 * pixel with the same value, so averaging and picking sample 0 look identical.
 *
 * Partial coverage separates them. The workload draws a rotated flat-white
 * triangle (a740-msaa-edge-*.glsl) into a 4x RGBA8 attachment cleared to black.
 * Pixels along the edge hold one, two or three covered samples out of four, so a
 * resolve that averages produces R in {64, 128, 192} there and one that reads a
 * single sample can only produce 0 or 255. Two arms, one command buffer:
 *
 *   in_rp   the render pass resolves into dst_a through a resolve attachment.
 *           This is the control: the CCU path, whose averaging is not in doubt.
 *           If this arm shows no intermediate bytes, the probe proves nothing and
 *           says so (the geometry did not produce partial coverage).
 *   out_rp  the samples are stored and then resolved with vkCmdResolveImage,
 *           which is the path under test.
 *
 * Output is one histogram line per arm plus a verdict, machine readable:
 *
 *   arm=in_rp hist=0:N,64:N,128:N,192:N,255:N,other:N intermediate=N
 *   verdict=out_rp-reads-one-sample | both-average | in_rp-also-binary
 *
 * The same geometry and the same pipeline state are used for both arms, and the
 * arms are also compared byte for byte, so a difference cannot be blamed on the
 * workload.
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#include "a740-msaa-edge-frag-spv.h"
#include "a740-msaa-edge-vert-spv.h"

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

static VkShaderModule
make_shader(VkDevice dev, const uint32_t *spv, size_t len)
{
   VkShaderModuleCreateInfo ci = {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = len,
      .pCode = spv,
   };
   VkShaderModule m;
   CHECK(vkCreateShaderModule(dev, &ci, NULL, &m));
   return m;
}

static uint32_t
find_memory(const VkPhysicalDeviceMemoryProperties *mp, uint32_t bits, uint32_t want)
{
   for (uint32_t i = 0; i < mp->memoryTypeCount; i++) {
      if ((bits & (1u << i)) &&
          (mp->memoryTypes[i].propertyFlags & want) == want)
         return i;
   }
   fprintf(stderr, "no memory type for flags 0x%x\n", want);
   exit(1);
}

static void
make_image(VkDevice dev, const VkPhysicalDeviceMemoryProperties *mp, uint32_t W,
           uint32_t H, uint32_t layers, VkSampleCountFlagBits samples,
           VkImageUsageFlags usage, VkImage *out_image, VkDeviceMemory *out_mem)
{
   VkImageCreateInfo ci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = VK_FORMAT_R8G8B8A8_UNORM,
      .extent = { W, H, 1 },
      .mipLevels = 1,
      .arrayLayers = layers,
      .samples = samples,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = usage,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   };
   CHECK(vkCreateImage(dev, &ci, NULL, out_image));
   VkMemoryRequirements req;
   vkGetImageMemoryRequirements(dev, *out_image, &req);
   VkMemoryAllocateInfo ai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = req.size,
      .memoryTypeIndex = find_memory(mp, req.memoryTypeBits,
                                     VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
   };
   CHECK(vkAllocateMemory(dev, &ai, NULL, out_mem));
   CHECK(vkBindImageMemory(dev, *out_image, *out_mem, 0));
}

static void
make_view(VkDevice dev, VkImage image, uint32_t layers, VkImageView *out)
{
   VkImageViewCreateInfo ci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .image = image,
      .viewType = layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY
                             : VK_IMAGE_VIEW_TYPE_2D,
      .format = VK_FORMAT_R8G8B8A8_UNORM,
      .subresourceRange = {
         .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
         .levelCount = 1,
         .layerCount = layers,
      },
   };
   CHECK(vkCreateImageView(dev, &ci, NULL, out));
}

/* R-channel buckets. 64/128/192 are one, two and three covered samples of four;
 * 0 and 255 are no coverage and full coverage. The tolerance of one absorbs the
 * round-to-nearest of 255/4 = 63.75.
 */
struct hist {
   uint32_t c0, c64, c128, c192, c255, other;
};

static void
bucket(struct hist *h, uint8_t v)
{
   if (v <= 1)
      h->c0++;
   else if (v >= 63 && v <= 65)
      h->c64++;
   else if (v >= 127 && v <= 129)
      h->c128++;
   else if (v >= 191 && v <= 193)
      h->c192++;
   else if (v >= 254)
      h->c255++;
   else
      h->other++;
}

int
main(void)
{
   const uint32_t W = env_u32("MS_W", 512);
   const uint32_t H = env_u32("MS_H", 512);
   const uint32_t LAYERS = env_u32("MS_LAYERS", 1);
   const VkSampleCountFlagBits SAMPLES =
      (VkSampleCountFlagBits) env_u32("MS_SAMPLES", 4);

   VkApplicationInfo ai = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "a740-msaa-resolve-sample-probe",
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

   const VkImageUsageFlags msaa_usage =
      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
   const VkImageUsageFlags dst_usage =
      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
      VK_IMAGE_USAGE_TRANSFER_SRC_BIT;

   VkImage msaa_a, dst_a, msaa_b, dst_b;
   VkDeviceMemory msaa_a_mem, dst_a_mem, msaa_b_mem, dst_b_mem;
   make_image(dev, &mp, W, H, LAYERS, SAMPLES, msaa_usage, &msaa_a, &msaa_a_mem);
   make_image(dev, &mp, W, H, LAYERS, VK_SAMPLE_COUNT_1_BIT, dst_usage, &dst_a,
              &dst_a_mem);
   make_image(dev, &mp, W, H, LAYERS, SAMPLES, msaa_usage, &msaa_b, &msaa_b_mem);
   make_image(dev, &mp, W, H, LAYERS, VK_SAMPLE_COUNT_1_BIT, dst_usage, &dst_b,
              &dst_b_mem);

   VkImageView msaa_a_v, dst_a_v, msaa_b_v, dst_b_v;
   make_view(dev, msaa_a, LAYERS, &msaa_a_v);
   make_view(dev, dst_a, LAYERS, &dst_a_v);
   make_view(dev, msaa_b, LAYERS, &msaa_b_v);
   make_view(dev, dst_b, LAYERS, &dst_b_v);

   /* arm in_rp: the pass resolves into dst_a. The attachment must be STOREd or
    * tu_pass.cc:683-700 deletes the resolve, so this arm also writes the samples
    * like arm out_rp does - the two arms differ in one thing only, where the
    * resolve is executed.
    */
   VkAttachmentDescription atts_a[2] = {
      [0] = {
         .format = VK_FORMAT_R8G8B8A8_UNORM,
         .samples = SAMPLES,
         .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
         .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
         .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
         .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
         .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
         .finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
      },
      [1] = {
         .format = VK_FORMAT_R8G8B8A8_UNORM,
         .samples = VK_SAMPLE_COUNT_1_BIT,
         .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
         .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
         .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
         .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
         .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
         .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
      },
   };
   VkAttachmentReference color_a = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
   VkAttachmentReference resolve_a = {
      1, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
   };
   VkSubpassDescription sub_a = {
      .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
      .colorAttachmentCount = 1,
      .pColorAttachments = &color_a,
      .pResolveAttachments = &resolve_a,
   };
   VkRenderPassCreateInfo rp_a_ci = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
      .attachmentCount = 2,
      .pAttachments = atts_a,
      .subpassCount = 1,
      .pSubpasses = &sub_a,
   };
   VkRenderPass rp_a;
   CHECK(vkCreateRenderPass(dev, &rp_a_ci, NULL, &rp_a));

   VkAttachmentDescription att_b = {
      .format = VK_FORMAT_R8G8B8A8_UNORM,
      .samples = SAMPLES,
      .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
      .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
      .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
      .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
      .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
   };
   VkSubpassDescription sub_b = {
      .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
      .colorAttachmentCount = 1,
      .pColorAttachments = &color_a, /* attachment 0 again */
   };
   VkRenderPassCreateInfo rp_b_ci = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
      .attachmentCount = 1,
      .pAttachments = &att_b,
      .subpassCount = 1,
      .pSubpasses = &sub_b,
   };
   VkRenderPass rp_b;
   CHECK(vkCreateRenderPass(dev, &rp_b_ci, NULL, &rp_b));

   VkFramebufferCreateInfo fb_ci = {
      .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
      .width = W,
      .height = H,
      .layers = LAYERS,
   };
   VkImageView fba[2] = { msaa_a_v, dst_a_v };
   VkImageView fbb[1] = { msaa_b_v };
   VkFramebuffer fb_a, fb_b;
   fb_ci.renderPass = rp_a;
   fb_ci.attachmentCount = 2;
   fb_ci.pAttachments = fba;
   CHECK(vkCreateFramebuffer(dev, &fb_ci, NULL, &fb_a));
   fb_ci.renderPass = rp_b;
   fb_ci.attachmentCount = 1;
   fb_ci.pAttachments = fbb;
   CHECK(vkCreateFramebuffer(dev, &fb_ci, NULL, &fb_b));

   VkShaderModule vert =
      make_shader(dev, a740_msaa_edge_vert_spv, sizeof(a740_msaa_edge_vert_spv));
   VkShaderModule frag =
      make_shader(dev, a740_msaa_edge_frag_spv, sizeof(a740_msaa_edge_frag_spv));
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
   VkPipelineVertexInputStateCreateInfo vi = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
   };
   VkPipelineInputAssemblyStateCreateInfo ia = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
   };
   VkViewport vp = { 0.0f, 0.0f, (float) W, (float) H, 0.0f, 1.0f };
   VkRect2D scissor = { { 0, 0 }, { W, H } };
   VkPipelineViewportStateCreateInfo vps = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
      .viewportCount = 1,
      .pViewports = &vp,
      .scissorCount = 1,
      .pScissors = &scissor,
   };
   VkPipelineRasterizationStateCreateInfo rs = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
      .polygonMode = VK_POLYGON_MODE_FILL,
      .cullMode = VK_CULL_MODE_NONE,
      .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
      .lineWidth = 1.0f,
   };
   VkPipelineMultisampleStateCreateInfo ms = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
      .rasterizationSamples = SAMPLES,
   };
   VkPipelineColorBlendAttachmentState cba = {
      .blendEnable = VK_FALSE,
      .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                        VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT,
   };
   VkPipelineColorBlendStateCreateInfo cb = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
      .attachmentCount = 1,
      .pAttachments = &cba,
   };
   /* Nothing dynamic: the viewport and scissor are the whole surface, so the two
    * arms cannot differ in state.
    */
   VkPipelineDynamicStateCreateInfo ds = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
      .dynamicStateCount = 0,
   };
   VkGraphicsPipelineCreateInfo gpi = {
      .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
      .stageCount = 2,
      .pStages = stages,
      .pVertexInputState = &vi,
      .pInputAssemblyState = &ia,
      .pViewportState = &vps,
      .pRasterizationState = &rs,
      .pMultisampleState = &ms,
      .pColorBlendState = &cb,
      .pDynamicState = &ds,
   };
   VkPipelineCache pcache;
   VkPipelineCacheCreateInfo pci = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO,
   };
   CHECK(vkCreatePipelineCache(dev, &pci, NULL, &pcache));
   VkPipeline pipe_a, pipe_b;
   gpi.renderPass = rp_a;
   gpi.subpass = 0;
   CHECK(vkCreateGraphicsPipelines(dev, pcache, 1, &gpi, NULL, &pipe_a));
   gpi.renderPass = rp_b;
   CHECK(vkCreateGraphicsPipelines(dev, pcache, 1, &gpi, NULL, &pipe_b));

   const size_t bytes = (size_t) W * H * 4 * LAYERS;
   VkBuffer buf_a, buf_b;
   VkDeviceMemory buf_a_mem, buf_b_mem;
   {
      VkBufferCreateInfo bci = {
         .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
         .size = bytes,
         .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
         .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      };
      CHECK(vkCreateBuffer(dev, &bci, NULL, &buf_a));
      CHECK(vkCreateBuffer(dev, &bci, NULL, &buf_b));
      VkMemoryRequirements req;
      vkGetBufferMemoryRequirements(dev, buf_a, &req);
      const uint32_t mt =
         find_memory(&mp, req.memoryTypeBits,
                     VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
      VkMemoryAllocateInfo bai = {
         .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
         .allocationSize = req.size,
         .memoryTypeIndex = mt,
      };
      CHECK(vkAllocateMemory(dev, &bai, NULL, &buf_a_mem));
      CHECK(vkBindBufferMemory(dev, buf_a, buf_a_mem, 0));
      vkGetBufferMemoryRequirements(dev, buf_b, &req);
      bai.allocationSize = req.size;
      CHECK(vkAllocateMemory(dev, &bai, NULL, &buf_b_mem));
      CHECK(vkBindBufferMemory(dev, buf_b, buf_b_mem, 0));
   }

   VkCommandPoolCreateInfo pool_ci = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .queueFamilyIndex = qf,
   };
   VkCommandPool pool;
   CHECK(vkCreateCommandPool(dev, &pool_ci, NULL, &pool));
   VkCommandBuffer cb2;
   VkCommandBufferAllocateInfo cbai = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   };
   CHECK(vkAllocateCommandBuffers(dev, &cbai, &cb2));
   VkCommandBufferBeginInfo bi = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
   };
   CHECK(vkBeginCommandBuffer(cb2, &bi));

   const VkClearValue clear_black[2] = {
      { .color = { { 0.0f, 0.0f, 0.0f, 1.0f } } },
      { .color = { { 0.0f, 0.0f, 0.0f, 1.0f } } },
   };

   /* arm in_rp */
   {
      VkRenderPassBeginInfo rp = {
         .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
         .renderPass = rp_a,
         .framebuffer = fb_a,
         .renderArea = { { 0, 0 }, { W, H } },
         .clearValueCount = 2,
         .pClearValues = clear_black,
      };
      vkCmdBeginRenderPass(cb2, &rp, VK_SUBPASS_CONTENTS_INLINE);
      vkCmdBindPipeline(cb2, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_a);
      vkCmdDraw(cb2, 3, 1, 0, 0);
      vkCmdEndRenderPass(cb2);
   }

   /* dst_a reaches TRANSFER_SRC (its pass left it COLOR_ATTACHMENT_OPTIMAL) */
   {
      VkImageMemoryBarrier bar = {
         .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
         .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
         .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
         .oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
         .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
         .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
         .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
         .image = dst_a,
         .subresourceRange = {
            .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
            .levelCount = 1,
            .layerCount = LAYERS,
         },
      };
      vkCmdPipelineBarrier(cb2, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                           VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL,
                           1, &bar);
   }

   /* arm out_rp: the pass leaves the samples in msaa_b memory, the resolve then
    * reads them back. dst_b needs TRANSFER_DST first.
    */
   {
      VkImageMemoryBarrier bar = {
         .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
         .srcAccessMask = 0,
         .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
         .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
         .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
         .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
         .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
         .image = dst_b,
         .subresourceRange = {
            .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
            .levelCount = 1,
            .layerCount = LAYERS,
         },
      };
      vkCmdPipelineBarrier(cb2, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                           VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL,
                           1, &bar);
   }
   {
      VkRenderPassBeginInfo rp = {
         .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
         .renderPass = rp_b,
         .framebuffer = fb_b,
         .renderArea = { { 0, 0 }, { W, H } },
         .clearValueCount = 1,
         .pClearValues = clear_black,
      };
      vkCmdBeginRenderPass(cb2, &rp, VK_SUBPASS_CONTENTS_INLINE);
      vkCmdBindPipeline(cb2, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_b);
      vkCmdDraw(cb2, 3, 1, 0, 0);
      vkCmdEndRenderPass(cb2);
   }
   {
      VkImageMemoryBarrier bar = {
         .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
         .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
         .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
         .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
         .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
         .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
         .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
         .image = msaa_b,
         .subresourceRange = {
            .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
            .levelCount = 1,
            .layerCount = LAYERS,
         },
      };
      vkCmdPipelineBarrier(cb2, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                           VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL,
                           1, &bar);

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
      vkCmdResolveImage(cb2, msaa_b, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst_b,
                        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &res);
   }
   {
      VkImageMemoryBarrier bar = {
         .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
         .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
         .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
         .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
         .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
         .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
         .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
         .image = dst_b,
         .subresourceRange = {
            .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
            .levelCount = 1,
            .layerCount = LAYERS,
         },
      };
      vkCmdPipelineBarrier(cb2, VK_PIPELINE_STAGE_TRANSFER_BIT,
                           VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL,
                           1, &bar);
   }

   VkBufferImageCopy region = {
      .imageSubresource = {
         .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
         .layerCount = LAYERS,
      },
      .imageExtent = { W, H, 1 },
   };
   vkCmdCopyImageToBuffer(cb2, dst_a, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          buf_a, 1, &region);
   vkCmdCopyImageToBuffer(cb2, dst_b, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          buf_b, 1, &region);
   CHECK(vkEndCommandBuffer(cb2));

   CHECK(vkQueueSubmit(queue, 1,
                       &(VkSubmitInfo){
                          .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                          .commandBufferCount = 1,
                          .pCommandBuffers = &cb2,
                       },
                       VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(queue));

   void *map_a, *map_b;
   CHECK(vkMapMemory(dev, buf_a_mem, 0, bytes, 0, &map_a));
   CHECK(vkMapMemory(dev, buf_b_mem, 0, bytes, 0, &map_b));

   struct hist ha = { 0 }, hb = { 0 };
   const uint8_t *pa = map_a, *pb = map_b;
   uint32_t first_diff = UINT32_MAX, n_diff = 0;
   uint32_t ch_diff[4] = { 0, 0, 0, 0 };
   /* A handful of the differences, with their bytes, so a difference in one
    * channel (alpha is the candidate) is visible without a second run.
    */
   uint32_t shown = 0;
   const size_t n_px = (size_t) W * H * LAYERS;
   for (size_t i = 0; i < n_px; i++) {
      bucket(&ha, pa[i * 4]);
      bucket(&hb, pb[i * 4]);
      if (memcmp(pa + i * 4, pb + i * 4, 4) != 0) {
         n_diff++;
         for (uint32_t c = 0; c < 4; c++) {
            if (pa[i * 4 + c] != pb[i * 4 + c])
               ch_diff[c]++;
         }
         if (first_diff == UINT32_MAX)
            first_diff = (uint32_t) i;
         if (shown < 6) {
            printf("diff px=%u (%u,%u) in_rp=%u,%u,%u,%u out_rp=%u,%u,%u,%u\n",
                   (unsigned) i, (unsigned) (i % W), (unsigned) (i / W),
                   pa[i * 4], pa[i * 4 + 1], pa[i * 4 + 2], pa[i * 4 + 3],
                   pb[i * 4], pb[i * 4 + 1], pb[i * 4 + 2], pb[i * 4 + 3]);
            shown++;
         }
      }
   }

   const uint32_t inter_a = ha.c64 + ha.c128 + ha.c192;
   const uint32_t inter_b = hb.c64 + hb.c128 + hb.c192;

   printf("probe=msaa-resolve-sample area=%ux%u layers=%u samples=%u\n", W, H,
          LAYERS, (unsigned) SAMPLES);
   printf("arm=in_rp  hist=0:%u,64:%u,128:%u,192:%u,255:%u,other:%u intermediate=%u\n",
          ha.c0, ha.c64, ha.c128, ha.c192, ha.c255, ha.other, inter_a);
   printf("arm=out_rp hist=0:%u,64:%u,128:%u,192:%u,255:%u,other:%u intermediate=%u\n",
          hb.c0, hb.c64, hb.c128, hb.c192, hb.c255, hb.other, inter_b);
   printf("arms_differ_pixels=%u by_channel=r:%u,g:%u,b:%u,a:%u first_diff=%d\n",
          n_diff, ch_diff[0], ch_diff[1], ch_diff[2], ch_diff[3],
          first_diff == UINT32_MAX ? -1 : (int) first_diff);

   const char *verdict;
   if (inter_a == 0)
      verdict = "inconclusive-in-rp-also-binary";
   else if (inter_b == 0)
      verdict = "out_rp-reads-one-sample";
   else if (n_diff == 0)
      verdict = "both-average-identical";
   else
      verdict = "both-average-but-differ";
   printf("verdict=%s\n", verdict);

   vkUnmapMemory(dev, buf_a_mem);
   vkUnmapMemory(dev, buf_b_mem);

   vkDestroyBuffer(dev, buf_a, NULL);
   vkDestroyBuffer(dev, buf_b, NULL);
   vkFreeMemory(dev, buf_a_mem, NULL);
   vkFreeMemory(dev, buf_b_mem, NULL);
   vkDestroyPipeline(dev, pipe_a, NULL);
   vkDestroyPipeline(dev, pipe_b, NULL);
   vkDestroyPipelineCache(dev, pcache, NULL);
   vkDestroyShaderModule(dev, vert, NULL);
   vkDestroyShaderModule(dev, frag, NULL);
   vkDestroyFramebuffer(dev, fb_a, NULL);
   vkDestroyFramebuffer(dev, fb_b, NULL);
   vkDestroyRenderPass(dev, rp_a, NULL);
   vkDestroyRenderPass(dev, rp_b, NULL);
   vkDestroyImageView(dev, msaa_a_v, NULL);
   vkDestroyImageView(dev, dst_a_v, NULL);
   vkDestroyImageView(dev, msaa_b_v, NULL);
   vkDestroyImageView(dev, dst_b_v, NULL);
   vkDestroyImage(dev, msaa_a, NULL);
   vkDestroyImage(dev, dst_a, NULL);
   vkDestroyImage(dev, msaa_b, NULL);
   vkDestroyImage(dev, dst_b, NULL);
   vkFreeMemory(dev, msaa_a_mem, NULL);
   vkFreeMemory(dev, dst_a_mem, NULL);
   vkFreeMemory(dev, msaa_b_mem, NULL);
   vkFreeMemory(dev, dst_b_mem, NULL);
   vkDestroyCommandPool(dev, pool, NULL);
   vkDestroyDevice(dev, NULL);
   free(queues);
   vkDestroyInstance(inst, NULL);
   return 0;
}

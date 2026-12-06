/*
 * Multi-tile LRZ probe for the A740 (a7xx gen2).
 *
 * The driver re-emits LRZ state before every gmem tile because of
 * skipsaverestore, and on A7xx that includes a conditional LRZ buffer flip
 * guarded by the CP_REG_TEST FIRST_TILE predicate.  A flip is only needed once
 * per renderpass, so the predicate can be replaced by a record-time flag.  This
 * probe is the functional gate for that change: it renders the same content
 * through renderpasses of different depth load ops and checks that depth was
 * actually stored and that the depth test both accepted and rejected what it
 * should have, which is what a wrong LRZ buffer or a missing/extra flip breaks.
 *
 * What each case proves:
 *   - one draw at depth 0.5 over a cleared depth image: the fragments must have
 *     been drawn at all (a wrongly rejecting LRZ direction drops them, and the
 *     colour would stay the clear colour);
 *   - a second draw behind it at depth 0.75 with COMPARE_OP_LESS: it must be
 *     rejected (an LRZ which fails to reject, or a flip that lost the stored
 *     direction, lets it through and paints the surface red);
 *   - a single-tile renderpass: the first tile of a renderpass has to behave
 *     exactly as it does now;
 *   - two renderpasses with depth LOAD_OP_LOAD in the second one: that is the
 *     reuse_previous_state path, where no flip is emitted at all.
 *
 * Packet counts are collected separately from RD dumps of this probe (see
 * docs/a740-packet-count-evidence.md for the cffdump recipe).
 *
 * STATUS (2026-12-06): this probe is a gate now, and it took two probe fixes to
 * get there - both in this file, neither in the driver:
 *
 *  - The expected colour word was built the wrong way round: R=64,G=128,B=192
 *    in B8G8R8A8_UNORM reads back as the little-endian uint32 0xFF4080C0, and
 *    the literal here was 0xFFC08040, which is the R8G8B8A8 order.  With that
 *    fixed, the three single-renderpass cases match on colour.
 *  - The depth expectation used the GL mapping ((z + 1) / 2), but Vulkan maps
 *    NDC z onto depth directly, so every correct surface read back as wrong by
 *    exactly that transform, and the "in front" draw at z = -0.5 was clipped
 *    away before it could write anything (z_c must be in [0, w] in Vulkan).
 *    That is the whole of results/lrz-tile-probe-diagnosis.log: the A2D copy
 *    was reading the real surface and the surface really held 0.0, which is
 *    the depth draw_c1 of that version wrote.  tests/a740-depth-sample-probe.c
 *    confirms it from the other side, by reading a render-pass-written D32
 *    through both the copy and a compute texelFetch against a Vulkan-correct
 *    expectation: both routes return the written value, bad=0.
 *
 * With z = 0.5 / 0.75 / 0.25 the probe checks what it was written to check:
 * the draw is accepted, the behind draw is rejected, and the LOAD pass sees
 * the stored depth and accepts a nearer draw.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#include "a740-lrz-tile-frag-spv.h"
#include "a740-lrz-tile-vert-spv.h"

#define CHECK(x)                                                              \
   do {                                                                       \
      VkResult r_ = (x);                                                      \
      if (r_ != VK_SUCCESS) {                                                 \
         fprintf(stderr, "FATAL %s:%d %s -> %d\n", __FILE__, __LINE__, #x,    \
                 (int) r_);                                                   \
         exit(1);                                                             \
      }                                                                       \
   } while (0)

#define MAX_W 1024
#define MAX_H 1024

/* Push constants: float z at offset 0, vec4 color at offset 16. */
struct pc {
   float z;
   float pad[3];
   float color[4];
};

struct draw {
   float z;
   float color[4];
   uint32_t rgba_bytes; /* what color must land in B8G8R8A8 as a little-endian word */
};

struct rp {
   VkAttachmentLoadOp color_load;
   VkAttachmentLoadOp depth_load;
   const struct draw *draws;
   unsigned ndraws;
};

struct case_desc {
   const char *name;
   uint32_t width, height;
   const struct rp *rps;
   unsigned nrps;
   const struct draw *want; /* expected final colour and depth */
};

static const struct draw draw_c1 = {
   .z = 0.5f,
   .color = { 64.0f / 255.0f, 128.0f / 255.0f, 192.0f / 255.0f, 1.0f },
   .rgba_bytes = 0xFF4080C0u, /* R=64 G=128 B=192 A=255, little-endian over B8G8R8A8 */
};
static const struct draw draw_c2 = {
   .z = 0.75f, /* behind draw_c1 with COMPARE_OP_LESS -> must be rejected */
   .color = { 1.0f, 0.0f, 0.0f, 1.0f },
   .rgba_bytes = 0xFFFF0000u,
};
static const struct draw draw_c3 = {
   .z = 0.25f, /* in front of draw_c1 -> must be accepted */
   .color = { 0.0f, 1.0f, 0.0f, 1.0f },
   .rgba_bytes = 0xFF00FF00u,
};

static uint32_t
fbits (float f)
{
   uint32_t u;
   memcpy(&u, &f, sizeof(u));
   return u;
}

/* Framebuffer depth for a clip-space z.  Vulkan keeps z_c in [0, w] and the
 * viewport maps NDC z onto [minDepth, maxDepth] = [0, 1] with no
 * (z + 1) / 2 step, so the NDC z *is* the depth.  The GL mapping this probe
 * used first read every correct surface as wrong by exactly that transform,
 * and a negative z is clipped away before any depth is written. */
static uint32_t
expected_depth_bits (const struct draw *d)
{
   return fbits(d->z);
}

static const struct rp rp_single_clear[] = {
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_CLEAR, &draw_c1, 1 },
};
static const struct rp rp_two_draws[] = {
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_CLEAR,
     (const struct draw[]){ draw_c1, draw_c2 }, 2 },
};
static const struct rp rp_reuse[] = {
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_CLEAR, &draw_c1, 1 },
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_LOAD, &draw_c3, 1 },
};

static const struct case_desc cases[] = {
   { "clear-onetile", 256, 256, rp_single_clear, 1, &draw_c1 },
   { "clear-multitile", 1024, 1024, rp_single_clear, 1, &draw_c1 },
   { "reject-behind", 1024, 1024, rp_two_draws, 1, &draw_c1 },
   { "load-reuses-lrz", 1024, 1024, rp_reuse, 2, &draw_c3 },
};

struct fixture {
   VkInstance inst;
   VkPhysicalDevice pd;
   VkDevice dev;
   VkQueue queue;
   uint32_t qf;
   uint32_t device_mem, host_mem;
   VkImage color, depth;
   VkDeviceMemory color_mem, depth_mem;
   VkImageView color_view, depth_view;
   VkBuffer color_buf, depth_buf;
   VkDeviceMemory color_buf_mem, depth_buf_mem;
   void *color_map, *depth_map;
   VkCommandPool pool;
   VkRenderPass rp_clear, rp_load;
   VkDescriptorSetLayout empty_dsl;
   VkPipelineLayout pipeline_layout;
   VkPipeline pipeline_clear, pipeline_load;
   bool readback_done;
};

static void
fixture_init (struct fixture *fx)
{
   VkApplicationInfo ai = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .apiVersion = VK_API_VERSION_1_1,
   };
   VkInstanceCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .pApplicationInfo = &ai,
   };
   CHECK(vkCreateInstance(&ici, NULL, &fx->inst));

   uint32_t nd = 0;
   CHECK(vkEnumeratePhysicalDevices(fx->inst, &nd, NULL));
   if (!nd)
      exit(1);
   VkPhysicalDevice devices[8];
   if (nd > 8)
      nd = 8;
   CHECK(vkEnumeratePhysicalDevices(fx->inst, &nd, devices));
   fx->pd = devices[0];

   VkPhysicalDeviceProperties props;
   vkGetPhysicalDeviceProperties(fx->pd, &props);
   printf("device: %s (vendor 0x%04x, chip_id 0x%08x)\n", props.deviceName,
          props.vendorID, props.deviceID);

   uint32_t nq = 0;
   vkGetPhysicalDeviceQueueFamilyProperties(fx->pd, &nq, NULL);
   VkQueueFamilyProperties queues[16];
   if (nq > 16)
      nq = 16;
   vkGetPhysicalDeviceQueueFamilyProperties(fx->pd, &nq, queues);
   fx->qf = UINT32_MAX;
   for (uint32_t i = 0; i < nq; i++) {
      if (queues[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
         fx->qf = i;
         break;
      }
   }
   if (fx->qf == UINT32_MAX)
      exit(1);

   float prio = 1.0f;
   VkDeviceQueueCreateInfo qci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueFamilyIndex = fx->qf,
      .queueCount = 1,
      .pQueuePriorities = &prio,
   };
   VkDeviceCreateInfo dci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .queueCreateInfoCount = 1,
      .pQueueCreateInfos = &qci,
   };
   CHECK(vkCreateDevice(fx->pd, &dci, NULL, &fx->dev));
   vkGetDeviceQueue(fx->dev, fx->qf, 0, &fx->queue);

   VkPhysicalDeviceMemoryProperties mp;
   vkGetPhysicalDeviceMemoryProperties(fx->pd, &mp);
   fx->device_mem = fx->host_mem = UINT32_MAX;
   for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
      VkMemoryPropertyFlags flags = mp.memoryTypes[i].propertyFlags;
      if (fx->device_mem == UINT32_MAX &&
          (flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
         fx->device_mem = i;
      if (fx->host_mem == UINT32_MAX &&
          (flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) &&
          (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))
         fx->host_mem = i;
   }
   if (fx->device_mem == UINT32_MAX || fx->host_mem == UINT32_MAX)
      exit(1);
}

static void
create_attachment (struct fixture *fx, VkFormat format, VkImageUsageFlags usage,
                   VkImageAspectFlags aspect, VkImage *image,
                   VkDeviceMemory *memory, VkImageView *view)
{
   VkImageCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = format,
      .extent = { MAX_W, MAX_H, 1 },
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = usage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   };
   CHECK(vkCreateImage(fx->dev, &ici, NULL, image));

   VkMemoryRequirements req;
   vkGetImageMemoryRequirements(fx->dev, *image, &req);
   VkMemoryAllocateInfo ai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = req.size,
      .memoryTypeIndex = fx->device_mem,
   };
   CHECK(vkAllocateMemory(fx->dev, &ai, NULL, memory));
   CHECK(vkBindImageMemory(fx->dev, *image, *memory, 0));

   VkImageViewCreateInfo vci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .image = *image,
      .viewType = VK_IMAGE_VIEW_TYPE_2D,
      .format = format,
      .subresourceRange = { .aspectMask = aspect, .levelCount = 1, .layerCount = 1 },
   };
   CHECK(vkCreateImageView(fx->dev, &vci, NULL, view));
}

static void
create_readback (struct fixture *fx, VkBuffer *buffer, VkDeviceMemory *memory,
                 void **map)
{
   VkBufferCreateInfo bci = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = (VkDeviceSize) MAX_W * MAX_H * 4,
      .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
   };
   CHECK(vkCreateBuffer(fx->dev, &bci, NULL, buffer));

   VkMemoryRequirements req;
   vkGetBufferMemoryRequirements(fx->dev, *buffer, &req);
   VkMemoryAllocateInfo ai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = req.size,
      .memoryTypeIndex = fx->host_mem,
   };
   CHECK(vkAllocateMemory(fx->dev, &ai, NULL, memory));
   CHECK(vkBindBufferMemory(fx->dev, *buffer, *memory, 0));
   CHECK(vkMapMemory(fx->dev, *memory, 0, VK_WHOLE_SIZE, 0, map));
   /* Fill with a pattern the render pass cannot produce. Without it, a copy that
    * wrote nothing and a copy that wrote zeros look the same, and that difference
    * is the whole question when a case reports 100% bad. */
   memset(*map, 0xa5, (size_t) MAX_W * MAX_H * 4);
}

static VkRenderPass
create_renderpass (struct fixture *fx, VkAttachmentLoadOp depth_load,
                   VkImageLayout color_initial, VkImageLayout depth_initial)
{
   VkAttachmentDescription atts[2] = {
      [0] =
         {
            .format = VK_FORMAT_B8G8R8A8_UNORM,
            .samples = VK_SAMPLE_COUNT_1_BIT,
            .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
            .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
            .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
            .initialLayout = color_initial,
            .finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
         },
      [1] =
         {
            .format = VK_FORMAT_D32_SFLOAT,
            .samples = VK_SAMPLE_COUNT_1_BIT,
            .loadOp = depth_load,
            .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
            .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
            .initialLayout = depth_initial,
            .finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
         },
   };
   VkAttachmentReference color_ref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
   VkAttachmentReference depth_ref = {
      1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL
   };
   VkSubpassDescription subpass = {
      .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
      .colorAttachmentCount = 1,
      .pColorAttachments = &color_ref,
      .pDepthStencilAttachment = &depth_ref,
   };
   VkSubpassDependency dep = {
      .srcSubpass = VK_SUBPASS_EXTERNAL,
      .dstSubpass = 0,
      .srcStageMask = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
      .dstStageMask = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
      .srcAccessMask = 0,
      .dstAccessMask = 0,
      .dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT,
   };
   VkRenderPassCreateInfo rpi = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
      .attachmentCount = 2,
      .pAttachments = atts,
      .subpassCount = 1,
      .pSubpasses = &subpass,
      .dependencyCount = 1,
      .pDependencies = &dep,
   };
   VkRenderPass rp;
   CHECK(vkCreateRenderPass(fx->dev, &rpi, NULL, &rp));
   return rp;
}

static VkShaderModule
create_shader (struct fixture *fx, const uint32_t *words, size_t count)
{
   VkShaderModuleCreateInfo sci = {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = count * sizeof(uint32_t),
      .pCode = words,
   };
   VkShaderModule module;
   CHECK(vkCreateShaderModule(fx->dev, &sci, NULL, &module));
   return module;
}

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

static VkPipeline
create_pipeline (struct fixture *fx, VkRenderPass rp, VkPipelineLayout layout)
{
   VkShaderModule vert =
      create_shader(fx, a740_lrz_tile_vert_spv, ARRAY_SIZE(a740_lrz_tile_vert_spv));
   VkShaderModule frag =
      create_shader(fx, a740_lrz_tile_frag_spv, ARRAY_SIZE(a740_lrz_tile_frag_spv));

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
      .depthTestEnable = VK_TRUE,
      .depthWriteEnable = VK_TRUE,
      .depthCompareOp = VK_COMPARE_OP_LESS,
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
      .renderPass = rp,
      .subpass = 0,
   };
   VkPipeline pipeline;
   CHECK(vkCreateGraphicsPipelines(fx->dev, VK_NULL_HANDLE, 1, &gpi, NULL,
                                   &pipeline));
   vkDestroyShaderModule(fx->dev, vert, NULL);
   vkDestroyShaderModule(fx->dev, frag, NULL);
   return pipeline;
}

static void
record_renderpass (struct fixture *fx, VkCommandBuffer cb,
                   const struct case_desc *c, const struct rp *r)
{
   VkClearColorValue clear_color = { .float32 = { 0.0f, 0.0f, 0.0f, 0.0f } };
   VkClearDepthStencilValue clear_depth = { .depth = 1.0f, .stencil = 0 };
   VkClearValue clears[2] = {
      [0] = { .color = clear_color },
      [1] = { .depthStencil = clear_depth },
   };
   VkRenderPassBeginInfo bi = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
      .renderArea = { .extent = { c->width, c->height } },
      .clearValueCount = 2,
      .pClearValues = clears,
   };
   if (r->depth_load == VK_ATTACHMENT_LOAD_OP_LOAD) {
      /* rp_load declares its attachments as already in the attachment-optimal
       * layouts, which is where the previous renderpass left them: this is the
       * depth LOAD_OP_LOAD path where the driver keeps the LRZ state of the
       * previous renderpass (reuse_previous_state) and emits no flip at all.
       * Only the colour is cleared again.
       */
      bi.renderPass = fx->rp_load;
   } else {
      bi.renderPass = fx->rp_clear;
   }

   VkImageView views[2] = { fx->color_view, fx->depth_view };
   VkFramebufferCreateInfo fbi = {
      .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
      .renderPass = bi.renderPass,
      .attachmentCount = 2,
      .pAttachments = views,
      .width = c->width,
      .height = c->height,
      .layers = 1,
   };
   VkFramebuffer fb;
   CHECK(vkCreateFramebuffer(fx->dev, &fbi, NULL, &fb));
   bi.framebuffer = fb;

   vkCmdBeginRenderPass(cb, &bi, VK_SUBPASS_CONTENTS_INLINE);

   VkViewport vp = {
      .x = 0, .y = 0, .width = c->width, .height = c->height, .minDepth = 0.0f,
      .maxDepth = 1.0f,
   };
   VkRect2D scissor = { .extent = { c->width, c->height } };
   vkCmdSetViewport(cb, 0, 1, &vp);
   vkCmdSetScissor(cb, 0, 1, &scissor);
   vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS,
                     r->depth_load == VK_ATTACHMENT_LOAD_OP_LOAD
                        ? fx->pipeline_load
                        : fx->pipeline_clear);

   for (unsigned i = 0; i < r->ndraws; i++) {
      struct pc pc = { .z = r->draws[i].z };
      memcpy(pc.color, r->draws[i].color, sizeof(pc.color));
      vkCmdPushConstants(cb, fx->pipeline_layout,
                         VK_SHADER_STAGE_VERTEX_BIT |
                            VK_SHADER_STAGE_FRAGMENT_BIT,
                         0, sizeof(pc), &pc);
      vkCmdDraw(cb, 3, 1, 0, 0);
   }

   vkCmdEndRenderPass(cb);
   vkDestroyFramebuffer(fx->dev, fb, NULL);
}

static bool
run_case (struct fixture *fx, const struct case_desc *c)
{
   VkCommandBufferAllocateInfo cbai = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = fx->pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   };
   VkCommandBuffer cb;
   CHECK(vkAllocateCommandBuffers(fx->dev, &cbai, &cb));
   CHECK(vkBeginCommandBuffer(cb, &(VkCommandBufferBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
   }));

   /* The first case starts from VK_IMAGE_LAYOUT_UNDEFINED, the layout the
    * images were created with; every later case starts from the
    * TRANSFER_SRC_OPTIMAL layout its own readback left them in.  The contents
    * are discarded either way, every case clears its depth image.
    */
   if (fx->readback_done) {
      const VkImageMemoryBarrier to_undefined[2] = {
         [0] =
            {
               .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
               .srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
               .dstAccessMask = 0,
               .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
               .newLayout = VK_IMAGE_LAYOUT_UNDEFINED,
               .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
               .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
               .image = fx->color,
               .subresourceRange = {
                  .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                  .levelCount = 1,
                  .layerCount = 1,
               },
            },
         [1] =
            {
               .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
               .srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
               .dstAccessMask = 0,
               .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
               .newLayout = VK_IMAGE_LAYOUT_UNDEFINED,
               .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
               .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
               .image = fx->depth,
               .subresourceRange = {
                  .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT,
                  .levelCount = 1,
                  .layerCount = 1,
               },
            },
      };
      vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                           VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0, 0, NULL, 0,
                           NULL, 2, to_undefined);
   }

   for (unsigned i = 0; i < c->nrps; i++)
      record_renderpass(fx, cb, c, &c->rps[i]);
   CHECK(vkEndCommandBuffer(cb));

   VkSubmitInfo render_submit = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &cb,
   };
   CHECK(vkQueueSubmit(fx->queue, 1, &render_submit, VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(fx->queue));

   /* The readback is recorded in its own command buffer and submitted after the
    * render passes have finished, the recipe of the two depth probes that pass
    * on this device (a740-lrz-clear-probe, a740-depth-clear-mips-probe). It
    * makes no difference here: with the copy in the same command buffer as the
    * passes, and with it in a second submit, the depth aspect reads back as
    * zeros either way, on the release line and on stock (see
    * results/lrz-tile-probe-diagnosis.log). */
   VkCommandBuffer rcb;
   CHECK(vkAllocateCommandBuffers(fx->dev, &(VkCommandBufferAllocateInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = fx->pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   }, &rcb));
   CHECK(vkBeginCommandBuffer(rcb, &(VkCommandBufferBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
   }));

   const VkImageMemoryBarrier to_transfer[2] = {
      [0] =
         {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = fx->color,
            .subresourceRange = {
               .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
               .levelCount = 1,
               .layerCount = 1,
            },
         },
      [1] =
         {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
            .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = fx->depth,
            .subresourceRange = {
               .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT,
               .levelCount = 1,
               .layerCount = 1,
            },
         },
   };
   vkCmdPipelineBarrier(rcb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                                   VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 2,
                        to_transfer);

   const VkImageSubresourceLayers sub = {
      .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
      .layerCount = 1,
   };
   vkCmdCopyImageToBuffer(rcb, fx->color, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          fx->color_buf, 1,
                          &(VkBufferImageCopy){
                             .bufferRowLength = c->width,
                             .bufferImageHeight = c->height,
                             .imageSubresource = sub,
                             .imageExtent = { c->width, c->height },
                          });
   vkCmdCopyImageToBuffer(rcb, fx->depth, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          fx->depth_buf, 1,
                          &(VkBufferImageCopy){
                             .bufferRowLength = c->width,
                             .bufferImageHeight = c->height,
                             .imageSubresource =
                                (VkImageSubresourceLayers){
                                   .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT,
                                   .layerCount = 1,
                                },
                             .imageExtent = { c->width, c->height },
                          });
   CHECK(vkEndCommandBuffer(rcb));

   VkSubmitInfo submit = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &rcb,
   };
   CHECK(vkQueueSubmit(fx->queue, 1, &submit, VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(fx->queue));
   fx->readback_done = true;

   uint32_t color_bad = 0, depth_bad = 0;
   const uint32_t want_color = c->want->rgba_bytes;
   const uint32_t want_depth = expected_depth_bits(c->want);
   const uint32_t *color = fx->color_map;
   const uint32_t *depth = fx->depth_map;
   /* What was actually read is printed per aspect, because a probe that only
    * says "100% bad" cannot tell a broken expectation from a broken readback:
    * 100% of the pixels disagree in exactly the same way when the copy wrote
    * nothing, when the surface is empty, and when the expectation itself has
    * the wrong byte order. */
   uint32_t got_color = 0, got_depth = 0, color_at = 0, depth_at = 0;
   for (uint32_t y = 0; y < c->height; y++) {
      for (uint32_t x = 0; x < c->width; x++) {
         const uint32_t i = y * c->width + x;
         if (color[i] != want_color && !color_bad) {
            got_color = color[i];
            color_at = i;
         }
         if (depth[i] != want_depth && !depth_bad) {
            got_depth = depth[i];
            depth_at = i;
         }
         color_bad += color[i] != want_color;
         depth_bad += depth[i] != want_depth;
      }
   }
   const uint32_t npix = c->width * c->height;
   if (color_bad) {
      printf("     color: first mismatch at px %u, got 0x%08x want 0x%08x\n",
             color_at, got_color, want_color);
   }
   if (depth_bad) {
      /* The shapes a failed depth readback comes in, told apart: a word still
       * equal to 0xa5a5a5a5 is what create_readback() filled the buffer with
       * before the first case, so the copy did not write that pixel; all words
       * zero means the copy ran and read an empty surface; anything else means
       * it read the right buffer with the wrong layout or scale.  Only the
       * first case can show the sentinel, later cases see the previous copy. */
      unsigned nz = 0, untouched = 0;
      for (uint32_t i = 0; i < npix; i++) {
         nz += depth[i] != 0;
         untouched += depth[i] == 0xa5a5a5a5u;
      }
      printf("     depth: first mismatch at px %u, got 0x%08x want 0x%08x\n",
             depth_at, got_depth, want_depth);
      printf("     depth: nonzero %u/%u, still 0xa5a5a5a5 %u, first 8:", nz,
             npix, untouched);
      for (uint32_t i = 0; i < 8 && i < npix; i++)
         printf(" 0x%08x", depth[i]);
      printf("\n");
   }

   bool ok = color_bad == 0 && depth_bad == 0;
   printf("case %-18s %ux%u rps=%u color_bad=%u/%u depth_bad=%u/%u "
          "(want rgba 0x%08x depth 0x%08x) %s\n",
          c->name, c->width, c->height, c->nrps, color_bad,
          c->width * c->height, depth_bad, c->width * c->height, want_color,
          want_depth, ok ? "PASS" : "FAIL");
   return ok;
}

int
main (void)
{
   struct fixture fx = { 0 };
   fixture_init(&fx);

   create_attachment(&fx, VK_FORMAT_B8G8R8A8_UNORM,
                     VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                     VK_IMAGE_ASPECT_COLOR_BIT, &fx.color, &fx.color_mem,
                     &fx.color_view);
   create_attachment(&fx, VK_FORMAT_D32_SFLOAT,
                     VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                     VK_IMAGE_ASPECT_DEPTH_BIT, &fx.depth, &fx.depth_mem,
                     &fx.depth_view);
   create_readback(&fx, &fx.color_buf, &fx.color_buf_mem, &fx.color_map);
   create_readback(&fx, &fx.depth_buf, &fx.depth_buf_mem, &fx.depth_map);

   VkCommandPoolCreateInfo cpi = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .queueFamilyIndex = fx.qf,
   };
   CHECK(vkCreateCommandPool(fx.dev, &cpi, NULL, &fx.pool));

   fx.rp_clear = create_renderpass(&fx, VK_ATTACHMENT_LOAD_OP_CLEAR,
                                   VK_IMAGE_LAYOUT_UNDEFINED,
                                   VK_IMAGE_LAYOUT_UNDEFINED);
   fx.rp_load = create_renderpass(&fx, VK_ATTACHMENT_LOAD_OP_LOAD,
                                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                  VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);

   VkPushConstantRange pcr = {
      .stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
      .offset = 0,
      .size = sizeof(struct pc),
   };
   VkPipelineLayoutCreateInfo pli = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .pushConstantRangeCount = 1,
      .pPushConstantRanges = &pcr,
   };
   CHECK(vkCreatePipelineLayout(fx.dev, &pli, NULL, &fx.pipeline_layout));

   fx.pipeline_clear = create_pipeline(&fx, fx.rp_clear, fx.pipeline_layout);
   fx.pipeline_load = create_pipeline(&fx, fx.rp_load, fx.pipeline_layout);

   unsigned failed = 0;
   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++)
      failed += !run_case(&fx, &cases[i]);

   printf("%s: %u expectation mismatch(es)\n", failed ? "PROBE-FAIL" : "PROBE-PASS",
          failed);

   vkDestroyPipeline(fx.dev, fx.pipeline_clear, NULL);
   vkDestroyPipeline(fx.dev, fx.pipeline_load, NULL);
   vkDestroyPipelineLayout(fx.dev, fx.pipeline_layout, NULL);
   vkDestroyRenderPass(fx.dev, fx.rp_clear, NULL);
   vkDestroyRenderPass(fx.dev, fx.rp_load, NULL);
   vkDestroyCommandPool(fx.dev, fx.pool, NULL);
   vkDestroyImageView(fx.dev, fx.color_view, NULL);
   vkDestroyImageView(fx.dev, fx.depth_view, NULL);
   vkDestroyImage(fx.dev, fx.color, NULL);
   vkDestroyImage(fx.dev, fx.depth, NULL);
   vkFreeMemory(fx.dev, fx.color_mem, NULL);
   vkFreeMemory(fx.dev, fx.depth_mem, NULL);
   vkDestroyBuffer(fx.dev, fx.color_buf, NULL);
   vkDestroyBuffer(fx.dev, fx.depth_buf, NULL);
   vkFreeMemory(fx.dev, fx.color_buf_mem, NULL);
   vkFreeMemory(fx.dev, fx.depth_buf_mem, NULL);
   vkDestroyDevice(fx.dev, NULL);
   vkDestroyInstance(fx.inst, NULL);
   return failed ? 1 : 0;
}

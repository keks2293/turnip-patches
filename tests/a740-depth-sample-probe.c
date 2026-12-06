/*
 * Item 5 of docs/a740-driver-optimization-backlog.md: prove whether the depth
 * a gen7 render pass leaves in memory is what a *shader* reads, because the
 * A2D copy route returns zeros on stock Mesa too
 * (results/lrz-tile-probe-diagnosis.log).
 *
 * One command buffer, one depth image, three routes over the same bytes:
 *
 *   1. write the depth, either with a render pass (colour + depth attachment,
 *      one full-screen draw at clip-space z = 0.25, so depth = 0.25) or with
 *      vkCmdClearDepthStencilImage as the control that is known to work;
 *   2. copy the depth image to a host buffer with vkCmdCopyImageToBuffer -
 *      the route the old gate used and that reads zeros;
 *   3. sample the same image with texelFetch() from a compute shader into a
 *      host-visible storage buffer.
 *
 * The two readbacks are compared word for word against the depth the pass
 * wrote.  A case passes only if the sampled half matches; the copied half is
 * printed either way, because the difference between the two is the answer to
 * the backlog question, not a failure of this probe.
 *
 * Why compute and not a second fragment pass: the sample is the thing under
 * test (the texture path), and a compute dispatch removes every other variable
 * - no render pass, no attachment formats, no blending, no depth state - so a
 * mismatch can only be the sampled image or its layout/barrier.  A real client
 * samples the same bytes from a fragment shader through the same TP.
 *
 * Usage: a740-depth-sample-probe            (pass-256, pass-1024, clear-256)
 *        a740-depth-sample-probe pass-1024  (one case)
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#include "a740-depth-sample-comp-spv.h"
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

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

/* Same push-constant block as a740-lrz-tile-vert.glsl / -frag.glsl. */
struct draw_pc {
   float z;
   float pad[3];
   float color[4];
};

struct case_desc {
   const char *name;
   uint32_t width, height;
   /* true: render pass writes depth; false: vkCmdClearDepthStencilImage does. */
   bool by_render_pass;
   float z;               /* clip-space z for the render-pass case */
   float clear_depth;     /* depth for the clear case */
};

static const struct case_desc cases[] = {
   { "pass-256", 256, 256, true, 0.25f, 0.0f },
   { "pass-1024", 1024, 1024, true, 0.25f, 0.0f },
   { "clear-256", 256, 256, false, 0.0f, 0.25f },
};

static uint32_t
fbits (float f)
{
   uint32_t u;
   memcpy(&u, &f, sizeof(u));
   return u;
}

/* Framebuffer depth for a clip-space z.  Vulkan's clip volume keeps z_c in
 * [0, w] - GL's -w..w range does not survive into NDC here - and the viewport
 * maps NDC z straight onto [minDepth, maxDepth] = [0, 1], so the NDC z is the
 * depth.  A negative z would be clipped and the draw would reach no pixel,
 * which is exactly what the first version of this probe measured.
 */
static uint32_t
expected_depth_bits (const struct case_desc *c)
{
   if (c->by_render_pass)
      return fbits(c->z);
   return fbits(c->clear_depth);
}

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
   VkSampler sampler;
   VkBuffer copy_buf, sample_buf;
   VkDeviceMemory copy_mem, sample_mem;
   void *copy_map, *sample_map;
   VkCommandPool pool;
   VkRenderPass rp;
   VkDescriptorSetLayout dsl;
   VkDescriptorPool dpool;
   VkDescriptorSet dset;
   VkPipelineLayout graphics_layout, compute_layout;
   VkPipeline graphics_pipeline, compute_pipeline;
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

   CHECK(vkCreateCommandPool(fx->dev, &(VkCommandPoolCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .queueFamilyIndex = fx->qf,
   }, NULL, &fx->pool));
}

static void
create_image (struct fixture *fx, VkFormat format, VkImageUsageFlags usage,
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
      .usage = usage,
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
create_host_buffer (struct fixture *fx, VkBuffer *buffer, VkDeviceMemory *memory,
                    void **map)
{
   VkBufferCreateInfo bci = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = (VkDeviceSize) MAX_W * MAX_H * 4,
      .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT |
               VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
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
   /* A copy that wrote nothing and a copy that wrote zeros must not look the
    * same: this is the whole question when a route reports 100% bad. */
   memset(*map, 0xa5, (size_t) MAX_W * MAX_H * 4);
}

static VkRenderPass
create_renderpass (struct fixture *fx)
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
            .initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            .finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
         },
      [1] =
         {
            .format = VK_FORMAT_D32_SFLOAT,
            .samples = VK_SAMPLE_COUNT_1_BIT,
            .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
            .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
            .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
            .initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
            .finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
         },
   };
   VkAttachmentReference color_ref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
   VkAttachmentReference depth_ref = { 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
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

static void
create_pipelines (struct fixture *fx)
{
   /* Graphics: the probe's depth writer, the same shaders the LRZ gate uses. */
   VkShaderModule vert = create_shader(fx, a740_lrz_tile_vert_spv,
                                       ARRAY_SIZE(a740_lrz_tile_vert_spv));
   VkShaderModule frag = create_shader(fx, a740_lrz_tile_frag_spv,
                                       ARRAY_SIZE(a740_lrz_tile_frag_spv));
   VkPushConstantRange pc_range = {
      .stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
      .offset = 0,
      .size = sizeof(struct draw_pc),
   };
   CHECK(vkCreatePipelineLayout(fx->dev, &(VkPipelineLayoutCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .pushConstantRangeCount = 1,
      .pPushConstantRanges = &pc_range,
   }, NULL, &fx->graphics_layout));

   VkPipelineShaderStageCreateInfo stages[2] = {
      { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
        .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vert, .pName = "main" },
      { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
        .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = frag, .pName = "main" },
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
   CHECK(vkCreateGraphicsPipelines(fx->dev, VK_NULL_HANDLE, 1,
      &(VkGraphicsPipelineCreateInfo) {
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
         .layout = fx->graphics_layout,
         .renderPass = fx->rp,
      }, NULL, &fx->graphics_pipeline));
   vkDestroyShaderModule(fx->dev, vert, NULL);
   vkDestroyShaderModule(fx->dev, frag, NULL);

   /* Compute: the sampler under test. */
   VkDescriptorSetLayoutBinding bindings[2] = {
      { .binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
      { .binding = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
   };
   CHECK(vkCreateDescriptorSetLayout(fx->dev, &(VkDescriptorSetLayoutCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
      .bindingCount = 2,
      .pBindings = bindings,
   }, NULL, &fx->dsl));

   VkPushConstantRange cpc = {
      .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
      .offset = 0,
      .size = 8,
   };
   CHECK(vkCreatePipelineLayout(fx->dev, &(VkPipelineLayoutCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .setLayoutCount = 1,
      .pSetLayouts = &fx->dsl,
      .pushConstantRangeCount = 1,
      .pPushConstantRanges = &cpc,
   }, NULL, &fx->compute_layout));

   VkDescriptorPoolSize sizes[2] = {
      { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1 },
      { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 },
   };
   CHECK(vkCreateDescriptorPool(fx->dev, &(VkDescriptorPoolCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
      .maxSets = 1,
      .poolSizeCount = 2,
      .pPoolSizes = sizes,
   }, NULL, &fx->dpool));
   CHECK(vkAllocateDescriptorSets(fx->dev, &(VkDescriptorSetAllocateInfo) {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
      .descriptorPool = fx->dpool,
      .descriptorSetCount = 1,
      .pSetLayouts = &fx->dsl,
   }, &fx->dset));

   CHECK(vkCreateSampler(fx->dev, &(VkSamplerCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
      .magFilter = VK_FILTER_NEAREST,
      .minFilter = VK_FILTER_NEAREST,
      .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
      .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
      .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
      .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
   }, NULL, &fx->sampler));

   VkShaderModule cs = create_shader(fx, a740_depth_sample_comp_spv,
                                     ARRAY_SIZE(a740_depth_sample_comp_spv));
   CHECK(vkCreateComputePipelines(fx->dev, VK_NULL_HANDLE, 1,
      &(VkComputePipelineCreateInfo) {
         .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
         .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                    .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                    .module = cs, .pName = "main" },
         .layout = fx->compute_layout,
      }, NULL, &fx->compute_pipeline));
   vkDestroyShaderModule(fx->dev, cs, NULL);
}

static void
image_barrier (VkCommandBuffer cb, VkImage image, VkImageAspectFlags aspect,
               VkImageLayout old_layout, VkImageLayout new_layout,
               VkAccessFlags src_access, VkAccessFlags dst_access,
               VkPipelineStageFlags src_stage, VkPipelineStageFlags dst_stage)
{
   vkCmdPipelineBarrier(cb, src_stage, dst_stage, 0, 0, NULL, 0, NULL, 1,
      &(VkImageMemoryBarrier) {
         .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
         .srcAccessMask = src_access,
         .dstAccessMask = dst_access,
         .oldLayout = old_layout,
         .newLayout = new_layout,
         .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
         .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
         .image = image,
         .subresourceRange = { .aspectMask = aspect,
                               .levelCount = 1, .layerCount = 1 },
      });
}

static void
record_case (struct fixture *fx, VkCommandBuffer cb, const struct case_desc *c)
{
   /* 1. Put the depth into memory, one of the two ways. */
   if (c->by_render_pass) {
      image_barrier(cb, fx->depth, VK_IMAGE_ASPECT_DEPTH_BIT,
                    VK_IMAGE_LAYOUT_UNDEFINED,
                    VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                    0, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                    VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                    VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                       VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT);
      image_barrier(cb, fx->color, VK_IMAGE_ASPECT_COLOR_BIT,
                    VK_IMAGE_LAYOUT_UNDEFINED,
                    VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                    VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                    VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);

      VkImageView views[2] = { fx->color_view, fx->depth_view };
      VkFramebuffer fb;
      CHECK(vkCreateFramebuffer(fx->dev, &(VkFramebufferCreateInfo) {
         .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
         .renderPass = fx->rp,
         .attachmentCount = 2,
         .pAttachments = views,
         .width = c->width,
         .height = c->height,
         .layers = 1,
      }, NULL, &fb));

      VkClearValue clears[2] = {
         [0] = { .color = { .float32 = { 0.0f, 0.0f, 0.0f, 1.0f } } },
         [1] = { .depthStencil = { .depth = 1.0f, .stencil = 0 } },
      };
      vkCmdBeginRenderPass(cb, &(VkRenderPassBeginInfo) {
         .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
         .renderPass = fx->rp,
         .framebuffer = fb,
         .renderArea = { .extent = { c->width, c->height } },
         .clearValueCount = 2,
         .pClearValues = clears,
      }, VK_SUBPASS_CONTENTS_INLINE);

      vkCmdSetViewport(cb, 0, 1, &(VkViewport) {
         .x = 0, .y = 0, .width = c->width, .height = c->height,
         .minDepth = 0.0f, .maxDepth = 1.0f,
      });
      vkCmdSetScissor(cb, 0, 1, &(VkRect2D) { .extent = { c->width, c->height } });
      vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, fx->graphics_pipeline);

      struct draw_pc pc = { .z = c->z, .color = { 0.0f, 1.0f, 0.0f, 1.0f } };
      vkCmdPushConstants(cb, fx->graphics_layout,
                         VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                         0, sizeof(pc), &pc);
      vkCmdDraw(cb, 3, 1, 0, 0);
      vkCmdEndRenderPass(cb);
      vkDestroyFramebuffer(fx->dev, fb, NULL);
   } else {
      image_barrier(cb, fx->depth, VK_IMAGE_ASPECT_DEPTH_BIT,
                    VK_IMAGE_LAYOUT_UNDEFINED,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    0, VK_ACCESS_TRANSFER_WRITE_BIT,
                    VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                    VK_PIPELINE_STAGE_TRANSFER_BIT);
      vkCmdClearDepthStencilImage(cb, fx->depth,
         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
         &(VkClearDepthStencilValue) { .depth = c->clear_depth, .stencil = 0 }, 1,
         &(VkImageSubresourceRange) { .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT,
                                      .levelCount = 1, .layerCount = 1 });
   }

   /* 2. The route the old gate used: A2D copy to a host buffer. */
   image_barrier(cb, fx->depth, VK_IMAGE_ASPECT_DEPTH_BIT,
                 c->by_render_pass ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL
                                   : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                 VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                 c->by_render_pass ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT
                                   : VK_ACCESS_TRANSFER_WRITE_BIT,
                 VK_ACCESS_TRANSFER_READ_BIT,
                 c->by_render_pass
                    ? VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT
                    : VK_PIPELINE_STAGE_TRANSFER_BIT,
                 VK_PIPELINE_STAGE_TRANSFER_BIT);
   vkCmdCopyImageToBuffer(cb, fx->depth, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          fx->copy_buf, 1,
      &(VkBufferImageCopy) {
         .bufferRowLength = c->width,
         .bufferImageHeight = c->height,
         .imageSubresource = { .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT,
                               .layerCount = 1 },
         .imageExtent = { c->width, c->height },
      });

   /* 3. The route under test: sample the same bytes in a compute shader. */
   image_barrier(cb, fx->depth, VK_IMAGE_ASPECT_DEPTH_BIT,
                 VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                 VK_ACCESS_TRANSFER_READ_BIT,
                 VK_ACCESS_SHADER_READ_BIT,
                 VK_PIPELINE_STAGE_TRANSFER_BIT,
                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);

   vkUpdateDescriptorSets(fx->dev, 2,
      (VkWriteDescriptorSet[2]) {
         { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
           .dstSet = fx->dset, .dstBinding = 0, .descriptorCount = 1,
           .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
           .pImageInfo = &(VkDescriptorImageInfo) {
              .sampler = fx->sampler,
              .imageView = fx->depth_view,
              .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
           } },
         { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
           .dstSet = fx->dset, .dstBinding = 1, .descriptorCount = 1,
           .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
           .pBufferInfo = &(VkDescriptorBufferInfo) {
              .buffer = fx->sample_buf, .offset = 0, .range = VK_WHOLE_SIZE,
           } },
      }, 0, NULL);

   vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, fx->compute_pipeline);
   vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE,
                           fx->compute_layout, 0, 1, &fx->dset, 0, NULL);
   struct { uint32_t width, height; } cpc = { c->width, c->height };
   vkCmdPushConstants(cb, fx->compute_layout, VK_SHADER_STAGE_COMPUTE_BIT,
                      0, sizeof(cpc), &cpc);
   vkCmdDispatch(cb, (c->width + 7) / 8, (c->height + 7) / 8, 1);

   /* Make the storage write visible to the host. */
   vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                        VK_PIPELINE_STAGE_HOST_BIT, 0, 0, NULL, 1,
      &(VkBufferMemoryBarrier) {
         .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
         .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
         .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
         .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
         .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
         .buffer = fx->sample_buf,
         .offset = 0,
         .size = VK_WHOLE_SIZE,
      }, 0, NULL);
}

struct result {
   uint32_t copy_bad, sample_bad;
   uint32_t copy_first, sample_first;
   uint32_t n;
};

static bool
run_case (struct fixture *fx, const struct case_desc *c, struct result *out)
{
   CHECK(vkResetCommandPool(fx->dev, fx->pool, 0));
   VkCommandBuffer cb;
   CHECK(vkAllocateCommandBuffers(fx->dev, &(VkCommandBufferAllocateInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = fx->pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   }, &cb));
   CHECK(vkBeginCommandBuffer(cb, &(VkCommandBufferBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
   }));
   record_case(fx, cb, c);
   CHECK(vkEndCommandBuffer(cb));
   CHECK(vkQueueSubmit(fx->queue, 1, &(VkSubmitInfo) {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &cb,
   }, VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(fx->queue));

   const uint32_t want = expected_depth_bits(c);
   const uint32_t *copy = fx->copy_map;
   const uint32_t *sample = fx->sample_map;
   memset(out, 0, sizeof(*out));
   out->n = c->width * c->height;
   for (uint32_t i = 0; i < out->n; i++) {
      if (copy[i] != want) {
         if (!out->copy_bad)
            out->copy_first = copy[i];
         out->copy_bad++;
      }
      if (sample[i] != want) {
         if (!out->sample_bad)
            out->sample_first = sample[i];
         out->sample_bad++;
      }
   }
   /* Fill the readbacks again for the next case, so a route that writes
    * nothing cannot inherit the previous case's words. */
   memset(fx->copy_map, 0xa5, (size_t) MAX_W * MAX_H * 4);
   memset(fx->sample_map, 0xa5, (size_t) MAX_W * MAX_H * 4);
   return out->sample_bad == 0;
}

int
main (int argc, char **argv)
{
   struct fixture fx = { 0 };
   fixture_init(&fx);
   fx.rp = create_renderpass(&fx);
   create_image(&fx, VK_FORMAT_B8G8R8A8_UNORM,
                VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                VK_IMAGE_ASPECT_COLOR_BIT, &fx.color, &fx.color_mem, &fx.color_view);
   create_image(&fx, VK_FORMAT_D32_SFLOAT,
                VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
                   VK_IMAGE_USAGE_SAMPLED_BIT |
                   VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                VK_IMAGE_ASPECT_DEPTH_BIT, &fx.depth, &fx.depth_mem, &fx.depth_view);
   create_host_buffer(&fx, &fx.copy_buf, &fx.copy_mem, &fx.copy_map);
   create_host_buffer(&fx, &fx.sample_buf, &fx.sample_mem, &fx.sample_map);
   create_pipelines(&fx);

   unsigned failed = 0, ran = 0;
   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      if (argc > 1 && strcmp(argv[1], cases[i].name) != 0)
         continue;
      struct result r;
      bool pass = run_case(&fx, &cases[i], &r);
      ran++;
      printf("case %-10s %ux%u want=0x%08x | sample bad=%u/%u first=0x%08x "
             "| copy bad=%u/%u first=0x%08x | %s\n",
             cases[i].name, cases[i].width, cases[i].height,
             expected_depth_bits(&cases[i]), r.sample_bad, r.n, r.sample_first,
             r.copy_bad, r.n, r.copy_first, pass ? "PASS" : "FAIL");
      if (!pass)
         failed++;
   }
   if (!ran) {
      fprintf(stderr, "no case matched '%s'\n", argc > 1 ? argv[1] : "");
      return 2;
   }
   printf("RESULT: %s (%u of %u cases sampled what the pass wrote)\n",
          failed ? "FAIL" : "PASS", ran - failed, ran);
   return failed ? 1 : 0;
}

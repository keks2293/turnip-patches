/*
 * Targeted probe for the 0023 dirty-state mask after vkCmdExecuteCommands().
 *
 * This covers the two gaps left by a740-secondary-dirty-probe.c:
 *
 *   - tessellation: the primary binds a patch-list pipeline with TCS/TES,
 *     executes a secondary that binds a non-tessellation pipeline, then draws
 *     again with no rebind. Stale PROGRAM/TES/TCS state would break the final
 *     tessellated draw.
 *
 *   - suspend/resume: the primary uses dynamic-rendering suspend/resume around
 *     the secondary. The final primary draw happens in a third rendering
 *     section that resumes the same instance without rebinding state.
 *
 * Output is pixel-exact pass/fail against the expected clear/red/blue regions.
 * No FPS or performance claim is made.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#include "a740-secondary-color-b-spv.h"
#include "a740-secondary-tess-frag-spv.h"
#include "a740-secondary-tess-tesc-spv.h"
#include "a740-secondary-tess-tese-spv.h"
#include "a740-secondary-tess-vert-spv.h"
#include "a740-secondary-vert-spv.h"

#define W 256
#define H 256
#define CHECK(x)                                                            \
   do {                                                                     \
      VkResult r_ = (x);                                                     \
      if (r_ != VK_SUCCESS) {                                                \
         fprintf(stderr, "FATAL %s:%d %s -> %d\n", __FILE__, __LINE__,       \
                 #x, (int) r_);                                              \
         exit(1);                                                            \
      }                                                                     \
   } while (0)

#define STEP(x) do { if (probe_enabled("PROBE_STEPS")) printf("[step] %s\n", x); } while (0)

static bool
probe_enabled(const char *name)
{
   const char *v = getenv(name);
   return v && strcmp(v, "0") && strcmp(v, "");
}

static bool
probe_disabled(const char *name)
{
   return probe_enabled(name);
}

struct ctx {
   VkInstance inst;
   VkPhysicalDevice pd;
   VkDevice dev;
   VkQueue queue;
   uint32_t qf;
   uint32_t host_mem;
   uint32_t device_mem;
   VkCommandPool pool;
};

static VkDeviceMemory
alloc_memory(struct ctx *c, VkDeviceSize size, uint32_t type)
{
   VkMemoryAllocateInfo ai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = size,
      .memoryTypeIndex = type,
   };
   VkDeviceMemory mem;
   CHECK(vkAllocateMemory(c->dev, &ai, NULL, &mem));
   return mem;
}

static VkBuffer
create_buffer(struct ctx *c, VkDeviceSize size, VkBufferUsageFlags usage,
              uint32_t mem_type, VkDeviceMemory *mem)
{
   VkBufferCreateInfo bi = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = size,
      .usage = usage,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
   };
   VkBuffer buffer;
   CHECK(vkCreateBuffer(c->dev, &bi, NULL, &buffer));
   VkMemoryRequirements req;
   vkGetBufferMemoryRequirements(c->dev, buffer, &req);
   *mem = alloc_memory(c, req.size, mem_type);
   CHECK(vkBindBufferMemory(c->dev, buffer, *mem, 0));
   return buffer;
}

static VkShaderModule
create_shader(struct ctx *c, const uint32_t *words, size_t size)
{
   VkShaderModuleCreateInfo si = {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = size,
      .pCode = words,
   };
   VkShaderModule module;
   CHECK(vkCreateShaderModule(c->dev, &si, NULL, &module));
   return module;
}

static VkCommandBuffer
alloc_cb(struct ctx *c, VkCommandBufferLevel level)
{
   VkCommandBufferAllocateInfo ai = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = c->pool,
      .level = level,
      .commandBufferCount = 1,
   };
   VkCommandBuffer cb;
   CHECK(vkAllocateCommandBuffers(c->dev, &ai, &cb));
   return cb;
}

static void
init_ctx(struct ctx *c)
{
   VkApplicationInfo ai = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "a740-secondary-tessellation-suspend-probe",
      .apiVersion = VK_API_VERSION_1_3,
   };
   VkInstanceCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .pApplicationInfo = &ai,
   };
   CHECK(vkCreateInstance(&ici, NULL, &c->inst));

   uint32_t nd = 0;
   CHECK(vkEnumeratePhysicalDevices(c->inst, &nd, NULL));
   VkPhysicalDevice *devices = malloc(nd * sizeof(*devices));
   CHECK(vkEnumeratePhysicalDevices(c->inst, &nd, devices));
   if (!nd) {
      fprintf(stderr, "no Vulkan device\n");
      exit(1);
   }
   c->pd = devices[0];
   free(devices);

   VkPhysicalDeviceProperties props;
   vkGetPhysicalDeviceProperties(c->pd, &props);
   printf("device: %s (vendor 0x%04x, chip_id 0x%08x)\n", props.deviceName,
          props.vendorID, props.deviceID);

   uint32_t nq = 0;
   vkGetPhysicalDeviceQueueFamilyProperties(c->pd, &nq, NULL);
   VkQueueFamilyProperties *queues = malloc(nq * sizeof(*queues));
   vkGetPhysicalDeviceQueueFamilyProperties(c->pd, &nq, queues);
   c->qf = UINT32_MAX;
   for (uint32_t i = 0; i < nq; i++) {
      if (queues[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
         c->qf = i;
         break;
      }
   }
   free(queues);
   if (c->qf == UINT32_MAX) {
      fprintf(stderr, "no graphics queue\n");
      exit(1);
   }

   VkPhysicalDeviceVulkan13Features v13 = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
      .dynamicRendering = VK_TRUE,
   };
   float prio = 1.0f;
   VkDeviceQueueCreateInfo qci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueFamilyIndex = c->qf,
      .queueCount = 1,
      .pQueuePriorities = &prio,
   };
   VkDeviceCreateInfo dci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .pNext = &v13,
      .queueCreateInfoCount = 1,
      .pQueueCreateInfos = &qci,
   };
   CHECK(vkCreateDevice(c->pd, &dci, NULL, &c->dev));
   vkGetDeviceQueue(c->dev, c->qf, 0, &c->queue);

   VkPhysicalDeviceMemoryProperties mp;
   vkGetPhysicalDeviceMemoryProperties(c->pd, &mp);
   c->host_mem = c->device_mem = UINT32_MAX;
   for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
      VkMemoryPropertyFlags flags = mp.memoryTypes[i].propertyFlags;
      if (c->host_mem == UINT32_MAX &&
          (flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) &&
          (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))
         c->host_mem = i;
      if (c->device_mem == UINT32_MAX &&
          (flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
         c->device_mem = i;
   }
   if (c->host_mem == UINT32_MAX || c->device_mem == UINT32_MAX) {
      fprintf(stderr, "no suitable memory types\n");
      exit(1);
   }

   VkCommandPoolCreateInfo pci = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .queueFamilyIndex = c->qf,
   };
   CHECK(vkCreateCommandPool(c->dev, &pci, NULL, &c->pool));
}

static void
transition(struct ctx *c, VkCommandBuffer cb, VkImage image,
           VkImageLayout old_layout, VkImageLayout new_layout)
{
   (void) c;
   VkImageMemoryBarrier barrier = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
      .oldLayout = old_layout,
      .newLayout = new_layout,
      .srcAccessMask = 0,
      .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                       VK_ACCESS_TRANSFER_READ_BIT,
      .subresourceRange = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                            .baseMipLevel = 0, .levelCount = 1,
                            .baseArrayLayer = 0, .layerCount = 1 },
      .image = image,
   };
   vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                           VK_PIPELINE_STAGE_TRANSFER_BIT,
                        0, 0, NULL, 0, NULL, 1, &barrier);
}

/* The readback-side transition, with the dependency this probe used to lack: a
 * layout transition makes only ALREADY-AVAILABLE writes visible (spec 1.4), so
 * reading the attachment after the render pass needs the attachment write in
 * srcAccessMask, exactly as results/d32s8-attach-clear-probe.log established for
 * a740-clear-attachments-probe and a740-rp-bench already does here. Before this,
 * the probe's final copy read through a TOP_OF_PIPE/srcAccessMask=0 transition:
 * a data race per spec that only ever passed because this driver flushes at pass
 * end - a driver-behaviour pin, not evidence an app may do this. PASS with the
 * real dependency means what the name says. */
static void
transition_to_read(struct ctx *c, VkCommandBuffer cb, VkImage image,
                   VkImageLayout old_layout, VkImageLayout new_layout)
{
   (void) c;
   VkImageMemoryBarrier barrier = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
      .oldLayout = old_layout,
      .newLayout = new_layout,
      .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
      .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
      .subresourceRange = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                            .baseMipLevel = 0, .levelCount = 1,
                            .baseArrayLayer = 0, .layerCount = 1 },
      .image = image,
   };
   vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT,
                        0, 0, NULL, 0, NULL, 1, &barrier);
}

static int
test_tessellation_suspend(struct ctx *c)
{
   const bool use_tess = !probe_disabled("PROBE_NO_TESS");
   const bool use_secondary = !probe_disabled("PROBE_NO_SECONDARY");
   const bool use_suspend = probe_enabled("PROBE_SUSPEND");
   printf("config: tess=%d secondary=%d suspend=%d\n", use_tess,
          use_secondary, use_suspend);

   VkImageCreateInfo ii = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = VK_FORMAT_R8G8B8A8_UNORM,
      .extent = { W, H, 1 },
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
               VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   };
   VkImage image;
   CHECK(vkCreateImage(c->dev, &ii, NULL, &image));
   VkMemoryRequirements req;
   vkGetImageMemoryRequirements(c->dev, image, &req);
   VkDeviceMemory image_mem = alloc_memory(c, req.size, c->device_mem);
   CHECK(vkBindImageMemory(c->dev, image, image_mem, 0));

   VkImageViewCreateInfo vi = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .image = image,
      .viewType = VK_IMAGE_VIEW_TYPE_2D,
      .format = VK_FORMAT_R8G8B8A8_UNORM,
      .subresourceRange = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                            .baseMipLevel = 0, .levelCount = 1,
                            .baseArrayLayer = 0, .layerCount = 1 },
   };
   VkImageView view;
   CHECK(vkCreateImageView(c->dev, &vi, NULL, &view));
   STEP("image-view");

   VkShaderModule tess_vert = create_shader(c, a740_secondary_tess_vert_spv,
                                            sizeof(a740_secondary_tess_vert_spv));
   VkShaderModule tess_tesc = create_shader(c, a740_secondary_tess_tesc_spv,
                                            sizeof(a740_secondary_tess_tesc_spv));
   VkShaderModule tess_tese = create_shader(c, a740_secondary_tess_tese_spv,
                                            sizeof(a740_secondary_tess_tese_spv));
   VkShaderModule tess_frag = create_shader(c, a740_secondary_tess_frag_spv,
                                            sizeof(a740_secondary_tess_frag_spv));
   VkShaderModule plain_vert = create_shader(c, a740_secondary_vert_spv,
                                             sizeof(a740_secondary_vert_spv));
   VkShaderModule plain_frag = create_shader(c, a740_secondary_color_b_spv,
                                             sizeof(a740_secondary_color_b_spv));
   STEP("shaders");

   VkPushConstantRange pcr = {
      .stageFlags = VK_SHADER_STAGE_VERTEX_BIT |
                    VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT |
                    VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT |
                    VK_SHADER_STAGE_FRAGMENT_BIT,
      .offset = 0,
      .size = 16,
   };
   VkPipelineLayoutCreateInfo pli = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .pushConstantRangeCount = 1,
      .pPushConstantRanges = &pcr,
   };
   VkPipelineLayout layout;
   CHECK(vkCreatePipelineLayout(c->dev, &pli, NULL, &layout));

   const VkFormat color_format = VK_FORMAT_R8G8B8A8_UNORM;
   VkPipelineRenderingCreateInfo pri = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
      .colorAttachmentCount = 1,
      .pColorAttachmentFormats = &color_format,
   };

   VkVertexInputBindingDescription binding = {
      .binding = 0,
      .stride = 2 * sizeof(float),
      .inputRate = VK_VERTEX_INPUT_RATE_VERTEX,
   };
   VkVertexInputAttributeDescription attr = {
      .location = 0,
      .binding = 0,
      .format = VK_FORMAT_R32G32_SFLOAT,
      .offset = 0,
   };
   VkPipelineVertexInputStateCreateInfo visi = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
      .vertexBindingDescriptionCount = 1,
      .pVertexBindingDescriptions = &binding,
      .vertexAttributeDescriptionCount = 1,
      .pVertexAttributeDescriptions = &attr,
   };
   VkPipelineInputAssemblyStateCreateInfo patch_iasi = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
      .topology = VK_PRIMITIVE_TOPOLOGY_PATCH_LIST,
   };
   VkPipelineInputAssemblyStateCreateInfo tri_iasi = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
   };
   VkPipelineTessellationStateCreateInfo tsi = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO,
      .patchControlPoints = 3,
   };
   VkViewport vp = { 0, 0, W, H, 0, 1 };
   VkRect2D scissor = { { 0, 0 }, { W, H } };
   VkPipelineViewportStateCreateInfo vpsi = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
      .viewportCount = 1,
      .pViewports = &vp,
      .scissorCount = 1,
      .pScissors = &scissor,
   };
   VkPipelineRasterizationStateCreateInfo rsi = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
      .polygonMode = VK_POLYGON_MODE_FILL,
      .cullMode = VK_CULL_MODE_NONE,
      .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
      .lineWidth = 1.0f,
   };
   VkPipelineMultisampleStateCreateInfo msi = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
      .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
   };
   VkPipelineColorBlendAttachmentState cba = {
      .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                        VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT,
   };
   VkPipelineColorBlendStateCreateInfo cbi = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
      .attachmentCount = 1,
      .pAttachments = &cba,
   };

   VkPipelineShaderStageCreateInfo tess_stages[4] = {
      { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
        .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = tess_vert, .pName = "main" },
      { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
        .stage = VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT,
        .module = tess_tesc, .pName = "main" },
      { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
        .stage = VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT,
        .module = tess_tese, .pName = "main" },
      { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
        .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = tess_frag, .pName = "main" },
   };
   VkGraphicsPipelineCreateInfo gpi = {
      .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
      .pNext = &pri,
      .stageCount = 4,
      .pStages = tess_stages,
      .pVertexInputState = &visi,
      .pInputAssemblyState = &patch_iasi,
      .pTessellationState = &tsi,
      .pViewportState = &vpsi,
      .pRasterizationState = &rsi,
      .pMultisampleState = &msi,
      .pColorBlendState = &cbi,
      .layout = layout,
   };
   VkPipeline tess_pipeline;
   CHECK(vkCreateGraphicsPipelines(c->dev, VK_NULL_HANDLE, 1, &gpi, NULL,
                                   &tess_pipeline));
   STEP("tess-pipeline");

   VkPipelineShaderStageCreateInfo plain_stages[2] = {
      { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
        .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = plain_vert, .pName = "main" },
      { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
        .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = plain_frag, .pName = "main" },
   };
   gpi.stageCount = 2;
   gpi.pStages = plain_stages;
   gpi.pInputAssemblyState = &tri_iasi;
   gpi.pTessellationState = NULL;
   VkPipeline plain_pipeline;
   CHECK(vkCreateGraphicsPipelines(c->dev, VK_NULL_HANDLE, 1, &gpi, NULL,
                                   &plain_pipeline));
   STEP("plain-pipeline");

   const float tri[3][2] = {
      { -0.9f, -0.9f }, { -0.1f, -0.9f }, { -0.5f, 0.9f },
   };
   const float quad[6][2] = {
      { 0.1f, -0.9f }, { 0.9f, -0.9f }, { 0.9f, 0.9f },
      { 0.1f, -0.9f }, { 0.9f, 0.9f }, { 0.1f, 0.9f },
   };
   VkDeviceMemory left_mem, right_mem;
   VkBuffer left = create_buffer(c, sizeof(tri), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                                 c->host_mem, &left_mem);
   VkBuffer right = create_buffer(c, sizeof(quad), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                                  c->host_mem, &right_mem);
   void *p;
   CHECK(vkMapMemory(c->dev, left_mem, 0, VK_WHOLE_SIZE, 0, &p));
   memcpy(p, tri, sizeof(tri));
   vkUnmapMemory(c->dev, left_mem);
   CHECK(vkMapMemory(c->dev, right_mem, 0, VK_WHOLE_SIZE, 0, &p));
   memcpy(p, quad, sizeof(quad));
   vkUnmapMemory(c->dev, right_mem);

   VkDeviceMemory readback_mem;
   VkBuffer readback = create_buffer(c, W * H * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                     c->host_mem, &readback_mem);

   VkRenderingAttachmentInfo color_clear = {
      .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
      .imageView = view,
      .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
      .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
      .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
      .clearValue = { .color = { .float32 = { 0, 0, 0, 1 } } },
   };
   /* Resumed sections must reuse the suspended section's attachment
    * description.  Separate render pass instances instead use LOAD so the
    * secondary's right-hand draw is preserved for readback. */
   VkRenderingAttachmentInfo color_load = color_clear;
   color_load.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;

   VkRenderingInfo begin = {
      .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
      .flags = use_suspend ? VK_RENDERING_SUSPENDING_BIT : 0,
      .renderArea = { { 0, 0 }, { W, H } },
      .layerCount = 1,
      .colorAttachmentCount = 1,
      .pColorAttachments = &color_clear,
   };
   VkRenderingInfo resume_secondary = begin;
   /* A suspend/resume chain starts with SUSPENDING, continues with
    * RESUMING|SUSPENDING, and exits with RESUMING.  The secondary executes in
    * the middle section, so the final primary draw tests state inherited
    * across both vkCmdExecuteCommands() and the suspend/resume boundary. */
   resume_secondary.flags =
      (use_suspend ? VK_RENDERING_RESUMING_BIT | VK_RENDERING_SUSPENDING_BIT : 0) |
      (use_secondary ? VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT : 0);
   resume_secondary.pColorAttachments = use_suspend ? &color_clear : &color_load;
   VkRenderingInfo resume_inline = resume_secondary;
   resume_inline.flags = use_suspend ? VK_RENDERING_RESUMING_BIT : 0;

   VkCommandBufferInheritanceRenderingInfo inherit_rendering = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_RENDERING_INFO,
      .colorAttachmentCount = 1,
      .pColorAttachmentFormats = &color_format,
      .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
   };
   VkCommandBufferInheritanceInfo inherit = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO,
      .pNext = &inherit_rendering,
   };
   VkCommandBufferBeginInfo secondary_begin = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT,
      .pInheritanceInfo = &inherit,
   };
   VkCommandBuffer primary = alloc_cb(c, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
   VkCommandBuffer secondary = alloc_cb(c, VK_COMMAND_BUFFER_LEVEL_SECONDARY);

   CHECK(vkBeginCommandBuffer(secondary, &secondary_begin));
   vkCmdBindPipeline(secondary, VK_PIPELINE_BIND_POINT_GRAPHICS, plain_pipeline);
   vkCmdBindVertexBuffers(secondary, 0, 1, &right, (VkDeviceSize[]) { 0 });
   const float blue[4] = { 0, 0, 1, 1 };
   vkCmdPushConstants(secondary, layout,
                      VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                      0, sizeof(blue), blue);
   vkCmdDraw(secondary, 6, 1, 0, 0);
   CHECK(vkEndCommandBuffer(secondary));
   STEP("secondary-recorded");

   VkCommandBufferBeginInfo cb_begin = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
   };
   CHECK(vkBeginCommandBuffer(primary, &cb_begin));
   transition(c, primary, image, VK_IMAGE_LAYOUT_UNDEFINED,
              VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);

   STEP("begin-rendering");
   vkCmdBeginRendering(primary, &begin);
   STEP("first-draw");
   vkCmdBindPipeline(primary, VK_PIPELINE_BIND_POINT_GRAPHICS,
                     use_tess ? tess_pipeline : plain_pipeline);
   vkCmdBindVertexBuffers(primary, 0, 1, &left, (VkDeviceSize[]) { 0 });
   const float red[4] = { 1, 0, 0, 1 };
   vkCmdPushConstants(primary, layout,
                      VK_SHADER_STAGE_VERTEX_BIT |
                         VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT |
                         VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT |
                         VK_SHADER_STAGE_FRAGMENT_BIT,
                      0, sizeof(red), red);
   vkCmdDraw(primary, 3, 1, 0, 0);
   vkCmdEndRendering(primary);

   STEP("resume-secondary");
   vkCmdBeginRendering(primary, &resume_secondary);
   STEP("execute-secondary");
   if (use_secondary)
      vkCmdExecuteCommands(primary, 1, &secondary);
   vkCmdEndRendering(primary);

   /* No rebind: the tessellation pipeline, vertex buffer and push constants
    * must still be current after the secondary and the suspend/resume. */
   STEP("resume-inline");
   vkCmdBeginRendering(primary, &resume_inline);
   STEP("final-draw");
   vkCmdDraw(primary, 3, 1, 0, 0);
   STEP("end-final-rendering");
   vkCmdEndRendering(primary);

   STEP("transition-to-src");
   transition_to_read(c, primary, image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
   VkBufferImageCopy copy = {
      .imageSubresource = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                            .baseArrayLayer = 0, .layerCount = 1 },
      .imageExtent = { W, H, 1 },
   };
   vkCmdCopyImageToBuffer(primary, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          readback, 1, &copy);
   STEP("primary-recorded");
   CHECK(vkEndCommandBuffer(primary));

   VkSubmitInfo si = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &primary,
   };
   STEP("submit");
   CHECK(vkQueueSubmit(c->queue, 1, &si, VK_NULL_HANDLE));
   STEP("wait");
   CHECK(vkQueueWaitIdle(c->queue));
   STEP("waited");

   CHECK(vkMapMemory(c->dev, readback_mem, 0, VK_WHOLE_SIZE, 0, &p));
   const uint32_t *pixels = p;
   struct {
      const char *name;
      uint32_t x, y;
      uint32_t expected;
   } samples[] = {
      /* The plain fallback pipeline uses the swapped-channel fragment shader,
       * so red becomes green when tessellation is disabled. */
      { "tess-left", 64, 128, use_tess ? 0xff0000ffu : 0xff00ff00u },
      { "secondary-right", 192, 128, 0xffff0000u },
      { "corner", 2, 2, 0xff000000u },
   };
   if (!use_secondary)
      samples[1].expected = 0xff000000u;
   int failures = 0;
   unsigned sample_count = use_secondary ? 3 : 2;
   for (unsigned i = 0; i < sample_count; i++) {
      uint32_t got = pixels[samples[i].y * W + samples[i].x];
      bool ok = got == samples[i].expected;
      printf("%s: got=0x%08x expected=0x%08x => %s\n", samples[i].name,
             got, samples[i].expected, ok ? "PASS" : "FAIL");
      failures |= !ok;
   }
   vkUnmapMemory(c->dev, readback_mem);

   vkDestroyBuffer(c->dev, readback, NULL);
   vkFreeMemory(c->dev, readback_mem, NULL);
   vkDestroyBuffer(c->dev, left, NULL);
   vkFreeMemory(c->dev, left_mem, NULL);
   vkDestroyBuffer(c->dev, right, NULL);
   vkFreeMemory(c->dev, right_mem, NULL);
   vkDestroyPipeline(c->dev, tess_pipeline, NULL);
   vkDestroyPipeline(c->dev, plain_pipeline, NULL);
   vkDestroyPipelineLayout(c->dev, layout, NULL);
   vkDestroyShaderModule(c->dev, tess_vert, NULL);
   vkDestroyShaderModule(c->dev, tess_tesc, NULL);
   vkDestroyShaderModule(c->dev, tess_tese, NULL);
   vkDestroyShaderModule(c->dev, tess_frag, NULL);
   vkDestroyShaderModule(c->dev, plain_vert, NULL);
   vkDestroyShaderModule(c->dev, plain_frag, NULL);
   vkDestroyImageView(c->dev, view, NULL);
   vkDestroyImage(c->dev, image, NULL);
   vkFreeMemory(c->dev, image_mem, NULL);
   return failures;
}

int
main(int argc, char **argv)
{
   (void) argc;
   (void) argv;
   struct ctx c = {};
   init_ctx(&c);
   int failures = test_tessellation_suspend(&c);
   printf("RESULT: %s\n", failures ? "FAIL" : "PASS");
   vkDestroyCommandPool(c.dev, c.pool, NULL);
   vkDestroyDevice(c.dev, NULL);
   vkDestroyInstance(c.inst, NULL);
   return failures ? 1 : 0;
}

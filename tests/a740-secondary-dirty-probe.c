/*
 * Targeted probe for the dirty-state reset after vkCmdExecuteCommands().
 *
 * Graphics pass:
 *   - primary binds pipeline A (identity color), left vertex buffer and a red
 *     push constant, then draws;
 *   - secondary binds pipeline B (swapped color channels), right vertex buffer
 *     and a blue push constant, then draws;
 *   - primary draws again without rebinding pipeline, vertex buffer or push
 *     constants.  A stale primary shadow state would put the second left draw
 *     on the right, use the swizzled shader, or use the blue push constant.
 *
 * Compute pass:
 *   - primary binds descriptor set A (base 0, value 11) and dispatches;
 *   - secondary binds descriptor set B (base 64, value 22) and dispatches;
 *   - primary dispatches again without rebinding descriptors.  Stale compute
 *     descriptors would write base 64 again instead of base 0.
 *
 * Both halves compare byte/pixel exact against a driver that resets all dirty
 * bits after executing secondaries.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#include "a740-secondary-color-a-spv.h"
#include "a740-secondary-color-b-spv.h"
#include "a740-secondary-vert-spv.h"
#include "a740-secondary-write-spv.h"

#define W 256
#define H 256
#define CHECK(x)                                                            \
   do {                                                                     \
      VkResult r_ = (x);                                                    \
      if (r_ != VK_SUCCESS) {                                               \
         fprintf(stderr, "FATAL %s:%d %s -> %d\n", __FILE__, __LINE__,      \
                 #x, (int) r_);                                             \
         exit(1);                                                           \
      }                                                                     \
   } while (0)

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
      .pApplicationName = "a740-secondary-dirty-probe",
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
      if ((queues[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) &&
          (queues[i].queueFlags & VK_QUEUE_COMPUTE_BIT)) {
         c->qf = i;
         break;
      }
   }
   free(queues);
   if (c->qf == UINT32_MAX) {
      fprintf(stderr, "no graphics+compute queue\n");
      exit(1);
   }

   float prio = 1.0f;
   VkDeviceQueueCreateInfo qci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueFamilyIndex = c->qf,
      .queueCount = 1,
      .pQueuePriorities = &prio,
   };
   VkDeviceCreateInfo dci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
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
fill_quad(float *dst, float x0, float x1, float y0, float y1)
{
   const float verts[6][2] = {
      { x0, y0 }, { x1, y0 }, { x1, y1 },
      { x0, y0 }, { x1, y1 }, { x0, y1 },
   };
   memcpy(dst, verts, sizeof(verts));
}

static int
test_graphics(struct ctx *c)
{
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

   VkAttachmentDescription att = {
      .format = VK_FORMAT_R8G8B8A8_UNORM,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
      .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
      .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
      .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
      .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
   };
   VkAttachmentReference ref = {
      .attachment = 0,
      .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
   };
   VkSubpassDescription subpass = {
      .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
      .colorAttachmentCount = 1,
      .pColorAttachments = &ref,
   };
   VkRenderPassCreateInfo rpci = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
      .attachmentCount = 1,
      .pAttachments = &att,
      .subpassCount = 1,
      .pSubpasses = &subpass,
   };
   VkRenderPass rp;
   CHECK(vkCreateRenderPass(c->dev, &rpci, NULL, &rp));

   VkFramebufferCreateInfo fbi = {
      .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
      .renderPass = rp,
      .attachmentCount = 1,
      .pAttachments = &view,
      .width = W,
      .height = H,
      .layers = 1,
   };
   VkFramebuffer fb;
   CHECK(vkCreateFramebuffer(c->dev, &fbi, NULL, &fb));

   VkShaderModule vert = create_shader(c, a740_secondary_vert_spv,
                                       sizeof(a740_secondary_vert_spv));
   VkShaderModule frag_a = create_shader(c, a740_secondary_color_a_spv,
                                         sizeof(a740_secondary_color_a_spv));
   VkShaderModule frag_b = create_shader(c, a740_secondary_color_b_spv,
                                         sizeof(a740_secondary_color_b_spv));

   VkPushConstantRange pcr = {
      .stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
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
   VkPipelineInputAssemblyStateCreateInfo iasi = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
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

   VkGraphicsPipelineCreateInfo gpi = {
      .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
      .stageCount = 2,
      .pVertexInputState = &visi,
      .pInputAssemblyState = &iasi,
      .pViewportState = &vpsi,
      .pRasterizationState = &rsi,
      .pMultisampleState = &msi,
      .pColorBlendState = &cbi,
      .layout = layout,
      .renderPass = rp,
      .subpass = 0,
   };
   VkPipelineShaderStageCreateInfo stages[2] = {
      { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
        .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vert, .pName = "main" },
      { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
        .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = frag_a, .pName = "main" },
   };
   gpi.pStages = stages;
   VkPipeline pipe_a;
   CHECK(vkCreateGraphicsPipelines(c->dev, VK_NULL_HANDLE, 1, &gpi, NULL, &pipe_a));
   stages[1].module = frag_b;
   VkPipeline pipe_b;
   CHECK(vkCreateGraphicsPipelines(c->dev, VK_NULL_HANDLE, 1, &gpi, NULL, &pipe_b));

   const VkDeviceSize vb_size = 6 * 2 * sizeof(float);
   VkDeviceMemory left_mem, right_mem;
   VkBuffer left = create_buffer(c, vb_size, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                                 c->host_mem, &left_mem);
   VkBuffer right = create_buffer(c, vb_size, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                                  c->host_mem, &right_mem);
   void *p;
   CHECK(vkMapMemory(c->dev, left_mem, 0, VK_WHOLE_SIZE, 0, &p));
   fill_quad(p, -0.9f, -0.1f, -0.9f, 0.9f);
   vkUnmapMemory(c->dev, left_mem);
   CHECK(vkMapMemory(c->dev, right_mem, 0, VK_WHOLE_SIZE, 0, &p));
   fill_quad(p, 0.1f, 0.9f, -0.9f, 0.9f);
   vkUnmapMemory(c->dev, right_mem);

   VkBuffer readback;
   VkDeviceMemory readback_mem;
   readback = create_buffer(c, W * H * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                            c->host_mem, &readback_mem);

   VkCommandBuffer primary = alloc_cb(c, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
   VkCommandBuffer secondary = alloc_cb(c, VK_COMMAND_BUFFER_LEVEL_SECONDARY);
   VkCommandBufferBeginInfo cbi_begin = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
   };
   VkCommandBufferInheritanceInfo inherit = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO,
      .renderPass = rp,
      .subpass = 0,
      .framebuffer = fb,
   };
   VkCommandBufferBeginInfo secondary_begin = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT,
      .pInheritanceInfo = &inherit,
   };

   CHECK(vkBeginCommandBuffer(secondary, &secondary_begin));
   vkCmdBindPipeline(secondary, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_b);
   vkCmdBindVertexBuffers(secondary, 0, 1, &right, (VkDeviceSize[]) { 0 });
   const float blue[4] = { 0, 0, 1, 1 };
   vkCmdPushConstants(secondary, layout,
                      VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                      0, sizeof(blue), blue);
   vkCmdDraw(secondary, 6, 1, 0, 0);
   CHECK(vkEndCommandBuffer(secondary));

   VkClearValue clear = { .color = { .float32 = { 0, 0, 0, 1 } } };
   VkRenderPassBeginInfo rpbi = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
      .renderPass = rp,
      .framebuffer = fb,
      .renderArea = { { 0, 0 }, { W, H } },
      .clearValueCount = 1,
      .pClearValues = &clear,
   };
   CHECK(vkBeginCommandBuffer(primary, &cbi_begin));
   vkCmdBeginRenderPass(primary, &rpbi,
                        VK_SUBPASS_CONTENTS_INLINE |
                           VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS);
   vkCmdBindPipeline(primary, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_a);
   vkCmdBindVertexBuffers(primary, 0, 1, &left, (VkDeviceSize[]) { 0 });
   const float red[4] = { 1, 0, 0, 1 };
   vkCmdPushConstants(primary, layout,
                      VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                      0, sizeof(red), red);
   vkCmdDraw(primary, 6, 1, 0, 0);
   vkCmdExecuteCommands(primary, 1, &secondary);
   /* No rebind: pipeline, vertex buffer and push constants must come from the
    * primary's restored shadow state.
    */
   vkCmdDraw(primary, 6, 1, 0, 0);
   vkCmdEndRenderPass(primary);

   VkBufferImageCopy copy = {
      .imageSubresource = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                            .baseArrayLayer = 0, .layerCount = 1 },
      .imageExtent = { W, H, 1 },
   };
   vkCmdCopyImageToBuffer(primary, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          readback, 1, &copy);
   CHECK(vkEndCommandBuffer(primary));

   VkSubmitInfo si = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &primary,
   };
   CHECK(vkQueueSubmit(c->queue, 1, &si, VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(c->queue));

   CHECK(vkMapMemory(c->dev, readback_mem, 0, VK_WHOLE_SIZE, 0, &p));
   const uint32_t *pixels = p;
   struct {
      const char *name;
      uint32_t x, y;
      uint32_t expected;
   } samples[] = {
      { "left", 64, 128, 0xff0000ffu },
      { "right", 192, 128, 0xffff0000u },
      { "corner", 2, 2, 0xff000000u },
   };
   int failures = 0;
   for (unsigned i = 0; i < sizeof(samples) / sizeof(samples[0]); i++) {
      uint32_t got = pixels[samples[i].y * W + samples[i].x];
      bool ok = got == samples[i].expected;
      printf("graphics/%s: got=0x%08x expected=0x%08x => %s\n", samples[i].name,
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
   vkDestroyPipeline(c->dev, pipe_a, NULL);
   vkDestroyPipeline(c->dev, pipe_b, NULL);
   vkDestroyPipelineLayout(c->dev, layout, NULL);
   vkDestroyShaderModule(c->dev, vert, NULL);
   vkDestroyShaderModule(c->dev, frag_a, NULL);
   vkDestroyShaderModule(c->dev, frag_b, NULL);
   vkDestroyFramebuffer(c->dev, fb, NULL);
   vkDestroyRenderPass(c->dev, rp, NULL);
   vkDestroyImageView(c->dev, view, NULL);
   vkDestroyImage(c->dev, image, NULL);
   vkFreeMemory(c->dev, image_mem, NULL);
   return failures;
}

static int
test_compute(struct ctx *c)
{
   VkDescriptorSetLayoutBinding bindings[2] = {
      { .binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
        .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
      { .binding = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
   };
   VkDescriptorSetLayoutCreateInfo dli = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
      .bindingCount = 2,
      .pBindings = bindings,
   };
   VkDescriptorSetLayout set_layout;
   CHECK(vkCreateDescriptorSetLayout(c->dev, &dli, NULL, &set_layout));

   VkPipelineLayoutCreateInfo pli = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .setLayoutCount = 1,
      .pSetLayouts = &set_layout,
   };
   VkPipelineLayout layout;
   CHECK(vkCreatePipelineLayout(c->dev, &pli, NULL, &layout));

   VkShaderModule shader = create_shader(c, a740_secondary_write_spv,
                                         sizeof(a740_secondary_write_spv));
   VkComputePipelineCreateInfo cpi = {
      .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
      .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                 .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                 .module = shader,
                 .pName = "main" },
      .layout = layout,
   };
   VkPipeline pipeline;
   CHECK(vkCreateComputePipelines(c->dev, VK_NULL_HANDLE, 1, &cpi, NULL,
                                  &pipeline));

   uint32_t params_a[4] = { 0, 11, 0, 0 };
   uint32_t params_b[4] = { 64, 22, 0, 0 };
   VkDeviceMemory ubo_a_mem, ubo_b_mem, out_mem;
   VkBuffer ubo_a = create_buffer(c, sizeof(params_a),
                                  VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                                  c->host_mem, &ubo_a_mem);
   VkBuffer ubo_b = create_buffer(c, sizeof(params_b),
                                  VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                                  c->host_mem, &ubo_b_mem);
   void *p;
   CHECK(vkMapMemory(c->dev, ubo_a_mem, 0, VK_WHOLE_SIZE, 0, &p));
   memcpy(p, params_a, sizeof(params_a));
   vkUnmapMemory(c->dev, ubo_a_mem);
   CHECK(vkMapMemory(c->dev, ubo_b_mem, 0, VK_WHOLE_SIZE, 0, &p));
   memcpy(p, params_b, sizeof(params_b));
   vkUnmapMemory(c->dev, ubo_b_mem);

   VkBuffer out = create_buffer(c, 128 * 4,
                                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                c->host_mem, &out_mem);
   CHECK(vkMapMemory(c->dev, out_mem, 0, VK_WHOLE_SIZE, 0, &p));
   memset(p, 0, 128 * 4);
   vkUnmapMemory(c->dev, out_mem);

   VkDescriptorPoolSize pool_sizes[2] = {
      { .type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .descriptorCount = 2 },
      { .type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 2 },
   };
   VkDescriptorPoolCreateInfo dpi = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
      .maxSets = 2,
      .poolSizeCount = 2,
      .pPoolSizes = pool_sizes,
   };
   VkDescriptorPool pool;
   CHECK(vkCreateDescriptorPool(c->dev, &dpi, NULL, &pool));
   VkDescriptorSetAllocateInfo dsai = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
      .descriptorPool = pool,
      .descriptorSetCount = 1,
      .pSetLayouts = &set_layout,
   };
   VkDescriptorSet sets[2];
   CHECK(vkAllocateDescriptorSets(c->dev, &dsai, &sets[0]));
   CHECK(vkAllocateDescriptorSets(c->dev, &dsai, &sets[1]));

   VkDescriptorBufferInfo ubo_infos[2] = {
      { .buffer = ubo_a, .range = sizeof(params_a) },
      { .buffer = ubo_b, .range = sizeof(params_b) },
   };
   VkDescriptorBufferInfo out_info = { .buffer = out, .range = 128 * 4 };
   for (unsigned i = 0; i < 2; i++) {
      VkWriteDescriptorSet writes[2] = {
         { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
           .dstSet = sets[i], .dstBinding = 0, .descriptorCount = 1,
           .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
           .pBufferInfo = &ubo_infos[i] },
         { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
           .dstSet = sets[i], .dstBinding = 1, .descriptorCount = 1,
           .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
           .pBufferInfo = &out_info },
      };
      vkUpdateDescriptorSets(c->dev, 2, writes, 0, NULL);
   }

   VkCommandBufferInheritanceInfo empty_inherit = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO,
   };
   VkCommandBufferBeginInfo begin = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .pInheritanceInfo = &empty_inherit,
   };
   VkCommandBuffer primary = alloc_cb(c, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
   VkCommandBuffer secondary = alloc_cb(c, VK_COMMAND_BUFFER_LEVEL_SECONDARY);

   CHECK(vkBeginCommandBuffer(secondary, &begin));
   vkCmdBindPipeline(secondary, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
   vkCmdBindDescriptorSets(secondary, VK_PIPELINE_BIND_POINT_COMPUTE, layout,
                           0, 1, &sets[1], 0, NULL);
   vkCmdDispatch(secondary, 1, 1, 1);
   CHECK(vkEndCommandBuffer(secondary));

   CHECK(vkBeginCommandBuffer(primary, &begin));
   vkCmdBindPipeline(primary, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
   vkCmdBindDescriptorSets(primary, VK_PIPELINE_BIND_POINT_COMPUTE, layout,
                           0, 1, &sets[0], 0, NULL);
   vkCmdDispatch(primary, 1, 1, 1);
   VkBufferMemoryBarrier barrier = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
      .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
      .dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
      .buffer = out,
      .offset = 0,
      .size = 128 * 4,
   };
   vkCmdPipelineBarrier(primary, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, NULL, 1,
                        &barrier, 0, NULL);
   vkCmdExecuteCommands(primary, 1, &secondary);
   vkCmdPipelineBarrier(primary, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, NULL, 1,
                        &barrier, 0, NULL);
   /* No rebind: descriptor set A must be restored. */
   vkCmdDispatch(primary, 1, 1, 1);
   CHECK(vkEndCommandBuffer(primary));

   VkSubmitInfo si = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &primary,
   };
   CHECK(vkQueueSubmit(c->queue, 1, &si, VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(c->queue));

   CHECK(vkMapMemory(c->dev, out_mem, 0, VK_WHOLE_SIZE, 0, &p));
   uint32_t *words = p;
   uint32_t bad_a = 0, bad_b = 0;
   for (unsigned i = 0; i < 64; i++)
      bad_a += words[i] != 11;
   for (unsigned i = 64; i < 128; i++)
      bad_b += words[i] != 22;
   printf("compute/set-a: bad=%u => %s\n", bad_a, bad_a ? "FAIL" : "PASS");
   printf("compute/set-b: bad=%u => %s\n", bad_b, bad_b ? "FAIL" : "PASS");
   vkUnmapMemory(c->dev, out_mem);

   vkDestroyBuffer(c->dev, out, NULL);
   vkFreeMemory(c->dev, out_mem, NULL);
   vkDestroyBuffer(c->dev, ubo_a, NULL);
   vkFreeMemory(c->dev, ubo_a_mem, NULL);
   vkDestroyBuffer(c->dev, ubo_b, NULL);
   vkFreeMemory(c->dev, ubo_b_mem, NULL);
   vkDestroyDescriptorPool(c->dev, pool, NULL);
   vkDestroyDescriptorSetLayout(c->dev, set_layout, NULL);
   vkDestroyPipeline(c->dev, pipeline, NULL);
   vkDestroyPipelineLayout(c->dev, layout, NULL);
   vkDestroyShaderModule(c->dev, shader, NULL);
   return (bad_a != 0 || bad_b != 0);
}

int
main(void)
{
   struct ctx c = {};
   init_ctx(&c);
   int failures = 0;
   failures |= test_graphics(&c);
   failures |= test_compute(&c);
   vkDestroyCommandPool(c.dev, c.pool, NULL);
   vkDestroyDevice(c.dev, NULL);
   vkDestroyInstance(c.inst, NULL);
   printf("RESULT: %s\n", failures == 0 ? "PASS" : "FAIL");
   return failures != 0;
}

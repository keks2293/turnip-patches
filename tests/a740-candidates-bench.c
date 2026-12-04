/*
 * Deterministic Vulkan microbenchmark for the A740 candidate stack.
 *
 * It measures the paths touched by 0015-0026 without a game or Wine:
 *   clear     - multi-attachment, 4-rect, 2-layer cmdClearAttachments
 *   i2b       - unaligned-VA image-to-buffer copy with an aligned pitch
 *   secondary - primary/secondary/primary graphics dispatch chain (0023)
 *   cmdbuf    - 32 small primary command buffers, re-recorded each iteration
 *               to include emit cost in the CPU timing (0015)
 *
 * Each iteration is a submit + queue wait, with core timestamp queries around
 * the command buffer batch. Output is raw per-iteration GPU/CPU ns plus
 * median/p5/p95.
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <vulkan/vulkan.h>

#include "a740-secondary-color-a-spv.h"
#include "a740-secondary-color-b-spv.h"
#include "a740-secondary-vert-spv.h"

#define W 512u
#define H 512u
#define BPP 4u
#define WARMUP 20u
#define ITERS 200u
#define CMDBUF_COUNT 32u

#define CHECK(x)                                                            \
   do {                                                                     \
      VkResult r_ = (x);                                                    \
      if (r_ != VK_SUCCESS) {                                               \
         fprintf(stderr, "FATAL %s:%d %s -> %d\n", __FILE__, __LINE__,      \
                 #x, (int) r_);                                             \
         exit(1);                                                           \
      }                                                                     \
   } while (0)

typedef struct {
   VkDevice dev;
   VkQueue queue;
   VkCommandPool pool;
   VkCommandBuffer cmdbufs[CMDBUF_COUNT];
   VkCommandBuffer *submit_cbs;
   uint32_t cb_count;
   VkCommandBuffer secondary;
   VkQueryPool query;
   VkRenderPass rp;
   VkFramebuffer fb;
   VkImage color[3];
   VkImage depth;
   VkDeviceMemory image_mem[4];
   VkImageView view[4];
   VkBuffer readback;
   VkDeviceMemory readback_mem;
   bool timestamps;
   float timestamp_period;
} Bench;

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

static uint32_t
find_mem_type(VkPhysicalDeviceMemoryProperties *mp, VkMemoryPropertyFlags want)
{
   for (uint32_t i = 0; i < mp->memoryTypeCount; i++)
      if ((mp->memoryTypes[i].propertyFlags & want) == want)
         return i;
   return UINT32_MAX;
}

static void
create_image(Bench *b, VkPhysicalDevice pd, VkFormat format,
             VkImageUsageFlags usage, VkImageAspectFlags aspect,
             uint32_t device_mem, VkImage *image, VkDeviceMemory *memory,
             VkImageView *view)
{
   (void) pd;
   VkImageCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = format,
      .extent = { W, H, 1 },
      .mipLevels = 1,
      .arrayLayers = 2,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = usage,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   };
   CHECK(vkCreateImage(b->dev, &ici, NULL, image));

   VkMemoryRequirements req;
   vkGetImageMemoryRequirements(b->dev, *image, &req);
   VkMemoryAllocateInfo mai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = req.size,
      .memoryTypeIndex = device_mem,
   };
   CHECK(vkAllocateMemory(b->dev, &mai, NULL, memory));
   CHECK(vkBindImageMemory(b->dev, *image, *memory, 0));

   VkImageViewCreateInfo vci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .image = *image,
      .viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY,
      .format = format,
      .subresourceRange = { aspect, 0, 1, 0, 2 },
   };
   CHECK(vkCreateImageView(b->dev, &vci, NULL, view));
}

static void
setup_clear(Bench *b, uint32_t device_mem)
{
   VkAttachmentDescription desc[4];
   VkAttachmentReference color_ref[3];
   memset(desc, 0, sizeof(desc));
   for (uint32_t i = 0; i < 3; i++) {
      desc[i].format = VK_FORMAT_R8G8B8A8_UNORM;
      desc[i].samples = VK_SAMPLE_COUNT_1_BIT;
      desc[i].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
      desc[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
      desc[i].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
      desc[i].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
      desc[i].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
      desc[i].finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
      color_ref[i].attachment = i;
      color_ref[i].layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
      create_image(b, VK_NULL_HANDLE, VK_FORMAT_R8G8B8A8_UNORM,
                   VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                   VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                   VK_IMAGE_ASPECT_COLOR_BIT, device_mem, &b->color[i],
                   &b->image_mem[i], &b->view[i]);
   }
   desc[3].format = VK_FORMAT_D32_SFLOAT_S8_UINT;
   desc[3].samples = VK_SAMPLE_COUNT_1_BIT;
   desc[3].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
   desc[3].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
   desc[3].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
   desc[3].stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE;
   desc[3].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
   desc[3].finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
   VkAttachmentReference depth_ref = { 3,
                                       VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
   create_image(b, VK_NULL_HANDLE, VK_FORMAT_D32_SFLOAT_S8_UINT,
                VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
                VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT,
                device_mem, &b->depth, &b->image_mem[3], &b->view[3]);

   VkSubpassDescription subpass = {
      .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
      .colorAttachmentCount = 3,
      .pColorAttachments = color_ref,
      .pDepthStencilAttachment = &depth_ref,
   };
   VkRenderPassCreateInfo rpci = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
      .attachmentCount = 4,
      .pAttachments = desc,
      .subpassCount = 1,
      .pSubpasses = &subpass,
   };
   CHECK(vkCreateRenderPass(b->dev, &rpci, NULL, &b->rp));

   VkFramebufferCreateInfo fbci = {
      .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
      .renderPass = b->rp,
      .attachmentCount = 4,
      .pAttachments = b->view,
      .width = W,
      .height = H,
      .layers = 2,
   };
   CHECK(vkCreateFramebuffer(b->dev, &fbci, NULL, &b->fb));

   VkClearValue clear[4];
   clear[0].color.float32[0] = 0.1f;
   clear[1].color.float32[1] = 0.2f;
   clear[2].color.float32[2] = 0.3f;
   clear[3].depthStencil.depth = 1.0f;
   clear[3].depthStencil.stencil = 0;

   VkRenderPassBeginInfo rpbi = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
      .renderPass = b->rp,
      .framebuffer = b->fb,
      .renderArea = { { 0, 0 }, { W, H } },
      .clearValueCount = 4,
      .pClearValues = clear,
   };
   vkCmdBeginRenderPass(b->cmdbufs[0], &rpbi, VK_SUBPASS_CONTENTS_INLINE);

   VkClearAttachment clears[4];
   for (uint32_t i = 0; i < 3; i++) {
      clears[i].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
      clears[i].colorAttachment = i;
      clears[i].clearValue = clear[i];
   }
   clears[3].aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
   clears[3].clearValue = clear[3];

   VkClearRect rects[4] = {
      { { { 0, 0 }, { W / 2, H / 2 } }, 0, 2 },
      { { { W / 2, 0 }, { W / 2, H / 2 } }, 0, 2 },
      { { { 0, H / 2 }, { W / 2, H / 2 } }, 0, 2 },
      { { { W / 2, H / 2 }, { W / 2, H / 2 } }, 0, 2 },
   };
   vkCmdClearAttachments(b->cmdbufs[0], 4, clears, 4, rects);
   vkCmdEndRenderPass(b->cmdbufs[0]);
}

static void
setup_i2b(Bench *b, VkPhysicalDevice pd, VkDevice dev, VkQueue queue,
          uint32_t qf, uint32_t device_mem, uint32_t host_mem)
{
   (void) qf;
   const VkDeviceSize fill_size = W * H * BPP;
   const VkDeviceSize readback_size = fill_size + 128;

   VkBufferCreateInfo bci = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = fill_size,
      .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
   };
   VkBuffer fill;
   CHECK(vkCreateBuffer(dev, &bci, NULL, &fill));
   VkMemoryRequirements req;
   vkGetBufferMemoryRequirements(dev, fill, &req);
   VkMemoryAllocateInfo mai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = req.size,
      .memoryTypeIndex = host_mem,
   };
   VkDeviceMemory fill_mem;
   CHECK(vkAllocateMemory(dev, &mai, NULL, &fill_mem));
   CHECK(vkBindBufferMemory(dev, fill, fill_mem, 0));

   void *fill_ptr;
   CHECK(vkMapMemory(dev, fill_mem, 0, VK_WHOLE_SIZE, 0, &fill_ptr));
   uint32_t *words = fill_ptr;
   for (uint32_t y = 0; y < H; y++)
      for (uint32_t x = 0; x < W; x++)
         words[y * W + x] = 0xa0000000u | (y << 16) | x;
   vkUnmapMemory(dev, fill_mem);

   bci.size = readback_size;
   bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
   CHECK(vkCreateBuffer(dev, &bci, NULL, &b->readback));
   vkGetBufferMemoryRequirements(dev, b->readback, &req);
   mai.allocationSize = req.size;
   CHECK(vkAllocateMemory(dev, &mai, NULL, &b->readback_mem));
   CHECK(vkBindBufferMemory(dev, b->readback, b->readback_mem, 0));

   create_image(b, pd, VK_FORMAT_R8G8B8A8_UNORM,
                VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                VK_IMAGE_ASPECT_COLOR_BIT, device_mem, &b->color[0],
                &b->image_mem[0], &b->view[0]);

   VkCommandBufferAllocateInfo cbai = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = b->pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   };
   VkCommandBuffer setup;
   CHECK(vkAllocateCommandBuffers(dev, &cbai, &setup));
   CHECK(vkBeginCommandBuffer(setup, &(VkCommandBufferBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
   }));

   VkImageMemoryBarrier barrier = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
      .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
      .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .image = b->color[0],
      .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 2 },
      .srcAccessMask = 0,
      .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
   };
   vkCmdPipelineBarrier(setup, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0,
                        NULL, 1, &barrier);
   VkBufferImageCopy copy = {
      .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 2 },
      .imageExtent = { W, H, 1 },
   };
   vkCmdCopyBufferToImage(setup, fill, b->color[0],
                          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
   barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
   barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
   barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
   barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
   vkCmdPipelineBarrier(setup, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0,
                        NULL, 1, &barrier);
   CHECK(vkEndCommandBuffer(setup));

   VkSubmitInfo si = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &setup,
   };
   CHECK(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(queue));
   vkFreeCommandBuffers(dev, b->pool, 1, &setup);
   vkDestroyBuffer(dev, fill, NULL);
   vkFreeMemory(dev, fill_mem, NULL);

   copy.bufferOffset = 4; // unaligned VA, aligned pitch
   copy.bufferRowLength = W;
   copy.bufferImageHeight = H;
   vkCmdCopyImageToBuffer(b->cmdbufs[0], b->color[0],
                          VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, b->readback,
                          1, &copy);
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

static VkShaderModule
create_shader(VkDevice dev, const uint32_t *words, size_t size)
{
   VkShaderModuleCreateInfo sci = {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = size,
      .pCode = words,
   };
   VkShaderModule module;
   CHECK(vkCreateShaderModule(dev, &sci, NULL, &module));
   return module;
}

static void
setup_secondary(Bench *b, uint32_t device_mem, uint32_t host_mem)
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
   CHECK(vkCreateImage(b->dev, &ii, NULL, &image));
   VkMemoryRequirements req;
   vkGetImageMemoryRequirements(b->dev, image, &req);
   VkMemoryAllocateInfo mai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = req.size,
      .memoryTypeIndex = device_mem,
   };
   VkDeviceMemory image_mem;
   CHECK(vkAllocateMemory(b->dev, &mai, NULL, &image_mem));
   CHECK(vkBindImageMemory(b->dev, image, image_mem, 0));

   VkImageViewCreateInfo vi = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .image = image,
      .viewType = VK_IMAGE_VIEW_TYPE_2D,
      .format = VK_FORMAT_R8G8B8A8_UNORM,
      .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
   };
   VkImageView view;
   CHECK(vkCreateImageView(b->dev, &vi, NULL, &view));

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
   VkAttachmentReference ref = { 0,
                                 VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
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
   CHECK(vkCreateRenderPass(b->dev, &rpci, NULL, &b->rp));
   VkFramebufferCreateInfo fbci = {
      .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
      .renderPass = b->rp,
      .attachmentCount = 1,
      .pAttachments = &view,
      .width = W,
      .height = H,
      .layers = 1,
   };
   CHECK(vkCreateFramebuffer(b->dev, &fbci, NULL, &b->fb));

   VkShaderModule vert = create_shader(b->dev, a740_secondary_vert_spv,
                                       sizeof(a740_secondary_vert_spv));
   VkShaderModule frag_a = create_shader(b->dev, a740_secondary_color_a_spv,
                                         sizeof(a740_secondary_color_a_spv));
   VkShaderModule frag_b = create_shader(b->dev, a740_secondary_color_b_spv,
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
   CHECK(vkCreatePipelineLayout(b->dev, &pli, NULL, &layout));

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
   VkPipelineShaderStageCreateInfo stages[2] = {
      { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
        .stage = VK_SHADER_STAGE_VERTEX_BIT,
        .module = vert,
        .pName = "main" },
      { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
        .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
        .module = frag_a,
        .pName = "main" },
   };
   VkGraphicsPipelineCreateInfo gpi = {
      .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
      .stageCount = 2,
      .pStages = stages,
      .pVertexInputState = &visi,
      .pInputAssemblyState = &iasi,
      .pViewportState = &vpsi,
      .pRasterizationState = &rsi,
      .pMultisampleState = &msi,
      .pColorBlendState = &cbi,
      .layout = layout,
      .renderPass = b->rp,
      .subpass = 0,
   };
   VkPipeline pipe_a, pipe_b;
   CHECK(vkCreateGraphicsPipelines(b->dev, VK_NULL_HANDLE, 1, &gpi, NULL,
                                   &pipe_a));
   stages[1].module = frag_b;
   CHECK(vkCreateGraphicsPipelines(b->dev, VK_NULL_HANDLE, 1, &gpi, NULL,
                                   &pipe_b));

   VkBufferCreateInfo bci = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = 6 * 2 * sizeof(float),
      .usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
   };
   VkBuffer left, right;
   VkDeviceMemory left_mem, right_mem;
   CHECK(vkCreateBuffer(b->dev, &bci, NULL, &left));
   vkGetBufferMemoryRequirements(b->dev, left, &req);
   mai.allocationSize = req.size;
   mai.memoryTypeIndex = host_mem;
   CHECK(vkAllocateMemory(b->dev, &mai, NULL, &left_mem));
   CHECK(vkBindBufferMemory(b->dev, left, left_mem, 0));
   CHECK(vkCreateBuffer(b->dev, &bci, NULL, &right));
   vkGetBufferMemoryRequirements(b->dev, right, &req);
   mai.allocationSize = req.size;
   CHECK(vkAllocateMemory(b->dev, &mai, NULL, &right_mem));
   CHECK(vkBindBufferMemory(b->dev, right, right_mem, 0));

   void *p;
   CHECK(vkMapMemory(b->dev, left_mem, 0, VK_WHOLE_SIZE, 0, &p));
   fill_quad(p, -0.9f, -0.1f, -0.9f, 0.9f);
   vkUnmapMemory(b->dev, left_mem);
   CHECK(vkMapMemory(b->dev, right_mem, 0, VK_WHOLE_SIZE, 0, &p));
   fill_quad(p, 0.1f, 0.9f, -0.9f, 0.9f);
   vkUnmapMemory(b->dev, right_mem);

   VkCommandBufferAllocateInfo cbai = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = b->pool,
      .level = VK_COMMAND_BUFFER_LEVEL_SECONDARY,
      .commandBufferCount = 1,
   };
   CHECK(vkAllocateCommandBuffers(b->dev, &cbai, &b->secondary));
   VkCommandBufferInheritanceInfo inherit = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO,
      .renderPass = b->rp,
      .subpass = 0,
      .framebuffer = b->fb,
   };
   CHECK(vkBeginCommandBuffer(b->secondary, &(VkCommandBufferBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT,
      .pInheritanceInfo = &inherit,
   }));
   vkCmdBindPipeline(b->secondary, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_b);
   vkCmdBindVertexBuffers(b->secondary, 0, 1, &right,
                          (VkDeviceSize[]) { 0 });
   const float blue[4] = { 0, 0, 1, 1 };
   vkCmdPushConstants(b->secondary, layout,
                      VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                      0, sizeof(blue), blue);
   vkCmdDraw(b->secondary, 6, 1, 0, 0);
   CHECK(vkEndCommandBuffer(b->secondary));

   VkClearValue clear = { .color = { .float32 = { 0, 0, 0, 1 } } };
   VkRenderPassBeginInfo rpbi = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
      .renderPass = b->rp,
      .framebuffer = b->fb,
      .renderArea = { { 0, 0 }, { W, H } },
      .clearValueCount = 1,
      .pClearValues = &clear,
   };
   vkCmdBeginRenderPass(b->cmdbufs[0], &rpbi,
                        VK_SUBPASS_CONTENTS_INLINE |
                           VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS);
   vkCmdBindPipeline(b->cmdbufs[0], VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_a);
   vkCmdBindVertexBuffers(b->cmdbufs[0], 0, 1, &left,
                          (VkDeviceSize[]) { 0 });
   const float red[4] = { 1, 0, 0, 1 };
   vkCmdPushConstants(b->cmdbufs[0], layout,
                      VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                      0, sizeof(red), red);
   vkCmdDraw(b->cmdbufs[0], 6, 1, 0, 0);
   vkCmdExecuteCommands(b->cmdbufs[0], 1, &b->secondary);
   vkCmdDraw(b->cmdbufs[0], 6, 1, 0, 0);
   vkCmdEndRenderPass(b->cmdbufs[0]);
}

static void
setup_cmdbuf(Bench *b, uint32_t device_mem)
{
   if (b->rp == VK_NULL_HANDLE) {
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
      CHECK(vkCreateImage(b->dev, &ii, NULL, &b->color[0]));
      VkMemoryRequirements req;
      vkGetImageMemoryRequirements(b->dev, b->color[0], &req);
      VkMemoryAllocateInfo mai = {
         .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
         .allocationSize = req.size,
         .memoryTypeIndex = device_mem,
      };
      CHECK(vkAllocateMemory(b->dev, &mai, NULL, &b->image_mem[0]));
      CHECK(vkBindImageMemory(b->dev, b->color[0], b->image_mem[0], 0));

      VkImageViewCreateInfo vi = {
         .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
         .image = b->color[0],
         .viewType = VK_IMAGE_VIEW_TYPE_2D,
         .format = VK_FORMAT_R8G8B8A8_UNORM,
         .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
      };
      CHECK(vkCreateImageView(b->dev, &vi, NULL, &b->view[0]));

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
      VkAttachmentReference ref = { 0,
                                    VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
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
      CHECK(vkCreateRenderPass(b->dev, &rpci, NULL, &b->rp));
      VkFramebufferCreateInfo fbci = {
         .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
         .renderPass = b->rp,
         .attachmentCount = 1,
         .pAttachments = b->view,
         .width = W,
         .height = H,
         .layers = 1,
      };
      CHECK(vkCreateFramebuffer(b->dev, &fbci, NULL, &b->fb));
   }

   VkClearValue clear = { .color = { .float32 = { 0.1f, 0.2f, 0.3f, 1 } } };
   for (uint32_t i = 0; i < CMDBUF_COUNT; i++) {
      VkRenderPassBeginInfo rpbi = {
         .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
         .renderPass = b->rp,
         .framebuffer = b->fb,
         .renderArea = { { 0, 0 }, { W, H } },
         .clearValueCount = 1,
         .pClearValues = &clear,
      };
      vkCmdBeginRenderPass(b->cmdbufs[i], &rpbi, VK_SUBPASS_CONTENTS_INLINE);
      VkClearAttachment ca = {
         .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
         .colorAttachment = 0,
         .clearValue = clear,
      };
      VkClearRect rect = { { { 0, 0 }, { W, H } }, 0, 1 };
      vkCmdClearAttachments(b->cmdbufs[i], 1, &ca, 1, &rect);
      vkCmdEndRenderPass(b->cmdbufs[i]);

      VkMemoryBarrier mb = {
         .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
         .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
         .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT,
      };
      vkCmdPipelineBarrier(b->cmdbufs[i],
                           VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                           VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0,
                           NULL, 0, NULL);
   }
}

static void
record_batch(Bench *b, const char *workload, uint32_t device_mem,
             uint32_t host_mem, bool reset)
{
   for (uint32_t i = 0; i < b->cb_count; i++) {
      if (reset)
         CHECK(vkResetCommandBuffer(b->cmdbufs[i], 0));
      CHECK(vkBeginCommandBuffer(b->cmdbufs[i], &(VkCommandBufferBeginInfo) {
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      }));
   }

   if (b->timestamps)
      vkCmdWriteTimestamp(b->cmdbufs[0], VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                          b->query, 0);
   if (!strcmp(workload, "clear"))
      setup_clear(b, device_mem);
   else if (!strcmp(workload, "i2b"))
      setup_i2b(b, VK_NULL_HANDLE, b->dev, b->queue, 0, device_mem, host_mem);
   else if (!strcmp(workload, "secondary"))
      setup_secondary(b, device_mem, host_mem);
   else
      setup_cmdbuf(b, device_mem);
   if (b->timestamps)
      vkCmdWriteTimestamp(b->cmdbufs[b->cb_count - 1],
                          VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, b->query, 1);

   for (uint32_t i = 0; i < b->cb_count; i++)
      CHECK(vkEndCommandBuffer(b->cmdbufs[i]));
}

int
main(int argc, char **argv)
{
   const char *workload = argc > 1 ? argv[1] : "clear";
   if (strcmp(workload, "clear") && strcmp(workload, "i2b") &&
       strcmp(workload, "secondary") && strcmp(workload, "cmdbuf")) {
      fprintf(stderr, "usage: %s [clear|i2b|secondary|cmdbuf]\n", argv[0]);
      return 2;
   }

   VkApplicationInfo ai = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "a740-candidates-bench",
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
   VkPhysicalDevice *devices = malloc(nd * sizeof(*devices));
   CHECK(vkEnumeratePhysicalDevices(inst, &nd, devices));
   VkPhysicalDevice pd = devices[0];
   free(devices);

   VkPhysicalDeviceProperties props;
   vkGetPhysicalDeviceProperties(pd, &props);
   VkPhysicalDeviceMemoryProperties mp;
   vkGetPhysicalDeviceMemoryProperties(pd, &mp);

   uint32_t host_mem = find_mem_type(&mp, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                          VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
   uint32_t device_mem = find_mem_type(&mp, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
   if (host_mem == UINT32_MAX || device_mem == UINT32_MAX)
      return 1;

   uint32_t nq = 0;
   vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, NULL);
   VkQueueFamilyProperties *queues = malloc(nq * sizeof(*queues));
   vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, queues);
   uint32_t qf = UINT32_MAX;
   for (uint32_t i = 0; i < nq; i++)
      if (queues[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
         qf = i;
         break;
      }
   free(queues);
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
      .pEnabledFeatures = NULL,
   };
   VkDevice dev;
   CHECK(vkCreateDevice(pd, &dci, NULL, &dev));

   Bench b;
   memset(&b, 0, sizeof(b));
   b.dev = dev;
   b.timestamps = props.limits.timestampPeriod > 0.0f;
   b.timestamp_period = props.limits.timestampPeriod;
   vkGetDeviceQueue(dev, qf, 0, &b.queue);

   VkCommandPoolCreateInfo pci = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .queueFamilyIndex = qf,
   };
   CHECK(vkCreateCommandPool(dev, &pci, NULL, &b.pool));
   VkCommandBufferAllocateInfo cbai = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = b.pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = CMDBUF_COUNT,
   };
   CHECK(vkAllocateCommandBuffers(dev, &cbai, b.cmdbufs));
   b.cb_count = !strcmp(workload, "cmdbuf") ? CMDBUF_COUNT : 1;
   b.submit_cbs = b.cmdbufs;
   bool rerecord = !strcmp(workload, "cmdbuf");

   if (b.timestamps) {
      VkQueryPoolCreateInfo qpci = {
         .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
         .queryType = VK_QUERY_TYPE_TIMESTAMP,
         .queryCount = 2,
      };
      CHECK(vkCreateQueryPool(dev, &qpci, NULL, &b.query));
   }

   record_batch(&b, workload, device_mem, host_mem, false);

   uint64_t *cpu = calloc(ITERS, sizeof(*cpu));
   uint64_t *gpu = calloc(ITERS, sizeof(*gpu));
   uint32_t recorded = 0;

   for (uint32_t i = 0; i < WARMUP + ITERS; i++) {
      if (b.timestamps)
         vkResetQueryPool(dev, b.query, 0, 2);
      uint64_t t0 = now_ns();
      if (rerecord)
         record_batch(&b, workload, device_mem, host_mem, true);
      VkSubmitInfo si = {
         .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
         .commandBufferCount = b.cb_count,
         .pCommandBuffers = b.submit_cbs,
      };
      CHECK(vkQueueSubmit(b.queue, 1, &si, VK_NULL_HANDLE));
      CHECK(vkQueueWaitIdle(b.queue));
      uint64_t t1 = now_ns();

      uint64_t ts[2] = { 0, 0 };
      if (b.timestamps)
         CHECK(vkGetQueryPoolResults(dev, b.query, 0, 2, sizeof(ts), ts,
                                     sizeof(uint64_t),
                                     VK_QUERY_RESULT_64_BIT |
                                     VK_QUERY_RESULT_WAIT_BIT));
      if (i >= WARMUP) {
         cpu[recorded] = t1 - t0;
         if (b.timestamps && ts[1] >= ts[0])
            gpu[recorded] = (uint64_t) ((double) (ts[1] - ts[0]) *
                                        b.timestamp_period);
         recorded++;
      }
   }

   qsort(cpu, recorded, sizeof(*cpu), cmp_u64);
   qsort(gpu, recorded, sizeof(*gpu), cmp_u64);
   printf("device=%s workload=%s cbs=%u iters=%u warmup=%u timestamps=%d\n",
          props.deviceName, workload, b.cb_count, ITERS, WARMUP,
          b.timestamps ? 1 : 0);
   printf("cpu_ns median=%" PRIu64 " p5=%" PRIu64 " p95=%" PRIu64 "\n",
          percentile(cpu, recorded, 50), percentile(cpu, recorded, 5),
          percentile(cpu, recorded, 95));
   printf("gpu_ns median=%" PRIu64 " p5=%" PRIu64 " p95=%" PRIu64 "\n",
          percentile(gpu, recorded, 50), percentile(gpu, recorded, 5),
          percentile(gpu, recorded, 95));
   for (uint32_t i = 0; i < recorded; i++)
      printf("iter=%u gpu_ns=%" PRIu64 " cpu_ns=%" PRIu64 "\n", i, gpu[i],
             cpu[i]);
   return 0;
}

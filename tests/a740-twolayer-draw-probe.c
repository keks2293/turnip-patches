/*
 * Where does a draw land in a layered attachment, and where does a clear?
 *
 * `docs/a740-driver-optimization-backlog.md` recorded that a dynamic render pass over a
 * two-layer colour attachment writes layer 0 and leaves layer 1 alone, and asked whether
 * that was the driver's mistake.  It is not: the spec puts the choice of layer in the
 * shader, not in `layerCount`.  "If the last active pre-rasterization shader stage shader
 * entry point's interface does not include a variable decorated with `Layer`, then the
 * first layer is used" (Vulkan spec, interfaces.adoc, `Layer` built-in), so a draw through
 * a vertex+fragment pipeline writes layer 0 of a two-layer pass by definition, while a
 * load-op clear and vkCmdClearAttachments cover every layer of the attachment.  This probe
 * measures exactly that, on the static path as well as the dynamic one, because the
 * layered gates in this repository (`a740-gmem-store-layers-probe`) only ever clear.
 *
 * The shape is legal: `VkRenderingInfo::layerCount` is "the number of layers rendered to
 * in each attachment when viewMask is 0" (renderpass.adoc), and
 * VUID-VkRenderingInfo-viewMask-06069 only forbids 0.  The driver knows the count -
 * `tu_setup_dynamic_framebuffer()` sets `framebuffer->layers = pRenderingInfo->layerCount`
 * (`tu_device.cc:4520`) - and my first version of this probe read "rendered to in each
 * attachment" as "every draw writes every layer", which is what the spec does not say.
 *
 * Five arms, each on its own 128x128x2 RGBA8 image filled with a sentinel:
 *
 *   S-draw    static render pass, framebuffer layers = 2, one draw      -> layer 0
 *   D-draw    vkCmdBeginRendering, layerCount = 2, viewMask = 0, draw   -> layer 0
 *   D-l1      dynamic, attachment view is layer 1 alone, layerCount = 1 -> layer 1
 *             (the control that layer 1 is reachable at all, so a blank layer 1 above is
 *             not a layout or binding bug)
 *   S-clear   static, layers = 2, vkCmdClearAttachments and no draw     -> both
 *   D-clear   dynamic, layerCount = 2, loadOp = CLEAR and no draw       -> both
 *
 * Exit code is the number of arms whose pixels disagree with the spec, not with the
 * driver: the same table is expected from every build.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#include "a740-dyn-tiling-memo-frag-spv.h"
#include "a740-dyn-tiling-memo-vert-spv.h"

#define CHECK(x)                                                             \
   do {                                                                      \
      VkResult r_ = (x);                                                     \
      if (r_ != VK_SUCCESS) {                                                \
         fprintf(stderr, "FATAL %s:%d %s -> %d\n", __FILE__, __LINE__,       \
                 #x, (int) r_);                                              \
         exit(1);                                                            \
      }                                                                      \
   } while (0)

#define W 128
#define H 128
#define LAYERS 2

static const uint8_t sentinel[4] = { 0x11, 0x22, 0x33, 0xff };

static VkDevice device;
static VkQueue queue;
static uint32_t qfamily;
static uint32_t device_mem, host_mem;
static VkCommandPool pool;
static VkPipelineLayout pl;
static PFN_vkCmdBeginRenderingKHR cmd_begin_rendering;
static PFN_vkCmdEndRenderingKHR cmd_end_rendering;

struct Arm {
   const char *name;
   VkImage img;
   VkDeviceMemory mem;
   VkImageView view_all, view_l1;
   VkBuffer buf;
   VkDeviceMemory buf_mem;
   uint8_t *map;
   VkPipeline pipe;
   uint8_t want[4];
   /* The shader's push constant is a uvec4, so the value is four uint32_t, not four
    * bytes: pushing a 4-byte array reads past it and the drawn colour is garbage.
    */
   uint32_t color[4];
   bool dyn, draw, one_layer;
};

static uint32_t
find_mem_type(VkPhysicalDevice pd, VkMemoryPropertyFlags want)
{
   VkPhysicalDeviceMemoryProperties mp;
   vkGetPhysicalDeviceMemoryProperties(pd, &mp);
   for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
      if ((mp.memoryTypes[i].propertyFlags & want) == want)
         return i;
   }
   fprintf(stderr, "FATAL no memory type for 0x%x\n", want);
   exit(1);
}

static void
make_arm(struct Arm *a, const char *name, bool dyn, bool draw, bool one_layer,
         uint8_t r, uint8_t g, uint8_t b)
{
   const size_t bytes = (size_t) W * H * LAYERS * 4;
   *a = (struct Arm){ .name = name, .dyn = dyn, .draw = draw,
                      .one_layer = one_layer };
   const uint8_t want[4] = { r, g, b, 0xff };
   memcpy(a->want, want, sizeof(want));
   a->color[0] = r;
   a->color[1] = g;
   a->color[2] = b;
   a->color[3] = 0xff;

   CHECK(vkCreateImage(device,
                       &(VkImageCreateInfo){
                          .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                          .imageType = VK_IMAGE_TYPE_2D,
                          .format = VK_FORMAT_R8G8B8A8_UNORM,
                          .extent = { W, H, 1 },
                          .mipLevels = 1,
                          .arrayLayers = LAYERS,
                          .samples = VK_SAMPLE_COUNT_1_BIT,
                          .tiling = VK_IMAGE_TILING_OPTIMAL,
                          .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                   VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                   VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                          .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                          .sharingMode = VK_SHARING_MODE_EXCLUSIVE },
                       NULL, &a->img));
   VkMemoryRequirements req;
   vkGetImageMemoryRequirements(device, a->img, &req);
   CHECK(vkAllocateMemory(device,
                          &(VkMemoryAllocateInfo){
                             .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                             .allocationSize = req.size,
                             .memoryTypeIndex = device_mem },
                          NULL, &a->mem));
   CHECK(vkBindImageMemory(device, a->img, a->mem, 0));

   CHECK(vkCreateImageView(device,
                           &(VkImageViewCreateInfo){
                              .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                              .image = a->img,
                              .viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY,
                              .format = VK_FORMAT_R8G8B8A8_UNORM,
                              .subresourceRange = {
                                 .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                                 .levelCount = 1,
                                 .layerCount = LAYERS,
                              } },
                           NULL, &a->view_all));
   CHECK(vkCreateImageView(device,
                           &(VkImageViewCreateInfo){
                              .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                              .image = a->img,
                              .viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY,
                              .format = VK_FORMAT_R8G8B8A8_UNORM,
                              .subresourceRange = {
                                 .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                                 .baseArrayLayer = 1,
                                 .levelCount = 1,
                                 .layerCount = 1,
                              } },
                           NULL, &a->view_l1));

   CHECK(vkCreateBuffer(device,
                        &(VkBufferCreateInfo){
                           .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                           .size = bytes,
                           .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                    VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                           .sharingMode = VK_SHARING_MODE_EXCLUSIVE },
                        NULL, &a->buf));
   vkGetBufferMemoryRequirements(device, a->buf, &req);
   CHECK(vkAllocateMemory(device,
                          &(VkMemoryAllocateInfo){
                             .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                             .allocationSize = req.size,
                             .memoryTypeIndex = host_mem },
                          NULL, &a->buf_mem));
   CHECK(vkBindBufferMemory(device, a->buf, a->buf_mem, 0));
   CHECK(vkMapMemory(device, a->buf_mem, 0, VK_WHOLE_SIZE, 0, (void **) &a->map));
   for (size_t i = 0; i < bytes; i++)
      a->map[i] = sentinel[i % 4];
}

static void
record_transition(VkCommandBuffer cb, VkImage img, VkImageLayout from,
                  VkImageLayout to)
{
   vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0,
                        NULL, 1,
                        &(VkImageMemoryBarrier){
                           .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                           .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                           .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT |
                                            VK_ACCESS_MEMORY_WRITE_BIT,
                           .oldLayout = from,
                           .newLayout = to,
                           .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                           .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                           .image = img,
                           .subresourceRange = {
                              .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                              .levelCount = 1,
                              .layerCount = LAYERS,
                           } });
}

/* The same two shader modules for every arm: a triangle from gl_VertexIndex and a
 * colour from a push constant.  A static arm is compiled against its VkRenderPass, a
 * dynamic one against VkPipelineRenderingCreateInfoKHR, which is what the two paths
 * ask of a pipeline.
 */
static void
make_arm_pipeline(struct Arm *a, VkRenderPass rp)
{
   VkShaderModule vs, fs;
   CHECK(vkCreateShaderModule(device,
                              &(VkShaderModuleCreateInfo){
                                 .sType =
                                    VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                 .codeSize =
                                    sizeof(a740_dyn_tiling_memo_vert_spv),
                                 .pCode = a740_dyn_tiling_memo_vert_spv },
                              NULL, &vs));
   CHECK(vkCreateShaderModule(device,
                              &(VkShaderModuleCreateInfo){
                                 .sType =
                                    VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                 .codeSize =
                                    sizeof(a740_dyn_tiling_memo_frag_spv),
                                 .pCode = a740_dyn_tiling_memo_frag_spv },
                              NULL, &fs));
   const VkPipelineShaderStageCreateInfo stages[2] = {
      [0] = { .sType =
                 VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
              .stage = VK_SHADER_STAGE_VERTEX_BIT,
              .module = vs,
              .pName = "main" },
      [1] = { .sType =
                 VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
              .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
              .module = fs,
              .pName = "main" },
   };
   const VkPipelineColorBlendAttachmentState blend = {
      .blendEnable = VK_FALSE,
      .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                        VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT,
   };
   /* Viewport and scissor stay dynamic for every arm: the coverage of the draw is what
    * the arm is about, and calling vkCmdSetViewport on a pipeline that did not declare
    * the state dynamic is what crashes the driver, not the layers.
    */
   static const VkDynamicState dynamics[] = { VK_DYNAMIC_STATE_VIEWPORT,
                                              VK_DYNAMIC_STATE_SCISSOR };
   /* Hoisted out of the `if` below: a compound literal inside a block stops living at
    * that block's closing brace, and the driver reads the format array during
    * vkCreateGraphicsPipelines, which is after it.  ASan caught this as
    * stack-use-after-scope in vk_graphics_pipeline_state_fill.
    */
   const VkFormat fmt = VK_FORMAT_R8G8B8A8_UNORM;
   const VkPipelineRenderingCreateInfoKHR rendering = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR,
      .colorAttachmentCount = 1,
      .pColorAttachmentFormats = &fmt,
   };
   const VkGraphicsPipelineCreateInfo ci = {
      .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
      .pNext = a->dyn ? &rendering : NULL,
      .stageCount = 2,
      .pStages = stages,
      .pDynamicState =
         &(VkPipelineDynamicStateCreateInfo){
            .sType =
               VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
            .dynamicStateCount = 2,
            .pDynamicStates = dynamics },
      .pVertexInputState =
         &(VkPipelineVertexInputStateCreateInfo){
            .sType =
               VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO },
      .pInputAssemblyState =
         &(VkPipelineInputAssemblyStateCreateInfo){
            .sType =
               VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
            .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST },
      .pViewportState =
         &(VkPipelineViewportStateCreateInfo){
            .sType =
               VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
            .viewportCount = 1,
            .scissorCount = 1 },
      .pRasterizationState =
         &(VkPipelineRasterizationStateCreateInfo){
            .sType =
               VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
            .polygonMode = VK_POLYGON_MODE_FILL,
            .cullMode = VK_CULL_MODE_NONE,
            .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
            .lineWidth = 1.0f },
      .pMultisampleState =
         &(VkPipelineMultisampleStateCreateInfo){
            .sType =
               VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
            .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT },
      /* No depth-stencil state: no arm has a depth attachment, and the dynamic
       * arm's pipeline carries none in the probe this one was modelled on.
       */
      .pColorBlendState =
         &(VkPipelineColorBlendStateCreateInfo){
            .sType =
               VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
            .logicOpEnable = VK_FALSE,
            .logicOp = VK_LOGIC_OP_COPY,
            .attachmentCount = 1,
            .pAttachments = &blend },
      .layout = pl,
      .renderPass = rp,
      .subpass = 0,
   };
   CHECK(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &ci, NULL,
                                   &a->pipe));
   vkDestroyShaderModule(device, vs, NULL);
   vkDestroyShaderModule(device, fs, NULL);

}

static void
run_arm(struct Arm *a, VkRenderPass rp, VkFramebuffer fb)
{
   VkCommandBuffer cb;
   CHECK(vkAllocateCommandBuffers(device,
                                  &(VkCommandBufferAllocateInfo){
                                     .sType =
                                        VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                     .commandPool = pool,
                                     .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                     .commandBufferCount = 1 },
                                  &cb));
   CHECK(vkBeginCommandBuffer(cb,
                              &(VkCommandBufferBeginInfo){
                                 .sType =
                                    VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO }));

   record_transition(cb, a->img, VK_IMAGE_LAYOUT_UNDEFINED,
                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
   vkCmdCopyBufferToImage(cb, a->buf, a->img,
                          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                          &(VkBufferImageCopy){
                             .imageSubresource =
                                (VkImageSubresourceLayers){
                                   .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                                   .layerCount = LAYERS },
                             .imageExtent = { W, H, 1 } });
   record_transition(cb, a->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                     VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);

   const VkImageView view =
      a->one_layer ? a->view_l1 : a->view_all;

   if (a->dyn) {
      const VkRenderingAttachmentInfo att = {
         .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO_KHR,
         .imageView = view,
         .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
         .loadOp = a->draw ? VK_ATTACHMENT_LOAD_OP_LOAD
                           : VK_ATTACHMENT_LOAD_OP_CLEAR,
         .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
         .clearValue = { .color = { .float32 = { a->want[0] / 255.0f,
                                                 a->want[1] / 255.0f,
                                                 a->want[2] / 255.0f, 1.0f } } },
      };
      cmd_begin_rendering(cb,
                          &(VkRenderingInfoKHR){
                             .sType = VK_STRUCTURE_TYPE_RENDERING_INFO_KHR,
                             .renderArea = { .offset = { 0, 0 },
                                             .extent = { W, H } },
                             .layerCount = a->one_layer ? 1 : LAYERS,
                             .viewMask = 0,
                             .colorAttachmentCount = 1,
                             .pColorAttachments = &att });
   } else {
      vkCmdBeginRenderPass(cb,
                           &(VkRenderPassBeginInfo){
                              .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
                              .renderPass = rp,
                              .framebuffer = fb,
                              .renderArea = { .offset = { 0, 0 },
                                              .extent = { W, H } } },
                           VK_SUBPASS_CONTENTS_INLINE);
   }

   vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, a->pipe);
   vkCmdSetViewport(cb, 0, 1,
                    &(VkViewport){ .x = 0, .y = 0, .width = W, .height = H,
                                   .minDepth = 0, .maxDepth = 1 });
   vkCmdSetScissor(cb, 0, 1,
                   &(VkRect2D){ .offset = { 0, 0 }, .extent = { W, H } });
   vkCmdPushConstants(cb, pl, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16, a->color);

   if (a->draw) {
      vkCmdDraw(cb, 3, 1, 0, 0);
   } else if (a->dyn) {
      /* The dynamic arm clears through the load op only, which is the shape the
       * backlog's two-layer observation was made with.
       */
   } else {
      vkCmdClearAttachments(cb, 1,
                            &(VkClearAttachment){
                               .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                               .colorAttachment = 0,
                               .clearValue =
                                  { .color = { .float32 = {
                                       a->want[0] / 255.0f,
                                       a->want[1] / 255.0f,
                                       a->want[2] / 255.0f, 1.0f } } } },
                            1,
                            &(VkClearRect){ .rect = { .offset = { 0, 0 },
                                                      .extent = { W, H } },
                                            .baseArrayLayer = 0,
                                            .layerCount = LAYERS });
   }

   if (a->dyn)
      cmd_end_rendering(cb);
   else
      vkCmdEndRenderPass(cb);

   record_transition(cb, a->img, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                     VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
   vkCmdCopyImageToBuffer(cb, a->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          a->buf, 1,
                          &(VkBufferImageCopy){
                             .imageSubresource =
                                (VkImageSubresourceLayers){
                                   .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                                   .layerCount = LAYERS },
                             .imageExtent = { W, H, 1 } });
   CHECK(vkEndCommandBuffer(cb));

   CHECK(vkQueueSubmit(queue, 1,
                       &(VkSubmitInfo){
                          .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                          .commandBufferCount = 1,
                          .pCommandBuffers = &cb },
                       VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(queue));
   vkFreeCommandBuffers(device, pool, 1, &cb);
}

static uint32_t
count_layer_matches(const struct Arm *a, uint32_t layer)
{
   const size_t stride = (size_t) W * H * 4;
   const uint8_t *p = a->map + layer * stride;
   uint32_t hits = 0;
   for (uint32_t i = 0; i < W * H; i++) {
      if (p[i * 4 + 0] == a->want[0] && p[i * 4 + 1] == a->want[1] &&
          p[i * 4 + 2] == a->want[2])
         hits++;
   }
   return hits;
}

int
main(void)
{
   VkInstance inst;
   CHECK(vkCreateInstance(
      &(VkInstanceCreateInfo){
         .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
         .pApplicationInfo =
            &(VkApplicationInfo){
               .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
               .pApplicationName = "a740-twolayer-draw-probe",
               .apiVersion = VK_API_VERSION_1_1 } },
      NULL, &inst));

   uint32_t n = 0;
   CHECK(vkEnumeratePhysicalDevices(inst, &n, NULL));
   VkPhysicalDevice devs[8];
   if (n > 8)
      n = 8;
   CHECK(vkEnumeratePhysicalDevices(inst, &n, devs));
   VkPhysicalDevice pd = devs[0];
   for (uint32_t i = 0; i < n; i++) {
      VkPhysicalDeviceProperties p;
      vkGetPhysicalDeviceProperties(devs[i], &p);
      if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
         pd = devs[i];
         break;
      }
   }
   device_mem = find_mem_type(pd, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
   host_mem = find_mem_type(pd, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                   VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);

   uint32_t qn = 0;
   vkGetPhysicalDeviceQueueFamilyProperties(pd, &qn, NULL);
   VkQueueFamilyProperties qp[16];
   if (qn > 16)
      qn = 16;
   vkGetPhysicalDeviceQueueFamilyProperties(pd, &qn, qp);
   for (uint32_t i = 0; i < qn; i++) {
      if (qp[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
         qfamily = i;
         break;
      }
   }

   const char *exts[] = { "VK_KHR_dynamic_rendering" };
   const VkPhysicalDeviceDynamicRenderingFeaturesKHR dyn = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES_KHR,
      .dynamicRendering = VK_TRUE,
   };
   CHECK(vkCreateDevice(pd,
                        &(VkDeviceCreateInfo){
                           .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                           .pNext = &dyn,
                           .enabledExtensionCount = 1,
                           .ppEnabledExtensionNames = exts,
                           .queueCreateInfoCount = 1,
                           .pQueueCreateInfos =
                              &(VkDeviceQueueCreateInfo){
                                 .sType =
                                    VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                 .queueFamilyIndex = qfamily,
                                 .queueCount = 1 } },
                        NULL, &device));
   vkGetDeviceQueue(device, qfamily, 0, &queue);
   cmd_begin_rendering = (PFN_vkCmdBeginRenderingKHR) vkGetDeviceProcAddr(
      device, "vkCmdBeginRenderingKHR");
   cmd_end_rendering =
      (PFN_vkCmdEndRenderingKHR) vkGetDeviceProcAddr(device,
                                                     "vkCmdEndRenderingKHR");
   if (!cmd_begin_rendering || !cmd_end_rendering) {
      printf("RESULT: SKIP VK_KHR_dynamic_rendering\n");
      return 0;
   }

   CHECK(vkCreatePipelineLayout(device,
                                &(VkPipelineLayoutCreateInfo){
                                   .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                   .pushConstantRangeCount = 1,
                                   .pPushConstantRanges =
                                      &(VkPushConstantRange){
                                         .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
                                         .offset = 0,
                                         .size = 16 } },
                                NULL, &pl));

   /* The one static render pass: a single colour attachment, the image's contents
    * kept, and no final layout change so the probe's own barrier does that.
    */
   VkRenderPass rp;
   CHECK(vkCreateRenderPass(device,
                            &(VkRenderPassCreateInfo){
                               .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
                               .attachmentCount = 1,
                               .pAttachments =
                                  &(VkAttachmentDescription){
                                     .format = VK_FORMAT_R8G8B8A8_UNORM,
                                     .samples = VK_SAMPLE_COUNT_1_BIT,
                                     .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
                                     .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
                                     .initialLayout =
                                        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                     .finalLayout =
                                        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL },
                               .subpassCount = 1,
                               .pSubpasses =
                                  &(VkSubpassDescription){
                                     .pipelineBindPoint =
                                        VK_PIPELINE_BIND_POINT_GRAPHICS,
                                     .colorAttachmentCount = 1,
                                     .pColorAttachments =
                                        &(VkAttachmentReference){
                                           .attachment = 0,
                                           .layout =
                                              VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL } } },
                            NULL, &rp));

   static struct Arm arms[5];
   static const char *names[5] = { "S-draw", "D-draw", "D-l1", "S-clear",
                                   "D-clear" };
   make_arm(&arms[0], names[0], false, true, false, 0x41, 0x52, 0x63);
   make_arm(&arms[1], names[1], true, true, false, 0x9a, 0x2b, 0x77);
   make_arm(&arms[2], names[2], true, true, true, 0x33, 0xcc, 0x11);
   make_arm(&arms[3], names[3], false, false, false, 0x77, 0x88, 0x99);
   make_arm(&arms[4], names[4], true, false, false, 0x12, 0xab, 0xcd );

   CHECK(vkCreateCommandPool(device,
                             &(VkCommandPoolCreateInfo){
                                .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                .queueFamilyIndex = qfamily },
                             NULL, &pool));

   for (int i = 0; i < 5; i++) {
      make_arm_pipeline(&arms[i], arms[i].dyn ? VK_NULL_HANDLE : rp);
   }

   for (int i = 0; i < 5; i++) {
      VkFramebuffer fb = VK_NULL_HANDLE;
      if (!arms[i].dyn) {
         CHECK(vkCreateFramebuffer(device,
                                   &(VkFramebufferCreateInfo){
                                      .sType =
                                         VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
                                      .renderPass = rp,
                                      .attachmentCount = 1,
                                      .pAttachments = &arms[i].view_all,
                                      .width = W,
                                      .height = H,
                                      .layers = LAYERS },
                                   NULL, &fb));
      }
      run_arm(&arms[i], rp, fb);
      if (fb != VK_NULL_HANDLE)
         vkDestroyFramebuffer(device, fb, NULL);
   }

   /* Expected, from the spec rather than from the driver: a draw reaches the layer the
    * `Layer` built-in names, and "if the last active pre-rasterization shader stage
    * shader entry point's interface does not include a variable decorated with `Layer`,
    * then the first layer is used" (Vulkan spec, interfaces.adoc, `Layer` built-in), so
    * S-draw and D-draw write layer 0 and leave layer 1 alone.  A load-op clear and
    * vkCmdClearAttachments cover every layer of the attachment, hence both SET there.
    * D-l1 is the control that layer 1 is reachable at all: its view selects it alone.
    */
   int mismatch = 0;
   printf("image %dx%dx2 RGBA8, sentinel %02x%02x%02x, one full-area arm per image\n",
          W, H, sentinel[0], sentinel[1], sentinel[2]);
   printf("%-8s %-9s %14s %14s %s\n", "arm", "op", "layer 0", "layer 1",
          "expected");
   for (int i = 0; i < 5; i++) {
      const struct Arm *a = &arms[i];
      const uint32_t h0 = count_layer_matches(a, 0);
      const uint32_t h1 = count_layer_matches(a, 1);
      const bool want0 = !a->one_layer;
      const bool want1 = a->one_layer || !a->draw;
      const bool got0 = h0 == W * H, got1 = h1 == W * H;
      if (want0 != got0 || want1 != got1)
         mismatch++;
      printf("%-8s %-9s %6u/%u %-3s %6u/%u %-3s %s\n", a->name,
             a->draw ? "draw" : "clear", h0, W * H, got0 ? "SET" : "blank",
             h1, W * H, got1 ? "SET" : "blank",
             want0 && want1 ? "both layers"
                            : (want1 ? "layer 1 only" : "layer 0 only"));
   }
   printf("RESULT: %s mismatched_spec_arms=%d\n", mismatch ? "FAIL" : "OK",
          mismatch);
   return mismatch ? 1 : 0;
}

/*
 * Dynamic render pass framebuffer reuse correctness probe.
 *
 * vkCmdBeginRendering makes turnip synthesise a framebuffer and search for a tile
 * layout on every call.  A candidate keeps that result across the begins of one
 * command buffer while the search's inputs are unchanged, so the hazard is a hit
 * that should not have happened: the pass renders with another pass's tile grid.  A
 * grid bigger than the framebuffer still writes the right pixels, a grid too small
 * leaves the pixels it does not reach at the value the pass before left there, and
 * nothing faults.  So the passes below alternate a small framebuffer with a large
 * one, each drawing a triangle over its whole render area in its own colour, and
 * every pixel of every image is read back and compared against a CPU reference
 * painted in the same order.
 *
 *    1  A 1920x1080 RGBA8          area (0,0,1920,1080)
 *    2  B 1024x1024 RGBA8          area (0,0,1024,1024)   smaller
 *    3  A                          area (0,0,1920,1080)   back to pass 1's inputs
 *    4  C  900x1600 RGBA8          area (0,0,900,1600)    portrait, another layout
 *    5  D 1920x1080 RGBA8 (new)    area (0,0,1920,1080)   big, new image
 *    6  A                          area (16,24,1900,1000) another extent
 *    7  D                          area (0,0,1920,1080)   big again
 *    8  E 1600x1200 RGBA8          area (0,0,1600,1200)   another extent
 *    9  E                          area (0,0,1600,1200)   back to pass 8's inputs
 *   10  F 1920x1080 R8_UNORM       area (0,0,1920,1080)   another bytes-per-pixel
 *   11  F                          area (0,0,1920,1080)   back to pass 10's inputs
 *   12  B                          area (0,0,1024,1024)   back to pass 2's inputs
 *
 * With DTMP_ARRAY=1 image E becomes 1920x1080 with two layers instead.  That shape is
 * the layered-draw question, and the answer is that the driver is right: a draw reaches
 * the layer the `Layer` built-in names, so with no pre-rasterization stage writing it "the
 * first layer is used" (Vulkan spec, interfaces.adoc), and only layer 0 may change.
 * `tests/a740-twolayer-draw-probe.c` measures the whole matrix (static and dynamic, draw
 * and clear); this arm keeps the memo gate honest for a layered image.
 *
 * Every image starts from a sentinel byte pattern, so the pixels no pass touched are
 * checked too.  Not covered: multiview (viewMask), FDM tile constraints, and
 * suspend/resume.
 *
 * What this probe does not settle: a key deliberately weakened to ignore the extent
 * and the layer count still passes it.  A stale tiling table does not change the
 * pixels of these shapes, so the pixel check is a gate on the render passes, not the
 * argument that the memo is safe.  That argument is that the memo compares every
 * input the search reads, checked directly by comparing the memoized table against a
 * fresh search (diag-0080eq, results/draw-state-dynamic-tiling-0080.log), and by the
 * command stream of a real render-pass workload hashing byte for byte the same.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <vulkan/vulkan.h>

#include "a740-dyn-tiling-memo-frag-spv.h"
#include "a740-dyn-tiling-memo-vert-spv.h"

#ifndef MIN2
#define MIN2(a, b) ((a) < (b) ? (a) : (b))
#endif
#ifndef MAX2
#define MAX2(a, b) ((a) > (b) ? (a) : (b))
#endif

#define CHECK(x)                                                             \
   do {                                                                      \
      VkResult r_ = (x);                                                     \
      if (r_ != VK_SUCCESS) {                                                \
         fprintf(stderr, "FATAL %s:%d %s -> %d\n", __FILE__, __LINE__,       \
                 #x, (int) r_);                                              \
         exit(1);                                                            \
      }                                                                      \
   } while (0)

static const uint8_t sentinel[4] = { 0x11, 0x22, 0x33, 0xff };

struct Img {
   VkImage img;
   VkDeviceMemory mem;
   VkImageView view;
   VkBuffer buf;
   VkDeviceMemory buf_mem;
   uint8_t *buf_map;
   uint8_t *ref;
   VkFormat fmt;
   VkPipeline pipe;
   uint32_t w, h, layers, bpp;
   size_t bytes;
};

#define A 0
#define B 1
#define C 2
#define D 3
#define E 4
#define F 5
#define NIMG 6

static struct Img imgs[NIMG];

static VkDevice device;
static VkQueue queue;
static uint32_t qfamily;
static uint32_t device_mem, host_mem;
static VkCommandPool pool;
static VkPipelineLayout pl;
static PFN_vkCmdBeginRenderingKHR cmd_begin_rendering;
static PFN_vkCmdEndRenderingKHR cmd_end_rendering;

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

/* The colour pass `pass` draws with, one byte per component.  Distinct per pass and
 * never the sentinel; both the push constant and the reference use these bytes.
 */
static void
color_for(uint32_t pass, uint8_t *c)
{
   c[0] = (uint8_t) (0x37 + pass * 0x2d);
   c[1] = (uint8_t) (0x1f + pass * 0x5b);
   c[2] = (uint8_t) (0x71 + pass * 0x39);
   c[3] = 0xff;
}

static void
make_image(int idx, uint32_t w, uint32_t h, uint32_t layers, VkFormat fmt,
           uint32_t bpp)
{
   struct Img *out = &imgs[idx];
   out->bytes = (size_t) w * h * layers * bpp;
   out->w = w;
   out->h = h;
   out->layers = layers;
   out->fmt = fmt;
   out->bpp = bpp;
   out->ref = calloc(out->bytes, 1);

   CHECK(vkCreateImage(device,
                       &(VkImageCreateInfo){
                          .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                          .imageType = VK_IMAGE_TYPE_2D,
                          .format = fmt,
                          .extent = { w, h, 1 },
                          .mipLevels = 1,
                          .arrayLayers = layers,
                          .samples = VK_SAMPLE_COUNT_1_BIT,
                          .tiling = VK_IMAGE_TILING_OPTIMAL,
                          .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                   VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                   VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                          .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                          .sharingMode = VK_SHARING_MODE_EXCLUSIVE },
                       NULL, &out->img));
   VkMemoryRequirements req;
   vkGetImageMemoryRequirements(device, out->img, &req);
   CHECK(vkAllocateMemory(device,
                          &(VkMemoryAllocateInfo){
                             .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                             .allocationSize = req.size,
                             .memoryTypeIndex = device_mem },
                          NULL, &out->mem));
   CHECK(vkBindImageMemory(device, out->img, out->mem, 0));

   CHECK(vkCreateImageView(device,
                           &(VkImageViewCreateInfo){
                              .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                              .image = out->img,
                              .viewType = layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY
                                                     : VK_IMAGE_VIEW_TYPE_2D,
                              .format = fmt,
                              .subresourceRange = {
                                 .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                                 .levelCount = 1,
                                 .layerCount = layers,
                              } },
                           NULL, &out->view));

   /* One host-visible buffer per image: it holds the sentinel that initialises the
    * image and then the readback.  The reference mirrors the passes on the CPU.
    */
   CHECK(vkCreateBuffer(device,
                        &(VkBufferCreateInfo){
                           .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                           .size = out->bytes,
                           .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                    VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                           .sharingMode = VK_SHARING_MODE_EXCLUSIVE },
                        NULL, &out->buf));
   vkGetBufferMemoryRequirements(device, out->buf, &req);
   CHECK(vkAllocateMemory(device,
                          &(VkMemoryAllocateInfo){
                             .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                             .allocationSize = req.size,
                             .memoryTypeIndex = host_mem },
                          NULL, &out->buf_mem));
   CHECK(vkBindBufferMemory(device, out->buf, out->buf_mem, 0));
   CHECK(vkMapMemory(device, out->buf_mem, 0, VK_WHOLE_SIZE, 0,
                     (void **) &out->buf_map));
   for (size_t i = 0; i < out->bytes; i++) {
      out->buf_map[i] = sentinel[i % bpp];
      out->ref[i] = sentinel[i % bpp];
   }
}

static VkShaderModule
make_module(const uint32_t *spv, size_t words)
{
   VkShaderModule m;
   CHECK(vkCreateShaderModule(device,
                              &(VkShaderModuleCreateInfo){
                                 .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                 .codeSize = words * sizeof(uint32_t),
                                 .pCode = spv },
                              NULL, &m));
   return m;
}

/* The one pipeline per attachment format: a triangle from gl_VertexIndex, a colour
 * from a push constant, and dynamic viewport and scissor so a pass can cover only
 * part of the framebuffer.  Created against no VkRenderPass, which is what dynamic
 * rendering asks for.
 */
static void
make_pipeline(struct Img *img)
{
   const VkShaderModule vs =
      make_module(a740_dyn_tiling_memo_vert_spv,
                  sizeof(a740_dyn_tiling_memo_vert_spv) / sizeof(uint32_t));
   const VkShaderModule fs =
      make_module(a740_dyn_tiling_memo_frag_spv,
                  sizeof(a740_dyn_tiling_memo_frag_spv) / sizeof(uint32_t));
   const VkPipelineShaderStageCreateInfo stages[2] = {
      [0] = {
         .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
         .stage = VK_SHADER_STAGE_VERTEX_BIT,
         .module = vs,
         .pName = "main",
      },
      [1] = {
         .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
         .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
         .module = fs,
         .pName = "main",
      },
   };
   static const VkDynamicState dynamics[] = { VK_DYNAMIC_STATE_VIEWPORT,
                                              VK_DYNAMIC_STATE_SCISSOR };
   const VkPipelineColorBlendAttachmentState blend = {
      .blendEnable = VK_FALSE,
      .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                        VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT,
   };
   const VkGraphicsPipelineCreateInfo ci = {
      .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
      .pNext =
         &(VkPipelineRenderingCreateInfoKHR){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR,
            .colorAttachmentCount = 1,
            .pColorAttachmentFormats = &img->fmt },
      .stageCount = 2,
      .pStages = stages,
      .pVertexInputState =
         &(VkPipelineVertexInputStateCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO },
      .pInputAssemblyState =
         &(VkPipelineInputAssemblyStateCreateInfo){
            .sType =
               VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
            .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST },
      .pViewportState =
         &(VkPipelineViewportStateCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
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
            .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
            .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT },
      .pColorBlendState =
         &(VkPipelineColorBlendStateCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
            .logicOpEnable = VK_FALSE,
            .logicOp = VK_LOGIC_OP_COPY,
            .attachmentCount = 1,
            .pAttachments = &blend },
      .pDynamicState =
         &(VkPipelineDynamicStateCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
            .dynamicStateCount = 2,
            .pDynamicStates = dynamics },
      .layout = pl,
      .renderPass = VK_NULL_HANDLE,
      .subpass = 0,
   };
   CHECK(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &ci, NULL,
                                   &img->pipe));
   vkDestroyShaderModule(device, vs, NULL);
   vkDestroyShaderModule(device, fs, NULL);
}

static void
ref_fill(struct Img *img, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
         const uint8_t *c)
{
   /* Layer 0 only: a draw reaches the layer the `Layer` built-in names, and with no
    * pre-rasterization stage writing `Layer` "the first layer is used" (Vulkan spec,
    * interfaces.adoc), whatever `layerCount` the pass declares.  The DTMP_ARRAY=1 arm
    * used to expect both layers and therefore reported a driver bug that is not one.
    */
   for (uint32_t l = 0; l < 1; l++) {
      for (uint32_t j = y; j < y + h && j < img->h; j++) {
         uint8_t *row = img->ref + ((size_t) l * img->h + j) * img->w * img->bpp;
         for (uint32_t i = x; i < x + w && i < img->w; i++) {
            /* The pass's colour bytes, one per component: an R8_UNORM
             * attachment keeps only the red component.
             */
            for (uint32_t k = 0; k < img->bpp; k++)
               row[(size_t) i * img->bpp + k] = c[k];
         }
      }
   }
}

static void
transition(VkCommandBuffer cb, struct Img *img, VkImageLayout from, VkImageLayout to)
{
   vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1,
                        &(VkImageMemoryBarrier){
                           .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                           .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                           .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT |
                                            VK_ACCESS_MEMORY_WRITE_BIT,
                           .oldLayout = from,
                           .newLayout = to,
                           .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                           .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                           .image = img->img,
                           .subresourceRange = {
                              .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                              .levelCount = 1,
                              .layerCount = img->layers,
                           } });
}

static VkCommandBuffer
begin_cb(void)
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
                                 .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO }));
   return cb;
}

static void
submit(VkCommandBuffer cb)
{
   CHECK(vkEndCommandBuffer(cb));
   CHECK(vkQueueSubmit(queue, 1,
                       &(VkSubmitInfo){
                          .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                          .commandBufferCount = 1,
                          .pCommandBuffers = &cb },
                       VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(queue));
}

/* One dynamic render pass: load what is there, draw the render area in the pass's
 * own colour, store it back.
 */
static void
draw_pass(VkCommandBuffer cb, struct Img *img, uint32_t x, uint32_t y, uint32_t w,
          uint32_t h, uint32_t pass)
{
   uint8_t c[4];
   color_for(pass, c);
   const VkRenderingAttachmentInfoKHR att = {
      .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO_KHR,
      .imageView = img->view,
      .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
      .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
      .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
   };
   cmd_begin_rendering(cb, &(VkRenderingInfoKHR){
                              .sType = VK_STRUCTURE_TYPE_RENDERING_INFO_KHR,
                              .renderArea = { { x, y }, { w, h } },
                              .layerCount = img->layers,
                              .colorAttachmentCount = 1,
                              .pColorAttachments = &att });
   vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, img->pipe);
   vkCmdSetViewport(cb, 0, 1,
                    &(VkViewport){ .x = (float) x, .y = (float) y,
                                   .width = (float) w, .height = (float) h,
                                   .minDepth = 0.0f, .maxDepth = 1.0f });
   vkCmdSetScissor(cb, 0, 1, &(VkRect2D){ { (int32_t) x, (int32_t) y }, { w, h } });
   const uint32_t pc[4] = { c[0], c[1], c[2], c[3] };
   vkCmdPushConstants(cb, pl, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), pc);
   vkCmdDraw(cb, 3, 1, 0, 0);
   cmd_end_rendering(cb);
   ref_fill(img, x, y, w, h, c);
}

int
main(void)
{
   VkInstance instance;
   CHECK(vkCreateInstance(
      &(VkInstanceCreateInfo){
         .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
         .pApplicationInfo =
            &(VkApplicationInfo){
               .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
               .pApplicationName = "a740-dyn-tiling-memo-probe",
               .apiVersion = VK_API_VERSION_1_1 } },
      NULL, &instance));

   uint32_t n = 0;
   CHECK(vkEnumeratePhysicalDevices(instance, &n, NULL));
   VkPhysicalDevice devs[8];
   if (n > 8)
      n = 8;
   CHECK(vkEnumeratePhysicalDevices(instance, &n, devs));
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
   const float prio = 1.0f;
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
                                 .queueCount = 1,
                                 .pQueuePriorities = &prio } },
                        NULL, &device));
   vkGetDeviceQueue(device, qfamily, 0, &queue);
   cmd_begin_rendering = (PFN_vkCmdBeginRenderingKHR) vkGetDeviceProcAddr(
      device, "vkCmdBeginRenderingKHR");
   cmd_end_rendering = (PFN_vkCmdEndRenderingKHR) vkGetDeviceProcAddr(
      device, "vkCmdEndRenderingKHR");
   if (!cmd_begin_rendering || !cmd_end_rendering) {
      printf("RESULT: SKIP VK_KHR_dynamic_rendering\n");
      return 0;
   }

   CHECK(vkCreatePipelineLayout(device,
                                &(VkPipelineLayoutCreateInfo){
                                   .sType =
                                      VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                   .pushConstantRangeCount = 1,
                                   .pPushConstantRanges =
                                      &(VkPushConstantRange){
                                         .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
                                         .offset = 0,
                                         .size = 16 } },
                                NULL, &pl));

   make_image(A, 1920, 1080, 1, VK_FORMAT_R8G8B8A8_UNORM, 4);
   make_image(B, 1024, 1024, 1, VK_FORMAT_R8G8B8A8_UNORM, 4);
   make_image(C, 900, 1600, 1, VK_FORMAT_R8G8B8A8_UNORM, 4);
   make_image(D, 1920, 1080, 1, VK_FORMAT_R8G8B8A8_UNORM, 4);
   make_image(E, getenv("DTMP_ARRAY") ? 1920 : 1600,
              getenv("DTMP_ARRAY") ? 1080 : 1200,
              getenv("DTMP_ARRAY") ? 2 : 1, VK_FORMAT_R8G8B8A8_UNORM, 4);
   make_image(F, 1920, 1080, 1, VK_FORMAT_R8_UNORM, 1);
   for (int i = 0; i < NIMG; i++)
      make_pipeline(&imgs[i]);

   CHECK(vkCreateCommandPool(device,
                             &(VkCommandPoolCreateInfo){
                                .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                .queueFamilyIndex = qfamily },
                             NULL, &pool));

   /* The sentinel into every image, then to the attachment layout. */
   VkCommandBuffer cb = begin_cb();
   for (int i = 0; i < NIMG; i++) {
      transition(cb, &imgs[i], VK_IMAGE_LAYOUT_UNDEFINED,
                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
      vkCmdCopyBufferToImage(
         cb, imgs[i].buf, imgs[i].img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
         &(VkBufferImageCopy){
            .imageSubresource =
               (VkImageSubresourceLayers){
                  .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                  .layerCount = imgs[i].layers },
            .imageExtent = { imgs[i].w, imgs[i].h, 1 } });
      transition(cb, &imgs[i], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                 VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
   }
   submit(cb);

   /* The passes, all in one command buffer, so the framebuffer and its tiling
    * table are what a later begin finds already there.
    */
   cb = begin_cb();
   draw_pass(cb, &imgs[A], 0, 0, 1920, 1080, 1);
   draw_pass(cb, &imgs[B], 0, 0, 1024, 1024, 2);
   draw_pass(cb, &imgs[A], 0, 0, 1920, 1080, 3);
   draw_pass(cb, &imgs[C], 0, 0, 900, 1600, 4);
   draw_pass(cb, &imgs[D], 0, 0, 1920, 1080, 5);
   draw_pass(cb, &imgs[A], 16, 24, 1900, 1000, 6);
   draw_pass(cb, &imgs[D], 0, 0, 1920, 1080, 7);
   draw_pass(cb, &imgs[E], 0, 0, imgs[E].w, imgs[E].h, 8);
   draw_pass(cb, &imgs[E], 0, 0, imgs[E].w, imgs[E].h, 9);
   draw_pass(cb, &imgs[F], 0, 0, 1920, 1080, 10);
   draw_pass(cb, &imgs[F], 0, 0, 1920, 1080, 11);
   draw_pass(cb, &imgs[B], 0, 0, 1024, 1024, 12);
   submit(cb);

   /* Read every image back. */
   cb = begin_cb();
   for (int i = 0; i < NIMG; i++) {
      transition(cb, &imgs[i], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                 VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
      vkCmdCopyImageToBuffer(
         cb, imgs[i].img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, imgs[i].buf, 1,
         &(VkBufferImageCopy){
            .imageSubresource =
               (VkImageSubresourceLayers){
                  .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                  .layerCount = imgs[i].layers },
            .imageExtent = { imgs[i].w, imgs[i].h, 1 } });
   }
   submit(cb);

   uint64_t bad_total = 0;
   for (int i = 0; i < NIMG; i++) {
      uint64_t bad = 0, first = 0;
      for (size_t j = 0; j < imgs[i].bytes; j++) {
         if (imgs[i].buf_map[j] != imgs[i].ref[j]) {
            if (!bad)
               first = j;
            bad++;
         }
      }
      if (bad) {
         const size_t px = first / imgs[i].bpp;
         const size_t layer_bytes = (size_t) imgs[i].w * imgs[i].h * imgs[i].bpp;
         printf("  BAD img%d %ux%ux%u bpp=%u bad=%" PRIu64
                " first=layer%zu y%zu x%zu want=0x%02x got=0x%02x per-layer:",
                i, imgs[i].w, imgs[i].h, imgs[i].layers, imgs[i].bpp, bad,
                px / ((size_t) imgs[i].w * imgs[i].h),
                (px / imgs[i].w) % imgs[i].h, px % imgs[i].w, imgs[i].ref[first],
                imgs[i].buf_map[first]);
         for (uint32_t l = 0; l < imgs[i].layers; l++) {
            uint64_t lb = 0;
            uint32_t x0 = imgs[i].w, x1 = 0, y0 = imgs[i].h, y1 = 0;
            for (size_t j = l * layer_bytes; j < (l + 1) * layer_bytes; j++) {
               if (imgs[i].buf_map[j] != imgs[i].ref[j]) {
                  const size_t px = (j - l * layer_bytes) / imgs[i].bpp;
                  lb++;
                  x0 = MIN2(x0, (uint32_t) (px % imgs[i].w));
                  x1 = MAX2(x1, (uint32_t) (px % imgs[i].w));
                  y0 = MIN2(y0, (uint32_t) (px / imgs[i].w));
                  y1 = MAX2(y1, (uint32_t) (px / imgs[i].w));
               }
            }
            printf(" l%u=%" PRIu64 "/%" PRIu64, l, lb, (uint64_t) layer_bytes);
            if (lb)
               printf(" x[%u,%u] y[%u,%u]", x0, x1, y0, y1);
         }
         printf("\n");
      }
      bad_total += bad;
   }
   printf("RESULT: %s bad_bytes=%" PRIu64 "\n", bad_total ? "FAIL" : "PASS",
          bad_total);
   return bad_total ? 1 : 0;
}

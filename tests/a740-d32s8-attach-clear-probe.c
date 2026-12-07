/*
 * What loses part of an in-render-pass depth clear on A7xx, and what does not.
 *
 * a740-clear-attachments-probe case d32s8/two-rects FAILs on the ship line AND on the unpatched
 * baseline, and the number of wrong pixels changes between runs of the SAME library (p68: 5376,
 * 5632, 5120; stock27: 3008, 4416, 3072), while the stencil half is always exact.  One shape
 * cannot say what that is, so this probe walks the shape apart, one axis at a time:
 *
 *   - format:        D32_SFLOAT_S8_UINT against D32_SFLOAT, to tell the D32S8 split into a depth
 *                    and a stencil surface from the depth path itself,
 *   - aspect mask:   depth|stencil, depth only, stencil only,
 *   - rectangles:    one, two, four, one aligned to the 32x32 tile grid, and the whole extent,
 *   - call shape:    one vkCmdClearAttachments with several rects, or one call per rect,
 *   - depth load op: LOAD (the attachment contents come in from memory) or CLEAR,
 *   - dependency:    whether a vkCmdPipelineBarrier sits between the render pass instance and
 *                    the copy that reads the attachment back (case names ending in +barrier).
 *
 * Each case is recorded D32_REPEATS times, so a non-deterministic result shows up as a spread
 * inside one process, and it reports where the wrong pixels are (bounding box plus the number of
 * distinct 32x32 blocks), because tile-shaped, band-shaped and scattered losses name different
 * mechanisms.
 *
 * What is measured (full run in results/d32s8-attach-clear-probe.log): every case WITHOUT the
 * +barrier suffix loses part of the depth on the ship line and on the unpatched baseline, and
 * every case WITH it is exact - 0 failures in 6 repeats on both arms for all seven +barrier
 * shapes, 84 recordings.  The stencil half is exact in both families.  So the missing thing is
 * the dependency between the render pass instance and the copy that reads the attachment back:
 * the implicit end-of-pass dependency does not give a later TRANSFER read visibility, and
 * TU_DEBUG=syncdraw, which injects CP_WAIT_MEM_WRITES/CP_WAIT_FOR_IDLE, makes the whole
 * under-synchronized family pass too.  That is a probe-shape artifact, not a driver bug: this
 * instrument documents that a readback after vkCmdEndRenderPass needs a barrier, and it says
 * nothing about the driver's depth clear.  Set D32_LEGAL_ONLY=1 to run only the +barrier family
 * and the stencil control, which is what belongs in a gate list.
 *
 * Legal-shape notes:
 *   - the pass is INLINE with one draw-free subpass; vkCmdClearAttachments is legal in it,
 *   - the image is cleared and layout-transitioned before the pass.  After the pass the cases
 *     split in two: the ones without a suffix read the attachment straight away, which is the
 *     shape where the render pass's implicit end-of-pass dependency is all the reader has, and
 *     the "+barrier" ones put a vkCmdPipelineBarrier between the pass and the copy, which is
 *     what a740-gmem-store-layers-probe does.  A case that only fails in the first family says
 *     something about the shape, not about the driver, and is recorded that way.
 *   - only the aspects a clear named are expected to change: a depth-only clear legitimately
 *     leaves the stencil alone, and comparing the other way round would make the probe, not the
 *     driver, the failure,
 *   - D24_UNORM_S8_UINT is not compared: its depth readback is 32 bits per texel with a 24-bit
 *     fixed-point value, not float bits, so it needs a reference capture, not a constant.
 *
 * Build: see scripts/build-test.sh.  Run: VK_DRIVER_FILES=<dir>/freedreno_icd.hostout.json
 * Env: D32_REPEATS=<n> (default 3).
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

/* The fullscreen-triangle pair a740-rp-bench uses: the vertex stage needs no vertex
 * buffer (position comes from gl_VertexIndex) and the fragment stage writes nothing,
 * so a draw can give the pass real binning work without touching any content.
 */
#include "a740-rp-vert-spv.h"
#include "a740-rp-null-frag-spv.h"

#define W 512
#define H 512

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

#define DEPTH_KEEP   0.25f
#define DEPTH_CLEAR  0.75f
#define STENCIL_KEEP 0x5a
#define STENCIL_CLEAR 0xa5

#define DEPTH_KEEP_BITS  0x3e800000u /* 0.25f */
#define DEPTH_CLEAR_BITS 0x3f400000u /* 0.75f */

#define CHECK(x)                                                               \
   do {                                                                        \
      VkResult r_ = (x);                                                       \
      if (r_ != VK_SUCCESS) {                                                  \
         fprintf(stderr, "FATAL %s:%d %s -> %d\n", __FILE__, __LINE__, #x,     \
                 (int) r_);                                                    \
         exit(1);                                                              \
      }                                                                        \
   } while (0)

struct ctx {
   VkInstance inst;
   VkPhysicalDevice pd;
   VkDevice dev;
   VkQueue queue;
   uint32_t queue_family;
   uint32_t host_mem;
   uint32_t device_mem;
   VkCommandPool pool;
   VkCommandBuffer cb;
};

static uint32_t
find_mem(struct ctx *c, VkMemoryPropertyFlags want)
{
   VkPhysicalDeviceMemoryProperties mp;
   vkGetPhysicalDeviceMemoryProperties(c->pd, &mp);
   for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
      if ((mp.memoryTypes[i].propertyFlags & want) == want)
         return i;
   fprintf(stderr, "FATAL no memory type for 0x%x\n", want);
   exit(1);
}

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

static void
init_ctx(struct ctx *c)
{
   VkApplicationInfo ai = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "a740-d32s8-attach-clear-probe",
      .apiVersion = VK_API_VERSION_1_3,
   };
   VkInstanceCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .pApplicationInfo = &ai,
   };
   CHECK(vkCreateInstance(&ici, NULL, &c->inst));

   uint32_t n = 0;
   CHECK(vkEnumeratePhysicalDevices(c->inst, &n, NULL));
   VkPhysicalDevice devs[16];
   if (n > 16)
      n = 16;
   CHECK(vkEnumeratePhysicalDevices(c->inst, &n, devs));
   c->pd = devs[0];
   for (uint32_t i = 0; i < n; i++) {
      VkPhysicalDeviceProperties p;
      vkGetPhysicalDeviceProperties(devs[i], &p);
      if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU)
         c->pd = devs[i];
   }

   uint32_t qn = 0;
   vkGetPhysicalDeviceQueueFamilyProperties(c->pd, &qn, NULL);
   VkQueueFamilyProperties qp[16];
   if (qn > 16)
      qn = 16;
   vkGetPhysicalDeviceQueueFamilyProperties(c->pd, &qn, qp);
   c->queue_family = 0;
   for (uint32_t i = 0; i < qn; i++)
      if (qp[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)
         c->queue_family = i;

   float prio = 1.0f;
   VkDeviceQueueCreateInfo qi = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueFamilyIndex = c->queue_family,
      .queueCount = 1,
      .pQueuePriorities = &prio,
   };
   VkDeviceCreateInfo di = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .queueCreateInfoCount = 1,
      .pQueueCreateInfos = &qi,
   };
   CHECK(vkCreateDevice(c->pd, &di, NULL, &c->dev));
   vkGetDeviceQueue(c->dev, c->queue_family, 0, &c->queue);

   c->host_mem = find_mem(c, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
   c->device_mem = find_mem(c, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

   VkCommandPoolCreateInfo cpi = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
      .queueFamilyIndex = c->queue_family,
   };
   CHECK(vkCreateCommandPool(c->dev, &cpi, NULL, &c->pool));
   VkCommandBufferAllocateInfo cai = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = c->pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   };
   CHECK(vkAllocateCommandBuffers(c->dev, &cai, &c->cb));
}

static VkImageAspectFlags
ds_aspects_of(VkFormat format)
{
   return format == VK_FORMAT_D32_SFLOAT ? VK_IMAGE_ASPECT_DEPTH_BIT
                                         : VK_IMAGE_ASPECT_DEPTH_BIT |
                                               VK_IMAGE_ASPECT_STENCIL_BIT;
}

/* ---- the draw that gives the pass something to resolve --------------------
 *
 * Depth test and depth write are both off, so the fullscreen triangle changes no
 * depth value; it only makes the pass a pass with binning draws, which is what
 * every real application looks like and what a draw-free pass is not.  The
 * render pass used for pipeline creation is a separate object with the same
 * attachment format, which is enough: VkRenderPass compatibility looks at
 * formats and sample counts, not at load/store ops.
 */
struct gfx {
   VkRenderPass rp;
   VkShaderModule vs;
   VkShaderModule fs;
   VkPipelineLayout layout;
   VkPipeline pipe;
   bool ready;
};

static VkShaderModule
make_shader(struct ctx *c, const uint32_t *spv, size_t len)
{
   VkShaderModuleCreateInfo mi = {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = len,
      .pCode = spv,
   };
   VkShaderModule m;
   CHECK(vkCreateShaderModule(c->dev, &mi, NULL, &m));
   return m;
}

static void
init_gfx(struct ctx *c, struct gfx *g, VkFormat format)
{
   VkAttachmentDescription att = {
      .format = format,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
      .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
      .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
      .stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE,
      .initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
      .finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
   };
   VkAttachmentReference ref = {
      .attachment = 0,
      .layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
   };
   VkSubpassDescription sub = {
      .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
      .pDepthStencilAttachment = &ref,
   };
   VkRenderPassCreateInfo rpci = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
      .attachmentCount = 1,
      .pAttachments = &att,
      .subpassCount = 1,
      .pSubpasses = &sub,
   };
   CHECK(vkCreateRenderPass(c->dev, &rpci, NULL, &g->rp));

   g->vs = make_shader(c, a740_rp_vert_spv, sizeof(a740_rp_vert_spv));
   g->fs = make_shader(c, a740_rp_null_frag_spv, sizeof(a740_rp_null_frag_spv));

   VkPushConstantRange pc = {
      .stageFlags = VK_SHADER_STAGE_VERTEX_BIT,
      .offset = 0,
      .size = 32,
   };
   VkPipelineLayoutCreateInfo li = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .pushConstantRangeCount = 1,
      .pPushConstantRanges = &pc,
   };
   CHECK(vkCreatePipelineLayout(c->dev, &li, NULL, &g->layout));

   VkPipelineShaderStageCreateInfo stages[2] = {
      { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
        .stage = VK_SHADER_STAGE_VERTEX_BIT,
        .module = g->vs,
        .pName = "main" },
      { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
        .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
        .module = g->fs,
        .pName = "main" },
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
   VkPipelineRasterizationStateCreateInfo ras = {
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
      .depthCompareOp = VK_COMPARE_OP_ALWAYS,
   };
   VkPipelineColorBlendAttachmentState cba = {
      .colorWriteMask = 0,
   };
   VkPipelineColorBlendStateCreateInfo cbs = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
      .attachmentCount = 0,
      .pAttachments = &cba,
   };
   VkDynamicState dyn[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
   VkPipelineDynamicStateCreateInfo dsi = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
      .dynamicStateCount = 2,
      .pDynamicStates = dyn,
   };
   VkGraphicsPipelineCreateInfo pi = {
      .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
      .stageCount = 2,
      .pStages = stages,
      .pVertexInputState = &vis,
      .pInputAssemblyState = &ias,
      .pViewportState = &vps,
      .pRasterizationState = &ras,
      .pMultisampleState = &mss,
      .pDepthStencilState = &dss,
      .pColorBlendState = &cbs,
      .pDynamicState = &dsi,
      .layout = g->layout,
      .renderPass = g->rp,
      .subpass = 0,
   };
   CHECK(vkCreateGraphicsPipelines(c->dev, VK_NULL_HANDLE, 1, &pi, NULL, &g->pipe));
   g->ready = true;
}

static void
destroy_gfx(struct ctx *c, struct gfx *g)
{
   if (!g->ready)
      return;
   vkDestroyPipeline(c->dev, g->pipe, NULL);
   vkDestroyPipelineLayout(c->dev, g->layout, NULL);
   vkDestroyShaderModule(c->dev, g->fs, NULL);
   vkDestroyShaderModule(c->dev, g->vs, NULL);
   vkDestroyRenderPass(c->dev, g->rp, NULL);
   g->ready = false;
}

/* Draws one fullscreen triangle with no effect on depth or colour. */
static void
draw_nothing(struct ctx *c, const struct gfx *g)
{
   VkViewport vp = { .x = 0, .y = 0, .width = W, .height = H,
                     .minDepth = 0.0f, .maxDepth = 1.0f };
   VkRect2D sc = { { 0, 0 }, { W, H } };
   float z = 0.5f;
   vkCmdSetViewport(c->cb, 0, 1, &vp);
   vkCmdSetScissor(c->cb, 0, 1, &sc);
   vkCmdPushConstants(c->cb, g->layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(z),
                      &z);
   vkCmdBindPipeline(c->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g->pipe);
   vkCmdDraw(c->cb, 3, 1, 0, 0);
}

static VkImage
create_ds_image(struct ctx *c, VkFormat format, VkDeviceMemory *mem)
{
   VkImageCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = format,
      .extent = { W, H, 1 },
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
               VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
               VK_IMAGE_USAGE_TRANSFER_DST_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   };
   VkImage image;
   CHECK(vkCreateImage(c->dev, &ici, NULL, &image));
   VkMemoryRequirements req;
   vkGetImageMemoryRequirements(c->dev, image, &req);
   *mem = alloc_memory(c, req.size, c->device_mem);
   CHECK(vkBindImageMemory(c->dev, image, *mem, 0));
   return image;
}

static VkImageView
create_ds_view(struct ctx *c, VkImage image, VkFormat format)
{
   VkImageViewCreateInfo vi = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .image = image,
      .viewType = VK_IMAGE_VIEW_TYPE_2D,
      .format = format,
      .subresourceRange = {
         .aspectMask = ds_aspects_of(format),
         .baseMipLevel = 0,
         .levelCount = 1,
         .baseArrayLayer = 0,
         .layerCount = 1,
      },
   };
   VkImageView view;
   CHECK(vkCreateImageView(c->dev, &vi, NULL, &view));
   return view;
}

static void
transition_ds(struct ctx *c, VkImage image, VkImageLayout old_layout,
              VkImageLayout new_layout, VkImageAspectFlags aspects)
{
   VkImageMemoryBarrier b = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
      .oldLayout = old_layout,
      .newLayout = new_layout,
      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .image = image,
      .subresourceRange = {
         .aspectMask = aspects,
         .baseMipLevel = 0,
         .levelCount = 1,
         .baseArrayLayer = 0,
         .layerCount = 1,
      },
   };
   if (old_layout == VK_IMAGE_LAYOUT_UNDEFINED)
      b.srcAccessMask = 0;
   else
      b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT |
                        VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
   if (new_layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL)
      b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
   else if (new_layout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL)
      b.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                        VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
   else
      b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
   vkCmdPipelineBarrier(c->cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL,
                        1, &b);
}

static VkBuffer
create_buffer(struct ctx *c, VkDeviceSize size, VkBufferUsageFlags usage,
              VkDeviceMemory *mem)
{
   VkBufferCreateInfo bi = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = size,
      .usage = usage,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
   };
   VkBuffer buf;
   CHECK(vkCreateBuffer(c->dev, &bi, NULL, &buf));
   VkMemoryRequirements req;
   vkGetBufferMemoryRequirements(c->dev, buf, &req);
   *mem = alloc_memory(c, req.size, c->host_mem);
   CHECK(vkBindBufferMemory(c->dev, buf, *mem, 0));
   return buf;
}

static void
submit_and_wait(struct ctx *c)
{
   VkSubmitInfo si = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &c->cb,
   };
   CHECK(vkQueueSubmit(c->queue, 1, &si, VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(c->queue));
}

static bool
in_rect(uint32_t x, uint32_t y, const VkClearRect *r)
{
   return x >= (uint32_t) r->rect.offset.x &&
          x < (uint32_t) (r->rect.offset.x + r->rect.extent.width) &&
          y >= (uint32_t) r->rect.offset.y &&
          y < (uint32_t) (r->rect.offset.y + r->rect.extent.height);
}

/* The rectangles. All of them are inside the 512x512 image; the two small ones
 * at the corners exist to make a per-rect bookkeeping error visible (they land
 * in different tiles and one of them touches the image edge).
 */
static const VkClearRect r0 = { .rect = { { 16, 16 }, { 160, 96 } },
                                .baseArrayLayer = 0, .layerCount = 1 };
static const VkClearRect r1 = { .rect = { { 320, 256 }, { 128, 192 } },
                                .baseArrayLayer = 0, .layerCount = 1 };
static const VkClearRect r2 = { .rect = { { 0, 448 }, { 64, 64 } },
                                .baseArrayLayer = 0, .layerCount = 1 };
static const VkClearRect r3 = { .rect = { { 448, 0 }, { 64, 64 } },
                                .baseArrayLayer = 0, .layerCount = 1 };
/* Offsets and sizes on the 32x32 tile grid: if only the unaligned rectangles
 * lose pixels, the scissor/tile rounding is involved.
 */
static const VkClearRect r_aligned = { .rect = { { 0, 0 }, { 160, 96 } },
                                       .baseArrayLayer = 0, .layerCount = 1 };
/* Whole attachment: the case where no scissor narrowing happens at all. */
static const VkClearRect r_full = { .rect = { { 0, 0 }, { W, H } },
                                    .baseArrayLayer = 0, .layerCount = 1 };

static const VkClearRect set_1[] = { r0 };
static const VkClearRect set_2[] = { r0, r1 };
static const VkClearRect set_4[] = { r0, r1, r2, r3 };
static const VkClearRect set_aligned[] = { r_aligned };
static const VkClearRect set_full[] = { r_full };

struct case_desc {
   const char *name;
   VkFormat format;               /* which depth/stencil layout is under test */
   const VkClearRect *rects;      /* the rectangles this case clears */
   uint32_t rect_count;
   VkImageAspectFlags aspect;
   bool separate_calls;         /* one vkCmdClearAttachments per rect */
   bool pass_clears_depth;      /* loadOp CLEAR on depth instead of LOAD */
   bool check_outside;
   /* Does the pass contain a draw?  A draw-free pass is legal and is what the
    * first failing shape looked like; a pass with draws is what an application
    * does.  The two take different paths through the driver's resolve.
    */
   enum { DRAW_NONE, DRAW_BEFORE_CLEAR, DRAW_AFTER_CLEAR } draw;
   const struct gfx *gfx;       /* filled in by main for the draw cases */
   /* Is there a dependency between the render pass instance and the copy that
    * reads the attachment back?  The implicit dependencies at the end of a
    * render pass instance do not give a later TRANSFER read memory visibility,
    * so without one this probe reads memory it never synchronized with: the
    * old cases below are that shape, and a740-gmem-store-layers-probe is the
    * precedent for the fixed one (its barrier sits right after EndRenderPass).
    * A difference between these two rows is a statement about the probe, not
    * about the driver, so both are recorded.
    */
   bool barrier_before_copy;
};

struct miss_stats {
   uint32_t bad;
   uint32_t min_x, min_y, max_x, max_y;
   uint32_t blocks;             /* distinct 32x32 blocks hit */
};

static void
stats_add(struct miss_stats *s, uint32_t x, uint32_t y)
{
   if (s->bad == 0) {
      s->min_x = s->max_x = x;
      s->min_y = s->max_y = y;
   } else {
      if (x < s->min_x) s->min_x = x;
      if (x > s->max_x) s->max_x = x;
      if (y < s->min_y) s->min_y = y;
      if (y > s->max_y) s->max_y = y;
   }
   s->bad++;
}

/* One recording of one case. Returns 1 on a mismatch. */
static int
run_case(struct ctx *c, const struct case_desc *cd, uint32_t repeat)
{
   const VkClearRect *rects = cd->rects;
   const bool draw_before = cd->draw == DRAW_BEFORE_CLEAR;
   const bool draw_after = cd->draw == DRAW_AFTER_CLEAR;
   const VkDeviceSize depth_bytes = (VkDeviceSize) W * H * 4;
   const VkDeviceSize stencil_bytes = (VkDeviceSize) W * H;
   const bool has_stencil = ds_aspects_of(cd->format) & VK_IMAGE_ASPECT_STENCIL_BIT;
   const VkImageAspectFlags aspects = ds_aspects_of(cd->format);
   VkDeviceMemory image_mem, readback_mem;
   VkImage image = create_ds_image(c, cd->format, &image_mem);
   VkImageView view = create_ds_view(c, image, cd->format);
   VkBuffer readback = create_buffer(c, depth_bytes + (has_stencil ? stencil_bytes : 0),
                                     VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                     &readback_mem);
   void *ptr;
   CHECK(vkMapMemory(c->dev, readback_mem, 0, VK_WHOLE_SIZE, 0, &ptr));

   VkAttachmentDescription att = {
      .format = cd->format,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .loadOp = cd->pass_clears_depth ? VK_ATTACHMENT_LOAD_OP_CLEAR
                                      : VK_ATTACHMENT_LOAD_OP_LOAD,
      .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
      .stencilLoadOp = cd->pass_clears_depth ? VK_ATTACHMENT_LOAD_OP_CLEAR
                                             : VK_ATTACHMENT_LOAD_OP_LOAD,
      .stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE,
      .initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
      .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
   };
   VkAttachmentReference ref = {
      .attachment = 0,
      .layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
   };
   VkSubpassDescription sub = {
      .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
      .pDepthStencilAttachment = &ref,
   };
   VkRenderPassCreateInfo rpci = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
      .attachmentCount = 1,
      .pAttachments = &att,
      .subpassCount = 1,
      .pSubpasses = &sub,
   };
   VkRenderPass rp;
   CHECK(vkCreateRenderPass(c->dev, &rpci, NULL, &rp));
   VkFramebufferCreateInfo fci = {
      .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
      .renderPass = rp,
      .attachmentCount = 1,
      .pAttachments = &view,
      .width = W,
      .height = H,
      .layers = 1,
   };
   VkFramebuffer fb;
   CHECK(vkCreateFramebuffer(c->dev, &fci, NULL, &fb));

   CHECK(vkBeginCommandBuffer(c->cb, &(VkCommandBufferBeginInfo){
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
   }));
   transition_ds(c, image, VK_IMAGE_LAYOUT_UNDEFINED,
                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, aspects);
   VkClearDepthStencilValue initial = { DEPTH_KEEP, STENCIL_KEEP };
   VkImageSubresourceRange range = {
      .aspectMask = aspects,
      .levelCount = 1,
      .layerCount = 1,
   };
   vkCmdClearDepthStencilImage(c->cb, image,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &initial, 1,
                               &range);
   transition_ds(c, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                 VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, aspects);

   /* With loadOp CLEAR the pass itself establishes the initial value, so the
    * pre-pass clear and its transitions are skipped: the case name says which
    * of the two the run used.
    */
   VkClearValue clear_val = { .depthStencil = { DEPTH_KEEP, STENCIL_KEEP } };
   VkRenderPassBeginInfo rpbi = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
      .renderPass = rp,
      .framebuffer = fb,
      .renderArea = { { 0, 0 }, { W, H } },
      .clearValueCount = cd->pass_clears_depth ? 1 : 0,
      .pClearValues = cd->pass_clears_depth ? &clear_val : NULL,
   };
   vkCmdBeginRenderPass(c->cb, &rpbi, VK_SUBPASS_CONTENTS_INLINE);

   if (draw_before)
      draw_nothing(c, cd->gfx);

   VkClearAttachment clear = {
      .aspectMask = cd->aspect,
      .colorAttachment = 0,
      .clearValue = { .depthStencil = { DEPTH_CLEAR, STENCIL_CLEAR } },
   };
   if (cd->separate_calls) {
      for (uint32_t i = 0; i < cd->rect_count; i++)
         vkCmdClearAttachments(c->cb, 1, &clear, 1, &rects[i]);
   } else {
      vkCmdClearAttachments(c->cb, 1, &clear, cd->rect_count, rects);
   }
   if (draw_after)
      draw_nothing(c, cd->gfx);
   vkCmdEndRenderPass(c->cb);

   if (cd->barrier_before_copy) {
      /* The pass already moved the image to TRANSFER_SRC_OPTIMAL, so this is a
       * no-op transition whose only job is the dependency: attachment writes
       * available and visible to the transfer read.
       */
      VkMemoryBarrier mb = {
         .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
         .srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
         .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
      };
      VkImageMemoryBarrier ib = {
         .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
         .srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
         .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
         .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
         .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
         .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
         .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
         .image = image,
         .subresourceRange = {
            .aspectMask = aspects,
            .levelCount = 1,
            .layerCount = 1,
         },
      };
      vkCmdPipelineBarrier(c->cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                           VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, NULL, 1,
                           &ib);
   }

   VkBufferImageCopy copies[2] = {
      { .bufferOffset = 0,
        .imageSubresource = { .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT,
                              .layerCount = 1 },
        .imageExtent = { W, H, 1 } },
      { .bufferOffset = depth_bytes,
        .imageSubresource = { .aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT,
                              .layerCount = 1 },
        .imageExtent = { W, H, 1 } },
   };
   vkCmdCopyImageToBuffer(c->cb, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          readback, has_stencil ? 2 : 1, copies);
   CHECK(vkEndCommandBuffer(c->cb));
   submit_and_wait(c);

   const uint32_t *depth = ptr;
   const uint8_t *stencil = (const uint8_t *) ptr + depth_bytes;
   struct miss_stats d = { 0 }, s = { 0 };
   uint32_t first_x = 0, first_y = 0;
   uint32_t first_got = 0, first_want = 0;

   for (uint32_t y = 0; y < H; y++) {
      for (uint32_t x = 0; x < W; x++) {
         bool cleared = false;
         for (uint32_t i = 0; i < cd->rect_count; i++)
            cleared |= in_rect(x, y, &rects[i]);
         if (!cleared && !cd->check_outside)
            continue;
         uint32_t i = y * W + x;

         /* Only the aspects the clear named change; the other keeps its value.
          * Getting this wrong makes the probe, not the driver, the failure - a
          * stencil-only clear legitimately leaves depth at 0.25.
          */
         bool clear_d = cleared && (cd->aspect & VK_IMAGE_ASPECT_DEPTH_BIT);
         bool clear_s = cleared && (cd->aspect & VK_IMAGE_ASPECT_STENCIL_BIT);
         uint32_t want_d = clear_d ? DEPTH_CLEAR_BITS : DEPTH_KEEP_BITS;
         if (depth[i] != want_d) {
            if (d.bad == 0) {
               first_x = x;
               first_y = y;
               first_got = depth[i];
               first_want = want_d;
            }
            stats_add(&d, x, y);
         }
         uint8_t want_s = clear_s ? STENCIL_CLEAR : STENCIL_KEEP;
         if (has_stencil && stencil[i] != want_s)
            stats_add(&s, x, y);
      }
   }

   /* Distinct 32x32 blocks: a tile-shaped loss names a different mechanism from
    * a band-shaped or scattered one.
    */
   {
      static bool seen[W / 32][H / 32];
      memset(seen, 0, sizeof(seen));
      for (uint32_t y = 0; y < H; y++) {
         for (uint32_t x = 0; x < W; x++) {
            bool cleared = false;
            for (uint32_t i = 0; i < cd->rect_count; i++)
               cleared |= in_rect(x, y, &rects[i]);
            if (!cleared && !cd->check_outside)
               continue;
            bool want_cleared =
               cleared && (cd->aspect & VK_IMAGE_ASPECT_DEPTH_BIT);
            if (depth[y * W + x] !=
                (want_cleared ? DEPTH_CLEAR_BITS : DEPTH_KEEP_BITS))
               seen[x / 32][y / 32] = true;
         }
      }
      for (uint32_t i = 0; i < W / 32; i++)
         for (uint32_t j = 0; j < H / 32; j++)
            d.blocks += seen[i][j];
   }

   printf("case=%-26s rep=%u bad_depth=%-6u bad_stencil=%-6u ", cd->name,
          repeat, d.bad, s.bad);
   if (d.bad)
      printf("bbox=[%u,%u..%u,%u] blocks32=%-4u", d.min_x, d.min_y, d.max_x,
             d.max_y, d.blocks);
   else
      printf("bbox=[none]                 ");
   if (d.bad)
      printf(" first=(x=%u y=%u) got=0x%08x want=0x%08x", first_x, first_y,
             first_got, first_want);
   printf(" => %s\n", (d.bad || s.bad) ? "FAIL" : "PASS");

   vkUnmapMemory(c->dev, readback_mem);
   vkDestroyBuffer(c->dev, readback, NULL);
   vkFreeMemory(c->dev, readback_mem, NULL);
   vkDestroyFramebuffer(c->dev, fb, NULL);
   vkDestroyRenderPass(c->dev, rp, NULL);
   vkDestroyImageView(c->dev, view, NULL);
   vkDestroyImage(c->dev, image, NULL);
   vkFreeMemory(c->dev, image_mem, NULL);

   return (d.bad || s.bad) ? 1 : 0;
}

int
main(void)
{
   /* D24_UNORM_S8_UINT is deliberately not compared here: its depth readback is
    * 32 bits per texel with a 24-bit fixed-point value, not the float bits, so a
    * bit-exact comparison against DEPTH_CLEAR_BITS would be a probe bug. That
    * format would need a reference capture instead of a constant.
    */
   struct case_desc cases[] = {
      { "1rect-DS-load", VK_FORMAT_D32_SFLOAT_S8_UINT, set_1, 1, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, false, false, true },
      { "aligned-DS-load", VK_FORMAT_D32_SFLOAT_S8_UINT, set_aligned, 1, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, false, false, true },
      { "full-extent-DS-load", VK_FORMAT_D32_SFLOAT_S8_UINT, set_full, 1, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, false, false, true },
      { "2rect-DS-load", VK_FORMAT_D32_SFLOAT_S8_UINT, set_2, 2, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, false, false, true },
      { "2rect-D-load", VK_FORMAT_D32_SFLOAT_S8_UINT, set_2, 2, VK_IMAGE_ASPECT_DEPTH_BIT, false, false, true },
      { "2rect-S-load", VK_FORMAT_D32_SFLOAT_S8_UINT, set_2, 2, VK_IMAGE_ASPECT_STENCIL_BIT, false, false, true },
      { "2rect-DS-two-calls", VK_FORMAT_D32_SFLOAT_S8_UINT, set_2, 2, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, true, false, true },
      { "4rect-DS-load", VK_FORMAT_D32_SFLOAT_S8_UINT, set_4, 4, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, false, false, true },
      { "2rect-DS-pass-clear", VK_FORMAT_D32_SFLOAT_S8_UINT, set_2, 2, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, false, true, true },
      /* No stencil plane at all: if the loss survives, it is the depth path, not
       * the D32S8 split into a depth and a stencil surface.
       */
      { "2rect-D32-D-load", VK_FORMAT_D32_SFLOAT, set_2, 2, VK_IMAGE_ASPECT_DEPTH_BIT, false, false, true },
      { "2rect-D32-pass-clear", VK_FORMAT_D32_SFLOAT, set_2, 2, VK_IMAGE_ASPECT_DEPTH_BIT, false, true, true },
      /* Same shapes, but the pass also contains a draw that changes nothing.
       * If the loss goes away, the trigger is the draw-free pass, not the clear.
       */
      { "2rect-DS-draw-before", VK_FORMAT_D32_SFLOAT_S8_UINT, set_2, 2, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, false, false, true, DRAW_BEFORE_CLEAR },
      { "2rect-DS-draw-after", VK_FORMAT_D32_SFLOAT_S8_UINT, set_2, 2, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, false, false, true, DRAW_AFTER_CLEAR },
      { "full-DS-draw-after", VK_FORMAT_D32_SFLOAT_S8_UINT, set_full, 1, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, false, false, true, DRAW_AFTER_CLEAR },
      { "2rect-D32-draw-after", VK_FORMAT_D32_SFLOAT, set_2, 2, VK_IMAGE_ASPECT_DEPTH_BIT, false, false, true, DRAW_AFTER_CLEAR },
      /* The same shapes with the dependency the reader needs. */
      { "2rect-DS-load+barrier", VK_FORMAT_D32_SFLOAT_S8_UINT, set_2, 2, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, false, false, true, DRAW_NONE, NULL, true },
      { "full-extent-DS-load+barrier", VK_FORMAT_D32_SFLOAT_S8_UINT, set_full, 1, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, false, false, true, DRAW_NONE, NULL, true },
      { "2rect-D-load+barrier", VK_FORMAT_D32_SFLOAT_S8_UINT, set_2, 2, VK_IMAGE_ASPECT_DEPTH_BIT, false, false, true, DRAW_NONE, NULL, true },
      { "4rect-DS-load+barrier", VK_FORMAT_D32_SFLOAT_S8_UINT, set_4, 4, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, false, false, true, DRAW_NONE, NULL, true },
      { "2rect-DS-pass-clear+barrier", VK_FORMAT_D32_SFLOAT_S8_UINT, set_2, 2, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, false, true, true, DRAW_NONE, NULL, true },
      { "2rect-D32-D-load+barrier", VK_FORMAT_D32_SFLOAT, set_2, 2, VK_IMAGE_ASPECT_DEPTH_BIT, false, false, true, DRAW_NONE, NULL, true },
      { "2rect-DS-draw-after+barrier", VK_FORMAT_D32_SFLOAT_S8_UINT, set_2, 2, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, false, false, true, DRAW_AFTER_CLEAR, NULL, true },
   };

   int repeats = 3;
   if (const char *e = getenv("D32_REPEATS"))
      repeats = atoi(e);

   struct ctx c = {};
   init_ctx(&c);

   struct gfx g_ds = {}, g_d32 = {};
   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      if (cases[i].draw == DRAW_NONE)
         continue;
      if (cases[i].format == VK_FORMAT_D32_SFLOAT) {
         if (!g_d32.ready)
            init_gfx(&c, &g_d32, cases[i].format);
         cases[i].gfx = &g_d32;
      } else {
         if (!g_ds.ready)
            init_gfx(&c, &g_ds, cases[i].format);
         cases[i].gfx = &g_ds;
      }
   }

   const bool legal_only = getenv("D32_LEGAL_ONLY") != NULL;

   printf("device probe: %dx%d, keep depth %.2f stencil 0x%02x, target depth %.2f "
          "stencil 0x%02x, %d repeats per case, %s\n",
          W, H, DEPTH_KEEP, STENCIL_KEEP, DEPTH_CLEAR, STENCIL_CLEAR, repeats,
          legal_only ? "only the shapes with a barrier (D32_LEGAL_ONLY)"
                     : "both the under-synchronized and the +barrier shapes");

   int failures = 0;
   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      if (legal_only && !cases[i].barrier_before_copy &&
          cases[i].aspect != VK_IMAGE_ASPECT_STENCIL_BIT)
         continue;
      VkFormatProperties fp;
      vkGetPhysicalDeviceFormatProperties(c.pd, cases[i].format, &fp);
      if (!(fp.optimalTilingFeatures &
            VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) {
         printf("case=%-26s SKIPPED (VkFormat %u has no DEPTH_STENCIL_ATTACHMENT)\n",
                cases[i].name, (unsigned) cases[i].format);
         continue;
      }
      int case_fails = 0;
      for (int rep = 0; rep < repeats; rep++)
         case_fails += run_case(&c, &cases[i], rep);
      printf("SUMMARY %-24s fails=%d/%d\n", cases[i].name, case_fails, repeats);
      failures += case_fails;
   }

   printf("RESULT: %s\n", failures == 0 ? "PASS" : "FAIL");

   destroy_gfx(&c, &g_d32);
   destroy_gfx(&c, &g_ds);
   vkDestroyCommandPool(c.dev, c.pool, NULL);
   vkDestroyDevice(c.dev, NULL);
   vkDestroyInstance(c.inst, NULL);
   return failures != 0;
}

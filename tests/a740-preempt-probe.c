/*
 * a740-preempt-probe: can anything run inside a batch that is already executing?
 *
 * Backlog 0055 (audit 12.19/12.20) attributes 16 of a tiled frame's 27 CP_WAIT_FOR_IDLE to one
 * line - tu_cs_emit_wfi() in front of RM6_BIN_RENDER_END, once per tile - and prices it at
 * -8.4% gpu on a chain frame, -18% at 2560x1440.  What keeps it a probe is the documented reason
 * for the wait: CP_SET_MARKER_0.USES_GMEM is "used by preemption to determine if GMEM needs to be
 * saved or not", so the marker that closes a tile is a preemption-relevant point, and dropping a
 * full-pipeline wait there is only safe if a preemption at that point cannot corrupt a frame.
 *
 * Every attempt to produce that hazard from the outside failed: three GPU-saturating competitor
 * processes moved the measured process's own per-batch gpu_ns by -0.4%, i.e. nothing ever ran
 * inside the batches (that earlier "pressure" verdict is retracted in the backlog).  This probe
 * asks the question in the two forms the kernel and the driver actually expose:
 *
 *   1. Does the stacking actually give us two rings?  VkQueueFamilyGlobalPriorityProperties::
 *      priorityCount is MIN(MSM_PARAM_PRIORITIES, 3) in turnip, so it says 3 for both one ring
 *      (3 priorities, no preemption) and four rings (12 priorities, preemption on) and cannot
 *      answer this.  The kernel-side number is nr_rings * 3: read MSM_PARAM_PRIORITIES raw (12 on
 *      this unit = four rings), and let device A's LOW queue be the in-band proof - turnip maps
 *      LOW to submitqueue priority 3, which the kernel converts to ring 1 and only accepts when
 *      nr_rings > 1.  HIGH maps to 1 and MEDIUM to 2, both ring 0, and msm only preempts across
 *      rings (a6xx_preempt_trigger/get_next_ring); equal-ring priority is drm_sched ordering and
 *      never interrupts a running batch.  So the arm that asks the question is long-on-LOW
 *      against short-on-HIGH; long-on-MEDIUM against short-on-HIGH was the first version of this
 *      probe and it could not have seen a preemption even if one were possible.
 *   2. Does a batch submitted while another context's long batch is executing get to run inside
 *      it?  Long batch (device A) timestamped once per clear; short batch (device B) submitted a
 *      third of the way in and bracketed by its own two timestamps.  Query timestamps on a6xx/gen7
 *      come from one GPU counter, so B's pair can be placed directly into A's per-clear timeline:
 *      if B ran inside A, its timestamps land between two of A's and that one interval of A is
 *      stretched by about B's duration.  If B merely queued behind, its first timestamp is after
 *      A's last one and A's intervals are unchanged.
 *
 * Two VkDevices on one physical device are two contexts here: tu_device_init() opens its own local
 * fd per device and on msm each fd is its own submit queue.  B is created with
 * VK_EXT_global_priority HIGH where that is accepted, which is what a real client's high-priority
 * queue looks like from the driver's side.
 *
 * The long batch is deliberately shader-free by default (a chain of whole-image
 * vkCmdClearColorImage), so what is being tested is the CP and the scheduler rather than a render
 * pass the driver happens to emit.  Passing "gmem" as the sixth argument replaces it with a chain
 * of GMEM render passes: each pass clears, draws a full-screen triangle and stores through the
 * tile loop, so it carries the CP_SET_MARKER(USES_GMEM)/RM6_BIN_RENDER_END pairs that a clear
 * cannot emit.  That is the arm that can actually settle 0055's marker question; the clear arms
 * can only settle whether a cross-ring submit can interrupt a submit at all.
 *
 * The default long batch is memory-bound by construction: clearing an *optimal*-tiled UBWC image
 * is a metadata-only fast clear (~6 us for 16 MiB here), far shorter than any scheduler timeslice,
 * so the default tiling is LINEAR and the optimal shape is opt-in only as a control.
 *
 * Usage: a740-preempt-probe [rounds=5] [clears-per-long-batch=24] [clear-mib=16]
 *                           [high|low|same] [linear|optimal] [gmem]
 *   high - long batch at default (MEDIUM, ring 0), short at HIGH (ring 0): same ring, control
 *   low  - long batch at LOW (ring 1), short at HIGH (ring 0): the cross-ring preemption arm
 *   gmem - long batch is `clears` GMEM render passes (imply optimal tiling); run with
 *          TU_DEBUG=gmem so the driver takes the GMEM path on every pass
 * Prints one line per round plus a summary and exits 0 (it measures, it does not assert).
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <vulkan/vulkan.h>

#include "a740-rp-blend-frag-spv.h"
#include "a740-rp-vert-spv.h"

/* Older headers know this only under its EXT spelling. */
#ifndef VK_STRUCTURE_TYPE_DEVICE_QUEUE_GLOBAL_PRIORITY_CREATE_INFO
#   define VK_STRUCTURE_TYPE_DEVICE_QUEUE_GLOBAL_PRIORITY_CREATE_INFO \
      VK_STRUCTURE_TYPE_DEVICE_QUEUE_GLOBAL_PRIORITY_CREATE_INFO_EXT
#endif

#define CHECK(call, msg)                                                       \
   do {                                                                        \
      VkResult _r = (call);                                                    \
      if (_r != VK_SUCCESS) {                                                  \
         fprintf(stderr, "%s failed: %d\n", (msg), (int) _r);                  \
         exit(1);                                                              \
      }                                                                        \
   } while (0)

static int64_t
now_ns(void)
{
   struct timespec ts;
   clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
   return (int64_t) ts.tv_sec * 1000000000ll + ts.tv_nsec;
}

static void
busy_wait_ns(int64_t ns)
{
   /* Busy-wait on purpose: the point is to submit at a known point of the long batch's execution,
    * and a nanosleep is rounded up to the scheduler tick, which at these durations is a third of
    * the window being tested. */
   int64_t t0 = now_ns();
   while (now_ns() - t0 < ns)
      ;
}

static uint32_t
find_memory_type(const VkPhysicalDeviceMemoryProperties *props, uint32_t bits,
                 VkMemoryPropertyFlags want)
{
   for (uint32_t i = 0; i < props->memoryTypeCount; i++) {
      if ((bits & (1u << i)) && (props->memoryTypes[i].propertyFlags & want) == want)
         return i;
   }
   return UINT32_MAX;
}

struct ctx {
   VkDevice dev;
   VkQueue queue;
   VkCommandPool pool;
   VkCommandBuffer cmd;
   VkFence fence;
   VkQueryPool ts_pool;
   uint32_t ts_count;
   VkImage img;
   VkDeviceMemory img_mem;
   VkImageView view;       /* GMEM long-batch path only */
   VkRenderPass rp;        /* GMEM long-batch path only */
   VkFramebuffer fb;       /* GMEM long-batch path only */
   VkPipeline pipe;        /* GMEM long-batch path only */
   VkPipelineLayout pipe_layout;
   bool gmem;
   uint32_t w, h;
   double period_ns; /* timestampPeriod, so GPU ticks become ns */
};

static VkResult
ctx_init(struct ctx *c, VkPhysicalDevice phys, const VkPhysicalDeviceMemoryProperties *mp,
         uint32_t qf, uint32_t w, uint32_t h, uint32_t ts_count, double period_ns,
         VkImageTiling tiling, const void *prio_chain, const char *const *dev_exts,
         uint32_t next, bool gmem)
{
   float prio = 1.0f;
   VkDeviceQueueCreateInfo qci = {
      .sType            = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueFamilyIndex = qf,
      .queueCount       = 1,
      .pQueuePriorities = &prio,
   };
   VkDeviceCreateInfo dci = {
      .sType                   = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .pNext                   = prio_chain,
      .queueCreateInfoCount    = 1,
      .pQueueCreateInfos       = &qci,
      .enabledExtensionCount   = next,
      .ppEnabledExtensionNames = dev_exts,
   };
   VkResult r = vkCreateDevice(phys, &dci, NULL, &c->dev);
   if (r != VK_SUCCESS)
      return r;

   vkGetDeviceQueue(c->dev, qf, 0, &c->queue);
   c->w = w;
   c->h = h;
   c->ts_count = ts_count;
   c->period_ns = period_ns;

   VkCommandPoolCreateInfo cpci = {
      .sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
      .queueFamilyIndex = qf,
   };
   CHECK(vkCreateCommandPool(c->dev, &cpci, NULL, &c->pool), "vkCreateCommandPool");

   VkCommandBufferAllocateInfo cbai = {
      .sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool        = c->pool,
      .level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   };
   CHECK(vkAllocateCommandBuffers(c->dev, &cbai, &c->cmd), "vkAllocateCommandBuffers");

   VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
   CHECK(vkCreateFence(c->dev, &fci, NULL, &c->fence), "vkCreateFence");

   VkQueryPoolCreateInfo qpci = {
      .sType      = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
      .queryType  = VK_QUERY_TYPE_TIMESTAMP,
      .queryCount = ts_count,
   };
   CHECK(vkCreateQueryPool(c->dev, &qpci, NULL, &c->ts_pool), "vkCreateQueryPool");

   VkImageCreateInfo ici = {
      .sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType     = VK_IMAGE_TYPE_2D,
      .format        = VK_FORMAT_R8G8B8A8_UNORM,
      .extent        = { w, h, 1 },
      .mipLevels     = 1,
      .arrayLayers   = 1,
      .samples       = VK_SAMPLE_COUNT_1_BIT,
      .tiling        = tiling,
      .usage         = VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                       (gmem ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : 0),
      .initialLayout = VK_IMAGE_LAYOUT_GENERAL,
   };
   CHECK(vkCreateImage(c->dev, &ici, NULL, &c->img), "vkCreateImage");

   VkMemoryRequirements mr;
   vkGetImageMemoryRequirements(c->dev, c->img, &mr);
   uint32_t mt = find_memory_type(mp, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
   if (mt == UINT32_MAX)
      return VK_ERROR_INITIALIZATION_FAILED;
   CHECK(vkAllocateMemory(c->dev,
          &(VkMemoryAllocateInfo){ .sType          = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                   .allocationSize = mr.size,
                                   .memoryTypeIndex = mt },
          NULL, &c->img_mem),
          "vkAllocateMemory");
   CHECK(vkBindImageMemory(c->dev, c->img, c->img_mem, 0), "vkBindImageMemory");

   if (!gmem)
      return VK_SUCCESS;

   /* GMEM long-batch path: a render pass chain, i.e. the one shape that carries the tile loop
    * and its CP_SET_MARKER(USES_GMEM)/RM6_BIN_RENDER_END markers.  A classic render pass is used
    * rather than dynamic rendering so the probe stays on an apiVersion 1.1 device and needs no
    * extra feature structs; the markers are emitted by the same tu6_render_tile() either way. */
   c->gmem = true;

   VkImageViewCreateInfo vci = {
      .sType            = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .image            = c->img,
      .viewType         = VK_IMAGE_VIEW_TYPE_2D,
      .format           = VK_FORMAT_R8G8B8A8_UNORM,
      .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
   };
   CHECK(vkCreateImageView(c->dev, &vci, NULL, &c->view), "vkCreateImageView");

   VkAttachmentDescription attachment = {
      /* GENERAL in and out: the image is created in it and clears use it too, so there is no
       * transition to get wrong in either mode. */
      .format         = VK_FORMAT_R8G8B8A8_UNORM,
      .samples        = VK_SAMPLE_COUNT_1_BIT,
      .loadOp         = VK_ATTACHMENT_LOAD_OP_CLEAR,
      .storeOp        = VK_ATTACHMENT_STORE_OP_STORE,
      .stencilLoadOp  = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
      .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
      .initialLayout  = VK_IMAGE_LAYOUT_GENERAL,
      .finalLayout    = VK_IMAGE_LAYOUT_GENERAL,
   };
   VkAttachmentReference color_ref = {
      .attachment = 0,
      .layout     = VK_IMAGE_LAYOUT_GENERAL,
   };
   VkSubpassDescription subpass = {
      .pipelineBindPoint    = VK_PIPELINE_BIND_POINT_GRAPHICS,
      .colorAttachmentCount = 1,
      .pColorAttachments    = &color_ref,
   };
   VkRenderPassCreateInfo rpci = {
      .sType           = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
      .attachmentCount = 1,
      .pAttachments    = &attachment,
      .subpassCount    = 1,
      .pSubpasses      = &subpass,
   };
   CHECK(vkCreateRenderPass(c->dev, &rpci, NULL, &c->rp), "vkCreateRenderPass");

   VkFramebufferCreateInfo fbci = {
      .sType           = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
      .renderPass      = c->rp,
      .attachmentCount = 1,
      .pAttachments    = &c->view,
      .width           = w,
      .height          = h,
      .layers          = 1,
   };
   CHECK(vkCreateFramebuffer(c->dev, &fbci, NULL, &c->fb), "vkCreateFramebuffer");

   VkShaderModuleCreateInfo smci = {
      .sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = sizeof(a740_rp_vert_spv),
      .pCode    = a740_rp_vert_spv,
   };
   VkShaderModule vert;
   CHECK(vkCreateShaderModule(c->dev, &smci, NULL, &vert), "vkCreateShaderModule(vert)");
   smci.codeSize = sizeof(a740_rp_blend_frag_spv);
   smci.pCode    = a740_rp_blend_frag_spv;
   VkShaderModule frag;
   CHECK(vkCreateShaderModule(c->dev, &smci, NULL, &frag), "vkCreateShaderModule(frag)");

   VkPushConstantRange pcr = {
      .stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
      .offset     = 0,
      .size       = 32,
   };
   VkPipelineLayoutCreateInfo plci = {
      .sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .pushConstantRangeCount = 1,
      .pPushConstantRanges    = &pcr,
   };
   CHECK(vkCreatePipelineLayout(c->dev, &plci, NULL, &c->pipe_layout),
         "vkCreatePipelineLayout");

   VkPipelineShaderStageCreateInfo stages[2] = {
      { .sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
        .stage  = VK_SHADER_STAGE_VERTEX_BIT,
        .module = vert,
        .pName  = "main" },
      { .sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
        .stage  = VK_SHADER_STAGE_FRAGMENT_BIT,
        .module = frag,
        .pName  = "main" },
   };
   VkPipelineVertexInputStateCreateInfo vis = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
   };
   VkPipelineInputAssemblyStateCreateInfo ias = {
      .sType    = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
   };
   VkPipelineViewportStateCreateInfo vps = {
      .sType         = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
      .viewportCount = 1,
      .scissorCount  = 1,
   };
   VkPipelineRasterizationStateCreateInfo rs = {
      .sType       = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
      .polygonMode = VK_POLYGON_MODE_FILL,
      .cullMode    = VK_CULL_MODE_NONE,
      .frontFace   = VK_FRONT_FACE_COUNTER_CLOCKWISE,
      .lineWidth   = 1.0f,
   };
   VkPipelineMultisampleStateCreateInfo ms = {
      .sType                = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
      .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
   };
   VkPipelineColorBlendAttachmentState cba = {
      .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                        VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT,
   };
   VkPipelineColorBlendStateCreateInfo cbs = {
      .sType           = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
      .attachmentCount = 1,
      .pAttachments    = &cba,
   };
   VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
   VkPipelineDynamicStateCreateInfo ds = {
      .sType             = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
      .dynamicStateCount = 2,
      .pDynamicStates    = dyn,
   };
   VkGraphicsPipelineCreateInfo gpci = {
      .sType               = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
      .stageCount          = 2,
      .pStages             = stages,
      .pVertexInputState   = &vis,
      .pInputAssemblyState = &ias,
      .pViewportState      = &vps,
      .pRasterizationState = &rs,
      .pMultisampleState   = &ms,
      .pColorBlendState    = &cbs,
      .pDynamicState       = &ds,
      .layout              = c->pipe_layout,
      .renderPass          = c->rp,
   };
   CHECK(vkCreateGraphicsPipelines(c->dev, VK_NULL_HANDLE, 1, &gpci, NULL, &c->pipe),
         "vkCreateGraphicsPipelines");

   vkDestroyShaderModule(c->dev, vert, NULL);
   vkDestroyShaderModule(c->dev, frag, NULL);
   return VK_SUCCESS;
}

/* Record `clears` whole-image clears, with a timestamp before the first and after every one, so the
 * batch carries its own per-clear timeline: ts[i+1] - ts[i] is the time clear i took. */
static void
record_clears(struct ctx *c, uint32_t clears, uint32_t pattern)
{
   VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
   CHECK(vkBeginCommandBuffer(c->cmd, &bi), "vkBeginCommandBuffer");
   /* vkCmdResetQueryPool is core 1.0; the host-side vkResetQueryPool is 1.3 and its dispatch is
    * unpopulated for a device created at apiVersion 1.1 (NULL dereference, not a driver bug). */
   vkCmdResetQueryPool(c->cmd, c->ts_pool, 0, c->ts_count);
   vkCmdWriteTimestamp(c->cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, c->ts_pool, 0);

   VkImageSubresourceRange range = {
      .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
      .levelCount = 1,
      .layerCount = 1,
   };
   for (uint32_t i = 0; i < clears; i++) {
      VkClearColorValue col = { .uint32 = { pattern + i, 0, 0, 0 } };
      vkCmdClearColorImage(c->cmd, c->img, VK_IMAGE_LAYOUT_GENERAL, &col, 1, &range);
      vkCmdWriteTimestamp(c->cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, c->ts_pool, i + 1);
   }
   CHECK(vkEndCommandBuffer(c->cmd), "vkEndCommandBuffer");
}

/* Record `passes` GMEM render passes, each one a full-attachment clear plus a full-screen draw
 * and a store, with a timestamp after every pass.  This is the marker-bearing long batch: every
 * pass runs the tile loop, so its store is preceded by RM6_BIN_RENDER_END with USES_GMEM set,
 * which is exactly the point 0055's per-tile CP_WAIT_FOR_IDLE protects. */
static void
record_gmem(struct ctx *c, uint32_t passes, uint32_t pattern)
{
   VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
   CHECK(vkBeginCommandBuffer(c->cmd, &bi), "vkBeginCommandBuffer");
   vkCmdResetQueryPool(c->cmd, c->ts_pool, 0, c->ts_count);
   vkCmdWriteTimestamp(c->cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, c->ts_pool, 0);

   VkViewport vp = { 0.0f, 0.0f, (float) c->w, (float) c->h, 0.0f, 1.0f };
   VkRect2D sc = { { 0, 0 }, { c->w, c->h } };
   struct {
      float z;
      float color[4];
   } pc = { 0.5f, { 0.4f, 0.5f, 0.6f, 1.0f } };

   for (uint32_t i = 0; i < passes; i++) {
      VkClearValue cv = { .color = { .float32 = { (float) ((pattern + i) & 0xff) / 255.0f,
                                                   0.25f, 0.5f, 1.0f } } };
      VkRenderPassBeginInfo rbi = {
         .sType           = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
         .renderPass      = c->rp,
         .framebuffer     = c->fb,
         .renderArea      = { { 0, 0 }, { c->w, c->h } },
         .clearValueCount = 1,
         .pClearValues    = &cv,
      };
      vkCmdBeginRenderPass(c->cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
      vkCmdBindPipeline(c->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, c->pipe);
      vkCmdSetViewport(c->cmd, 0, 1, &vp);
      vkCmdSetScissor(c->cmd, 0, 1, &sc);
      vkCmdPushConstants(c->cmd, c->pipe_layout,
                         VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                         sizeof(pc), &pc);
      vkCmdDraw(c->cmd, 3, 1, 0, 0);
      vkCmdEndRenderPass(c->cmd);
      vkCmdWriteTimestamp(c->cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, c->ts_pool, i + 1);
   }
   CHECK(vkEndCommandBuffer(c->cmd), "vkEndCommandBuffer");
}

static void
read_ticks(struct ctx *c, uint64_t *out)
{
   CHECK(vkGetQueryPoolResults(c->dev, c->ts_pool, 0, c->ts_count,
                               c->ts_count * sizeof(uint64_t), out, sizeof(uint64_t),
                               VK_QUERY_RESULT_64_BIT),
         "vkGetQueryPoolResults");
}

static void
submit(struct ctx *c)
{
   VkSubmitInfo si = {
      .sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers    = &c->cmd,
   };
   CHECK(vkQueueSubmit(c->queue, 1, &si, c->fence), "vkQueueSubmit");
}

int
main(int argc, char **argv)
{
   uint32_t rounds = argc > 1 ? (uint32_t) strtoul(argv[1], NULL, 0) : 5;
   uint32_t clears = argc > 2 ? (uint32_t) strtoul(argv[2], NULL, 0) : 24;
   uint32_t mib    = argc > 3 ? (uint32_t) strtoul(argv[3], NULL, 0) : 16;
   bool b_same     = argc > 4 && !strcmp(argv[4], "same");
   bool a_low      = argc > 4 && !strcmp(argv[4], "low");
   /* Optimal tiling + UBWC makes vkCmdClearColorImage a metadata-only fast clear (~6 us for
    * 16 MiB here), which is too short to reach any scheduler timeslice.  Linear tiling forces the
    * clear to write the pixels, so the long batch is memory-bound and milliseconds long. */
   VkImageTiling tiling = argc > 5 && !strcmp(argv[5], "optimal") ? VK_IMAGE_TILING_OPTIMAL
                                                                  : VK_IMAGE_TILING_LINEAR;
   /* 6th argument: "gmem" makes the long batch a chain of GMEM render passes instead of clears.
    * That is the batch shape 0055 edits: every pass carries the tile loop and its
    * CP_SET_MARKER(USES_GMEM) / RM6_BIN_RENDER_END pair, which a chain of clears never emits.
    * The short batch stays a linear clear on device B (optimal clears are ~6 us fast clears and
    * too short to see), so the two devices deliberately use different images and tilings here. */
   bool a_gmem = argc > 6 && !strcmp(argv[6], "gmem");
   if (a_gmem)
      tiling = VK_IMAGE_TILING_OPTIMAL;

   VkApplicationInfo app = {
      .sType              = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName   = "a740-preempt-probe",
      .apiVersion         = VK_MAKE_VERSION(1, 1, 0),
   };
   VkInstanceCreateInfo ici = {
      .sType            = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .pApplicationInfo = &app,
   };
   VkInstance inst;
   CHECK(vkCreateInstance(&ici, NULL, &inst), "vkCreateInstance");

   uint32_t n = 0;
   CHECK(vkEnumeratePhysicalDevices(inst, &n, NULL), "enumerate(count)");
   if (!n) {
      fprintf(stderr, "no physical device\n");
      return 1;
   }
   n = 1;
   VkPhysicalDevice phys;
   CHECK(vkEnumeratePhysicalDevices(inst, &n, &phys), "enumerate");

   uint32_t qfn = 0;
   vkGetPhysicalDeviceQueueFamilyProperties(phys, &qfn, NULL);
   VkQueueFamilyProperties qfps[8];
   if (qfn > 8)
      qfn = 8;
   vkGetPhysicalDeviceQueueFamilyProperties(phys, &qfn, qfps);
   uint32_t qf = 0;
   for (uint32_t i = 0; i < qfn; i++) {
      if (qfps[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
         qf = i;
         break;
      }
   }

   VkPhysicalDeviceProperties pp;
   vkGetPhysicalDeviceProperties(phys, &pp);
   VkPhysicalDeviceMemoryProperties mp;
   vkGetPhysicalDeviceMemoryProperties(phys, &mp);

   /* The driver's own answer to "can one submit be a higher priority than another".  Turnip fills
    * this from MSM_PARAM_PRIORITIES, so priorityCount==1 means the kernel gives it one submit
    * queue priority and priority preemption is not a thing to protect against. */
   VkQueueFamilyGlobalPriorityProperties gpp = {
      .sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_GLOBAL_PRIORITY_PROPERTIES,
   };
   VkQueueFamilyProperties2 qfp2 = {
      .sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2,
      .pNext = &gpp,
   };
   /* The count is in/out and counts structs, not the family index. */
   uint32_t one = 1;
   vkGetPhysicalDeviceQueueFamilyProperties2(phys, &one, &qfp2);

   uint32_t extn = 0;
   vkEnumerateDeviceExtensionProperties(phys, NULL, &extn, NULL);
   VkExtensionProperties *exts = calloc(extn ? extn : 1, sizeof(*exts));
   vkEnumerateDeviceExtensionProperties(phys, NULL, &extn, exts);
   bool has_gp = false;
   for (uint32_t i = 0; i < extn; i++) {
      if (!strcmp(exts[i].extensionName, "VK_EXT_global_priority") ||
          !strcmp(exts[i].extensionName, "VK_KHR_global_priority"))
         has_gp = true;
   }

   printf("device=%s driver=%d api=%d timestampPeriod=%.3f ns\n", pp.deviceName,
          pp.driverVersion, pp.apiVersion, pp.limits.timestampPeriod);
   printf("queue family %u: queueCount=%u global_priority_advertised=%d priorityCount=%u [", qf,
          qfp2.queueFamilyProperties.queueCount, has_gp, gpp.priorityCount);
   for (uint32_t i = 0; i < gpp.priorityCount && i < 16; i++) {
      const char *nm = "?";
      switch (gpp.priorities[i]) {
      case VK_QUEUE_GLOBAL_PRIORITY_LOW: nm = "LOW"; break;
      case VK_QUEUE_GLOBAL_PRIORITY_MEDIUM: nm = "MEDIUM"; break;
      case VK_QUEUE_GLOBAL_PRIORITY_HIGH: nm = "HIGH"; break;
      case VK_QUEUE_GLOBAL_PRIORITY_REALTIME: nm = "REALTIME"; break;
      default: break;
      }
      printf("%s%s", i ? "," : "", nm);
   }
   printf("]\n");
   fflush(stdout);

   /* Image sized from the argument: mib mebibytes of RGBA8, so one clear is a known amount of
    * memory traffic and a long batch is a predictable number of milliseconds. */
   uint32_t px = mib * 1048576u / 4u;
   uint32_t w = 2048;
   uint32_t h = (px + w - 1) / w;
   double period = pp.limits.timestampPeriod;

   const char *dev_exts[] = { "VK_EXT_global_priority" };
   VkDeviceQueueGlobalPriorityCreateInfo gp_high = {
      .sType          = VK_STRUCTURE_TYPE_DEVICE_QUEUE_GLOBAL_PRIORITY_CREATE_INFO,
      .globalPriority = VK_QUEUE_GLOBAL_PRIORITY_HIGH,
   };
   VkDeviceQueueGlobalPriorityCreateInfo gp_low = {
      .sType          = VK_STRUCTURE_TYPE_DEVICE_QUEUE_GLOBAL_PRIORITY_CREATE_INFO,
      .globalPriority = VK_QUEUE_GLOBAL_PRIORITY_LOW,
   };

   struct ctx a = { 0 }, b = { 0 };
   VkResult ra = ctx_init(&a, phys, &mp, qf, w, h, clears + 1, period, tiling,
                          a_low ? &gp_low : NULL, a_low ? dev_exts : NULL, a_low ? 1 : 0,
                          a_gmem);
   if (ra != VK_SUCCESS && a_low) {
      /* The LOW queue is the cross-ring arm; if the kernel rejects it, this is a one-ring unit
       * and there is no priority preemption for the wait to protect against.  Say so instead of
       * silently falling back to the same-ring control. */
      printf("device A: LOW rejected (VkResult %d) - single ring, no cross-ring preemption\n", ra);
      return 0;
   }
   CHECK(ra, "device A (LOW/default)");

   bool want_high = has_gp && !b_same;
   VkResult rb = ctx_init(&b, phys, &mp, qf, w, h, 2, period, VK_IMAGE_TILING_LINEAR,
                          want_high ? &gp_high : NULL, want_high ? dev_exts : NULL,
                          want_high ? 1 : 0, false);
   const char *b_state = want_high ? "HIGH" : "default-priority";
   if (rb == VK_SUCCESS && want_high) {
      b_state = "HIGH";
   } else if (rb == VK_SUCCESS) {
      b_state = "default-priority";
   }
   else if (rb != VK_SUCCESS) {
      /* Without a second priority the question "does anything run inside a batch" still has an
       * answer, because the kernel could timeslice equal-priority contexts: retry B at the default
       * priority and label every line with what was actually tested. */
      CHECK(ctx_init(&b, phys, &mp, qf, w, h, 2, period, VK_IMAGE_TILING_LINEAR, NULL, NULL, 0,
                     false),
            "device B (default)");
   }
   printf("device A: %s\n", a_low ? "LOW (ring 1)" : "default-priority (MEDIUM, ring 0)");
   printf("device B: %s\n", b_state);
   if (a_gmem)
      printf("# long batch = %u GMEM render passes of %ux%u on device A (forced with "
             "TU_DEBUG=gmem); short batch = 1 linear clear on device B\n",
             clears, w, h);
   else
      printf("# long batch = %u %s clears of %ux%u (%u MiB) on device A; short batch = 1 clear on "
             "device B\n",
             clears, tiling == VK_IMAGE_TILING_LINEAR ? "linear" : "optimal", w, h, mib);
   const char *unit = a_gmem ? "pass" : "clear";
   printf("%-5s %11s %11s %11s %11s %11s %11s %11s  %s\n", "round", "A_solo_ns", "A_long_ns",
          "A_infl_ns", "B_gpu_ns", "B_wall_ns", "B_after_A", "A_gap_at_ns", "verdict");
   fflush(stdout);

   uint64_t *a_ts = calloc(clears + 1, sizeof(uint64_t));
   uint64_t a_solo_ts[2] = { 0, 0 };
   uint64_t b_ts[2] = { 0, 0 };

   /* Reference timeline: the mean per-clear interval of the undisturbed long batch. */
   double solo_mean_gap = 0.0;
   uint32_t intr_rounds = 0;
   double infl_sum = 0.0;

   for (uint32_t r = 0; r < rounds; r++) {
      /* 1. Reference: the long batch alone, taken frames - not minutes - away. */
      if (a_gmem)
         record_gmem(&a, clears, 0x10);
      else
         record_clears(&a, clears, 0x10);
      submit(&a);
      vkWaitForFences(a.dev, 1, &a.fence, VK_TRUE, UINT64_MAX);
      read_ticks(&a, a_ts);
      uint64_t solo = a_ts[clears] > a_ts[0] ? a_ts[clears] - a_ts[0] : 0;
      double solo_ns = solo * period;
      solo_mean_gap = solo ? solo_ns / clears : 0.0;
      a_solo_ts[0] = a_ts[0];
      a_solo_ts[1] = a_ts[clears];

      /* 2. The same batch again, with B submitted a third of the way into its execution. */
      if (a_gmem)
         record_gmem(&a, clears, 0x20);
      else
         record_clears(&a, clears, 0x20);
      int64_t t_a = now_ns();
      submit(&a);
      double a_submit_ms = (double) (now_ns() - t_a) / 1e6;
      busy_wait_ns((int64_t) (solo_ns / 3.0));

      record_clears(&b, 1, 0x30);
      int64_t t_b = now_ns();
      submit(&b);
      double b_submit_ms = (double) (now_ns() - t_b) / 1e6;
      vkWaitForFences(b.dev, 1, &b.fence, VK_TRUE, UINT64_MAX);
      int64_t t_b_done = now_ns();

      vkWaitForFences(a.dev, 1, &a.fence, VK_TRUE, UINT64_MAX);
      int64_t t_a_done = now_ns();

      read_ticks(&a, a_ts);
      read_ticks(&b, b_ts);

      uint64_t a_long = a_ts[clears] > a_ts[0] ? a_ts[clears] - a_ts[0] : 0;
      double a_long_ns = a_long * period;
      double b_gpu_ns = b_ts[1] > b_ts[0] ? (b_ts[1] - b_ts[0]) * period : 0.0;
      double infl_ns = a_long_ns - solo_ns;
      double b_wall_ns = (double) (t_b_done - t_b);

      /* Place B's window in A's per-clear timeline.  ts[i+1] closes clear i, so B started inside
       * clear j where j = (number of A timestamps <= B's first). */
      uint32_t j = 0;
      while (j < clears && a_ts[j + 1] <= b_ts[0])
         j++;
      bool after = b_ts[0] >= a_ts[clears];
      bool inside = !after && b_ts[1] <= a_ts[clears];
      double gap_at_ns = 0.0;
      if (!after && j < clears)
         gap_at_ns = (a_ts[j + 1] > a_ts[j] ? (double) (a_ts[j + 1] - a_ts[j]) : 0.0) * period;

      const char *verdict;
      if (after) {
         verdict = "B-after-A";
      } else if (inside && infl_ns > solo_ns * 0.02 && gap_at_ns > solo_mean_gap * 1.5) {
         verdict = "INTRUDED";
         intr_rounds++;
         infl_sum += infl_ns;
      } else if (inside) {
         verdict = "inside-no-inflation";
      } else {
         verdict = "overlapping-tail";
      }

      printf("%-5u %11.0f %11.0f %11.0f %11.0f %11.0f %11s %11.0f  %s (B began in %s %u of %u, "
             "A's mean %s %.0f ns, A wall %.1f ms)\n",
             r, solo_ns, a_long_ns, infl_ns, b_gpu_ns, b_wall_ns, after ? "yes" : "no", gap_at_ns,
             verdict, unit, j, clears, unit, solo_mean_gap, (double) (t_a_done - t_a) / 1e6);
      printf("      submit_ms: A %.3f B %.3f   B_wait_ms %.3f\n", a_submit_ms, b_submit_ms,
             (double) (t_b_done - t_b) / 1e6);
      fflush(stdout);
   }

   printf("# A_solo raw ticks first/last %llu/%llu; B first round raw %llu/%llu (one counter means\n"
          "# the same numeric range)\n",
          (unsigned long long) a_solo_ts[0], (unsigned long long) a_solo_ts[1],
          (unsigned long long) b_ts[0], (unsigned long long) b_ts[1]);
   printf("summary: B intruded in %u of %u rounds; device B was %s; priorityCount=%u\n", intr_rounds,
          rounds, b_state, gpp.priorityCount);
   if (intr_rounds)
      printf("# mean A inflation over intruding rounds: %.3f ms\n",
             infl_sum / intr_rounds / 1e6);
   printf("# reading: INTRUDED with A_infl about B_gpu means a higher-priority submit preempted a\n"
          "#          running batch, so a preemption point inside a batch exists and 0055's hazard\n"
          "#          is producible on this host.  B-after-A in every round with A_infl ~ 0 means\n"
          "#          nothing runs inside a batch here, and the per-tile wait cannot be justified\n"
          "#          or removed by measurement on this machine - only by the upstream contract.\n");
   if (a_gmem)
      printf("# gmem: the long batch was %u tile-loop render passes, each one carrying\n"
             "#       CP_SET_MARKER(USES_GMEM) and RM6_BIN_RENDER_END per tile.  B-after-A here is\n"
             "#       the marker-bearing case, not just the clear case.\n", clears);

   vkDestroyDevice(a.dev, NULL);
   vkDestroyDevice(b.dev, NULL);
   vkDestroyInstance(inst, NULL);
   free(exts);
   free(a_ts);
   return 0;
}

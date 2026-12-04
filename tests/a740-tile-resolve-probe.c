/*
 * Many-tile, multi-pass store -> load correctness gate.
 *
 * Why this exists: the driver emits a CP_WAIT_FOR_IDLE at the end of every tile of every
 * render pass (tu_cmd_buffer.cc, tu6_render_tile(), immediately before
 * CP_SET_MARKER(RM6_BIN_RENDER_END)).  Backlog 0055 measured that those 16 waits cost 8.4%
 * of a 16-tile frame and 18% at 2560x1440, so somebody will eventually want to remove or
 * narrow them.  The commit that added the wait (b6432a6c66e, "add missing USES_GMEM flag
 * and BIN_RENDER_END markers") says what the marker is for: the USES_GMEM bit is what the
 * preemption logic reads to decide whether GMEM has to be saved and restored (see the
 * bitfield's comment in adreno_pm4.xml), so the wait protects the moment GMEM stops being
 * live while work is still draining.  That is a memory-correctness question, and the only
 * instrument that can answer it is a workload whose pixels are known in advance, rendered
 * in many tiles, where every pass reads what the previous pass resolved.  No such vehicle
 * existed: results/rp-lrz-flip-packet-census.log and results/rp-tile-end-wfi.log measure
 * time, and the vehicle reads no pixels.
 *
 * What it renders: a chain of PASSES render passes over W x H.  Pass 0 writes a hash of
 * (x, y, iteration); every later pass samples the texel the previous pass stored and mixes
 * it with (x, y, iteration) again.  The format is an integer one and the read is a
 * texelFetch, so nothing is converted on the way through: what the CPU expects is what the
 * previous pass wrote.  The iteration enters the hash on purpose - contents left over from
 * an earlier iteration, or produced by a resolve that never happened, cannot coincidentally
 * match what the CPU computes for this one.
 *
 * After the chain the last image is copied to a buffer and every pixel is compared, and the
 * chain is repeated ITER times with new values each time, so a race that only fires once in
 * a while is caught.  Mismatches are reported as a coarse grid over the frame, so
 * corruption that follows a tile boundary is visible as such.
 *
 * HOW TO USE IT AS A GATE
 *   1. Run it on the *unpatched* driver and require exit 0.  A probe that already fails on
 *      the baseline validates nothing - that mistake cost candidate 0052 its gate (see the
 *      0052 section of the backlog: a740-lrz-tile-probe.c fails all four cases unpatched).
 *   2. Run it on the candidate with the same W/H/PASSES/ITER and require exit 0.
 *   3. Because the wait's stated purpose is preemption, run it a third time while another
 *      process competes for the GPU - any long a740-rp-bench run in another shell does, it
 *      forces context switches into exactly the gaps the candidate would leave open.
 *   4. Run both forced modes (TU_AUTOTUNE_ALGO=prefer_gmem and prefer_sysmem): the waits
 *      exist only in GMEM mode, so a candidate must not change behaviour in the other one.
 *
 * Exit code 0 = every pixel of every iteration matched.  1 = at least one mismatch.  77 =
 * the device cannot run the test at all, which is a skip and never a pass.
 *
 * Knobs (environment):
 *   W, H      framebuffer (default 1600x900: 16 tiles per pass at the tile size the a740
 *             driver picks - the count the 0028 WFI census reports)
 *   PASSES    chain length (default 5)
 *   ITER      chain repetitions with new values (default 100)
 *   SPLIT_CB  1 = one command buffer and one submit per pass instead of one per chain, so
 *             the store -> load dependency must also survive a submission boundary
 *   DETAIL    0 = suppress the grid and the per-pixel list (default 1)
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#include "a740-tile-resolve-gen-frag-spv.h"
#include "a740-tile-resolve-mix-frag-spv.h"
#include "a740-tile-resolve-vert-spv.h"

#define CHECK(x)                                                            \
   do {                                                                     \
      VkResult r_ = (x);                                                    \
      if (r_ != VK_SUCCESS) {                                               \
         fprintf(stderr, "FATAL %s:%d %s -> %d\n", __FILE__, __LINE__, #x,  \
                 (int) r_);                                                 \
         exit(1);                                                           \
      }                                                                     \
   } while (0)

/* Set-up checkpoints: there is no debugger on this host, and a probe that is meant to
 * catch other people's bugs has to say where it died when it dies. TRACE=0 silences it. */
#define STEP(name)                                                               \
   do {                                                                          \
      if (env_u32("TRACE", 0))                                                   \
         fprintf(stderr, "[step] %s\n", name);                                   \
   } while (0)

#define MAX_PASSES 16
#define GRID 8

struct Ctx {
   VkInstance inst;
   VkPhysicalDevice pd;
   VkDevice dev;
   VkQueue queue;
   uint32_t qf;

   uint32_t w, h, passes, iter;
   uint32_t rb_pass;
   int detail;

   VkImage img[MAX_PASSES];
   VkDeviceMemory img_mem[MAX_PASSES];
   VkImageView view[MAX_PASSES];
   VkFramebuffer fb[MAX_PASSES];

   VkSampler sampler;
   VkDescriptorSetLayout dsl;
   VkDescriptorPool dpool;
   VkDescriptorSet ds[MAX_PASSES];

   VkRenderPass rp;
   VkPipelineLayout layout;      /* no descriptor sets: pass 0 */
   VkPipelineLayout layout_tex;  /* one set: every later pass */
   VkPipeline pl_first;
   VkPipeline pl_rest;

   VkBuffer readback;
   VkDeviceMemory readback_mem;
   uint32_t *map;

   VkCommandPool pool;
   VkFence fence;
};

static uint32_t
env_u32(const char *name, uint32_t dflt)
{
   const char *s = getenv(name);
   if (!s || !*s)
      return dflt;
   char *end = NULL;
   unsigned long v = strtoul(s, &end, 0);
   return (end == s) ? dflt : (uint32_t) v;
}

/* The contract between the shaders and this file.  32-bit unsigned arithmetic is modular
 * in both, so this is bit-exact on both sides. */
static inline uint32_t
hmix(uint32_t v)
{
   v ^= v >> 16;
   v *= 0x7feb352du;
   v ^= v >> 15;
   v *= 0x846ca68bu;
   v ^= v >> 16;
   return v;
}

static inline uint32_t
pass_value(uint32_t v, uint32_t x, uint32_t y, uint32_t it, bool first)
{
   if (first)
      return hmix(x * 1973u + y * 9277u + it * 2654435761u + 1u);
   return hmix(v ^ (it * 2654435761u) ^ (x * 7u) ^ (y * 13u));
}

static uint32_t
expected_at(uint32_t x, uint32_t y, uint32_t it, uint32_t upto)
{
   uint32_t v = pass_value(0, x, y, it, true);
   for (uint32_t p = 1; p <= upto; p++)
      v = pass_value(v, x, y, it, false);
   return v;
}

static uint32_t
expected_final(uint32_t x, uint32_t y, uint32_t it, uint32_t passes)
{
   return expected_at(x, y, it, passes - 1);
}

/* Memory type selection is done from the allocation's own memoryTypeBits: a render target
 * wants device-local memory if the device has any, the readback buffer wants host-visible
 * cached, and neither should silently land in a type the object cannot live in. */
static uint32_t
pick_mem_type(struct Ctx *c, uint32_t bits, VkMemoryPropertyFlags required,
              VkMemoryPropertyFlags preferred)
{
   VkPhysicalDeviceMemoryProperties mp;
   vkGetPhysicalDeviceMemoryProperties(c->pd, &mp);

   for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
      if ((bits & (1u << i)) &&
          (mp.memoryTypes[i].propertyFlags & preferred) == preferred)
         return i;
   }
   for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
      if ((bits & (1u << i)) &&
          (mp.memoryTypes[i].propertyFlags & required) == required)
         return i;
   }
   fprintf(stderr, "SKIP: no memory type for this allocation (bits %#x)\n", bits);
   exit(77);
}

static void
make_image(struct Ctx *c)
{
   for (uint32_t i = 0; i < c->passes; i++) {
      STEP("image: create");
      CHECK(vkCreateImage(c->dev, &(VkImageCreateInfo){
         .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
         .imageType = VK_IMAGE_TYPE_2D,
         .format = VK_FORMAT_R8G8B8A8_UINT,
         .extent = { c->w, c->h, 1 },
         .mipLevels = 1,
         .arrayLayers = 1,
         .samples = VK_SAMPLE_COUNT_1_BIT,
         .tiling = VK_IMAGE_TILING_OPTIMAL,
         .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                  VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
         .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
         .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
      }, NULL, &c->img[i]));

      STEP("image: memory requirements");
      VkMemoryRequirements req;
      vkGetImageMemoryRequirements(c->dev, c->img[i], &req);
      CHECK(vkAllocateMemory(c->dev, &(VkMemoryAllocateInfo){
         .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
         .allocationSize = req.size,
         .memoryTypeIndex = pick_mem_type(c, req.memoryTypeBits, 0,
                                         VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
      }, NULL, &c->img_mem[i]));
      STEP("image: bind memory");
      CHECK(vkBindImageMemory(c->dev, c->img[i], c->img_mem[i], 0));

      CHECK(vkCreateImageView(c->dev, &(VkImageViewCreateInfo){
         .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
         .image = c->img[i],
         .viewType = VK_IMAGE_VIEW_TYPE_2D,
         .format = VK_FORMAT_R8G8B8A8_UINT,
         .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
      }, NULL, &c->view[i]));

      STEP("image: view");
      CHECK(vkCreateImageView(c->dev, &(VkImageViewCreateInfo){
         .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
         .image = c->img[i],
         .viewType = VK_IMAGE_VIEW_TYPE_2D,
         .format = VK_FORMAT_R8G8B8A8_UINT,
         .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
      }, NULL, &c->view[i]));
   }
}

/* Every pass renders into its own framebuffer; all of them share the one render pass. */
static void
make_framebuffers(struct Ctx *c)
{
   for (uint32_t i = 0; i < c->passes; i++) {
      CHECK(vkCreateFramebuffer(c->dev, &(VkFramebufferCreateInfo){
         .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
         .renderPass = c->rp,
         .attachmentCount = 1,
         .pAttachments = &c->view[i],
         .width = c->w,
         .height = c->h,
         .layers = 1,
      }, NULL, &c->fb[i]));
   }
}

static void
xition(struct Ctx *c, VkCommandBuffer cb, VkImage img, VkImageLayout old_l,
       VkImageLayout new_l, VkPipelineStageFlags src_stage, VkAccessFlags src_access,
       VkPipelineStageFlags dst_stage, VkAccessFlags dst_access)
{
   vkCmdPipelineBarrier(cb, src_stage, dst_stage, 0, 0, NULL, 0, NULL, 1,
                        &(VkImageMemoryBarrier){
                           .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                           .srcAccessMask = src_access,
                           .dstAccessMask = dst_access,
                           .oldLayout = old_l,
                           .newLayout = new_l,
                           .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                           .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                           .image = img,
                           .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
                        });
}

/* attachment -> sampled: what the chain does between two passes. */
static void
to_sampled(struct Ctx *c, VkCommandBuffer cb, VkImage img)
{
   xition(c, cb, img, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
          VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
          VK_ACCESS_SHADER_READ_BIT);
}

static void
to_color(struct Ctx *c, VkCommandBuffer cb, VkImage img, VkPipelineStageFlags src_stage,
         VkAccessFlags src_access)
{
   xition(c, cb, img, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
          VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, src_stage, src_access,
          VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
}

static VkCommandBuffer
begin_cb(struct Ctx *c)
{
   VkCommandBuffer cb;
   CHECK(vkAllocateCommandBuffers(c->dev, &(VkCommandBufferAllocateInfo){
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = c->pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   }, &cb));
   CHECK(vkBeginCommandBuffer(cb, &(VkCommandBufferBeginInfo){
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
   }));
   return cb;
}

static void
end_cb(struct Ctx *c, VkCommandBuffer cb)
{
   CHECK(vkEndCommandBuffer(cb));
}

/* One vkQueueSubmit per command buffer, which is what SPLIT_CB is for: with one command
 * buffer the dependency between two passes is intra-buffer, with several it is a
 * submission boundary, and the driver has to close both.
 */
static void
submit_chain(struct Ctx *c, VkCommandBuffer *cbs, uint32_t n)
{
   for (uint32_t i = 0; i < n; i++) {
      CHECK(vkResetFences(c->dev, 1, &c->fence));
      CHECK(vkQueueSubmit(c->queue, 1,
                          &(VkSubmitInfo){
                             .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                             .commandBufferCount = 1,
                             .pCommandBuffers = &cbs[i],
                          },
                          (i == n - 1) ? c->fence : VK_NULL_HANDLE));
   }
   CHECK(vkWaitForFences(c->dev, 1, &c->fence, true, UINT64_MAX));
}

static void
render_pass(struct Ctx *c, VkCommandBuffer cb, uint32_t pass, uint32_t iter)
{
   vkCmdBeginRenderPass(cb, &(VkRenderPassBeginInfo){
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
      .renderPass = c->rp,
      .framebuffer = c->fb[pass],
      .renderArea = { { 0, 0 }, { c->w, c->h } },
   }, VK_SUBPASS_CONTENTS_INLINE);

   vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS,
                     pass == 0 ? c->pl_first : c->pl_rest);
   /* A positive viewport: a negative height is not legal before maintenance5, and with one
    * the frame silently rasterizes nothing.  The Y direction is irrelevant here - the
    * shaders read gl_FragCoord and texelFetch at the same coordinates, so a pixel is
    * compared against the value written at that pixel whichever way the axis points. */
   vkCmdSetViewport(cb, 0, 1,
                    &(VkViewport){ 0.0f, 0.0f, (float) c->w, (float) c->h, 0.0f, 1.0f });
   vkCmdSetScissor(cb, 0, 1, &(VkRect2D){ { 0, 0 }, { c->w, c->h } });
   /* layout_tex declares set 0 and the same push constant range as layout, so one layout
    * is correct for both pipelines; binding through the set-less one would be undefined. */
   if (pass > 0)
      vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, c->layout_tex, 0, 1,
                              &c->ds[pass], 0, NULL);
   const uint32_t pc[4] = { iter, 0, 0, 0 };
   vkCmdPushConstants(cb, c->layout_tex, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), pc);
   vkCmdDraw(cb, 3, 1, 0, 0);

   vkCmdEndRenderPass(cb);
}

/* Records one chain.  Returns the number of command buffers written into cbs.
 *
 * Layout bookkeeping: every image is in COLOR_ATTACHMENT_OPTIMAL at the start of a chain
 * and again at the end of it, so the chains are independent.  Inside a chain an image goes
 * COLOR_ATTACHMENT -> SHADER_READ_ONLY when the pass that wrote it ends, and back after the
 * last pass has read it, which is what makes the driver take the attachment through a
 * resolve and back rather than leaving it in GMEM for the whole chain.
 */
static uint32_t
record_chain(struct Ctx *c, VkCommandBuffer *cbs, uint32_t iter, bool split)
{
   uint32_t n = 0;

   for (uint32_t pass = 0; pass < c->passes; pass++) {
      if (split || pass == 0)
         cbs[n] = begin_cb(c);

      render_pass(c, cbs[n], pass, iter);

      if (pass != c->rb_pass) {
         if (pass + 1 < c->passes)
            to_sampled(c, cbs[n], c->img[pass]);
         if (pass + 1 == c->passes) {
            /* Nothing was copied in this chain (rb_pass is earlier), so put the sampled
             * images back where the next chain expects them. */
            for (uint32_t p = 0; p + 1 < c->passes; p++)
               to_color(c, cbs[n], c->img[p], VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                        VK_ACCESS_SHADER_READ_BIT);
         }
      } else {
         /* Last pass: hand the final image to the readback copy. */
         xition(c, cbs[n], c->img[pass], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_ACCESS_TRANSFER_READ_BIT);
         VkBufferImageCopy region = {
            .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
            .imageExtent = { c->w, c->h, 1 },
         };
         vkCmdCopyImageToBuffer(cbs[n], c->img[pass], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                c->readback, 1, &region);

         /* Restore every image to COLOR_ATTACHMENT_OPTIMAL for the next chain. */
         xition(c, cbs[n], c->img[pass], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
         for (uint32_t p = 0; p + 1 < c->passes; p++)
            to_color(c, cbs[n], c->img[p], VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                     VK_ACCESS_SHADER_READ_BIT);
      }

      if (split || pass + 1 == c->passes) {
         end_cb(c, cbs[n]);
         n++;
      }
   }
   return n;
}

static uint64_t
verify(struct Ctx *c, uint32_t iter, uint64_t grid[GRID][GRID], uint64_t bad_x[10],
       uint64_t bad_y[10], uint32_t bad_want[10], uint32_t bad_got[10], uint32_t *nbad_shown)
{
   uint64_t bad = 0;

   for (uint32_t y = 0; y < c->h; y++) {
      const uint32_t *row = c->map + (size_t) y * c->w;
      for (uint32_t x = 0; x < c->w; x++) {
         uint32_t want = expected_at(x, y, iter, c->rb_pass);
         if (row[x] == want)
            continue;
         bad++;
         grid[(y * GRID) / c->h][(x * GRID) / c->w]++;
         if (*nbad_shown < 10) {
            bad_x[*nbad_shown] = x;
            bad_y[*nbad_shown] = y;
            bad_want[*nbad_shown] = want;
            bad_got[*nbad_shown] = row[x];
            (*nbad_shown)++;
         }
      }
   }
   return bad;
}

static VkPipeline
make_pipeline(struct Ctx *c, VkPipelineLayout layout, const uint32_t *frag_spv,
              size_t frag_len)
{
   VkShaderModule vert, frag;
   CHECK(vkCreateShaderModule(c->dev, &(VkShaderModuleCreateInfo){
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = sizeof(a740_tile_resolve_vert_spv),
      .pCode = a740_tile_resolve_vert_spv,
   }, NULL, &vert));
   CHECK(vkCreateShaderModule(c->dev, &(VkShaderModuleCreateInfo){
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = frag_len,
      .pCode = frag_spv,
   }, NULL, &frag));

   VkPipeline pl;
   CHECK(vkCreateGraphicsPipelines(c->dev, VK_NULL_HANDLE, 1,
                                   &(VkGraphicsPipelineCreateInfo){
                                      .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                      .stageCount = 2,
                                      .pStages =
                                         (VkPipelineShaderStageCreateInfo[]){
                                            {
                                               .sType =
                                                  VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                               .stage = VK_SHADER_STAGE_VERTEX_BIT,
                                               .module = vert,
                                               .pName = "main",
                                            },
                                            {
                                               .sType =
                                                  VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                               .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
                                               .module = frag,
                                               .pName = "main",
                                            },
                                         },
                                      .pVertexInputState =
                                         &(VkPipelineVertexInputStateCreateInfo){
                                            .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
                                         },
                                      .pInputAssemblyState =
                                         &(VkPipelineInputAssemblyStateCreateInfo){
                                            .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                            .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
                                         },
                                      .pViewportState =
                                         &(VkPipelineViewportStateCreateInfo){
                                            .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                            .viewportCount = 1,
                                            .scissorCount = 1,
                                         },
                                      .pRasterizationState =
                                         &(VkPipelineRasterizationStateCreateInfo){
                                            .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                            .polygonMode = VK_POLYGON_MODE_FILL,
                                            .cullMode = VK_CULL_MODE_NONE,
                                            .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
                                            .lineWidth = 1.0f,
                                         },
                                      .pMultisampleState =
                                         &(VkPipelineMultisampleStateCreateInfo){
                                            .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                            .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
                                         },
                                      .pDepthStencilState =
                                         &(VkPipelineDepthStencilStateCreateInfo){
                                            .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
                                         },
                                      .pColorBlendState =
                                         &(VkPipelineColorBlendStateCreateInfo){
                                            .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                            .attachmentCount = 1,
                                            .pAttachments =
                                               &(VkPipelineColorBlendAttachmentState){
                                                  .colorWriteMask = 0xf,
                                                  .blendEnable = VK_FALSE,
                                               },
                                         },
                                      .pDynamicState =
                                         &(VkPipelineDynamicStateCreateInfo){
                                            .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                                            .dynamicStateCount = 2,
                                            .pDynamicStates =
                                               (VkDynamicState[]){ VK_DYNAMIC_STATE_VIEWPORT,
                                                                    VK_DYNAMIC_STATE_SCISSOR },
                                         },
                                      .layout = layout,
                                      .renderPass = c->rp,
                                      .subpass = 0,
                                   },
                                   NULL, &pl));
   vkDestroyShaderModule(c->dev, vert, NULL);
   vkDestroyShaderModule(c->dev, frag, NULL);
   return pl;
}

int
main(void)
{
   struct Ctx c = { 0 };
   c.w = env_u32("W", 1600);
   c.h = env_u32("H", 900);
   c.passes = env_u32("PASSES", 5);
   c.iter = env_u32("ITER", 100);
   c.detail = (int) env_u32("DETAIL", 1);
   bool split = env_u32("SPLIT_CB", 0) != 0;
   /* DEBUG: read image N back instead of the last one, to tell a chain that loses data
    * from a pass that never draws anything. */
   int32_t rbp = (int32_t) env_u32("READBACK_PASS", c.passes - 1);

   if (rbp < 0 || (uint32_t) rbp > c.passes - 1) {
      fprintf(stderr, "READBACK_PASS must be 0..%u\n", c.passes - 1);
      return 1;
   }
   c.rb_pass = (uint32_t) rbp;

   if (c.passes < 2 || c.passes > MAX_PASSES) {
      fprintf(stderr, "PASSES must be 2..%d\n", MAX_PASSES);
      return 1;
   }

   CHECK(vkCreateInstance(&(VkInstanceCreateInfo){
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .pApplicationInfo = &(VkApplicationInfo){
         .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
         .pApplicationName = "a740-tile-resolve-probe",
         .apiVersion = VK_API_VERSION_1_1,
      },
   }, NULL, &c.inst));
   STEP("instance");

   uint32_t nd = 0;
   CHECK(vkEnumeratePhysicalDevices(c.inst, &nd, NULL));
   if (!nd) {
      fprintf(stderr, "SKIP: no vulkan device\n");
      return 77;
   }
   VkPhysicalDevice devs[8];
   STEP("physical devices");
   if (nd > 8)
      nd = 8;
   CHECK(vkEnumeratePhysicalDevices(c.inst, &nd, devs));

   /* The first device that can attach, sample and copy an 8-bit integer image.  If none
    * can, the probe says so and exits 77: reporting "no mismatch" for a chain that was
    * never rendered would be worse than reporting nothing.
    */
   for (uint32_t i = 0; i < nd; i++) {
      VkFormatProperties fp;
      vkGetPhysicalDeviceFormatProperties(devs[i], VK_FORMAT_R8G8B8A8_UINT, &fp);
      const VkFormatFeatureFlags want = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
                                        VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                                        VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;
      if ((fp.optimalTilingFeatures & want) == want) {
         c.pd = devs[i];
         break;
      }
   }
   if (!c.pd) {
      fprintf(stderr,
              "SKIP: no device supports R8G8B8A8_UINT as colour attachment + sampled + "
              "transfer source\n");
      return 77;
   }

   VkPhysicalDeviceProperties pp;
   vkGetPhysicalDeviceProperties(c.pd, &pp);

   uint32_t nq = 0;
   vkGetPhysicalDeviceQueueFamilyProperties(c.pd, &nq, NULL);
   VkQueueFamilyProperties qfp[16];
   if (nq > 16)
      nq = 16;
   vkGetPhysicalDeviceQueueFamilyProperties(c.pd, &nq, qfp);
   bool have_gfx = false;
   for (uint32_t i = 0; i < nq && !have_gfx; i++)
      have_gfx = (qfp[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0;
   if (!have_gfx) {
      fprintf(stderr, "SKIP: no graphics queue\n");
      return 77;
   }

   const float prio = 1.0f;
   CHECK(vkCreateDevice(c.pd, &(VkDeviceCreateInfo){
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .queueCreateInfoCount = 1,
      .pQueueCreateInfos = &(VkDeviceQueueCreateInfo){
         .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
         .queueFamilyIndex = c.qf,
         .queueCount = 1,
         .pQueuePriorities = &prio,
      },
   }, NULL, &c.dev));
   vkGetDeviceQueue(c.dev, c.qf, 0, &c.queue);
   STEP("device");

   make_image(&c);
   STEP("images");

   CHECK(vkCreateSampler(c.dev, &(VkSamplerCreateInfo){
      .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
      .magFilter = VK_FILTER_NEAREST,
      .minFilter = VK_FILTER_NEAREST,
      .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
      .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
      .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
   }, NULL, &c.sampler));
   STEP("sampler");

   CHECK(vkCreateDescriptorSetLayout(c.dev, &(VkDescriptorSetLayoutCreateInfo){
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
      .bindingCount = 1,
      .pBindings = &(VkDescriptorSetLayoutBinding){
         .binding = 0,
         .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
         .descriptorCount = 1,
         .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
      },
   }, NULL, &c.dsl));
   STEP("descriptor set layout");

   CHECK(vkCreateDescriptorPool(c.dev, &(VkDescriptorPoolCreateInfo){
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
      .maxSets = MAX_PASSES,
      .poolSizeCount = 1,
      .pPoolSizes = &(VkDescriptorPoolSize){
         .type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
         .descriptorCount = MAX_PASSES,
      },
   }, NULL, &c.dpool));
   STEP("descriptor pool");

   /* Set i samples image i-1: the chain is fixed at setup, the only per-iteration input is
    * the push constant, so nothing about the descriptors can mask a resolve error. */
   for (uint32_t i = 1; i < c.passes; i++) {
      CHECK(vkAllocateDescriptorSets(c.dev, &(VkDescriptorSetAllocateInfo){
         .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
         .descriptorPool = c.dpool,
         .descriptorSetCount = 1,
         .pSetLayouts = &c.dsl,
      }, &c.ds[i]));
      const VkDescriptorImageInfo si = {
         .sampler = c.sampler,
         .imageView = c.view[i - 1],
         .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
      };
      vkUpdateDescriptorSets(c.dev, 1,
                             &(VkWriteDescriptorSet){
                                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                .dstSet = c.ds[i],
                                .dstBinding = 0,
                                .descriptorCount = 1,
                                .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                .pImageInfo = &si,
                             }, 0, NULL);
   }

   const VkPushConstantRange pcr = {
      .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
      .offset = 0,
      .size = 16,
   };
   CHECK(vkCreatePipelineLayout(c.dev, &(VkPipelineLayoutCreateInfo){
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .pushConstantRangeCount = 1,
      .pPushConstantRanges = &pcr,
   }, NULL, &c.layout));

   const VkAttachmentDescription att = {
      .format = VK_FORMAT_R8G8B8A8_UINT,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
      .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
      .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
      .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
      .initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
      .finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
   };
   const VkAttachmentReference att_ref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
   VkSubpassDescription sub = {
      .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
      .colorAttachmentCount = 1,
      .pColorAttachments = &att_ref,
   };
   CHECK(vkCreateRenderPass(c.dev, &(VkRenderPassCreateInfo){
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
      .attachmentCount = 1,
      .pAttachments = &att,
      .subpassCount = 1,
      .pSubpasses = &sub,
   }, NULL, &c.rp));
   make_framebuffers(&c);
   STEP("render pass and framebuffers");

   /* Pass 0 needs no descriptor set, the later ones need the sampled image.  Two pipeline
    * layouts, one render pass: the render pass itself is identical, only the pipeline
    * layout declares the set. */
   CHECK(vkCreatePipelineLayout(c.dev, &(VkPipelineLayoutCreateInfo){
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .setLayoutCount = 1,
      .pSetLayouts = &c.dsl,
      .pushConstantRangeCount = 1,
      .pPushConstantRanges = &pcr,
   }, NULL, &c.layout_tex));
   c.pl_first = make_pipeline(&c, c.layout, a740_tile_resolve_gen_frag_spv,
                              sizeof(a740_tile_resolve_gen_frag_spv));
   STEP("pipeline pass 0");
   c.pl_rest = make_pipeline(&c, c.layout_tex, a740_tile_resolve_mix_frag_spv,
                             sizeof(a740_tile_resolve_mix_frag_spv));
   STEP("pipeline pass n");

   const VkDeviceSize rb_size = (VkDeviceSize) c.w * c.h * 4;
   CHECK(vkCreateBuffer(c.dev, &(VkBufferCreateInfo){
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = rb_size,
      .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
   }, NULL, &c.readback));
   VkMemoryRequirements req;
   vkGetBufferMemoryRequirements(c.dev, c.readback, &req);
   CHECK(vkAllocateMemory(c.dev, &(VkMemoryAllocateInfo){
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = req.size,
      .memoryTypeIndex = pick_mem_type(
         &c, req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT |
            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT),
   }, NULL, &c.readback_mem));
   CHECK(vkBindBufferMemory(c.dev, c.readback, c.readback_mem, 0));
   void *mapped = NULL;
   CHECK(vkMapMemory(c.dev, c.readback_mem, 0, VK_WHOLE_SIZE, 0, &mapped));
   STEP("readback buffer");
   c.map = mapped;

   CHECK(vkCreateCommandPool(c.dev, &(VkCommandPoolCreateInfo){
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT,
      .queueFamilyIndex = c.qf,
   }, NULL, &c.pool));
   CHECK(vkCreateFence(c.dev, &(VkFenceCreateInfo){
      .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
   }, NULL, &c.fence));
   STEP("command pool and fence");

   /* One-time: UNDEFINED -> COLOR_ATTACHMENT_OPTIMAL, so the first chain does not start
    * from a layout that discards, which would be legal but would hide an image that was
    * never written at all. */
   {
      VkCommandBuffer cb = begin_cb(&c);
      for (uint32_t i = 0; i < c.passes; i++)
         xition(&c, cb, c.img[i], VK_IMAGE_LAYOUT_UNDEFINED,
                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
      end_cb(&c, cb);
      submit_chain(&c, &cb, 1);
      STEP("initial layout submit");
      vkFreeCommandBuffers(c.dev, c.pool, 1, &cb);
   }

   fprintf(stderr, "device: %s\n", pp.deviceName);
   fprintf(stderr,
           "chain: %ux%u, %u passes, %u iterations, %s, R8G8B8A8_UINT, readback every "
           "iteration\n",
           c.w, c.h, c.passes, c.iter, split ? "one submit per pass" : "one submit per chain");
   fprintf(stderr, "readback: image %u of %u\n", c.rb_pass, c.passes - 1);
   fprintf(stderr, "env: TU_AUTOTUNE_ALGO=%s TU_DEBUG=%s\n",
           getenv("TU_AUTOTUNE_ALGO") ? getenv("TU_AUTOTUNE_ALGO") : "(default)",
           getenv("TU_DEBUG") ? getenv("TU_DEBUG") : "(none)");
   fflush(stdout);

   uint64_t grid[GRID][GRID] = { { 0 } };
   uint64_t total_bad = 0;
   uint32_t first_bad_iter = UINT32_MAX;
   uint32_t shown = 0;
   uint64_t bad_x[10] = { 0 }, bad_y[10] = { 0 };
   uint32_t bad_want[10] = { 0 }, bad_got[10] = { 0 };
   VkCommandBuffer cbs[MAX_PASSES];

   for (uint32_t it = 0; it < c.iter; it++) {
      if (env_u32("TRACE", 0) >= 2)
         fprintf(stderr, "[step] iteration %u\n", it);
      uint32_t n = record_chain(&c, cbs, it, split);
      submit_chain(&c, cbs, n);
      CHECK(vkInvalidateMappedMemoryRanges(c.dev, 1, &(VkMappedMemoryRange){
         .sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE,
         .memory = c.readback_mem,
         .offset = 0,
         .size = VK_WHOLE_SIZE,
      }));
      vkFreeCommandBuffers(c.dev, c.pool, n, cbs);

      uint64_t iter_grid[GRID][GRID] = { { 0 } };
      uint64_t iter_bad = verify(&c, it, iter_grid, bad_x, bad_y, bad_want, bad_got, &shown);
      if (iter_bad) {
         if (first_bad_iter == UINT32_MAX) {
            first_bad_iter = it;
            for (uint32_t gy = 0; gy < GRID; gy++)
               for (uint32_t gx = 0; gx < GRID; gx++)
                  grid[gy][gx] = iter_grid[gy][gx];
         }
         total_bad += iter_bad;
      }
   }

   const uint64_t pixels = (uint64_t) c.w * c.h * c.iter;
   if (total_bad) {
      fprintf(stderr, "FAIL %llu mismatched pixels of %llu (first bad iteration %u of %u)\n",
              (unsigned long long) total_bad, (unsigned long long) pixels, first_bad_iter,
              c.iter);
      if (c.detail) {
         fprintf(stderr, "mismatch grid, iteration %u (%dx%d cells, each %ux%u px):\n",
                 first_bad_iter, GRID, GRID, c.w / GRID, c.h / GRID);
         for (uint32_t gy = 0; gy < GRID; gy++) {
            fprintf(stderr, "   ");
            for (uint32_t gx = 0; gx < GRID; gx++)
               fprintf(stderr, "%8llu", (unsigned long long) grid[gy][gx]);
            fprintf(stderr, "\n");
         }
         for (uint32_t i = 0; i < shown; i++)
            fprintf(stderr, "   (%llu,%llu) want %08x got %08x\n",
                    (unsigned long long) bad_x[i], (unsigned long long) bad_y[i], bad_want[i],
                    bad_got[i]);
      }
      return 1;
   }

   fprintf(stderr, "PASS %llu pixels checked (%u iterations x %u passes x %ux%u), 0 mismatches\n",
           (unsigned long long) pixels, c.iter, c.passes, c.w, c.h);
   fprintf(stderr, "sample: (%u,%u) iteration %u expected %08x\n", 0u, 0u, 0u,
           expected_final(0, 0, 0, c.passes));
   return 0;
}

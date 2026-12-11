/*
 * a740-rp-bench - a deterministic many-renderpass, many-tile Vulkan workload.
 *
 * Why this exists (docs/archive/plan-next-checks.md, "what to measure on after RE4"):
 * every earlier microbench here runs at 512x512, which on A740 gives 1x4 or 1x1
 * tiles with binning_useful == 0, so per-tile and per-renderpass costs are
 * invisible in them *by construction* (docs/a740-code-audit-2026-12-01.md, P-3
 * and the note about NOBIN/FORCEBIN in docs/architecture-audit.log). This probe
 * is the vehicle for the censuses that need the opposite shape:
 *
 *   RP_W x RP_H  render resolution, large enough for many tiles
 *   RP_DRAWS     draws per pass, above the autotuner's "too few draws"
 *                threshold of 5 (tu_autotune.cc:1863)
 *   RP_CYCLES    frames recorded one after another into one command buffer, so
 *                consecutive renderpasses are recorded back to back and the
 *                PS-1 question (what share of consecutive vkCmdBeginRendering
 *                calls take an identical VkRenderingInfo) is answerable
 *
 * One cycle is the renderpass structure a deferred renderer produces, recorded
 * with VK_KHR_dynamic_rendering, which is vkd3d-proton's normal path:
 *
 *   1. depth-only shadow, RP_DRAWS overlapping draws, NO fragment stage in the
 *      create. This is the case where nir_opt_varyings_bulk sees a single shader
 *      and therefore removes nothing (audit section 11, IR-2).
 *   2. the same shadow with an empty fragment stage - the control: two shaders
 *      are linked, so unused VS outputs must be removed (IR-1).
 *   3. G-buffer, 4 colour attachments + depth with LOAD_OP_LOAD on depth.
 *   4. lighting: reads the G-buffer and the shadow depth through input
 *      attachments, and binds a uniform buffer with a *dynamic* offset once per
 *      draw (audit item PS-5).
 *   5. tonemap: reads the lighting result as an input attachment.
 *
 * What it reports, and which finding each number serves:
 *
 *   gpu_ns  one cycle on the GPU (0052; prefer_gmem/prefer_sysmem A/B)
 *   cpu_ns  record + submit + wait for one cycle
 *   rp_ns   CPU ns inside vkCmdBeginRendering and vkCmdEndRendering only. The
 *           direct measurement of PS-1 (dynamic pass, its five analysis calls
 *           and the tiling config rebuilt per begin) and of PS-3/PS-6 (autotune
 *           key, history lookup, rp_entry allocation and GPU-readback
 *           allocation, all at end).
 *   rss_kb  process RSS per cycle: growth here is the autotune suballocator
 *           churning 128 KiB BOs (PS-3) and the command arena growing for
 *           identical draw states (PS-7). Neither is visible through Vulkan.
 *
 * RP_VARY selects the vertex stage: 0 writes gl_Position only, 1 additionally
 * writes four varyings that no fragment stage of this workload reads. The pair
 * disassembled with IR3_SHADER_DEBUG=disasm,vs is the IR-1/IR-2 instrument: the
 * difference (or its absence) shows up in the VERT variant's END sources and
 * register high-water, while the BVERT variant of both must be identical.
 *
 * RP_LRZ_CASE makes the first pass hostile to LRZ, to price the granularity of
 * tu_lrz_invalidate() (tu_lrz.cc:87-93), which drops the grid for the whole
 * renderpass and also sets lrz_disable_for_next_rp, so the following pass starts
 * without LRZ too. 0 = depth test enabled and LESS everywhere (LRZ stays valid);
 * 1 = the shadow pass writes depth with ALWAYS (:1419 is the site); 2 = the
 * shadow pass writes half its draws with LESS and half with GREATER, a compare-op
 * direction change (:1462). Both sites print their reason under TU_DEBUG=perf,
 * which is the direct evidence that the case fires:
 *
 *   TU_DEBUG=perf a740-rp-bench 2>&1 | grep -i "Disabling LRZ"
 *
 * Adding this option also enabled the depth test in the two shadow passes, which
 * previously wrote depth with depthTestEnable = VK_FALSE and were therefore never
 * considered for LRZ, and stopped the lighting pass from writing a read-only
 * depth attachment.  So the LRZ-case series has its own baseline: its case 0 is
 * not comparable with numbers recorded by the earlier binary.
 *
 * Neither case is a pure LRZ change: ALWAYS and GREATER also let fragments
 * through that LESS would have rejected, so the extra work is part of the delta.
 * The attribution is the 2x2, run with and without TU_DEBUG=nolrz:
 *
 *   (case1 - case0) - (case1_nolrz - case0_nolrz)  = the invalidation's cost
 *
 * because with LRZ already off both arms do the same amount of depth rejection.
 *
 * RP_AREA makes the renderArea of every pass that clears a depth attachment one
 * pixel smaller than the depth image.  That is the exact condition
 * tu_lrz_init_state() refuses LRZ reuse on (tu_lrz.cc:297-314): the LRZ clear is
 * a whole-image event, so a pass that clears depth over a sub-rect would claim
 * the clear value for the tiles outside that sub-rect, and the driver therefore
 * sets rp.lrz_disable_for_next_rp and the next render pass over the same depth
 * image starts with no LRZ.  0 (the default) records the command streams of
 * every earlier revision; 1 shrinks the area of the passes that clear a depth
 * attachment (in shape 0 that is the shadow pass and the G-buffer pass, each of
 * which is followed by a pass loading that image).
 *
 * One pixel and not one tile, so the tile grid is identical in both arms: the
 * census in results/rp-lrz-area.log counts the bin-render starts per pass in the
 * command stream to prove the delta is lost LRZ and not a lost row of tiles.
 *
 * RP_COVER_H sets the height, in pixels, of the scissor every draw of every pass
 * gets.  The geometry stays full-screen, so the rasteriser clips the coverage: a
 * pass' draws then cover cover_h/h of the render area, and the samples that reach
 * memory are cover_h*w per draw instead of w*h per draw.  That is the shape of a
 * sprite, particle or decal pass, and it is the case no cell of the mode map
 * exercised: the estimator's counter sees the coverage, while the estimate
 * pixels * drawcall_count of results/rp-mode-static-prior.log does not, and
 * over-crediting a pass is what the p2 cells there price.  0 (the default) keeps
 * every command stream byte-for-byte what earlier revisions recorded.
 *
 * RP_SHAPE is the second point on the curve that a mode-selection rule needs.
 * Everything measured so far was the deferred chain (shape 0), where each pass
 * samples what the previous one wrote, so the attachments have to resolve to
 * system memory anyway: TU_AUTOTUNE_ALGO=prefer_sysmem is 32% faster than the
 * default there (audit 12.10). That single point cannot say whether the answer is
 * "prefer SYSMEM" or "the terms are wrong", so the probe now also runs shapes
 * where GMEM has something to sell:
 *
 *   0  the deferred chain above, five passes, each sampling the previous one
 *   1  the same five passes and the same load/store ops, but the fragment stages
 *      sample a static texture instead of this cycle's outputs, so no attachment
 *      written in a cycle is sampled in it and the sampled-layout transitions are
 *      gone. Isolates "written then read this cycle" from "five passes".
 *   2  one forward pass: colour + depth, both cleared and stored, RP_DRAWS
 *      overlapping draws with the depth test and depth write on, nothing sampled.
 *      Measured (audit 12.12): SYSMEM is 30-43% faster here, so this shape does
 *      not defend the GMEM side of the estimator either.
 *   3  one blended pass: the colour attachment is LOADED, RP_DRAWS overlapping
 *      full-screen quads blend into it with a constant alpha 0.5, and it is
 *      stored.  No depth, no sampling, so nothing but the destination traffic
 *      differs between the modes.  This is the case the tiled path is actually
 *      for - in SYSMEM every blended fragment reads and writes the target in
 *      memory, in GMEM the target is tile memory and memory sees one load and one
 *      store per tile - so it is the control that says whether the shape-2 result
 *      means "GMEM is never better on this GPU" or "these shapes never exercise
 *      it".  If the estimator picks GMEM here too, it is right for the wrong
 *      reason everywhere, which matters before anyone retunes its terms.
 *   4  one depth-only pass with no fragment stage in the create, drawing RP_VERTS
 *      vertices as small (~2 px) triangles placed from gl_VertexID, so the pass
 *      costs vertex work rather than raster.  Shapes 0-3 place full-screen quads,
 *      three vertices per draw, which makes any vertex-stage claim unmeasurable by
 *      construction: 24 vertex invocations per cycle against millions of fragments.
 *      With RP_VARY this pass's vertex stage additionally writes four outputs that
 *      nothing can read, and because the create has no fragment stage nothing
 *      removes them (nir_opt_varyings.c:6252), so RP_VARY=1 minus RP_VARY=0 on
 *      shape 4 is the price of audit IR-2 for real, and the slope in RP_VERTS says
 *      what one vertex costs at all.
 *
 *      Measured: results/ir2-varying-dce-cost.log.
 *
 *      (The shader text says gl_VertexIndex, which is what GLSL for Vulkan calls
 *      what GLSL ES called gl_VertexID; glslang rejects the latter here.)
 *   5  a frame of RP_HASHES distinct renderpasses, from many_cell(): four areas
 *      (640x512, 1280x720, 1600x900, 1920x1080) by four draw counts (4, 8, 16, 32),
 *      alternating the depth-tested pass (colour+depth CLEAR/STORE, pipe_forward)
 *      and the blended pass (colour LOAD, pipe_blend, no depth).  Every shape up to
 *      here reuses its attachments, so the autotuner holds one history per shape;
 *      the tile-replay charge and the profiled algorithm are decided per renderpass
 *      identity, and the questions they still owe - what a set of decisions costs,
 *      whether a decision moves between frames, what holding N histories costs on
 *      the CPU - could not be asked of a shape with one hash (audit 12.14, 12.17
 *      item 3, which is the gate on the 0053 default flip).  Distinctness comes from
 *      the attachment image ids, which are part of the tuner's rp_key
 *      (tu_autotune.cc:826-880) along with the extent and the load/store flags, so
 *      one dynamic-rendering description and N image pairs are enough.
 *
 *      Measured: results/rp-many-hash.log.
 *
 * RP_PIPE chooses the pipeline - and for 3 also the attachment set - that shape 2
 * records.  It exists because the crossover map pins the estimator's error but not
 * its subject: shape 2 measures SYSMEM-faster in every cell and shape 3
 * GMEM-faster in every cell, so the sign follows some *feature*, while the missing
 * term has so far only been pinned as a magnitude.  That magnitude is suspiciously
 * clean: the map's deficit for shape 2 is exactly 10 model-bytes per pixel at every
 * size and every draw count, which is the estimator's own draw-term asymmetry
 * (total_draw_call_bandwidth goes to SYSMEM whole and to GMEM at one tenth,
 * tu_autotune.cc:1156-1178) rather than a traffic figure the GMEM side omits.  A
 * term keyed on the wrong feature would be a rule shaped like the probe, so the
 * features are separated here - same fragment work, same colour CLEAR/STORE:
 *   0  as measured so far: colour + depth, depth test and write on, no blend
 *      (pipe_forward).  SYSMEM is faster in every mapped cell.
 *   1  the same pass with the depth test and write *off*, the attachment still
 *      present, cleared and stored.  If the sign flips, the SYSMEM advantage
 *      belongs to the depth test, not to the second attachment.
 *   2  colour + depth as in 0 but with blending *on* (blend_fs, constant alpha
 *      0.5): whether the read-modify-write saving that makes shape 3 prefer GMEM
 *      survives a live depth test.
 *   3  colour only, no depth attachment, test and write off: the null case, which
 *      differs from 1 in nothing but the presence of the depth attachment.
 *   4  depth test on, depth write *off*, blending on: the case the estimator's
 *      10x discount of draw traffic in GMEM is supposed to be for - nothing
 *      rejects, so every sample of every draw reads and writes the colour buffer.
 *   5  depth test on, depth write off, no blend: same surviving overdraw as 4
 *      without the read-modify-write, so the two separate "many samples per pixel"
 *      from "those samples read what is already there".
 * The depth format in VkPipelineRenderingCreateInfo has to match the render pass,
 * so 3 needs its own pipeline; 1 and 2 keep the attachment and so keep 0's pass.
 *
 * Shapes are not comparable to each other in absolute ns - different GPU work. The
 * comparison is always default against prefer_sysmem against prefer_gmem *within*
 * one shape, which is what says whether the estimator moves in the right direction.
 *
 * RP_DRAWS_LIST overrides the draw count per pass ("12,8,12,4,1"), which is what
 * makes a per-renderpass attribution possible at all: TU_AUTOTUNE_FLAGS=big_gmem
 * selects renderpasses by drawcall_count >= 10 (tu_autotune.cc:1882) and forces
 * GMEM for those alone, so with distinguishable counts the difference against the
 * default is the price of the mode for that subset of passes rather than for the
 * whole environment.
 *
 * RP_CHECK=1 reads the attachments the last cycle wrote back into a buffer and
 * prints a hash of each. A driver change that only moves *when* state is loaded
 * - TU_DEBUG=hoist_draw_state is one - may not change *what* is drawn, so the
 * hashes have to be identical for every arm of such an A/B: the pixel-exactness
 * gate that a gpu_ns median cannot provide. Opt-in, because the copies need
 * VK_IMAGE_USAGE_TRANSFER_SRC_BIT on the colour images and usage flags are an
 * input to the mode decision; a checking run is therefore not a timing run.
 *
 * RD-derived statements are packet evidence only; timing statements are GPU/CPU
 * ns medians only (docs/a740-packet-count-evidence.md). One GPU workload at a
 * time - do not run CTS or a game alongside this.
 *
 *   RP_W=1600 RP_H=900 RP_CYCLES=24 a740-rp-bench
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <vulkan/vulkan.h>

#include "a740-rp-blend-frag-spv.h"
#include "a740-rp-gbuf-frag-spv.h"
#include "a740-rp-light-frag-spv.h"
#include "a740-rp-null-frag-spv.h"
#include "a740-rp-tonemap-frag-spv.h"
#include "a740-rp-vert-spv.h"
#include "a740-rp-vert-vary-spv.h"
#include "a740-rp-mesh-vert-spv.h"
#include "a740-rp-mesh-vert-vary-spv.h"
#include "a740-rp-mesh-vert-heavy-spv.h"

#define CHECK(x)                                                             \
   do {                                                                      \
      VkResult r_ = (x);                                                     \
      if (r_ != VK_SUCCESS) {                                                \
         fprintf(stderr, "FATAL %s:%d %s -> %d\n", __FILE__, __LINE__, #x,   \
                 (int) r_);                                                  \
         exit(1);                                                            \
      }                                                                      \
   } while (0)

/* Long enough for the profiled autotuner's own time constants to elapse: the lock in
 * profiled_algo::update() needs 15 samples per mode and 30 s with the same mode winning,
 * and this vehicle runs ~3000 cycles/s, so a lock cannot be observed below ~10^5 cycles.
 * Raising the cap changes nothing that is recorded, so PROBE_REV stays 3 and short runs
 * continue the same series; only the per-cycle dump grows (~200 bytes per cycle - write
 * long runs to tmpfs, not to the card).
 */
#define MAX_CYCLES 262144u
#define DEPTH_FMT VK_FORMAT_D32_SFLOAT
#define COLOR_FMT VK_FORMAT_R8G8B8A8_UNORM
#define NUM_GBUF 4u
/* sampler2D tex[5] in a740-rp-light-frag / a740-rp-tonemap-frag:
 * 0..3 the G-buffer, 4 the lighting result. The shadow map is not in the set:
 * an image written as a depth attachment sits in
 * VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, and switching it to
 * SHADER_READ_ONLY_OPTIMAL to sample it would force a layout ping-pong every
 * cycle for no measurement benefit.
 */
#define NUM_TEX 5u
#define PASSES_PER_CYCLE 5u
/* What the recorded command stream looks like, so a log says which contract it
 * belongs to: 1 = original (2026-12-01); 2 = the shadow passes test depth (with
 * depthTestEnable = VK_FALSE they were never considered for LRZ, tu_lrz.cc:1321)
 * and the lighting pass no longer writes a read-only depth attachment.  GPU time
 * moved with the change - case 0 went from 744 us to 861-868 us at
 * 1600x900/24 cycles - so the revisions are separate data sets and a number from
 * one must not be compared against a number from the other.  3 = adds RP_SHAPE and
 *   RP_DRAWS_LIST; shape 0 records the same command stream as revision 2, so its
 *   numbers continue the rev-2 series rather than starting a third one (checked:
 *   1600x900/8 draws/24 cycles lands in the rev-2 band of 860-870 us).  4 = adds
 *   RP_PIPE, which only changes shape 2; with RP_PIPE unset every shape records
 *   what revision 3 recorded.  5 = adds RP_AREA, which only fires on a pass that
 *   clears a depth attachment; with RP_AREA unset every shape records what
 *   revision 4 recorded, so those numbers continue the rev-4 series.
 */
#define PROBE_REV 5
#define MAX2_(a, b) ((a) > (b) ? (a) : (b))

struct Env {
   uint32_t w, h, draws, cycles;
   int vary;
   /* See the RP_LRZ_CASE block in the header comment. */
   int lrz_case;
   /* See the RP_SHAPE block in the header comment. */
   int shape;
   /* See the RP_PIPE block in the header comment: shape 2's pipeline variant. */
   int pipe;
   /* See the RP_AREA block in the header comment: 1 shrinks the renderArea of
    * every pass that clears a depth attachment by one pixel in height. */
   int area;
   /* See the RP_COVER_H block in the header comment: the scissor height, in
    * pixels, of every draw.  0 means the whole render area. */
   int cover_h;
   /* Bisect knob: 0 creates neither the static texture nor the set that points at
    * it and records no setup transition, so shape 0 then records exactly the
    * command stream probe_rev 2 recorded.  Only meaningful with RP_SHAPE=0, which
    * is the shape that does not read the texture.
    */
   int src;
   /* RP_DRAWS_LIST: per-pass draw counts, empty means "RP_DRAWS everywhere". */
   uint32_t pass_draws[8];
   uint32_t n_pass_draws;
   /* Shape 4's vertex count (RP_VERTS, see the RP_SHAPE block): the workload of a
    * pass whose vertex stage, not its raster, is the thing being measured.
    */
   uint32_t verts;
   /* Shape 4 only: use the heavy vertex stage, whose extra 256 fmas calibrate how
    * much gpu_ns can see per unit of vertex work (see a740-rp-mesh-vert-heavy.glsl).
    */
   int mesh_heavy;
   /* Shape 5 only (RP_HASHES): how many cells of the many-hash grid to record per
    * cycle, 1..MAX_MANY, default all of them.  One cell is one renderpass identity
    * to the autotuner, so this is the number of rp_history entries the tuner holds
    * and the number of mode decisions a frame makes (see the shape 5 block).
    */
   uint32_t hashes;
   /* RP_CHECK: hash the attachments after the timing loop. See the RP_CHECK block
    * in the header comment. Shape 0 only - that is the shape whose pass chain
    * writes all of them. */
   int check;
};

/* Shape 5's grid: cells of (area, draw count) that the tuner sees as distinct
 * renderpasses, chosen so the tile count spans 1..14 and each cell is one the
 * forced-mode map of scripts/rp-mode-map.sh measured, which is what makes a
 * decision here comparable to a measured optimum.  Kind alternates with (area +
 * draw index) so that every area contains both a depth-tested pass, where the map
 * says SYSMEM wins, and a blended one, where it says GMEM wins; nothing about the
 * pass kind is confounded with the area.
 */
#define MAX_MANY 16
static const uint32_t many_area[4][2] = {
   { 640, 512 }, { 1280, 720 }, { 1600, 900 }, { 1920, 1080 }
};
static const uint32_t many_draws[4] = { 4, 8, 16, 32 };

static void
many_cell(uint32_t i, uint32_t *w, uint32_t *h, uint32_t *draws, int *blend)
{
   const uint32_t a = i / 4u, d = i % 4u;
   *w = many_area[a][0];
   *h = many_area[a][1];
   *draws = many_draws[d];
   *blend = (a + d) % 2u;
}

struct Ctx {
   uint32_t w, h;
   /* RP_AREA, read from the environment once: how many pixels to take off the
    * renderArea height of a pass that clears a depth attachment.  0 keeps every
    * command stream exactly as it was. */
   uint32_t area_shrink_h;
   /* RP_COVER_H: the height in pixels of the scissor every draw gets, so a pass'
    * draws cover cover_h/w of the render area instead of all of it.  The geometry
    * stays full-screen, which is what makes this the sprite/particle shape: the
    * rasteriser clips the coverage, the driver still sees the same draws, and the
    * samples a pass earns fall below pixels * drawcall_count - the one case the
    * estimator's measured counter shows and a computed estimate has to not assume.
    * 0 keeps every command stream exactly as it was. */
   uint32_t cover_h;
   VkInstance inst;
   VkPhysicalDevice pd;
   VkDevice dev;
   VkQueue queue;
   uint32_t qf;
   uint32_t host_mem, device_mem;
   uint32_t ubo_align;
   float ts_period;
   bool timestamps;
   VkCommandPool pool;
   VkCommandBuffer cb;
   /* RP_SECONDARY=1: the cycle's passes go here, and c.cb executes them.  NULL
    * otherwise, which is what the cycle loop tests. */
   VkCommandBuffer cb_sec;
   VkQueryPool query;
   uint32_t alloc_count;

   VkSampler sampler;
   VkBuffer ubo;
   VkDeviceMemory ubo_mem;
   VkDescriptorSetLayout dsl;
   VkDescriptorPool dpool;
   VkDescriptorSet ds;

   /* shadow is written as a depth attachment and later sampled; maindepth is the
    * G-buffer pass's depth buffer and is only ever a depth attachment. They
    * cannot be the same image: once shadow is sampled it has to sit in
    * VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, and a depth attachment may not be
    * written in that layout (VUID-VkRenderingAttachmentInfo-imageLayout).
    */
   VkImage shadow, maindepth, gbuf[NUM_GBUF], light, tonemap;
   VkDeviceMemory shadow_mem, maindepth_mem, gbuf_mem[NUM_GBUF], light_mem,
       tonemap_mem;
   VkImageView shadow_view, maindepth_view, gbuf_view[NUM_GBUF], light_view,
       tonemap_view;

   /* The shape-1/2 sampled reads go here: one texture transitioned to
    * SHADER_READ_ONLY_OPTIMAL once at setup and never written again, so a cycle
    * in those shapes samples nothing it wrote itself.  See RP_SHAPE.
    */
   VkImage src;
   VkDeviceMemory src_mem;
   VkImageView src_view;
   VkDescriptorSet ds_static;

   /* Shape 5's attachments (see RP_SHAPE and many_cell()): one colour image per
    * cell plus a depth image for the cells whose pass is depth-tested.  They are
    * separate allocations because that is what makes them separate renderpasses:
    * tu_autotune::rp_key hashes each attachment's image id along with the
    * framebuffer extent and the load/store flags (tu_autotune.cc:826-880), so N
    * distinct image ids are N distinct histories while one dynamic-rendering
    * description is reused.  Sharing a depth image between cells would collapse
    * histories that are meant to be decided on their own.
    */
   VkImage many_color[MAX_MANY], many_depth[MAX_MANY];
   VkDeviceMemory many_color_mem[MAX_MANY], many_depth_mem[MAX_MANY];
   VkImageView many_color_view[MAX_MANY], many_depth_view[MAX_MANY];
   uint32_t n_many;

   VkPipelineLayout layout;
   VkPipeline pipe_shadow, pipe_shadow_null, pipe_shadow_greater, pipe_gbuf,
       pipe_light, pipe_tonemap, pipe_forward, pipe_blend, pipe_mesh,
       pipe_forward_notest, pipe_forward_blend, pipe_forward_nodepth,
       pipe_nowrite_blend, pipe_nowrite;
};

/* CPU ns accumulated inside the four driver entry points this probe is about,
 * reset per cycle. They are timed separately because the audit findings sit in
 * different ones: PS-1 is vkCmdBeginRendering, PS-3/PS-6 are vkCmdEndRendering,
 * PS-5 is vkCmdBindDescriptorSets. Barriers are timed too so that their cost
 * cannot be mistaken for any of the three.
 */
struct Timing {
   uint64_t begin;
   uint64_t end;
   uint64_t bind;
   uint64_t barrier;
   /* Single-call maxima: an outlier is only interpretable if it is attributed to
    * one call rather than to a cycle total.
    */
   uint64_t max_begin;
   uint64_t max_end;
   uint64_t max_bind;
};

static struct Timing t_acc;

static uint64_t
now_ns(void)
{
   struct timespec ts;
   clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
   return (uint64_t) ts.tv_sec * 1000000000ull + (uint64_t) ts.tv_nsec;
}

static void
acc_begin(VkCommandBuffer cb, const VkRenderingInfo *ri)
{
   uint64_t t0 = now_ns();
   vkCmdBeginRendering(cb, ri);
   uint64_t d = now_ns() - t0;
   t_acc.begin += d;
   t_acc.max_begin = MAX2_(t_acc.max_begin, d);
}

static void
acc_end(VkCommandBuffer cb)
{
   uint64_t t0 = now_ns();
   vkCmdEndRendering(cb);
   uint64_t d = now_ns() - t0;
   t_acc.end += d;
   t_acc.max_end = MAX2_(t_acc.max_end, d);
}

static void
acc_bind(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipelineLayout layout,
         uint32_t first, uint32_t count, const VkDescriptorSet *sets,
         uint32_t ndyn, const uint32_t *dyn)
{
   uint64_t t0 = now_ns();
   vkCmdBindDescriptorSets(cb, bp, layout, first, count, sets, ndyn, dyn);
   uint64_t d = now_ns() - t0;
   t_acc.bind += d;
   t_acc.max_bind = MAX2_(t_acc.max_bind, d);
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
   return sorted[(uint64_t) (n - 1) * pct / 100u];
}

/* kB. Long-run RSS growth is the only application-visible sign of the autotune
 * suballocator BO churn (PS-3) and of arena growth for identical draw states
 * (PS-7).
 */
static uint64_t
rss_kb(void)
{
   FILE *f = fopen("/proc/self/status", "r");
   if (!f)
      return 0;
   char line[256];
   uint64_t kb = 0;
   while (fgets(line, sizeof(line), f)) {
      if (!strncmp(line, "VmRSS:", 6)) {
         sscanf(line + 6, "%" SCNu64, &kb);
         break;
      }
   }
   fclose(f);
   return kb;
}

static uint32_t
env_u32(const char *name, uint32_t dflt)
{
   const char *v = getenv(name);
   if (!v || !*v)
      return dflt;
   unsigned long x = strtoul(v, NULL, 10);
   return x ? (uint32_t) x : dflt;
}

/* RP_SIMULT_USE picks the usage flags the probe records with, and how many of
 * its command buffers carry VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT:
 *
 *   0  no command buffer carries the flag.
 *   1  every command buffer carries it, which is what the visibility-stream
 *      census ran (results/vis-pool-census-p78.log).  Note what it also does:
 *      a buffer with the flag never reaches the autotuner's mode dispatch
 *      (tu_autotune.cc:2305 returns SYSMEM before it), so on a shape that bins
 *      the flag removes the binning - the visibility stream then measures
 *      absent and the patchpoint pool is never reached (results/simult-use-mode-p78.log
 *      prices that switch at +24.58% of a shape-5 frame).
 *   2  only the primary carries it, and the cycle's passes are recorded in a
 *      plain secondary (RP_SECONDARY=1).  The secondary keeps the mode decision,
 *      so the passes bin, and the primary's vsc_size and vis-stream patchpoints
 *      are inherited from it (tu_cmd_buffer.cc:6878).  That is the combination
 *      the census could not produce: a binned render pass inside a
 *      simultaneous-use submission, which is what sends
 *      resolve_vis_stream_patchpoints through get_vis_stream_patchpoint_cs and
 *      dev->vis_stream_suballocator (tu_queue.cc:101-158, :236-262).
 *
 * The cycle loop waits the queue before resetting, so re-recording one buffer
 * stays legal with any of these.
 */
static VkCommandBufferUsageFlags
cb_begin_flags(void)
{
   return env_u32("RP_SIMULT_USE", 0) != 0
      ? VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT : 0;
}

/* The flags of the cycle's secondary, for RP_SECONDARY=1.  RP_SIMULT_USE=1 flags
 * it too (and then it does not bin); RP_SIMULT_USE=2 leaves it plain, which is
 * the arm that bins inside a flagged primary. */
static VkCommandBufferUsageFlags
sec_begin_flags(void)
{
   return env_u32("RP_SIMULT_USE", 0) == 1
      ? VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT : 0;
}

/* RP_SECONDARY=1 records each cycle's passes into a secondary command buffer and
 * has the primary execute it.  Alone it only changes how the command stream is
 * assembled; combined with RP_SIMULT_USE=2 it is the route described above. */
static int
secondary_mode(void)
{
   return (int) env_u32("RP_SECONDARY", 0) ? 1 : 0;
}

/* Draws for pass index `pass`: RP_DRAWS_LIST where given (repeating its last
 * entry), RP_DRAWS otherwise.  Distinguishable counts per pass are what let
 * TU_AUTOTUNE_FLAGS=big_gmem (drawcall_count >= 10) move a subset of the passes
 * and nothing else, which is the only way to price one renderpass's mode.
 */
static uint32_t
draws_of_pass(const struct Env *e, uint32_t pass)
{
   if (e->n_pass_draws == 0)
      return e->draws;
   return e->pass_draws[pass < e->n_pass_draws ? pass : e->n_pass_draws - 1];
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
make_image_sized(struct Ctx *c, uint32_t w, uint32_t h, VkFormat format,
                 VkImageUsageFlags usage, VkImageAspectFlags aspect,
                 VkImage *image, VkDeviceMemory *mem, VkImageView *view)
{
   VkImageCreateInfo ii = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = format,
      .extent = { w, h, 1 },
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = usage,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   };
   CHECK(vkCreateImage(c->dev, &ii, NULL, image));

   VkMemoryRequirements req;
   vkGetImageMemoryRequirements(c->dev, *image, &req);
   CHECK(vkAllocateMemory(c->dev, &(VkMemoryAllocateInfo) {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = req.size,
      .memoryTypeIndex = c->device_mem,
   }, NULL, mem));
   c->alloc_count++;
   CHECK(vkBindImageMemory(c->dev, *image, *mem, 0));

   VkImageViewCreateInfo vi = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .image = *image,
      .viewType = VK_IMAGE_VIEW_TYPE_2D,
      .format = format,
      .subresourceRange = { aspect, 0, 1, 0, 1 },
   };
   CHECK(vkCreateImageView(c->dev, &vi, NULL, view));
}

/* Every image the other shapes use is the size of the frame, so this is the
 * common case spelled once; only shape 5's grid needs another extent per image.
 */
static void
make_image(struct Ctx *c, VkFormat format, VkImageUsageFlags usage,
           VkImageAspectFlags aspect, VkImage *image, VkDeviceMemory *mem,
           VkImageView *view)
{
   make_image_sized(c, c->w, c->h, format, usage, aspect, image, mem, view);
}

static void
transition(struct Ctx *c, VkImage image, VkImageAspectFlags aspect,
           VkImageLayout from, VkImageLayout to,
           VkPipelineStageFlags src_stage, VkAccessFlags src_access,
           VkPipelineStageFlags dst_stage, VkAccessFlags dst_access)
{
   VkImageMemoryBarrier mb = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
      .srcAccessMask = src_access,
      .dstAccessMask = dst_access,
      .oldLayout = from,
      .newLayout = to,
      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .image = image,
      .subresourceRange = { aspect, 0, 1, 0, 1 },
   };
   uint64_t t0 = now_ns();
   vkCmdPipelineBarrier(c->cb, src_stage, dst_stage, 0, 0, NULL, 0, NULL, 1,
                        &mb);
   t_acc.barrier += now_ns() - t0;
}

/* Same-layout dependency barrier: ordering only, no transition. The layout has
 * to be the image's real one - VK_IMAGE_LAYOUT_UNDEFINED here would discard the
 * attachment contents that the next pass loads.
 */
static void
dep_barrier(struct Ctx *c, VkImage image, VkImageAspectFlags aspect,
            VkImageLayout layout, VkPipelineStageFlags src_stage,
            VkAccessFlags src_access, VkPipelineStageFlags dst_stage,
            VkAccessFlags dst_access)
{
   transition(c, image, aspect, layout, layout, src_stage, src_access, dst_stage,
              dst_access);
}

/* Attachment -> sampled, from the layout the attachment was written in. */
static void
att_to_sampled(struct Ctx *c, VkImage image, VkImageAspectFlags aspect)
{
   if (aspect == VK_IMAGE_ASPECT_DEPTH_BIT)
      transition(c, image, aspect,
                 VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                 VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
                 VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                 VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                 VK_ACCESS_SHADER_READ_BIT);
   else
      transition(c, image, aspect, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                 VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                 VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                 VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                 VK_ACCESS_SHADER_READ_BIT);
}

/* Sampled -> attachment, the inverse of att_to_sampled. */
static void
sampled_to_att(struct Ctx *c, VkImage image, VkImageAspectFlags aspect)
{
   if (aspect == VK_IMAGE_ASPECT_DEPTH_BIT)
      transition(c, image, aspect, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                 VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                 VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                 VK_ACCESS_SHADER_READ_BIT,
                 VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
                 VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
   else
      transition(c, image, aspect, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                 VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                 VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                 VK_ACCESS_SHADER_READ_BIT,
                 VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                 VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
}

/* RP_CHECK - see the header comment. Hash of a byte range; FNV-1a, so that the
 * value depends on every pixel and a one-bit change moves it. */
static uint64_t
fnv1a64(const void *data, size_t size)
{
   const uint8_t *p = data;
   uint64_t h = 1469598103934665603ull;
   for (size_t i = 0; i < size; i++)
      h = (h ^ p[i]) * 1099511628211ull;
   return h;
}

/* RP_CHECK: one attachment into the staging buffer, back to its own layout, and
 * print what it hashed to. `from` is the layout the cycle contract leaves the
 * image in - the sampled ones sit in SHADER_READ_ONLY_OPTIMAL, tonemap in
 * COLOR_ATTACHMENT_OPTIMAL - because a transition out of the wrong layout is
 * undefined and would make the hash meaningless rather than merely different. */
static void
check_image(struct Ctx *c, VkImage image, VkImageLayout from, uint32_t w,
            uint32_t h, VkBuffer buf, void *map, const char *name)
{
   const size_t size = (size_t) w * h * 4u;

   CHECK(vkResetCommandBuffer(c->cb, 0));
   CHECK(vkBeginCommandBuffer(c->cb, &(VkCommandBufferBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
   .flags = cb_begin_flags(),
   }));
   transition(c, image, VK_IMAGE_ASPECT_COLOR_BIT, from,
              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
              VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
   vkCmdCopyImageToBuffer(c->cb, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          buf, 1, &(VkBufferImageCopy) {
                             .imageSubresource = {
                                VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                             .imageExtent = { w, h, 1 },
                          });
   transition(c, image, VK_IMAGE_ASPECT_COLOR_BIT,
              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, from,
              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT,
              VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0);
   CHECK(vkEndCommandBuffer(c->cb));
   CHECK(vkQueueSubmit(c->queue, 1, &(VkSubmitInfo) {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &c->cb,
   }, VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(c->queue));

   const uint32_t *px = map;
   printf("check %-8s hash=%016" PRIx64 " px0=%08x px_mid=%08x px_end=%08x\n",
          name, fnv1a64(map, size), px[0], px[size / 4 / 2], px[size / 4 - 1]);
}

static VkShaderModule
make_shader(struct Ctx *c, const uint32_t *words, size_t size)
{
   VkShaderModuleCreateInfo sci = {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = size,
      .pCode = words,
   };
   VkShaderModule m;
   CHECK(vkCreateShaderModule(c->dev, &sci, NULL, &m));
   return m;
}

/* Pipeline for the dynamic-rendering passes. fs == NULL with color_count == 0
 * is the depth-only case: no fragment stage enters the create, which is exactly
 * what makes nir_opt_varyings_bulk's single-shader branch skip the cross-stage
 * removal (nir_opt_varyings.c:6251-6266).
 */
static VkPipeline
make_pipe(struct Ctx *c, VkShaderModule vs, VkShaderModule fs,
          uint32_t color_count, bool with_depth, bool depth_test,
          bool depth_write, VkCompareOp depth_op, bool blend)
{
   VkFormat formats[NUM_GBUF + 1];
   for (uint32_t i = 0; i < NUM_GBUF + 1; i++)
      formats[i] = COLOR_FMT;

   VkPipelineRenderingCreateInfo pri = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
      .viewMask = 0,
      .colorAttachmentCount = color_count,
      .pColorAttachmentFormats = color_count ? formats : NULL,
      .depthAttachmentFormat = with_depth ? DEPTH_FMT : VK_FORMAT_UNDEFINED,
      .stencilAttachmentFormat = VK_FORMAT_UNDEFINED,
   };

   VkPipelineShaderStageCreateInfo stages[2];
   stages[0] = (VkPipelineShaderStageCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
      .stage = VK_SHADER_STAGE_VERTEX_BIT,
      .module = vs,
      .pName = "main",
   };
   stages[1] = (VkPipelineShaderStageCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
      .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
      .module = fs,
      .pName = "main",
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
      .depthTestEnable = (with_depth && depth_test) ? VK_TRUE : VK_FALSE,
      .depthWriteEnable = (with_depth && depth_write) ? VK_TRUE : VK_FALSE,
      .depthCompareOp = depth_op,
   };
   /* depth_write must be false wherever the pass uses the depth attachment in a
    * read-only layout; the earlier version of this probe wrote from the
    * lighting pass too, which the driver tolerated.  depth_test is the state
    * that decides whether LRZ is considered at all (tu_lrz.cc:1321 returns early
    * when the depth test is disabled), so the RP_LRZ_CASE arms need it on.
    */
   /* One attachment state per colour attachment: attachmentCount and
    * pAttachments have to agree, or the driver reads past the array (it shows up
    * as garbage component_enable in RB_MRT_CONTROL).
    */
   /* `blend` is the shape-3 control: SRC_ALPHA/ONE_MINUS_SRC_ALPHA with the
    * stage's constant alpha 0.5, so every fragment has to read the destination.
    * That is the only work the on-chip buffer can make cheaper (see RP_SHAPE).
    */
   VkPipelineColorBlendAttachmentState blend_att[NUM_GBUF];
   for (uint32_t i = 0; i < NUM_GBUF; i++) {
      blend_att[i] = (VkPipelineColorBlendAttachmentState) {
         .blendEnable = blend ? VK_TRUE : VK_FALSE,
         .srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA,
         .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
         .colorBlendOp = VK_BLEND_OP_ADD,
         .srcAlphaBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA,
         .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
         .alphaBlendOp = VK_BLEND_OP_ADD,
         .colorWriteMask = 0xf,
      };
   }
   VkPipelineColorBlendStateCreateInfo cbs = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
      .logicOpEnable = VK_FALSE,
      .attachmentCount = color_count,
      .pAttachments = blend_att,
   };
   const VkDynamicState dynamic[] = { VK_DYNAMIC_STATE_VIEWPORT,
                                      VK_DYNAMIC_STATE_SCISSOR };
   VkPipelineDynamicStateCreateInfo dsi = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
      .dynamicStateCount = 2,
      .pDynamicStates = dynamic,
   };

   VkGraphicsPipelineCreateInfo pci = {
      .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
      .pNext = &pri,
      .stageCount = fs ? 2 : 1,
      .pStages = stages,
      .pVertexInputState = &vis,
      .pInputAssemblyState = &ias,
      .pViewportState = &vps,
      .pRasterizationState = &ras,
      .pMultisampleState = &mss,
      .pDepthStencilState = &dss,
      .pColorBlendState = &cbs,
      .pDynamicState = &dsi,
      .layout = c->layout,
   };

   VkPipeline pipe;
   CHECK(vkCreateGraphicsPipelines(c->dev, VK_NULL_HANDLE, 1, &pci, NULL,
                                   &pipe));
   return pipe;
}

/* One renderpass. color_views NULL means depth-only. Reads of earlier passes go
 * through sampled descriptors, not input attachments: dynamic rendering has no
 * input attachments (VkPipelineRenderingCreateInfo carries no
 * pInputAttachmentFormats in vulkan_core.h header 341).
 */
static void
begin_pass_sized(struct Ctx *c, uint32_t w, uint32_t h, uint32_t color_count,
           VkImageView *color_views,
           VkAttachmentLoadOp color_load, VkImageView depth_view,
           VkImageLayout depth_layout, VkAttachmentLoadOp depth_load,
           VkAttachmentStoreOp depth_store)
{
   VkRenderingAttachmentInfo col[NUM_GBUF];
   for (uint32_t i = 0; i < color_count; i++) {
      col[i] = (VkRenderingAttachmentInfo) {
         .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
         .imageView = color_views[i],
         .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
         .loadOp = color_load,
         .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
         .clearValue = { .color = { { 0.25f, 0.5f, 0.75f, 1.0f } } },
      };
   }

   VkRenderingAttachmentInfo depth = {
      .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
      .imageView = depth_view,
      .imageLayout = depth_layout,
      .loadOp = depth_load,
      .storeOp = depth_store,
      .clearValue = { .depthStencil = { 1.0f, 0 } },
   };

   VkRenderingInfo ri = {
      .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
      .renderArea = { { 0, 0 }, { w, h } },
      .layerCount = 1,
      .colorAttachmentCount = color_count,
      .pColorAttachments = color_count ? col : NULL,
      .pDepthAttachment = depth_view ? &depth : NULL,
   };

   VkViewport vp = {
      .x = 0,
      .y = 0,
      .width = (float) w,
      .height = (float) h,
      .minDepth = 0.0f,
      .maxDepth = 1.0f,
   };
   VkRect2D scissor = { { 0, 0 }, { w, h } };
   if (c->cover_h)
      scissor.extent.height = c->cover_h;

   /* Only vkCmdBeginRendering is timed; the viewport/scissor are separate
    * commands and their cost is not part of PS-1. */
   acc_begin(c->cb, &ri);
   vkCmdSetViewport(c->cb, 0, 1, &vp);
   vkCmdSetScissor(c->cb, 0, 1, &scissor);
}

/* The frame-sized case, which is every shape but 5: forwarding here keeps the
 * command streams of shapes 0-4 byte-for-byte what they were before the render
 * area became a parameter.
 *
 * RP_AREA is the one exception and it is narrow on purpose: it shortens the
 * renderArea only of a pass that clears a depth attachment, because that is the
 * only pass the driver's "the LRZ clear does not respect the render area" test
 * (tu_lrz.cc:297-314) looks at.  A pass with no depth attachment is not cleared
 * depth, so it must not be shrunk - otherwise the arm changes shape for a reason
 * that has nothing to do with LRZ.
 */
static void
begin_pass(struct Ctx *c, uint32_t color_count, VkImageView *color_views,
           VkAttachmentLoadOp color_load, VkImageView depth_view,
           VkImageLayout depth_layout, VkAttachmentLoadOp depth_load,
           VkAttachmentStoreOp depth_store)
{
   uint32_t h = c->h;
   if (c->area_shrink_h && depth_view && depth_load == VK_ATTACHMENT_LOAD_OP_CLEAR)
      h -= c->area_shrink_h;
   begin_pass_sized(c, c->w, h, color_count, color_views, color_load,
                    depth_view, depth_layout, depth_load, depth_store);
}

static void
end_pass(struct Ctx *c)
{
   acc_end(c->cb);
}

static void
draw_quads(struct Ctx *c, uint32_t n)
{
   for (uint32_t i = 0; i < n; i++) {
      struct {
         float z;
         float color[4];
      } pc;
      /* Same xy, spread z: the draws overlap, which is the condition for LRZ
       * and for a per-tile saving to exist at all.
       */
      pc.z = (float) i / (float) (n + 1u);
      pc.color[0] = 0.2f + 0.1f * (float) (i & 3u);
      pc.color[1] = 0.4f;
      pc.color[2] = 0.6f;
      pc.color[3] = 1.0f;
      vkCmdPushConstants(c->cb, c->layout,
                         VK_SHADER_STAGE_VERTEX_BIT |
                            VK_SHADER_STAGE_FRAGMENT_BIT,
                         0, sizeof(pc), &pc);
      vkCmdDraw(c->cb, 3, 1, 0, 0);
   }
}

/* The draw group of a site that draws once when no list is given.  The reason
 * this is not simply draw_quads(c, 1) is that draw_quads() also writes the push
 * constants, which carry z: with a depth test enabled, giving these draws a
 * different z changes how much of the fragment stage the depth test rejects.
 * Writing draw_quads(c, 1) here cost +12% of gpu_ns on the whole cycle (862 us to
 * 964 us at 1600x900/8 draws, measured against a probe_rev 2 binary in the same
 * process order), which is the whole size of the effects this probe is meant to
 * resolve.  So the default stays the bare draw, and RP_DRAWS_LIST opts in to the
 * push-constant form.
 */
static void
draw_site(struct Ctx *c, const struct Env *e, uint32_t pass)
{
   if (e->n_pass_draws)
      draw_quads(c, draws_of_pass(e, pass));
   else
      vkCmdDraw(c->cb, 3, 1, 0, 0);
}

/* Layout contract. Every attachment starts a cycle in the layout it ends the
 * previous cycle in, so consecutive cycles record the same command stream and a
 * candidate/baseline difference in rp_ns cannot come from layout bookkeeping:
 *
 *   shadow     VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL (never sampled)
 *   maindepth  VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL
 *   gbuf[0..3] VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
 *   light      VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
 *   tonemap    VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
 *
 * Inside a cycle the sampled reads need SHADER_READ_ONLY_OPTIMAL and the
 * read-only depth attachment needs DEPTH_READ_ONLY_OPTIMAL, so each cycle
 * carries the transitions in and back out. Those barriers are recorded, i.e.
 * GPU work inside gpu_ns, identical in every cycle.
 */
static void
record_cycle(struct Ctx *c, const struct Env *e, uint32_t cycle)
{
   /* Only the chain (shape 0) samples a pass's output in a later pass of the same
    * cycle, so only it needs the sampled-layout transitions of the layout
    * contract below.  Shapes 1 and 2 read the static texture instead, which is
    * what lets every attachment stay in its attachment layout for the whole
    * cycle.  See the RP_SHAPE block in the header comment.
    */
   const bool chain = e->shape == 0;
   const VkDescriptorSet set = chain ? c->ds : c->ds_static;

   if (e->shape == 5) {
      /* A frame of RP_HASHES distinct renderpasses - the state an application is
       * actually in, and the one this vehicle could not reach: every other shape
       * reuses its attachments, so the tuner held one history per shape and no
       * question about a *set* of renderpasses was answerable (audit 12.14 "the
       * default flip needs a workload with many distinct renderpass hashes",
       * 12.17 item 3).
       *
       * Cells come from many_cell(): four areas by four draw counts, tile count
       * spanning 1..14, alternating the depth-tested pass (colour+depth cleared and
       * stored - the kind the forced-mode map measures SYSMEM winning) and the
       * blended one (colour loaded - the kind where GMEM wins).  Each cell records
       * what its single-pass equivalent in shape 2 or 3 records, at its own extent,
       * so a decision here can be read against that cell's measured optimum in
       * results/rp-mode-map.log.
       *
       * No barriers between cells: they touch disjoint images, and the only
       * same-image reuse is a blended cell loading what the previous cycle stored,
       * which is exactly what shape 3 already does.
       */
      const uint32_t fwd_offset = 0;
      for (uint32_t i = 0; i < c->n_many; i++) {
         uint32_t w, h, d;
         int blend;
         many_cell(i, &w, &h, &d, &blend);
         if (blend) {
            begin_pass_sized(c, w, h, 1, &c->many_color_view[i],
                             VK_ATTACHMENT_LOAD_OP_LOAD, NULL,
                             VK_IMAGE_LAYOUT_UNDEFINED,
                             VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                             VK_ATTACHMENT_STORE_OP_DONT_CARE);
            vkCmdBindPipeline(c->cb, VK_PIPELINE_BIND_POINT_GRAPHICS,
                              c->pipe_blend);
         } else {
            begin_pass_sized(c, w, h, 1, &c->many_color_view[i],
                             VK_ATTACHMENT_LOAD_OP_CLEAR, c->many_depth_view[i],
                             VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                             VK_ATTACHMENT_LOAD_OP_CLEAR,
                             VK_ATTACHMENT_STORE_OP_STORE);
            vkCmdBindPipeline(c->cb, VK_PIPELINE_BIND_POINT_GRAPHICS,
                              c->pipe_forward);
            acc_bind(c->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, c->layout, 0, 1,
                     &set, 1, &fwd_offset);
         }
         draw_quads(c, d);
         end_pass(c);
      }
      (void) cycle;
      return;
   }

   if (e->shape == 4) {
      /* One depth-only pass over RP_VERTS vertices, nothing sampled, nothing
       * stored but depth.  At about two pixels per triangle the fragment work is a
       * rounding error, so the pass costs vertex work: the difference between two
       * vertex stages shows up in gpu_ns at the rate it really costs per vertex,
       * which is the only way to price claims about the vertex stage on this GPU.
       * The pipeline has no fragment stage, and that absence is the subject: it is
       * the state in which no cross-stage pass can remove dead outputs (audit IR-2,
       * results/ir2-varying-dce-cost.log).
       */
      begin_pass(c, 0, NULL,
                       VK_ATTACHMENT_LOAD_OP_CLEAR, c->shadow_view,
                 VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                 VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE);
      vkCmdBindPipeline(c->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, c->pipe_mesh);
      /* color.w is 0.0 on purpose: the calibration variant multiplies its extra
       * arithmetic by it, so base, vary and heavy draw bit-identical geometry and
       * the only difference between them is what the vertex stage costs.
       */
      struct {
         float z;
         float color[4];
      } pc = { 0.5f, { 0.2f, 0.4f, 0.6f, 0.0f } };
      vkCmdPushConstants(c->cb, c->layout,
                         VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                         0, sizeof(pc), &pc);
      vkCmdDraw(c->cb, e->verts, 1, 0, 0);
      end_pass(c);
      (void) cycle;
      return;
   }

   if (e->shape == 3) {
      /* One blended pass over the colour attachment, loaded rather than cleared:
       * the pass reads what the previous cycle stored and blends RP_DRAWS
       * overlapping full-screen quads into it.  This is the control for the GMEM
       * side of the mode decision: the destination has to live somewhere, and the
       * tiled path claims that keeping it on-chip beats read-modify-write in
       * memory once more than one draw covers a pixel.  Nothing is sampled, no
       * depth, so no LRZ term can explain the result.
       */
      begin_pass(c, 1, &c->tonemap_view, VK_ATTACHMENT_LOAD_OP_LOAD, NULL,
                 VK_IMAGE_LAYOUT_UNDEFINED, VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                 VK_ATTACHMENT_STORE_OP_DONT_CARE);
      vkCmdBindPipeline(c->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, c->pipe_blend);
      draw_quads(c, draws_of_pass(e, 0));
      end_pass(c);
      (void) cycle;
      return;
   }

   if (e->shape == 2) {
      /* One forward pass: colour and depth cleared and stored, overlapping draws
       * with the depth test and the depth write on, and nothing sampled after it.
       * This is the shape where the on-chip buffer is supposed to earn its keep;
       * audit 12.12 measured SYSMEM 30-43% faster here, which is why shape 3
       * exists as a control - and why RP_PIPE exists, to say which feature of this
       * pass the decision actually follows (see the RP_PIPE block above).
       * exists as the case where the on-chip buffer does have a job to do.
       */
      VkPipeline fwd_pipe = c->pipe_forward;
      if (e->pipe == 1)
         fwd_pipe = c->pipe_forward_notest;
      else if (e->pipe == 2)
         fwd_pipe = c->pipe_forward_blend;
      else if (e->pipe == 3)
         fwd_pipe = c->pipe_forward_nodepth;
      else if (e->pipe == 4)
         fwd_pipe = c->pipe_nowrite_blend;
      else if (e->pipe == 5)
         fwd_pipe = c->pipe_nowrite;
      if (e->pipe == 3) {
         /* RP_PIPE=3 drops the depth attachment; that is the whole difference
          * between this variant and RP_PIPE=1, where test and write are off too.
          */
         begin_pass(c, 1, &c->tonemap_view, VK_ATTACHMENT_LOAD_OP_CLEAR, NULL,
                    VK_IMAGE_LAYOUT_UNDEFINED, VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                    VK_ATTACHMENT_STORE_OP_DONT_CARE);
      } else {
         begin_pass(c, 1, &c->tonemap_view,
                          VK_ATTACHMENT_LOAD_OP_CLEAR, c->maindepth_view,
                    VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                    VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE);
      }
      vkCmdBindPipeline(c->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, fwd_pipe);
      uint32_t fwd_offset = 0;
      acc_bind(c->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, c->layout, 0, 1, &set, 1,
               &fwd_offset);
      draw_quads(c, draws_of_pass(e, 0));
      end_pass(c);
      (void) cycle;
      return;
   }

   /* 1. depth-only shadow, no fragment stage in the create. */
   begin_pass(c, 0, NULL,
                    VK_ATTACHMENT_LOAD_OP_CLEAR, c->shadow_view,
              VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
              VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE);
   vkCmdBindPipeline(c->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, c->pipe_shadow);
   if (e->lrz_case == 2) {
      /* Half the draws with LESS, half with GREATER: the second half is the
       * compare-op direction change with a depth write, the second site that
       * invalidates the grid for the whole renderpass.
       */
      draw_quads(c, draws_of_pass(e, 0) / 2u);
      vkCmdBindPipeline(c->cb, VK_PIPELINE_BIND_POINT_GRAPHICS,
                        c->pipe_shadow_greater);
      draw_quads(c, draws_of_pass(e, 0) - draws_of_pass(e, 0) / 2u);
   } else {
      draw_quads(c, draws_of_pass(e, 0));
   }
   end_pass(c);
   /* Pass 2 loads what pass 1 wrote, so this ordering barrier belongs to every
    * shape, not only to the chain: it changes no layout.
    */
   dep_barrier(c, c->shadow, VK_IMAGE_ASPECT_DEPTH_BIT,
               VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
               VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
               VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
               VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
               VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                  VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);

   /* 2. same shadow with an empty fragment stage: the control for IR-1/IR-2. */
   begin_pass(c, 0, NULL,
                    VK_ATTACHMENT_LOAD_OP_CLEAR, c->shadow_view,
              VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
              VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_STORE_OP_STORE);
   vkCmdBindPipeline(c->cb, VK_PIPELINE_BIND_POINT_GRAPHICS,
                     c->pipe_shadow_null);
   draw_quads(c, draws_of_pass(e, 1));
   end_pass(c);

   /* 3. G-buffer: 4 colour attachments, plus maindepth as its depth buffer. */
   begin_pass(c, NUM_GBUF, c->gbuf_view,
                    VK_ATTACHMENT_LOAD_OP_CLEAR, c->maindepth_view,
              VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
              VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE);
   vkCmdBindPipeline(c->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, c->pipe_gbuf);
   draw_quads(c, draws_of_pass(e, 2));
   end_pass(c);
   if (chain) {
      for (uint32_t i = 0; i < NUM_GBUF; i++)
         att_to_sampled(c, c->gbuf[i], VK_IMAGE_ASPECT_COLOR_BIT);
      transition(c, c->maindepth, VK_IMAGE_ASPECT_DEPTH_BIT,
                 VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                 VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL,
                 VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
                 VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                 VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
                 VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT);
   }

   /* 4. lighting: in the chain the depth attachment is read only, which is why
    * its store has to be DONT_CARE; outside it the pass keeps the attachment
    * layout it was written in and may write it.  Four binds each carrying a
    * dynamic offset - the PS-5 path.
    */
   if (!chain) {
      /* Same-layout barrier: pass 4 loads and writes what pass 3 wrote. */
      dep_barrier(c, c->maindepth, VK_IMAGE_ASPECT_DEPTH_BIT,
                  VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                  VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
                  VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                  VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
                  VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                     VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
   }
   begin_pass(c, 1, &c->light_view,
                    VK_ATTACHMENT_LOAD_OP_CLEAR, c->maindepth_view,
              chain ? VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL
                    : VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
              VK_ATTACHMENT_LOAD_OP_LOAD,
              chain ? VK_ATTACHMENT_STORE_OP_DONT_CARE
                    : VK_ATTACHMENT_STORE_OP_STORE);
   vkCmdBindPipeline(c->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, c->pipe_light);
   for (uint32_t i = 0; i < NUM_GBUF; i++) {
      /* pDynamicOffsets is uint32_t[], not VkDeviceSize. */
      uint32_t offset = i * c->ubo_align;
      acc_bind(c->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, c->layout, 0, 1, &set, 1,
               &offset);
      draw_site(c, e, 3);
   }
   end_pass(c);
   if (chain) {
      att_to_sampled(c, c->light, VK_IMAGE_ASPECT_COLOR_BIT);
      transition(c, c->maindepth, VK_IMAGE_ASPECT_DEPTH_BIT,
                 VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL,
                 VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                 VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
                 VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT,
                 VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
                 VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
   }

   /* 5. tonemap: in the chain it reads the lighting result, no depth attachment
    * at all. This is the pass whose draw states differ from all the others
    * (PS-7). */
   begin_pass(c, 1, &c->tonemap_view,
                    VK_ATTACHMENT_LOAD_OP_CLEAR, NULL, VK_IMAGE_LAYOUT_UNDEFINED,
              VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE);
   vkCmdBindPipeline(c->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, c->pipe_tonemap);
   /* The set has one dynamic binding, so this bind has to carry one offset too
    * (VUID-vkCmdBindDescriptorSets-dynamicOffsetCount, asserted by
    * tu_bind_descriptor_sets). */
   uint32_t last_offset = 0;
   acc_bind(c->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, c->layout, 0, 1, &set, 1,
            &last_offset);
   draw_site(c, e, 4);
   end_pass(c);

   /* Restore the steady state for the next cycle. */
   if (chain) {
      for (uint32_t i = 0; i < NUM_GBUF; i++)
         sampled_to_att(c, c->gbuf[i], VK_IMAGE_ASPECT_COLOR_BIT);
      sampled_to_att(c, c->light, VK_IMAGE_ASPECT_COLOR_BIT);
   }
   (void) cycle;
}

/* median/p5/p95/max of one metric over the cycles, on a copy so the caller keeps
 * its per-cycle order.
 */
/* RP_AREA=1 costs 40.9% of gpu_ns on shape 0 and no difference at all with
 * TU_DEBUG=nolrz, which is the 2x2 attribution the RP_LRZ_CASE header describes:
 * the whole delta is the lost LRZ, not extra loads, stores or a lost row of
 * tiles (results/rp-lrz-area.log).  It also says what the 40% is: not the
 * cross-pass value of the grid, which a clearing pass throws away anyway, but
 * the following pass running with no LRZ at all, so its own 8 overlapping draws
 * reject nothing.
 */
static void
report(const char *name, uint64_t *vals, uint32_t n)
{
   uint64_t *s = malloc(n * sizeof(*s));
   memcpy(s, vals, n * sizeof(*s));
   qsort(s, n, sizeof(*s), cmp_u64);
   printf("%-11s median=%" PRIu64 " p5=%" PRIu64 " p95=%" PRIu64
          " max=%" PRIu64 "\n",
          name, percentile(s, n, 50), percentile(s, n, 5), percentile(s, n, 95),
          s[n - 1]);
   free(s);
}

/* Record one cycle and close whatever command buffers it used.  Without
 * RP_SECONDARY this is exactly the sequence the probe always ran.  With it, the
 * passes go into the secondary and the primary only executes them, which keeps
 * the mode decision (and so the binning) in the secondary while the primary's
 * usage flags decide whether the driver patches the visibility stream on the CPU
 * or on the GPU.  The two timestamp items stay in the primary either way, so
 * gpu_ns keeps the same meaning on both arms. */
static void
record_cycle_closed(struct Ctx *c, const struct Env *e, uint32_t cycle)
{
   if (!c->cb_sec) {
      CHECK(vkBeginCommandBuffer(c->cb, &(VkCommandBufferBeginInfo) {
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = cb_begin_flags(),
      }));
      if (c->timestamps)
         vkCmdWriteTimestamp(c->cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, c->query,
                             0);
      record_cycle(c, e, cycle);
      if (c->timestamps)
         vkCmdWriteTimestamp(c->cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                             c->query, 1);
      CHECK(vkEndCommandBuffer(c->cb));
      return;
   }

   VkCommandBuffer prim = c->cb;
   c->cb = c->cb_sec;
   /* pInheritanceInfo is optional by the spec when the secondary does not
    * continue a render pass, and turnip dereferences it for every secondary
    * anyway (tu_cmd_buffer.cc: tu_BeginCommandBuffer reads
    * pInheritanceInfo->pipelineStatistics right after its NDEBUG-compiled-out
    * assert), so the probe passes one.  That crash is recorded in
    * results/vis-pool-binned-p78.log; it is not what this probe measures. */
   VkCommandBufferInheritanceInfo inh = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO,
      .renderPass = VK_NULL_HANDLE,
      .subpass = 0,
      .occlusionQueryEnable = VK_FALSE,
      .queryFlags = 0,
      .pipelineStatistics = 0,
   };
   CHECK(vkBeginCommandBuffer(c->cb, &(VkCommandBufferBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = sec_begin_flags(),
      .pInheritanceInfo = &inh,
      }));
   record_cycle(c, e, cycle);
   CHECK(vkEndCommandBuffer(c->cb));
   c->cb = prim;

   CHECK(vkBeginCommandBuffer(c->cb, &(VkCommandBufferBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = cb_begin_flags(),
      }));
   if (c->timestamps)
      vkCmdWriteTimestamp(c->cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, c->query, 0);
   vkCmdExecuteCommands(c->cb, 1, &c->cb_sec);
   if (c->timestamps)
      vkCmdWriteTimestamp(c->cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                          c->query, 1);
   CHECK(vkEndCommandBuffer(c->cb));
}

int
main(void)
{
   struct Ctx c;
   memset(&c, 0, sizeof(c));

   struct Env e = {
      .w = env_u32("RP_W", 1600),
      .h = env_u32("RP_H", 900),
      .draws = env_u32("RP_DRAWS", 8),
      .cycles = env_u32("RP_CYCLES", 24),
      .vary = (int) env_u32("RP_VARY", 0),
      .lrz_case = (int) env_u32("RP_LRZ_CASE", 0),
      .shape = (int) env_u32("RP_SHAPE", 0),
      .pipe = (int) env_u32("RP_PIPE", 0),
      .area = (int) env_u32("RP_AREA", 0),
      .cover_h = (int) env_u32("RP_COVER_H", 0),
      .src = (int) env_u32("RP_SRC", 1),
      .verts = env_u32("RP_VERTS", 786432),
      .mesh_heavy = (int) env_u32("RP_MESH_HEAVY", 0),
      .hashes = env_u32("RP_HASHES", MAX_MANY),
      .check = (int) env_u32("RP_CHECK", 0),
   };
   if (e.cycles > MAX_CYCLES)
      e.cycles = MAX_CYCLES;
   /* Out of range is an error, not a silent fall back to 0: a shape that is
    * quietly replaced by another one still prints a plausible gpu_ns, which is
    * exactly how a measurement becomes wrong without looking wrong.
    */
   if (e.shape < 0 || e.shape > 5) {
      fprintf(stderr,
              "RP_SHAPE=%d is not implemented by this probe (0..5, see the header)\n",
              e.shape);
      return 1;
   }
   if (e.hashes < 1 || e.hashes > MAX_MANY) {
      fprintf(stderr, "RP_HASHES=%u is out of range 1..%d\n", e.hashes, MAX_MANY);
      return 1;
   }
   {
      const char *l = getenv("RP_DRAWS_LIST");
      while (l && *l && e.n_pass_draws < 8) {
         char *end;
         unsigned long v = strtoul(l, &end, 10);
         if (end == l)
            break;
         e.pass_draws[e.n_pass_draws++] = v ? (uint32_t) v : e.draws;
         l = end;
         while (*l == ',' || *l == ' ')
            l++;
      }
   }
   /* The image and render-area helpers read the extent from the context. */
   c.w = e.w;
   c.h = e.h;
   c.area_shrink_h = e.area > 0 ? (uint32_t) e.area : 0u;
   if (e.cover_h < 0 || (uint32_t) e.cover_h >= e.h) {
      fprintf(stderr, "RP_COVER_H=%d must be 0 (no scissor) or below RP_H=%u\n",
              e.cover_h, e.h);
      return 1;
   }
   c.cover_h = e.cover_h > 0 ? (uint32_t) e.cover_h : 0u;
   if (c.area_shrink_h >= e.h) {
      fprintf(stderr, "RP_AREA=%d must be smaller than RP_H=%u\n", e.area, e.h);
      return 1;
   }

   VkApplicationInfo ai = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "a740-rp-bench",
      .apiVersion = VK_API_VERSION_1_3,
   };
   CHECK(vkCreateInstance(&(VkInstanceCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .pApplicationInfo = &ai,
   }, NULL, &c.inst));

   uint32_t nd = 0;
   CHECK(vkEnumeratePhysicalDevices(c.inst, &nd, NULL));
   if (!nd)
      return 1;
   VkPhysicalDevice *devices = malloc(nd * sizeof(*devices));
   CHECK(vkEnumeratePhysicalDevices(c.inst, &nd, devices));
   c.pd = devices[0];
   free(devices);

   VkPhysicalDeviceProperties props;
   vkGetPhysicalDeviceProperties(c.pd, &props);
   VkPhysicalDeviceMemoryProperties mp;
   vkGetPhysicalDeviceMemoryProperties(c.pd, &mp);
   c.ubo_align = props.limits.minUniformBufferOffsetAlignment
                    ? props.limits.minUniformBufferOffsetAlignment
                    : 256;
   c.ts_period = props.limits.timestampPeriod;
   c.timestamps = c.ts_period > 0.0f;

   c.host_mem = find_mem_type(&mp, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                      VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
   c.device_mem = find_mem_type(&mp, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
   if (c.host_mem == UINT32_MAX || c.device_mem == UINT32_MAX)
      return 1;

   uint32_t nq = 0;
   vkGetPhysicalDeviceQueueFamilyProperties(c.pd, &nq, NULL);
   VkQueueFamilyProperties *qprops = malloc(nq * sizeof(*qprops));
   vkGetPhysicalDeviceQueueFamilyProperties(c.pd, &nq, qprops);
   c.qf = UINT32_MAX;
   for (uint32_t i = 0; i < nq; i++)
      if (qprops[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
         c.qf = i;
         break;
      }
   free(qprops);
   if (c.qf == UINT32_MAX)
      return 1;

   float prio = 1.0f;
   VkDeviceQueueCreateInfo qci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueFamilyIndex = c.qf,
      .queueCount = 1,
      .pQueuePriorities = &prio,
   };
   CHECK(vkCreateDevice(c.pd, &(VkDeviceCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .queueCreateInfoCount = 1,
      .pQueueCreateInfos = &qci,
   }, NULL, &c.dev));
   vkGetDeviceQueue(c.dev, c.qf, 0, &c.queue);

   CHECK(vkCreateCommandPool(c.dev, &(VkCommandPoolCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
      .queueFamilyIndex = c.qf,
   }, NULL, &c.pool));
   CHECK(vkAllocateCommandBuffers(c.dev, &(VkCommandBufferAllocateInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = c.pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   }, &c.cb));

   if (secondary_mode()) {
      CHECK(vkAllocateCommandBuffers(c.dev, &(VkCommandBufferAllocateInfo) {
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
         .commandPool = c.pool,
         .level = VK_COMMAND_BUFFER_LEVEL_SECONDARY,
         .commandBufferCount = 1,
      }, &c.cb_sec));
   }

   if (c.timestamps)
      CHECK(vkCreateQueryPool(c.dev, &(VkQueryPoolCreateInfo) {
         .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
         .queryType = VK_QUERY_TYPE_TIMESTAMP,
         .queryCount = 2,
      }, NULL, &c.query));

   /* shadow is sampled after being written; maindepth is only a depth
    * attachment. See the note on struct Ctx for why they are separate images. */
   const VkImageUsageFlags check_usage =
      e.check ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0u;
   make_image(&c, DEPTH_FMT,
              VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
                 VK_IMAGE_USAGE_SAMPLED_BIT,
              VK_IMAGE_ASPECT_DEPTH_BIT, &c.shadow, &c.shadow_mem,
              &c.shadow_view);
   make_image(&c, DEPTH_FMT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
              VK_IMAGE_ASPECT_DEPTH_BIT, &c.maindepth, &c.maindepth_mem,
              &c.maindepth_view);
   for (uint32_t i = 0; i < NUM_GBUF; i++)
      make_image(&c, COLOR_FMT,
                 VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                    VK_IMAGE_USAGE_SAMPLED_BIT | check_usage,
                 VK_IMAGE_ASPECT_COLOR_BIT, &c.gbuf[i], &c.gbuf_mem[i],
                 &c.gbuf_view[i]);
   make_image(&c, COLOR_FMT,
              VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                 VK_IMAGE_USAGE_SAMPLED_BIT | check_usage,
              VK_IMAGE_ASPECT_COLOR_BIT, &c.light, &c.light_mem,
              &c.light_view);
   make_image(&c, COLOR_FMT,
              VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | check_usage,
              VK_IMAGE_ASPECT_COLOR_BIT, &c.tonemap, &c.tonemap_mem,
              &c.tonemap_view);
   /* The source texture for shapes 1 and 2 (see RP_SHAPE).  Its layout is set
    * once below and it is never written again, so a cycle that reads it is not
    * reading what it wrote.
    */
   if (e.src)
      make_image(&c, COLOR_FMT,
                 VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                    VK_IMAGE_USAGE_SAMPLED_BIT,
                 VK_IMAGE_ASPECT_COLOR_BIT, &c.src, &c.src_mem, &c.src_view);

   /* Shape 5's grid (see RP_SHAPE): the attachments that make each cell a
    * distinct renderpass to the autotuner.  Allocated per cell and never shared,
    * and only for shape 5, so the allocation count of the other shapes - which is
    * itself something earlier measurements read - does not move.
    */
   c.n_many = e.shape == 5 ? e.hashes : 0u;
   for (uint32_t i = 0; i < c.n_many; i++) {
      uint32_t w, h, d;
      int blend;
      many_cell(i, &w, &h, &d, &blend);
      make_image_sized(&c, w, h, COLOR_FMT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                       VK_IMAGE_ASPECT_COLOR_BIT, &c.many_color[i],
                       &c.many_color_mem[i], &c.many_color_view[i]);
      if (!blend) {
         make_image_sized(&c, w, h, DEPTH_FMT,
                          VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                          VK_IMAGE_ASPECT_DEPTH_BIT, &c.many_depth[i],
                          &c.many_depth_mem[i], &c.many_depth_view[i]);
      }
   }

   CHECK(vkCreateSampler(c.dev, &(VkSamplerCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
      .magFilter = VK_FILTER_NEAREST,
      .minFilter = VK_FILTER_NEAREST,
      .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
      .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
      .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
   }, NULL, &c.sampler));

   /* The uniform buffer is bound with a dynamic offset, so it needs one
    * minUniformBufferOffsetAlignment-sized slot per bind.
    */
   VkDeviceSize slot = c.ubo_align;
   VkDeviceSize ubo_size = slot * NUM_GBUF;
   CHECK(vkCreateBuffer(c.dev, &(VkBufferCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = ubo_size,
      .usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
   }, NULL, &c.ubo));
   VkMemoryRequirements ubo_req;
   vkGetBufferMemoryRequirements(c.dev, c.ubo, &ubo_req);
   CHECK(vkAllocateMemory(c.dev, &(VkMemoryAllocateInfo) {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = ubo_req.size,
      .memoryTypeIndex = c.host_mem,
   }, NULL, &c.ubo_mem));
   c.alloc_count++;
   CHECK(vkBindBufferMemory(c.dev, c.ubo, c.ubo_mem, 0));
   {
      void *map;
      CHECK(vkMapMemory(c.dev, c.ubo_mem, 0, ubo_size, 0, &map));
      float *f = map;
      for (VkDeviceSize i = 0; i < ubo_size / sizeof(float); i++)
         f[i] = 0.25f + 0.001f * (float) i;
      vkUnmapMemory(c.dev, c.ubo_mem);
   }

   /* The set carries the sampled G-buffer array and a uniform buffer bound with
    * a *dynamic* offset (PS-5).
    */
   VkDescriptorSetLayoutBinding binds[2] = {
      {
         .binding = 0,
         .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
         .descriptorCount = NUM_TEX,
         .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
      },
      {
         .binding = 1,
         /* UNIFORM_BUFFER_DYNAMIC, not UNIFORM_BUFFER: only the _DYNAMIC types
          * consume an entry of pDynamicOffsets, and tu_bind_descriptor_sets()
          * skips a set whose layout has no dynamic bindings
          * (tu_cmd_buffer.cc:4985), which trips
          * assert(dyn_idx == info->dynamicOffsetCount).
          */
         .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,
         .descriptorCount = 1,
         .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
      },
   };
   CHECK(vkCreateDescriptorSetLayout(c.dev, &(VkDescriptorSetLayoutCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
      .bindingCount = 2,
      .pBindings = binds,
   }, NULL, &c.dsl));

   VkPushConstantRange pcr = {
      .stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
      .offset = 0,
      .size = 32,
   };
   CHECK(vkCreatePipelineLayout(c.dev, &(VkPipelineLayoutCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .setLayoutCount = 1,
      .pSetLayouts = &c.dsl,
      .pushConstantRangeCount = 1,
      .pPushConstantRanges = &pcr,
   }, NULL, &c.layout));

   CHECK(vkCreateDescriptorPool(c.dev, &(VkDescriptorPoolCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
      /* Two sets: the chain's (this cycle's outputs) and the static one. */
      .maxSets = 2,
      .poolSizeCount = 2,
      .pPoolSizes = (VkDescriptorPoolSize[]) {
         { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2 * NUM_TEX },
         { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 2 },
      },
   }, NULL, &c.dpool));
   {
      /* pSetLayouts is per set, so the same layout listed twice. */
      VkDescriptorSetLayout layouts[2] = { c.dsl, c.dsl };
      VkDescriptorSet sets[2];
      CHECK(vkAllocateDescriptorSets(c.dev, &(VkDescriptorSetAllocateInfo) {
         .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
         .descriptorPool = c.dpool,
         .descriptorSetCount = 2,
         .pSetLayouts = layouts,
      }, sets));
      c.ds = sets[0];
      /* Without the texture there is one useful set; aliasing keeps every bind of
       * shape 0 identical to the earlier probe.
       */
      c.ds_static = e.src ? sets[1] : sets[0];
   }
   {
      /* tex[0..3] the G-buffer, tex[4] the lighting result. */
      VkDescriptorImageInfo img[NUM_TEX] = {
         { .sampler = c.sampler,
           .imageView = c.gbuf_view[0],
           .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
         { .sampler = c.sampler,
           .imageView = c.gbuf_view[1],
           .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
         { .sampler = c.sampler,
           .imageView = c.gbuf_view[2],
           .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
         { .sampler = c.sampler,
           .imageView = c.gbuf_view[3],
           .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
         { .sampler = c.sampler,
           .imageView = c.light_view,
           .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
      };
      VkDescriptorBufferInfo buf = { .buffer = c.ubo, .offset = 0, .range = 32 };
      VkWriteDescriptorSet writes[2] = {
         {
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = c.ds,
            .dstBinding = 0,
            .descriptorCount = NUM_TEX,
            .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .pImageInfo = img,
         },
         {
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = c.ds,
            .dstBinding = 1,
            .descriptorCount = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,
            .pBufferInfo = &buf,
         },
      };
      vkUpdateDescriptorSets(c.dev, 2, writes, 0, NULL);

      if (!e.src)
         goto skip_static;

      /* The static set: tex[0..4] all the same never-rewritten texture. */
      VkDescriptorImageInfo static_img[NUM_TEX];
      for (uint32_t i = 0; i < NUM_TEX; i++)
         static_img[i] = (VkDescriptorImageInfo) {
            .sampler = c.sampler,
            .imageView = c.src_view,
            .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
         };
      VkWriteDescriptorSet static_writes[2] = {
         {
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = c.ds_static,
            .dstBinding = 0,
            .descriptorCount = NUM_TEX,
            .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .pImageInfo = static_img,
         },
         {
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = c.ds_static,
            .dstBinding = 1,
            .descriptorCount = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,
            .pBufferInfo = &buf,
         },
      };
      vkUpdateDescriptorSets(c.dev, 2, static_writes, 0, NULL);
   }

   /* One-off command buffer that only moves the static texture out of
    * UNDEFINED; outside the cycles, so it is not part of any measured cycle.
    */
   CHECK(vkBeginCommandBuffer(c.cb, &(VkCommandBufferBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
   .flags = cb_begin_flags(),
   }));
   transition(&c, c.src, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
              VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0,
              VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
   CHECK(vkEndCommandBuffer(c.cb));
   CHECK(vkQueueSubmit(c.queue, 1, &(VkSubmitInfo) {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &c.cb,
   }, VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(c.queue));
skip_static:

   VkShaderModule vs = make_shader(&c, e.vary ? a740_rp_vert_vary_spv
                                              : a740_rp_vert_spv,
                                   e.vary ? sizeof(a740_rp_vert_vary_spv)
                                          : sizeof(a740_rp_vert_spv));
   VkShaderModule null_fs =
      make_shader(&c, a740_rp_null_frag_spv, sizeof(a740_rp_null_frag_spv));
   /* Shape 4's vertex stage (see RP_SHAPE): the same push-constant interface as
    * `vs`, but it places one small triangle per three vertices instead of one
    * full-screen quad, so the pass costs vertex work rather than raster.  Three
    * variants: the base one, one that also writes four outputs nothing can read
    * (what audit IR-2 is about), and one with 256 extra fmas that calibrates how
    * much of gpu_ns a vertex-stage instruction is worth at all.
    */
   const uint32_t *mesh_spv = e.mesh_heavy ? a740_rp_mesh_vert_heavy_spv
                            : e.vary       ? a740_rp_mesh_vert_vary_spv
                                           : a740_rp_mesh_vert_spv;
   size_t mesh_len = e.mesh_heavy ? sizeof(a740_rp_mesh_vert_heavy_spv)
                       : e.vary   ? sizeof(a740_rp_mesh_vert_vary_spv)
                                  : sizeof(a740_rp_mesh_vert_spv);
   VkShaderModule mesh_vs = make_shader(&c, mesh_spv, mesh_len);
   VkShaderModule gbuf_fs =
      make_shader(&c, a740_rp_gbuf_frag_spv, sizeof(a740_rp_gbuf_frag_spv));
   VkShaderModule light_fs =
      make_shader(&c, a740_rp_light_frag_spv, sizeof(a740_rp_light_frag_spv));
   VkShaderModule tonemap_fs = make_shader(
      &c, a740_rp_tonemap_frag_spv, sizeof(a740_rp_tonemap_frag_spv));
   VkShaderModule blend_fs =
      make_shader(&c, a740_rp_blend_frag_spv, sizeof(a740_rp_blend_frag_spv));

   /* RP_LRZ_CASE 1 makes the shadow pass write depth with ALWAYS, one of the two
    * states that make tu_lrz_invalidate() drop the grid for the whole renderpass
    * (tu_lrz.cc:1419 in the audit tree); RP_LRZ_CASE 2 keeps LESS for half the
    * draws and switches to GREATER for the rest, the other site (:1462).  All
    * three arms enable the depth test, because that is the state that decides
    * whether LRZ is considered at all (:1321), so the compare op is the only
    * difference between them.
    */
   VkCompareOp shadow_op = e.lrz_case == 1 ? VK_COMPARE_OP_ALWAYS
                                           : VK_COMPARE_OP_LESS;
   c.pipe_shadow =
      make_pipe(&c, vs, NULL, 0, true, true, true, shadow_op, false);
   c.pipe_shadow_greater =
      make_pipe(&c, vs, NULL, 0, true, true, true, VK_COMPARE_OP_GREATER, false);
   c.pipe_shadow_null =
      make_pipe(&c, vs, null_fs, 0, true, true, true, VK_COMPARE_OP_LESS, false);
   c.pipe_gbuf =
      make_pipe(&c, vs, gbuf_fs, NUM_GBUF, true, true, true, VK_COMPARE_OP_LESS, false);
   c.pipe_light =
      make_pipe(&c, vs, light_fs, 1, true, true, false, VK_COMPARE_OP_LESS, false);
   c.pipe_tonemap =
      make_pipe(&c, vs, tonemap_fs, 1, false, false, false, VK_COMPARE_OP_LESS, false);
   /* Shape 2: the lighting fragment stage over one colour attachment with the
    * depth test *and* the depth write on, i.e. a forward pass with a live LRZ
    * rather than a deferred one.
    */
   c.pipe_forward =
      make_pipe(&c, vs, light_fs, 1, true, true, true, VK_COMPARE_OP_LESS, false);
   /* Shape 3: constant fractional colour, blending on, no depth at all, so the
    * only thing the draws cost is the read-modify-write of the attachment.
    */
   c.pipe_blend =
      make_pipe(&c, vs, blend_fs, 1, false, false, false, VK_COMPARE_OP_LESS, true);
   /* RP_PIPE variants of shape 2 (see the RP_PIPE block): the same fragment work
    * with one feature of the pass removed or added, so that the sign of the mode
    * decision can be attributed to a feature instead of fitted as a magnitude.
    */
   c.pipe_forward_notest =
      make_pipe(&c, vs, light_fs, 1, true, false, false, VK_COMPARE_OP_LESS, false);
   c.pipe_forward_blend =
      make_pipe(&c, vs, blend_fs, 1, true, true, true, VK_COMPARE_OP_LESS, true);
   c.pipe_forward_nodepth =
      make_pipe(&c, vs, light_fs, 1, false, false, false, VK_COMPARE_OP_LESS, false);
   c.pipe_nowrite_blend =
      make_pipe(&c, vs, blend_fs, 1, true, true, false, VK_COMPARE_OP_LESS, true);
   c.pipe_nowrite =
      make_pipe(&c, vs, light_fs, 1, true, true, false, VK_COMPARE_OP_LESS, false);
   /* Shape 4: depth-only, no fragment stage in the create. That absence is the
    * point - it is the state in which nir_opt_varyings_bulk has no consumer to
    * remove dead outputs for, so whether RP_VARY costs anything here is exactly
    * the question audit IR-2 asks (results/ir2-varying-dce-cost.log).
    */
   c.pipe_mesh =
      make_pipe(&c, mesh_vs, NULL, 0, true, true, true, VK_COMPARE_OP_LESS, false);

   /* Put every image into the steady-state layout the cycle contract expects,
    * once, before any measurement: the images start in UNDEFINED. */
   CHECK(vkBeginCommandBuffer(c.cb, &(VkCommandBufferBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
   .flags = cb_begin_flags(),
   }));
   for (uint32_t i = 0; i < NUM_GBUF; i++)
      transition(&c, c.gbuf[i], VK_IMAGE_ASPECT_COLOR_BIT,
                 VK_IMAGE_LAYOUT_UNDEFINED,
                 VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                 VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0,
                 VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                 VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
   transition(&c, c.light, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
              VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
              VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0,
              VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
              VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
   transition(&c, c.tonemap, VK_IMAGE_ASPECT_COLOR_BIT,
              VK_IMAGE_LAYOUT_UNDEFINED,
              VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
              VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0,
              VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
              VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
   transition(&c, c.shadow, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
              VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
              VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0,
              VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
              VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
   transition(&c, c.maindepth, VK_IMAGE_ASPECT_DEPTH_BIT,
              VK_IMAGE_LAYOUT_UNDEFINED,
              VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
              VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0,
              VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
              VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
   CHECK(vkEndCommandBuffer(c.cb));
   CHECK(vkQueueSubmit(c.queue, 1, &(VkSubmitInfo) {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &c.cb,
   }, VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(c.queue));

   /* Shape 5's cells need the same one-off move out of UNDEFINED - the blended
    * cells LOAD their colour attachment, so its layout has to be real before the
    * first cycle.  A separate command buffer, so the setup stream of every other
    * shape is untouched and its numbers stay comparable to older logs.
    */
   if (c.n_many) {
      CHECK(vkBeginCommandBuffer(c.cb, &(VkCommandBufferBeginInfo) {
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = cb_begin_flags(),
      }));
      for (uint32_t i = 0; i < c.n_many; i++) {
         transition(&c, c.many_color[i], VK_IMAGE_ASPECT_COLOR_BIT,
                    VK_IMAGE_LAYOUT_UNDEFINED,
                    VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0,
                    VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                    VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
         if (c.many_depth[i]) {
            transition(&c, c.many_depth[i], VK_IMAGE_ASPECT_DEPTH_BIT,
                       VK_IMAGE_LAYOUT_UNDEFINED,
                       VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                       VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0,
                       VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
                       VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
         }
      }
      CHECK(vkEndCommandBuffer(c.cb));
      CHECK(vkQueueSubmit(c.queue, 1, &(VkSubmitInfo) {
         .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
         .commandBufferCount = 1,
         .pCommandBuffers = &c.cb,
      }, VK_NULL_HANDLE));
      CHECK(vkQueueWaitIdle(c.queue));
   }

   /* First recording, so nothing cold lands inside the measured window. */
   record_cycle_closed(&c, &e, 0);

   uint64_t *cpu = calloc(e.cycles, sizeof(*cpu));
   uint64_t *gpu = calloc(e.cycles, sizeof(*gpu));
   uint64_t *rec = calloc(e.cycles, sizeof(*rec));
   uint64_t *sync = calloc(e.cycles, sizeof(*sync));
   uint64_t *rss = calloc(e.cycles, sizeof(*rss));
   struct Timing *tm = calloc(e.cycles, sizeof(*tm));
   uint64_t *begin = calloc(e.cycles, sizeof(*begin));
   uint64_t *end = calloc(e.cycles, sizeof(*end));
   uint64_t *bind_ = calloc(e.cycles, sizeof(*bind_));
   uint64_t *barrier = calloc(e.cycles, sizeof(*barrier));

   for (uint32_t i = 0; i < e.cycles; i++) {
      if (c.timestamps)
         vkResetQueryPool(c.dev, c.query, 0, 2);

      CHECK(vkResetCommandBuffer(c.cb, 0));
      if (c.cb_sec)
         CHECK(vkResetCommandBuffer(c.cb_sec, 0));
      memset(&t_acc, 0, sizeof(t_acc));
      uint64_t t0 = now_ns();
      record_cycle_closed(&c, &e, i);
      /* Record-only wall time. The PS items are record-time work, so their share
       * has to be taken of this, not of the submit+wait total below - in a game
       * the queue is not drained after every frame, so most of sync_ns is an
       * artefact of this probe's shape.
       */
      uint64_t t_rec = now_ns();

      CHECK(vkQueueSubmit(c.queue, 1, &(VkSubmitInfo) {
         .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
         .commandBufferCount = 1,
         .pCommandBuffers = &c.cb,
      }, VK_NULL_HANDLE));
      CHECK(vkQueueWaitIdle(c.queue));
      uint64_t t1 = now_ns();

      uint64_t ts[2] = { 0, 0 };
      if (c.timestamps)
         CHECK(vkGetQueryPoolResults(c.dev, c.query, 0, 2, sizeof(ts), ts,
                                     sizeof(uint64_t),
                                     VK_QUERY_RESULT_64_BIT |
                                        VK_QUERY_RESULT_WAIT_BIT));

      cpu[i] = t1 - t0;
      rec[i] = t_rec - t0;
      sync[i] = t1 - t_rec;
      tm[i] = t_acc;
      begin[i] = t_acc.begin;
      end[i] = t_acc.end;
      bind_[i] = t_acc.bind;
      barrier[i] = t_acc.barrier;
      rss[i] = rss_kb();
      if (c.timestamps && ts[1] >= ts[0])
         gpu[i] = (uint64_t) ((double) (ts[1] - ts[0]) * c.ts_period);
   }

   /* The shape decides how much of the cycle there is; report it together with
    * the resulting counts so a log says which command stream it belongs to.
    */
   const uint32_t pass_count = e.shape == 5
                                  ? c.n_many
                                  : (e.shape >= 2 ? 1u : PASSES_PER_CYCLE);
   /* Shapes 3 and 4 bind no descriptor set: shape 3's fragment stage reads
    * nothing and shape 4 has no fragment stage at all.  Shape 5 binds once per
    * depth-tested cell, which is the cells that need the sampled texture.
    */
   uint32_t bind_count = e.shape == 5
                            ? 0u
                            : (e.shape >= 3
                                  ? 0u
                                  : (e.shape == 2 ? 1u : NUM_GBUF + 1u));
   if (e.shape == 5) {
      for (uint32_t i = 0; i < c.n_many; i++) {
         uint32_t w, h, d;
         int blend;
         many_cell(i, &w, &h, &d, &blend);
         bind_count += blend ? 0u : 1u;
      }
   }
   printf("device=%s w=%u h=%u draws=%u cycles=%u vary=%d lrz_case=%d shape=%d "
          "pipe=%d area=%d draws_list=%s timestamps=%d alloc_count=%u "
          "passes_per_cycle=%u binds_per_cycle=%u mesh_verts=%u mesh_heavy=%d "
          "hashes=%u probe_rev=%d\n",
          props.deviceName, e.w, e.h, e.draws, e.cycles, e.vary, e.lrz_case,
          e.shape, e.pipe, e.area,
          getenv("RP_DRAWS_LIST") ? getenv("RP_DRAWS_LIST") : "<none>",
          c.timestamps ? 1 : 0, c.alloc_count, pass_count, bind_count,
          e.shape == 4 ? e.verts : 0u, e.mesh_heavy,
          e.shape == 5 ? e.hashes : 0u, PROBE_REV);

   /* Its own line: the device= line is parsed by scripts, and this is only
    * bookkeeping about how the command buffer was recorded.
    */
   printf("cb_begin_flags=%u simult_use=%d secondary=%d sec_flags=%u\n",
          cb_begin_flags(),
          cb_begin_flags() == VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT,
          secondary_mode(), sec_begin_flags());
   report("cpu_ns", cpu, e.cycles);
   report("record_ns", rec, e.cycles);
   report("sync_ns", sync, e.cycles);
   if (c.timestamps)
      report("gpu_ns", gpu, e.cycles);
   /* Per cycle, 5 renderpasses: */
   report("begin_ns", begin, e.cycles);
   report("end_ns", end, e.cycles);
   /* Per cycle, NUM_GBUF + 1 binds, of which NUM_GBUF carry a dynamic offset: */
   report("bind_ns", bind_, e.cycles);
   /* Per cycle, the layout transitions of the layout contract: */
   report("barrier_ns", barrier, e.cycles);
   printf("rss_kb first=%" PRIu64 " last=%" PRIu64 " per_cycle=%" PRIu64 "\n",
          rss[0], rss[e.cycles - 1],
          e.cycles > 1 ? (rss[e.cycles - 1] - rss[0]) / (e.cycles - 1) : 0);

   for (uint32_t i = 0; i < e.cycles; i++)
      printf("cycle=%u gpu_ns=%" PRIu64 " cpu_ns=%" PRIu64 " record_ns=%" PRIu64
             " sync_ns=%" PRIu64 " begin_ns=%" PRIu64 " end_ns=%" PRIu64
             " bind_ns=%" PRIu64 " barrier_ns=%" PRIu64
             " max_begin_ns=%" PRIu64 " max_end_ns=%" PRIu64
             " max_bind_ns=%" PRIu64 " rss_kb=%" PRIu64 "\n",
             i, gpu[i], cpu[i], rec[i], sync[i], begin[i], end[i], bind_[i],
             barrier[i], tm[i].max_begin, tm[i].max_end, tm[i].max_bind, rss[i]);

   /* The pixel-exactness gate (RP_CHECK, see the header comment): printed after
    * the timings so a checking run's metrics stay comparable to the ones of the
    * run it mirrors. Two arms that differ only in when draw state is loaded must
    * print the same hashes. */
   if (e.check) {
      if (e.shape != 0) {
         printf("check skipped shape=%d (only shape 0 writes every "
                "attachment checked here)\n", e.shape);
      } else {
         const VkDeviceSize bytes = (VkDeviceSize) e.w * e.h * 4u;
         VkBuffer buf;
         VkDeviceMemory buf_mem;
         CHECK(vkCreateBuffer(c.dev, &(VkBufferCreateInfo) {
            .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .size = bytes,
            .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
         }, NULL, &buf));
         VkMemoryRequirements mr;
         vkGetBufferMemoryRequirements(c.dev, buf, &mr);
         CHECK(vkAllocateMemory(c.dev, &(VkMemoryAllocateInfo) {
            .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
            .allocationSize = mr.size,
            .memoryTypeIndex = c.host_mem,
         }, NULL, &buf_mem));
         CHECK(vkBindBufferMemory(c.dev, buf, buf_mem, 0));

         void *map = NULL;
         CHECK(vkMapMemory(c.dev, buf_mem, 0, VK_WHOLE_SIZE, 0, &map));

         for (uint32_t i = 0; i < NUM_GBUF; i++) {
            char name[16];
            snprintf(name, sizeof(name), "gbuf%u", i);
            check_image(&c, c.gbuf[i], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                        e.w, e.h, buf, map, name);
         }
         check_image(&c, c.light, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, e.w,
                     e.h, buf, map, "light");
         check_image(&c, c.tonemap, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                     e.w, e.h, buf, map, "tonemap");
      }
   }
   return 0;
}

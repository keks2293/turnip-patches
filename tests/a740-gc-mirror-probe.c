/*
 * Mirror zero-draw shapes for the generic-clear investigation, A740.
 *
 * A copy of a740-lrz-tile-probe.c whose rp struct carries the colour load op
 * as well as the depth one (the base probe hardcodes colour CLEAR).  It adds
 * four cases: colour LOAD + depth CLEAR and colour LOAD + depth LOAD, each
 * with zero draws in the second pass, at 1024 and 64 px.  These are the
 * viewmodel/HUD/decal empty-pass shapes translation layers produce; whether
 * upstream's generic-clear emission corrupts them the way it corrupts the
 * colour-CLEAR + depth-LOAD shape (bottom band from 16 px up, constant
 * 49152 px above 256 px) is what this variant measures.  All sixteen base
 * cases run unchanged beside them as controls.
 *
 * Below is the original probe header, kept for the shared mechanics.
 *
 * Multi-tile LRZ probe for the A740 (a7xx gen2).
 *
 * The driver re-emits LRZ state before every gmem tile because of
 * skipsaverestore, and on A7xx that includes a conditional LRZ buffer flip
 * guarded by the CP_REG_TEST FIRST_TILE predicate.  A flip is only needed once
 * per renderpass, so the predicate can be replaced by a record-time flag.  This
 * probe is the functional gate for that change: it renders the same content
 * through renderpasses of different depth load ops and checks that depth was
 * actually stored and that the depth test both accepted and rejected what it
 * should have, which is what a wrong LRZ buffer or a missing/extra flip breaks.
 *
 * What each case proves:
 *   - one draw at depth 0.5 over a cleared depth image: the fragments must have
 *     been drawn at all (a wrongly rejecting LRZ direction drops them, and the
 *     colour would stay the clear colour);
 *   - a second draw behind it at depth 0.75 with COMPARE_OP_LESS: it must be
 *     rejected (an LRZ which fails to reject, or a flip that lost the stored
 *     direction, lets it through and paints the surface red);
 *   - a single-tile renderpass: the first tile of a renderpass has to behave
 *     exactly as it does now;
 *   - two renderpasses with depth LOAD_OP_LOAD in the second one: that is the
 *     reuse_previous_state path, where no flip is emitted at all.
 *
 * Packet counts are collected separately from RD dumps of this probe (see
 * docs/a740-packet-count-evidence.md for the cffdump recipe).
 *
 * STATUS (2026-12-06): this probe is a gate now, and it took two probe fixes to
 * get there - both in this file, neither in the driver:
 *
 *  - The expected colour word was built the wrong way round: R=64,G=128,B=192
 *    in B8G8R8A8_UNORM reads back as the little-endian uint32 0xFF4080C0, and
 *    the literal here was 0xFFC08040, which is the R8G8B8A8 order.  With that
 *    fixed, the three single-renderpass cases match on colour.
 *  - The depth expectation used the GL mapping ((z + 1) / 2), but Vulkan maps
 *    NDC z onto depth directly, so every correct surface read back as wrong by
 *    exactly that transform, and the "in front" draw at z = -0.5 was clipped
 *    away before it could write anything (z_c must be in [0, w] in Vulkan).
 *    That is the whole of results/lrz-tile-probe-diagnosis.log: the A2D copy
 *    was reading the real surface and the surface really held 0.0, which is
 *    the depth draw_c1 of that version wrote.  tests/a740-depth-sample-probe.c
 *    confirms it from the other side, by reading a render-pass-written D32
 *    through both the copy and a compute texelFetch against a Vulkan-correct
 *    expectation: both routes return the written value, bad=0.
 *
 * With z = 0.5 / 0.75 / 0.25 the probe checks what it was written to check:
 * the draw is accepted, the behind draw is rejected, and the LOAD pass sees
 * the stored depth and accepts a nearer draw.
 *
 * STATUS (2026-12-06, second round).  Six cases were added for
 * docs/a740-driver-optimization-backlog.md item 7 (the per-image "LRZ memory is
 * initialised" memo), and one of them found something else: a wrong-colour
 * regression that is in every published release (results/lrz-stale-clear-probe.log).
 *
 *  - The whole-LRZ memory write of tu6_clear_lrz() is needed on an image whose
 *    LRZ memory has never been written and on no other shape we could
 *    construct: with the write removed
 *    (patches/diag/exp-16-skip-lrz-slow-clear.patch) clear-onetile and the
 *    depth-sample probe fail while the other cases pass.  The pixels neither
 *    confirm nor deny the memo.
 *  - stale-lrz-tiles, clear-load-load and one-load-nodraw fail on the release
 *    line and pass without has_generic_clear.  The shape is a render pass that
 *    fast-clears its colour attachment and LOADS its depth attachment: the
 *    generic clear (CCU_RESOLVE BLIT_EVENT_CLEAR) loses the bottom 48 rows of
 *    the image, and only a pass that draws little or nothing there shows it.
 *    Stock Mesa with the same flag set in the device table fails identically,
 *    so this is a7xx_gen2 hardware and 0008's decision to set the flag.  The
 *    per-pass gate (use the blit clear in any pass that loads an attachment)
 *    keeps all eleven cases green while the clear-family prices stay where
 *    they were.  These three cases are the regression gate for that gate.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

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

/* Push constants: float z at offset 0, vec4 color at offset 16. */
struct pc {
   float z;
   float pad[3];
   float color[4];
};

struct draw {
   float z;
   float color[4];
   uint32_t rgba_bytes; /* what color must land in B8G8R8A8 as a little-endian word */
   /* A draw smaller than the framebuffer: the pass still covers the whole
    * image, so nothing about its LRZ setup changes, but only the tiles inside
    * this rect get a fragment and only their LRZ entries are rewritten.  Zero
    * extent means the whole framebuffer. */
   VkRect2D scissor;
};

struct rp {
   /* The colour load op.  The base probe hardcodes CLEAR and varies only the
    * depth op; this variant adds the colour op so the mirror zero-draw shapes
    * (colour LOAD + depth CLEAR / LOAD) can be measured.  Every base table
    * initialiser was rewritten with an explicit CLEAR so behaviour there is
    * unchanged. */
   VkAttachmentLoadOp color_load;
   /* The depth load op; with a CLEAR colour it still selects rp_clear vs
    * rp_load, and with a LOAD colour it picks rp_cload_clear vs rp_cload_load. */
   VkAttachmentLoadOp depth_load;
   const struct draw *draws;
   unsigned ndraws;
   /* A render area smaller than the framebuffer is what makes the driver give
    * up fast clear for this pass (tu_lrz.cc:300-313) and pay the whole-LRZ
    * memory write in tu6_clear_lrz() instead.  Zero-sized means the whole
    * framebuffer, as every case but the three partial ones used. */
   VkRect2D area;
   /* A depth clear value the fast-clear format cannot represent - anything but
    * 0.0 or 1.0 - forfeits fast clear the same way and for the same reason, and
    * unlike a small render area it leaves the whole image well defined, so every
    * pixel of the following passes is legal to check.  0.0f means 1.0f. */
   float depth_clear;
   /* The colour clear value as the little-endian B8G8R8A8 word it must read
    * back as.  0 means black, which is what every case before this field used;
    * a non-zero value lets a pass leave a colour behind that a lost clear in a
    * later pass cannot imitate. */
   uint32_t clear_color;
};

/* A case whose final image is two regions with two different expectations.
 * The partial-render-area cases cannot state one whole-image expectation: the
 * pass with the small area leaves the rest of the attachment undefined, so the
 * only pixels it is legal to assert on are the ones the pass itself covered,
 * and the rest have to be checked against what the earlier pass put there. */
struct region_split {
   bool by_column;      /* true: left of boundary / right of it; false: rows */
   uint32_t boundary;
   uint32_t want_a;
   uint32_t want_b;
};

struct case_desc {
   const char *name;
   uint32_t width, height;
   const struct rp *rps;
   unsigned nrps;
   const struct draw *want; /* expected final colour and depth */
   const struct region_split *split; /* two-region case; want then unused */
   /* Define the attachments with vkCmdClearColorImage / vkCmdClearDepthStencilImage
    * before the first render pass, so the first pass can LOAD without a previous
    * render pass or draw having written them. */
   bool pre_clear;
   /* Insert a depth-only pipeline barrier between the passes.  The colour
    * attachment is cleared by the second pass, so it needs no barrier; the
    * depth LOAD does.  This is the sync a CTS case can use without touching
    * the colour attachment at all. */
   bool depth_barrier;
   /* Same position, but an execution-only barrier (access masks 0).  If this
    * also masks the bug, no legal inter-pass sync can be a regression gate. */
   bool exec_barrier;
};

static const struct draw draw_c1 = {
   .z = 0.5f,
   .color = { 64.0f / 255.0f, 128.0f / 255.0f, 192.0f / 255.0f, 1.0f },
   .rgba_bytes = 0xFF4080C0u, /* R=64 G=128 B=192 A=255, little-endian over B8G8R8A8 */
};
static const struct draw draw_c2 = {
   .z = 0.75f, /* behind draw_c1 with COMPARE_OP_LESS -> must be rejected */
   .color = { 1.0f, 0.0f, 0.0f, 1.0f },
   .rgba_bytes = 0xFFFF0000u,
};
static const struct draw draw_c3 = {
   .z = 0.25f, /* in front of draw_c1 -> must be accepted */
   .color = { 0.0f, 1.0f, 0.0f, 1.0f },
   .rgba_bytes = 0xFF00FF00u,
};
static const struct draw draw_c4 = {
   .z = 0.5f, /* over a sub-rect just cleared to 1.0 -> must be accepted */
   .color = { 1.0f, 1.0f, 0.0f, 1.0f },
   .rgba_bytes = 0xFFFFFF00u, /* B,G,R,A = 00,FF,FF,FF */
};
static const struct draw draw_c5 = {
   .z = 0.125f, /* in front of the 0.25 depth stored by the first pass */
   .color = { 0.0f, 1.0f, 0.0f, 1.0f },
   .rgba_bytes = 0xFF00FF00u,
};

static uint32_t
fbits (float f)
{
   uint32_t u;
   memcpy(&u, &f, sizeof(u));
   return u;
}

/* Framebuffer depth for a clip-space z.  Vulkan keeps z_c in [0, w] and the
 * viewport maps NDC z onto [minDepth, maxDepth] = [0, 1] with no
 * (z + 1) / 2 step, so the NDC z *is* the depth.  The GL mapping this probe
 * used first read every correct surface as wrong by exactly that transform,
 * and a negative z is clipped away before any depth is written. */
static uint32_t
expected_depth_bits (const struct draw *d)
{
   return fbits(d->z);
}

static const struct rp rp_single_clear[] = {
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_CLEAR, &draw_c1, 1 },
};
static const struct rp rp_two_draws[] = {
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_CLEAR,
     (const struct draw[]){ draw_c1, draw_c2 }, 2 },
};
static const struct rp rp_reuse[] = {
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_CLEAR, &draw_c1, 1 },
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_LOAD, &draw_c3, 1 },
};

/* The three partial-render-area shapes.  A render area smaller than the image
 * makes tu_lrz_init_state() give up fast clear for that pass, and the pass then
 * pays the whole-LRZ memory write in tu6_clear_lrz().  Two things can go wrong
 * there and only pixel checks tell them apart:
 *
 *   - the write is dropped: the LRZ tiles of the sub-rect still describe the
 *     0.25 depth the first pass stored there, so the 0.5 draw of the second
 *     pass is rejected before it reaches the depth test and the sub-rect keeps
 *     the clear colour instead of turning yellow;
 *   - the write is restricted to the rows or columns the pass covers: the
 *     sub-rect itself looks right, and what breaks is a later pass that loads
 *     the untouched part of the image, which is why the untouched half is
 *     checked against the first pass's colour here rather than ignored.
 */
static const struct rp rp_subrect_cols[] = {
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_CLEAR, &draw_c1, 1 },
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_CLEAR, &draw_c4, 1,
     {{ 0, 0 }, { 512, 1024 }} },
};
static const struct rp rp_subrect_rows[] = {
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_CLEAR, &draw_c1, 1 },
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_CLEAR, &draw_c4, 1,
     {{ 0, 0 }, { 1024, 512 }} },
};
/* No clear in the second pass: that is the reuse_previous_state path 0066 keeps
 * alive for a partial area, so the reusing pass has to cull against what the
 * first pass stored, and its own small area must not change that. */
static const struct rp rp_subrect_reuse[] = {
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_CLEAR, &draw_c1, 1 },
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_LOAD, &draw_c5, 1,
     {{ 0, 0 }, { 512, 1024 }} },
};

/* The shape in which the whole-LRZ memory write is the only thing standing
 * between the next pass and a wrong answer, and the whole image stays defined:
 *
 *   1. clear to 1.0 (fast clear), draw at 0.25, store: LRZ memory now says 0.25
 *      for every tile and the direction stored with it is LESS;
 *   2. clear to 0.75 over the whole image.  Fast clear cannot represent 0.75, so
 *      this pass forfeits it and writes the LRZ memory with 0.75 instead;
 *   3. load depth and draw at 0.5.  Against the 0.75 that is really in memory
 *      the draw is accepted; against the stale 0.25 the LRZ tiles would still
 *      hold if step 2 had skipped its write, LESS rejects it and the surface
 *      keeps the clear colour.
 *
 * This is the gate for the "LRZ memory has already been initialised, skip the
 * write" argument of backlog item 7: a memo may only skip a write whose effect a
 * later load cannot observe, and step 3 is such a load.
 */
static const struct rp rp_nonfc_clear_then_load[] = {
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_CLEAR, &draw_c1, 1,
     { { 0, 0 }, { 0, 0 } }, 0.0f },
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_CLEAR, NULL, 0,
     { { 0, 0 }, { 0, 0 } }, 0.75f },
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_LOAD, &draw_c4, 1,
     { { 0, 0 }, { 0, 0 } }, 0.0f },
};

/* The same skipped write, one step further: after the 0.75 clear, only the left
 * half is drawn in, so the LRZ tiles of the right half are the ones that would
 * still hold 0.25 if the clear had skipped its write, while the depth memory
 * there holds 0.75.  The last pass loads and draws over the whole image: 0.5 has
 * to be accepted in the right half (0.5 < 0.75) and rejected in the left (0.5 >
 * the 0.125 the second half-draw stored).  A stale LRZ tile in the right half
 * says LESS/0.25 and culls the fragment, and that half then keeps the clear
 * colour instead of turning yellow.
 */
static const struct draw draw_c5_left = {
   .z = 0.125f,
   .color = { 0.0f, 1.0f, 0.0f, 1.0f },
   .rgba_bytes = 0xFF00FF00u,
   .scissor = { { 0, 0 }, { 512, 1024 } },
};
static const struct rp rp_stale_lrz_tiles[] = {
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_CLEAR, &draw_c1, 1,
     { { 0, 0 }, { 0, 0 } }, 0.0f },
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_CLEAR, NULL, 0,
     { { 0, 0 }, { 0, 0 } }, 0.75f },
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_LOAD, &draw_c5_left, 1,
     { { 0, 0 }, { 0, 0 } }, 0.0f },
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_LOAD, &draw_c4, 1,
     { { 0, 0 }, { 0, 0 } }, 0.0f },
};

static const struct region_split split_cols = {
   .by_column = true, .boundary = 512,
   .want_a = 0xFFFFFF00u, /* the sub-rect: the 0.5 draw was accepted */
   .want_b = 0xFF4080C0u, /* untouched half: still what the first pass wrote */
};
static const struct region_split split_rows = {
   .by_column = false, .boundary = 512,
   .want_a = 0xFFFFFF00u, .want_b = 0xFF4080C0u,
};
static const struct region_split split_reuse = {
   .by_column = true, .boundary = 512,
   .want_a = 0xFF00FF00u, /* the nearer draw inside the area was accepted */
   .want_b = 0xFF4080C0u,
};

static const struct region_split split_stale = {
   .by_column = true, .boundary = 512,
   /* Every pass of this case clears the colour attachment (the fixture has two
    * renderpass objects and both clear it), so what the last pass leaves is what
    * that pass drew and nothing else: black where its 0.5 draw was rejected,
    * yellow where it was accepted. */
   .want_a = 0x00000000u, /* left: 0.5 against the 0.125 drawn there */
   .want_b = 0xFFFFFF00u, /* right: 0.5 against the 0.75 clear */
};

/* Same chain as stale-lrz-tiles with every draw over the whole image: if the
 * fourth pass still loses its colour clear on the bottom band, the trigger is
 * the chain of two depth-LOAD passes, not the scissor. */
static const struct draw want_black2 = {
   .z = 1.0f,     /* the second pass clears depth to 1.0 and draws nothing */
   .rgba_bytes = 0x00000000u,
};
static const struct draw want_black = {
   .z = 0.5f,     /* depth left by the first pass, which the second only loads */
   .rgba_bytes = 0x00000000u,
};
static const struct draw want_black_at_125 = {
   .z = 0.125f,    /* depth left by the accepted green draw */
   .rgba_bytes = 0x00000000u, /* the last pass draws nothing over its own clear */
};
static const struct draw want_black_at_05 = {
   .z = 0.5f,      /* depth left by the first pass's 0.5 clear */
   .rgba_bytes = 0x00000000u,
};
static const struct rp rp_load_load_noscissor[] = {
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_CLEAR, &draw_c1, 1,
     { { 0, 0 }, { 0, 0 } }, 0.0f },
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_CLEAR, NULL, 0,
     { { 0, 0 }, { 0, 0 } }, 0.75f },
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_LOAD, &draw_c5, 1,
     { { 0, 0 }, { 0, 0 } }, 0.0f },
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_LOAD, &draw_c4, 1,
     { { 0, 0 }, { 0, 0 } }, 0.0f },
};

/* One pass of each shape, to find the minimum trigger for the generic-clear
 * band loss bisected to 0008: does the colour clear go missing already when the
 * same pass loads depth (rp_load), or only later in the chain? */
static const struct rp rp_one_load[] = {
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_CLEAR, &draw_c1, 1 },
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_LOAD, &draw_c5, 1 },
};
static const struct rp rp_one_load_nodraw[] = {
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_CLEAR, &draw_c1, 1 },
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_LOAD, NULL, 0 },
};

/* The same zero-draw pass 2 as one-load-nodraw with the depth attachment
 * cleared rather than loaded: separates "generic colour clear on a pass with no
 * draws" from its combination with a depth LOAD in the same pass. */
static const struct rp rp_two_clear_nodraw[] = {
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_CLEAR, &draw_c1, 1 },
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_CLEAR, NULL, 0 },
};

/* Mirror shapes: the second pass LOADS the colour (the previous pass's pixels
 * must survive the STORE) while the depth is cleared or loaded, with no draws.
 * This is the shape translation layers produce for viewmodel/HUD/decal passes
 * that end up empty; the base probe could not express it because it hardcodes
 * the colour load op to CLEAR. */
static const struct rp rp_mirror_cload_dclear[] = {
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_CLEAR, &draw_c1, 1 },
   { VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_LOAD_OP_CLEAR, NULL, 0 },
};
static const struct rp rp_mirror_cload_dload[] = {
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_CLEAR, &draw_c1, 1 },
   { VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_LOAD_OP_LOAD, NULL, 0 },
};
/* Does the trigger need the first pass to DRAW?  Both passes here are
 * zero-draw clears; the second still has colour CLEAR + depth LOAD.  If this
 * fails on upstream, a shader-free two-pass CTS case suffices; if it passes,
 * the CTS case needs a draw pass first (LRZ state from real geometry).
 *
 * This first version clears the same value in both passes, so a clear lost in
 * the second pass is invisible: the image is black either way.  It stayed in
 * the table as a shape record, but it is not evidence; the distinct-colour
 * shape below is. */
static const struct rp rp_preclear_zero_dload[] = {
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_CLEAR, NULL, 0 },
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_LOAD, NULL, 0 },
};

/* The same zero-draw two-pass shape with the first pass clearing the colour to
 * a value the second pass's black clear cannot imitate.  If the second pass's
 * colour clear is lost, the bottom band keeps 0xFF4080C0 instead of turning
 * black; if it passes, the lost-clear mechanism needs the first pass's draw,
 * not merely its clear. */
static const struct rp rp_preclear_distinct[] = {
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_CLEAR, NULL, 0,
     { { 0, 0 }, { 0, 0 } }, 0.0f, 0xFF4080C0u },
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_LOAD, NULL, 0 },
};

/* The same shape, but the first pass clears depth to 0.5 instead of leaving the
 * fast-clear value 1.0.  That is the difference between a draw writing 0.5 and
 * a clear writing 0.5 with no fragment: if this fails, the trigger is the depth
 * value the first pass leaves (and the slow LRZ clear that writes it), not the
 * draw itself. */
static const struct rp rp_preclear_nonfc[] = {
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_CLEAR, NULL, 0,
     { { 0, 0 }, { 0, 0 } }, 0.5f, 0xFF4080C0u },
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_LOAD, NULL, 0 },
};

/* One pass only: colour CLEAR + depth LOAD + zero draws, with both attachments
 * defined by image clears before the pass.  If this fails, the generic-clear
 * band loss needs no previous render pass and no draw at all - only a pass that
 * clears colour while loading depth. */
static const struct rp rp_single_dload[] = {
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_LOAD, NULL, 0 },
};
/* Colour stays draw_c1 (0xFF4080C0); depth is 1.0 after the clear or the 0.5
 * the first pass's draw left, per shape. */
static const struct draw want_c1_depth1 = {
   .z = 1.0f,
   .rgba_bytes = 0xFF4080C0u,
};
static const struct draw want_c1_depth05 = {
   .z = 0.5f,
   .rgba_bytes = 0xFF4080C0u,
};

/* The two shapes the LRZ memo (candidate 0071) has to answer for, and the only
 * cases in this file where the memo actually skips a write: every earlier case
 * contains at most one fast-clear forfeit, and the first forfeit of a command
 * buffer always pays the write.
 *
 * The memo's argument is that after a whole-LRZ write has really executed, a
 * second forfeit may skip its own, because the clear event the forfeit still
 * emits resets the direction and dirties the fast-clear buffer, so nothing reads
 * the per-tile values the skipped write would have left behind.  That argument is
 * about a mechanism, and these cases put two different clear values behind each
 * other so the mechanism has something to get wrong:
 *
 *   - memo-two-forfeits: 0.75 written by the first forfeit, 0.25 by the second.
 *     The last pass loads and draws at 0.5.  Against the 0.25 that is really in
 *     depth memory LESS rejects it; a stale 0.75 in the LRZ tiles would accept
 *     it and the surface would turn yellow instead of staying black.
 *   - memo-forfeit-stale-draw: the first forfeit draws at 0.5 over its 0.75, so
 *     the LRZ tiles inherit 0.5 from the pass's own fragments rather than from a
 *     clear.  The last pass draws at 0.3: 0.25 rejects it, a stale 0.5 does not.
 *     Each arm is compared against TU_DEBUG=no_lrz_memo, which restores the
 *     unconditional write: the two arms must agree, and both must match `want`.
 */
static const struct draw draw_c6 = {
   .z = 0.3f, /* between the 0.25 clear and the stale 0.5 */
   .color = { 1.0f, 0.0f, 1.0f, 1.0f },
   .rgba_bytes = 0xFFFF00FFu, /* B,G,R,A = FF,00,FF,FF */
};
static const struct draw want_black_at_025 = {
   .z = 0.25f, /* the second forfeit's clear value, never overwritten */
   .rgba_bytes = 0x00000000u,
};
static const struct rp rp_memo_two_forfeits[] = {
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_CLEAR, &draw_c1, 1,
     { { 0, 0 }, { 0, 0 } }, 0.0f },
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_CLEAR, NULL, 0,
     { { 0, 0 }, { 0, 0 } }, 0.75f },
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_CLEAR, NULL, 0,
     { { 0, 0 }, { 0, 0 } }, 0.25f },
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_LOAD, &draw_c4, 1,
     { { 0, 0 }, { 0, 0 } }, 0.0f },
};
static const struct rp rp_memo_forfeit_stale_draw[] = {
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_CLEAR, &draw_c1, 1,
     { { 0, 0 }, { 0, 0 } }, 0.0f },
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_CLEAR, &draw_c4, 1,
     { { 0, 0 }, { 0, 0 } }, 0.75f },
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_CLEAR, NULL, 0,
     { { 0, 0 }, { 0, 0 } }, 0.25f },
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_LOAD, &draw_c6, 1,
     { { 0, 0 }, { 0, 0 } }, 0.0f },
};

/* The shape that can actually fail, and therefore the only one of the three that
 * is a gate.  A stale per-tile value can only lose pixels in one direction: LRZ
 * rejects a fragment that the real depth test would have accepted, so the stale
 * tile has to be *nearer* than the depth memory holds.  Here the second forfeit
 * is skipped by the memo, which leaves the first forfeit's 0.1 in the tiles while
 * depth memory holds 0.25 - and the last draw at 0.15 sits between the two: the
 * real test accepts it, the stale tile rejects it, and the half the fourth pass
 * never touched stays black.
 *
 *   pass 1  clear 1.0, draw 0.05           LRZ tiles 0.05
 *   pass 2  forfeit clear 0.1, no draw     memo: writes 0.1; a skipping build keeps 0.05
 *   pass 3  forfeit clear 0.25, no draw    memo: skips (tiles stay 0.1); skipping builds: 0.05
 *   pass 4  load, draw 0.2 left half       accepted, and re-establishes direction LESS
 *   pass 5  load, draw 0.15 whole image    left: 0.15 < 0.2 accepted
 *                                          right: 0.15 < 0.25 accepted against memory,
 *                                          rejected against a stale 0.1 or 0.05 tile
 *
 * Both arms must leave magenta at depth 0.15.  The witness that the shape works is
 * out/diag-lrz-noslow: it skips the write with no conditions at all, and it fails
 * this case.  If the memo arm passes where diag-lrz-noslow fails, the skip after a
 * real write is not observable in this shape; if it fails, the memo is wrong.
 */
static const struct draw draw_c7 = {
   .z = 0.05f, /* what the first pass leaves in the LRZ tiles */
   .color = { 0.0f, 0.5f, 0.5f, 1.0f },
   .rgba_bytes = 0xFF008080u,
};
static const struct draw draw_c8 = {
   .z = 0.2f, /* accepted, and enough to establish the direction */
   .color = { 0.0f, 1.0f, 0.0f, 1.0f },
   .rgba_bytes = 0xFF00FF00u,
   .scissor = { { 0, 0 }, { 512, 1024 } },
};
static const struct draw draw_c9 = {
   .z = 0.15f, /* between the stale 0.1 and the real 0.25 */
   .color = { 1.0f, 0.0f, 1.0f, 1.0f },
   .rgba_bytes = 0xFFFF00FFu,
};
static const struct draw want_all_magenta = {
   .z = 0.15f,
   .rgba_bytes = 0xFFFF00FFu,
};
static const struct rp rp_memo_stale_gap[] = {
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_CLEAR, &draw_c7, 1,
     { { 0, 0 }, { 0, 0 } }, 0.0f },
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_CLEAR, NULL, 0,
     { { 0, 0 }, { 0, 0 } }, 0.1f },
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_CLEAR, NULL, 0,
     { { 0, 0 }, { 0, 0 } }, 0.25f },
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_LOAD, &draw_c8, 1,
     { { 0, 0 }, { 0, 0 } }, 0.0f },
   { VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_LOAD, &draw_c9, 1,
     { { 0, 0 }, { 0, 0 } }, 0.0f },
};

static const struct case_desc cases[] = {
   { "clear-onetile", 256, 256, rp_single_clear, 1, &draw_c1 },
   { "clear-multitile", 1024, 1024, rp_single_clear, 1, &draw_c1 },
   { "reject-behind", 1024, 1024, rp_two_draws, 1, &draw_c1 },
   { "load-reuses-lrz", 1024, 1024, rp_reuse, 2, &draw_c3 },
   { "subrect-clear-col", 1024, 1024, rp_subrect_cols, 2, NULL, &split_cols },
   { "subrect-clear-row", 1024, 1024, rp_subrect_rows, 2, NULL, &split_rows },
   { "subrect-reuse-load", 1024, 1024, rp_subrect_reuse, 2, NULL, &split_reuse },
   { "nonfc-clear-then-load", 1024, 1024, rp_nonfc_clear_then_load, 3,
     &draw_c4 },
   { "stale-lrz-tiles", 1024, 1024, rp_stale_lrz_tiles, 4, NULL, &split_stale },
   { "clear-load-load", 1024, 1024, rp_load_load_noscissor, 4,
     &want_black_at_125 },
   { "one-load-draw", 1024, 1024, rp_one_load, 2, &draw_c5 },
   { "one-load-nodraw", 1024, 1024, rp_one_load_nodraw, 2,
     &want_black },
   { "one-load-nodraw-depth-barrier", 1024, 1024, rp_one_load_nodraw, 2,
     &want_black, NULL, false, true, false },
   { "one-load-nodraw-exec-barrier", 1024, 1024, rp_one_load_nodraw, 2,
     &want_black, NULL, false, false, true },
   { "two-clear-nodraw", 1024, 1024, rp_two_clear_nodraw, 2, &want_black2 },
   { "mirror-cload-dclear", 1024, 1024, rp_mirror_cload_dclear, 2,
     &want_c1_depth1 },
   { "mirror-cload-dload", 1024, 1024, rp_mirror_cload_dload, 2,
     &want_c1_depth05 },
   { "mirror64-cload-dclear", 64, 64, rp_mirror_cload_dclear, 2,
     &want_c1_depth1 },
   { "mirror64-cload-dload", 64, 64, rp_mirror_cload_dload, 2,
     &want_c1_depth05 },
   { "preclear-dload-64", 64, 64, rp_preclear_zero_dload, 2, &want_black2 },
   { "preclear-dload-1024", 1024, 1024, rp_preclear_zero_dload, 2, &want_black2 },
   { "preclear-distinct-64", 64, 64, rp_preclear_distinct, 2, &want_black2 },
   { "preclear-distinct-1024", 1024, 1024, rp_preclear_distinct, 2, &want_black2 },
   { "preclear-nonfc-64", 64, 64, rp_preclear_nonfc, 2, &want_black_at_05 },
   { "preclear-nonfc-1024", 1024, 1024, rp_preclear_nonfc, 2, &want_black_at_05 },
   { "single-dload-64", 64, 64, rp_single_dload, 1, &want_black_at_05,
     NULL, true },
   { "single-dload-1024", 1024, 1024, rp_single_dload, 1, &want_black_at_05,
     NULL, true },
   { "memo-two-forfeits", 1024, 1024, rp_memo_two_forfeits, 4,
     &want_black_at_025 },
   { "memo-forfeit-stale-draw", 1024, 1024, rp_memo_forfeit_stale_draw, 4,
     &want_black_at_025 },
   { "memo-stale-gap", 1024, 1024, rp_memo_stale_gap, 5, &want_all_magenta },
};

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
   VkBuffer color_buf, depth_buf;
   VkDeviceMemory color_buf_mem, depth_buf_mem;
   void *color_map, *depth_map;
   VkCommandPool pool;
   VkRenderPass rp_clear, rp_load, rp_cload_clear, rp_cload_load;
   VkDescriptorSetLayout empty_dsl;
   VkPipelineLayout pipeline_layout;
   VkPipeline pipeline_clear, pipeline_load;
   bool readback_done;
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
}

static void
create_attachment (struct fixture *fx, VkFormat format, VkImageUsageFlags usage,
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
      .usage = usage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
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
create_readback (struct fixture *fx, VkBuffer *buffer, VkDeviceMemory *memory,
                 void **map)
{
   VkBufferCreateInfo bci = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = (VkDeviceSize) MAX_W * MAX_H * 4,
      .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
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
   /* Fill with a pattern the render pass cannot produce. Without it, a copy that
    * wrote nothing and a copy that wrote zeros look the same, and that difference
    * is the whole question when a case reports 100% bad. */
   memset(*map, 0xa5, (size_t) MAX_W * MAX_H * 4);
}

static VkRenderPass
create_renderpass (struct fixture *fx, VkAttachmentLoadOp color_load,
                   VkAttachmentLoadOp depth_load,
                   VkImageLayout color_initial, VkImageLayout depth_initial)
{
   VkAttachmentDescription atts[2] = {
      [0] =
         {
            .format = VK_FORMAT_B8G8R8A8_UNORM,
            .samples = VK_SAMPLE_COUNT_1_BIT,
            .loadOp = color_load,
            .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
            .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
            .initialLayout = color_initial,
            .finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
         },
      [1] =
         {
            .format = VK_FORMAT_D32_SFLOAT,
            .samples = VK_SAMPLE_COUNT_1_BIT,
            .loadOp = depth_load,
            .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
            .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
            .initialLayout = depth_initial,
            .finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
         },
   };
   VkAttachmentReference color_ref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
   VkAttachmentReference depth_ref = {
      1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL
   };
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
      .dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT,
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

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

static VkPipeline
create_pipeline (struct fixture *fx, VkRenderPass rp, VkPipelineLayout layout)
{
   VkShaderModule vert =
      create_shader(fx, a740_lrz_tile_vert_spv, ARRAY_SIZE(a740_lrz_tile_vert_spv));
   VkShaderModule frag =
      create_shader(fx, a740_lrz_tile_frag_spv, ARRAY_SIZE(a740_lrz_tile_frag_spv));

   VkPipelineShaderStageCreateInfo stages[2] = {
      {
         .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
         .stage = VK_SHADER_STAGE_VERTEX_BIT,
         .module = vert,
         .pName = "main",
      },
      {
         .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
         .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
         .module = frag,
         .pName = "main",
      },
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
   VkGraphicsPipelineCreateInfo gpi = {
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
      .layout = layout,
      .renderPass = rp,
      .subpass = 0,
   };
   VkPipeline pipeline;
   CHECK(vkCreateGraphicsPipelines(fx->dev, VK_NULL_HANDLE, 1, &gpi, NULL,
                                   &pipeline));
   vkDestroyShaderModule(fx->dev, vert, NULL);
   vkDestroyShaderModule(fx->dev, frag, NULL);
   return pipeline;
}

static void
record_renderpass (struct fixture *fx, VkCommandBuffer cb,
                   const struct case_desc *c, const struct rp *r)
{
   VkClearColorValue clear_color = { .uint32 = { 0, 0, 0, 0 } };
   if (r->clear_color)
      clear_color.uint32[0] = r->clear_color;
   VkClearDepthStencilValue clear_depth = {
      .depth = r->depth_clear != 0.0f ? r->depth_clear : 1.0f, .stencil = 0
   };
   VkClearValue clears[2] = {
      [0] = { .color = clear_color },
      [1] = { .depthStencil = clear_depth },
   };
   VkRenderPassBeginInfo bi = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
      .renderArea = r->area.extent.width ? r->area
                                         : (VkRect2D){ .extent = { c->width,
                                                                   c->height } },
      .clearValueCount = 2,
      .pClearValues = clears,
   };
   if (r->color_load == VK_ATTACHMENT_LOAD_OP_LOAD) {
      /* The colour-LOAD mirror passes: same layout contract as rp_load for
       * the colour (already attachment-optimal), depth picked as above. */
      bi.renderPass = r->depth_load == VK_ATTACHMENT_LOAD_OP_LOAD
                         ? fx->rp_cload_load
                         : fx->rp_cload_clear;
   } else if (r->depth_load == VK_ATTACHMENT_LOAD_OP_LOAD) {
      /* rp_load declares its attachments as already in the attachment-optimal
       * layouts, which is where the previous renderpass left them: this is the
       * depth LOAD_OP_LOAD path where the driver keeps the LRZ state of the
       * previous renderpass (reuse_previous_state) and emits no flip at all.
       * Only the colour is cleared again.
       */
      bi.renderPass = fx->rp_load;
   } else {
      bi.renderPass = fx->rp_clear;
   }

   VkImageView views[2] = { fx->color_view, fx->depth_view };
   VkFramebufferCreateInfo fbi = {
      .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
      .renderPass = bi.renderPass,
      .attachmentCount = 2,
      .pAttachments = views,
      .width = c->width,
      .height = c->height,
      .layers = 1,
   };
   VkFramebuffer fb;
   CHECK(vkCreateFramebuffer(fx->dev, &fbi, NULL, &fb));
   bi.framebuffer = fb;

   vkCmdBeginRenderPass(cb, &bi, VK_SUBPASS_CONTENTS_INLINE);

   VkViewport vp = {
      .x = 0, .y = 0, .width = c->width, .height = c->height, .minDepth = 0.0f,
      .maxDepth = 1.0f,
   };
   /* The viewport stays the whole image, so the fullscreen triangle lands in the
    * same place whether the pass covers half of it or all of it: what limits the
    * draw is the render area, and the scissor repeats it so a pass that covers
    * half cannot paint a fragment outside that half by accident. */
   VkRect2D scissor = r->area.extent.width ? r->area
                                           : (VkRect2D){ .extent = { c->width,
                                                                     c->height } };
   vkCmdSetViewport(cb, 0, 1, &vp);
   vkCmdSetScissor(cb, 0, 1, &scissor);
   /* Zero-draw passes bind nothing: the mirror rp objects have no pipelines
    * of their own, and binding a pipeline from another renderpass would be
    * incompatible with the framebuffer. */
   if (r->ndraws)
      vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS,
                        r->depth_load == VK_ATTACHMENT_LOAD_OP_LOAD
                            ? fx->pipeline_load
                            : fx->pipeline_clear);

   for (unsigned i = 0; i < r->ndraws; i++) {
      if (r->draws[i].scissor.extent.width)
         vkCmdSetScissor(cb, 0, 1, &r->draws[i].scissor);
      else
         vkCmdSetScissor(cb, 0, 1, &scissor);
      struct pc pc = { .z = r->draws[i].z };
      memcpy(pc.color, r->draws[i].color, sizeof(pc.color));
      vkCmdPushConstants(cb, fx->pipeline_layout,
                         VK_SHADER_STAGE_VERTEX_BIT |
                            VK_SHADER_STAGE_FRAGMENT_BIT,
                         0, sizeof(pc), &pc);
      vkCmdDraw(cb, 3, 1, 0, 0);
   }

   vkCmdEndRenderPass(cb);
   vkDestroyFramebuffer(fx->dev, fb, NULL);
}

static bool
run_case (struct fixture *fx, const struct case_desc *c)
{
   VkCommandBufferAllocateInfo cbai = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = fx->pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   };
   VkCommandBuffer cb;
   CHECK(vkAllocateCommandBuffers(fx->dev, &cbai, &cb));
   CHECK(vkBeginCommandBuffer(cb, &(VkCommandBufferBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
   }));

   /* The first case starts from VK_IMAGE_LAYOUT_UNDEFINED, the layout the
    * images were created with; every later case starts from the
    * TRANSFER_SRC_OPTIMAL layout its own readback left them in.  The contents
    * are discarded either way, every case clears its depth image.
    */
   if (fx->readback_done) {
      const VkImageMemoryBarrier to_undefined[2] = {
         [0] =
            {
               .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
               .srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
               .dstAccessMask = 0,
               .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
               .newLayout = VK_IMAGE_LAYOUT_UNDEFINED,
               .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
               .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
               .image = fx->color,
               .subresourceRange = {
                  .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                  .levelCount = 1,
                  .layerCount = 1,
               },
            },
         [1] =
            {
               .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
               .srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
               .dstAccessMask = 0,
               .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
               .newLayout = VK_IMAGE_LAYOUT_UNDEFINED,
               .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
               .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
               .image = fx->depth,
               .subresourceRange = {
                  .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT,
                  .levelCount = 1,
                  .layerCount = 1,
               },
            },
      };
      vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                           VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0, 0, NULL, 0,
                           NULL, 2, to_undefined);
   }

   if (c->pre_clear) {
      const VkImageLayout from = fx->readback_done
         ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL
         : VK_IMAGE_LAYOUT_UNDEFINED;
      const VkImageMemoryBarrier to_transfer_dst[2] = {
         [0] = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = fx->readback_done ? VK_ACCESS_TRANSFER_READ_BIT : 0,
            .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .oldLayout = from,
            .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = fx.color,
            .subresourceRange = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                                  .levelCount = 1, .layerCount = 1 },
         },
         [1] = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = fx->readback_done ? VK_ACCESS_TRANSFER_READ_BIT : 0,
            .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .oldLayout = from,
            .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = fx.depth,
            .subresourceRange = { .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT,
                                  .levelCount = 1, .layerCount = 1 },
         },
      };
      vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                           VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL,
                           2, to_transfer_dst);

      const VkClearColorValue cc = { .uint32 = { 0xFF4080C0u, 0, 0, 0 } };
      vkCmdClearColorImage(cb, fx.color, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                           &cc, 1, &(VkImageSubresourceRange){
                              .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                              .levelCount = 1, .layerCount = 1 });

      const VkClearDepthStencilValue ds = { .depth = 0.5f, .stencil = 0 };
      vkCmdClearDepthStencilImage(cb, fx.depth,
                                  VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &ds, 1,
                                  &(VkImageSubresourceRange){
                                     .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT,
                                     .levelCount = 1, .layerCount = 1 });

      const VkImageMemoryBarrier to_attachment[2] = {
         [0] = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = fx.color,
            .subresourceRange = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                                  .levelCount = 1, .layerCount = 1 },
         },
         [1] = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                             VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = fx.depth,
            .subresourceRange = { .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT,
                                  .levelCount = 1, .layerCount = 1 },
         },
      };
      vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                           VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                              VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
                           0, 0, NULL, 0, NULL, 2, to_attachment);
   }

   for (unsigned i = 0; i < c->nrps; i++) {
      if ((c->depth_barrier || c->exec_barrier) && i > 0) {
         const VkAccessFlags src = c->depth_barrier
            ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT : 0;
         const VkAccessFlags dst = c->depth_barrier
            ? (VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
               VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT)
            : 0;
         const VkImageMemoryBarrier depth_barrier = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = src,
            .dstAccessMask = dst,
            .oldLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
            .newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = fx.depth,
            .subresourceRange = { .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT,
                                  .levelCount = 1, .layerCount = 1 },
         };
         vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                              VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT, 0,
                              0, NULL, 0, NULL, 1, &depth_barrier);
      }
      record_renderpass(fx, cb, c, &c->rps[i]);
   }
   CHECK(vkEndCommandBuffer(cb));

   VkSubmitInfo render_submit = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &cb,
   };
   CHECK(vkQueueSubmit(fx->queue, 1, &render_submit, VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(fx->queue));

   /* The readback is recorded in its own command buffer and submitted after the
    * render passes have finished, the recipe of the two depth probes that pass
    * on this device (a740-lrz-clear-probe, a740-depth-clear-mips-probe). It
    * makes no difference here: with the copy in the same command buffer as the
    * passes, and with it in a second submit, the depth aspect reads back as
    * zeros either way, on the release line and on stock (see
    * results/lrz-tile-probe-diagnosis.log). */
   VkCommandBuffer rcb;
   CHECK(vkAllocateCommandBuffers(fx->dev, &(VkCommandBufferAllocateInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = fx->pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   }, &rcb));
   CHECK(vkBeginCommandBuffer(rcb, &(VkCommandBufferBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
   }));

   const VkImageMemoryBarrier to_transfer[2] = {
      [0] =
         {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = fx->color,
            .subresourceRange = {
               .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
               .levelCount = 1,
               .layerCount = 1,
            },
         },
      [1] =
         {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
            .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = fx->depth,
            .subresourceRange = {
               .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT,
               .levelCount = 1,
               .layerCount = 1,
            },
         },
   };
   vkCmdPipelineBarrier(rcb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                                   VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 2,
                        to_transfer);

   const VkImageSubresourceLayers sub = {
      .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
      .layerCount = 1,
   };
   vkCmdCopyImageToBuffer(rcb, fx->color, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          fx->color_buf, 1,
                          &(VkBufferImageCopy){
                             .bufferRowLength = c->width,
                             .bufferImageHeight = c->height,
                             .imageSubresource = sub,
                             .imageExtent = { c->width, c->height },
                          });
   vkCmdCopyImageToBuffer(rcb, fx->depth, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          fx->depth_buf, 1,
                          &(VkBufferImageCopy){
                             .bufferRowLength = c->width,
                             .bufferImageHeight = c->height,
                             .imageSubresource =
                                (VkImageSubresourceLayers){
                                   .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT,
                                   .layerCount = 1,
                                },
                             .imageExtent = { c->width, c->height },
                          });
   CHECK(vkEndCommandBuffer(rcb));

   VkSubmitInfo submit = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &rcb,
   };
   CHECK(vkQueueSubmit(fx->queue, 1, &submit, VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(fx->queue));
   fx->readback_done = true;

   uint32_t color_bad = 0, depth_bad = 0;
   const uint32_t want_color = c->split ? 0u : c->want->rgba_bytes;
   const uint32_t want_depth = c->split ? 0u : expected_depth_bits(c->want);
   const uint32_t *color = fx->color_map;
   const uint32_t *depth = fx->depth_map;
   /* What was actually read is printed per aspect, because a probe that only
    * says "100% bad" cannot tell a broken expectation from a broken readback:
    * 100% of the pixels disagree in exactly the same way when the copy wrote
    * nothing, when the surface is empty, and when the expectation itself has
    * the wrong byte order. */
   uint32_t got_color = 0, got_depth = 0, color_at = 0, depth_at = 0;
   uint32_t want_at = want_color;
   for (uint32_t y = 0; y < c->height; y++) {
      for (uint32_t x = 0; x < c->width; x++) {
         const uint32_t i = y * c->width + x;
         /* A split case expects one word on one side of the boundary and
          * another word on the other side.  Its depth is printed below but not
          * judged: the second pass of a partial-area case clears only its own
          * area, so the words outside it are whatever this implementation kept
          * and say nothing about LRZ. */
         uint32_t want_c = want_color;
         if (c->split) {
            bool side_a = c->split->by_column ? x < c->split->boundary
                                              : y < c->split->boundary;
            want_c = side_a ? c->split->want_a : c->split->want_b;
         }
         if (color[i] != want_c && !color_bad) {
            got_color = color[i];
            color_at = i;
            want_at = want_c;
         }
         if (!c->split && depth[i] != want_depth && !depth_bad) {
            got_depth = depth[i];
            depth_at = i;
         }
         color_bad += color[i] != want_c;
         if (!c->split)
            depth_bad += depth[i] != want_depth;
      }
   }
   const uint32_t npix = c->width * c->height;
   if (color_bad) {
      printf("     color: first mismatch at px %u (x=%u y=%u), got 0x%08x "
             "want 0x%08x\n",
             color_at, color_at % c->width, color_at / c->width, got_color,
             want_at);
   }
   if (depth_bad) {
      /* The shapes a failed depth readback comes in, told apart: a word still
       * equal to 0xa5a5a5a5 is what create_readback() filled the buffer with
       * before the first case, so the copy did not write that pixel; all words
       * zero means the copy ran and read an empty surface; anything else means
       * it read the right buffer with the wrong layout or scale.  Only the
       * first case can show the sentinel, later cases see the previous copy. */
      unsigned nz = 0, untouched = 0;
      for (uint32_t i = 0; i < npix; i++) {
         nz += depth[i] != 0;
         untouched += depth[i] == 0xa5a5a5a5u;
      }
      printf("     depth: first mismatch at px %u, got 0x%08x want 0x%08x\n",
             depth_at, got_depth, want_depth);
      printf("     depth: nonzero %u/%u, still 0xa5a5a5a5 %u, first 8:", nz,
             npix, untouched);
      for (uint32_t i = 0; i < 8 && i < npix; i++)
         printf(" 0x%08x", depth[i]);
      printf("\n");
   }

   bool ok = color_bad == 0 && depth_bad == 0;
   if (c->split) {
      printf("case %-18s %ux%u rps=%u color_bad=%u/%u split=%s@%u "
             "(want 0x%08x then 0x%08x) %s\n",
             c->name, c->width, c->height, c->nrps, color_bad,
             c->width * c->height,
             c->split->by_column ? "col" : "row", c->split->boundary,
             c->split->want_a, c->split->want_b, ok ? "PASS" : "FAIL");
   } else {
      printf("case %-18s %ux%u rps=%u color_bad=%u/%u depth_bad=%u/%u "
             "(want rgba 0x%08x depth 0x%08x) %s\n",
             c->name, c->width, c->height, c->nrps, color_bad,
             c->width * c->height, depth_bad, c->width * c->height, want_color,
             want_depth, ok ? "PASS" : "FAIL");
   }
   return ok;
}

int
main (int argc, char **argv)
{
   struct fixture fx = { 0 };
   fixture_init(&fx);

   create_attachment(&fx, VK_FORMAT_B8G8R8A8_UNORM,
                     VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                        VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                     VK_IMAGE_ASPECT_COLOR_BIT, &fx.color, &fx.color_mem,
                     &fx.color_view);
   create_attachment(&fx, VK_FORMAT_D32_SFLOAT,
                     VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
                        VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                     VK_IMAGE_ASPECT_DEPTH_BIT, &fx.depth, &fx.depth_mem,
                     &fx.depth_view);
   create_readback(&fx, &fx.color_buf, &fx.color_buf_mem, &fx.color_map);
   create_readback(&fx, &fx.depth_buf, &fx.depth_buf_mem, &fx.depth_map);

   VkCommandPoolCreateInfo cpi = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .queueFamilyIndex = fx.qf,
   };
   CHECK(vkCreateCommandPool(fx.dev, &cpi, NULL, &fx.pool));

   fx.rp_clear = create_renderpass(&fx, VK_ATTACHMENT_LOAD_OP_CLEAR,
                                   VK_ATTACHMENT_LOAD_OP_CLEAR,
                                   VK_IMAGE_LAYOUT_UNDEFINED,
                                   VK_IMAGE_LAYOUT_UNDEFINED);
   fx.rp_load = create_renderpass(&fx, VK_ATTACHMENT_LOAD_OP_CLEAR,
                                  VK_ATTACHMENT_LOAD_OP_LOAD,
                                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                  VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
   /* Mirror objects for the zero-draw colour-LOAD cases: colour must be in its
    * attachment-optimal layout at pass start (where the previous pass left it),
    * depth CLEAR may start UNDEFINED, depth LOAD must start attachment-optimal. */
   fx.rp_cload_clear = create_renderpass(&fx, VK_ATTACHMENT_LOAD_OP_LOAD,
                                         VK_ATTACHMENT_LOAD_OP_CLEAR,
                                         VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                         VK_IMAGE_LAYOUT_UNDEFINED);
   fx.rp_cload_load = create_renderpass(&fx, VK_ATTACHMENT_LOAD_OP_LOAD,
                                        VK_ATTACHMENT_LOAD_OP_LOAD,
                                        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                        VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);

   VkPushConstantRange pcr = {
      .stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
      .offset = 0,
      .size = sizeof(struct pc),
   };
   VkPipelineLayoutCreateInfo pli = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .pushConstantRangeCount = 1,
      .pPushConstantRanges = &pcr,
   };
   CHECK(vkCreatePipelineLayout(fx.dev, &pli, NULL, &fx.pipeline_layout));

   fx.pipeline_clear = create_pipeline(&fx, fx.rp_clear, fx.pipeline_layout);
   fx.pipeline_load = create_pipeline(&fx, fx.rp_load, fx.pipeline_layout);

   unsigned failed = 0;
   /* argv[1] selects one case by name, for FD_RD_DUMP captures of a single
    * shape. */
   const char *only = argc > 1 ? argv[1] : NULL;
   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      if (only && strcmp(cases[i].name, only) != 0)
         continue;
      failed += !run_case(&fx, &cases[i]);
   }

   printf("%s: %u expectation mismatch(es)\n", failed ? "PROBE-FAIL" : "PROBE-PASS",
          failed);

   vkDestroyPipeline(fx.dev, fx.pipeline_clear, NULL);
   vkDestroyPipeline(fx.dev, fx.pipeline_load, NULL);
   vkDestroyPipelineLayout(fx.dev, fx.pipeline_layout, NULL);
   vkDestroyRenderPass(fx.dev, fx.rp_clear, NULL);
   vkDestroyRenderPass(fx.dev, fx.rp_load, NULL);
   vkDestroyRenderPass(fx.dev, fx.rp_cload_clear, NULL);
   vkDestroyRenderPass(fx.dev, fx.rp_cload_load, NULL);
   vkDestroyCommandPool(fx.dev, fx.pool, NULL);
   vkDestroyImageView(fx.dev, fx.color_view, NULL);
   vkDestroyImageView(fx.dev, fx.depth_view, NULL);
   vkDestroyImage(fx.dev, fx.color, NULL);
   vkDestroyImage(fx.dev, fx.depth, NULL);
   vkFreeMemory(fx.dev, fx.color_mem, NULL);
   vkFreeMemory(fx.dev, fx.depth_mem, NULL);
   vkDestroyBuffer(fx.dev, fx.color_buf, NULL);
   vkDestroyBuffer(fx.dev, fx.depth_buf, NULL);
   vkFreeMemory(fx.dev, fx.color_buf_mem, NULL);
   vkFreeMemory(fx.dev, fx.depth_buf_mem, NULL);
   vkDestroyDevice(fx.dev, NULL);
   vkDestroyInstance(fx.inst, NULL);
   return failed ? 1 : 0;
}

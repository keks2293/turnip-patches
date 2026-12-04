# Dropped patches

Files here are kept for provenance only. They are **not** part of the patch
set applied from `patches/0*.patch` and are not included in a source bundle.

## 0009: NV12 + MUTABLE keep tiling — restored 04.12.2026

Restored into the ship stack on 2026-12-04 after passing the gate this note
set for itself. The gate result and the price are in `results/nv12-0009-ab.log`
(`tests/a740-nv12-bench.c`, `scripts/run-nv12-ab.sh`); the patch file lives in
`patches/` again, in the stack's sorted position, and one hunk context of 0050
was adjusted for the round trip (note in that file). Everything below is kept
as the history of the drop.

`0009-turnip-nv12-mutable-keep-tiling.patch` shipped in the published
`27.0.0-devel-p14` release. It removes the pre-existing
`force_linear_tile = true` from the NV12 + `VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT`
branch, so those images stay `TILE6_3` with UBWC disabled. The original
argument and the probe N result are recorded in `docs/analysis.md` §18.

It was dropped from the working stack on 2026-11-30. The two-round RE4 A/B in
`docs/re4-nv12-ab-kit.md` found no reproducible FPS difference between keeping
tiling, reverting to linear, and losing the create path; the ordering and even
the menu control flipped between rounds. With no measured win, the safer
choice is to keep upstream's conservative linear fallback and accept that
vkd3d's planar NV12 + `SPARSE_RESIDENCY` create is refused by 0004's gate
(`FEATURE_NOT_PRESENT`) instead of risking an unverified tiled reinterpretation
path.

### Why the drop costs nothing in the D3D12 path

0009's header says it "removes the only path reachable from vkd3d into the 0004
rejection". Checked in vkd3d-proton (`/var/home/armada/opencode/vkd3d-proton`),
that reachability does not exist, and the drop is therefore stronger than
"no measured FPS win":

- `libs/vkd3d/utils.c:686`, probing a format's capabilities:
  `/* Planar and depth-stencil formats do not support sparse in D3D12 */ if
  (format->plane_count > 1 || ...) return;` - the sparse flags are never even
  probed for a two-plane format;
- `libs/vkd3d/resource.c:896`, on a resource in a tiled heap:
  `if (!is_power_of_two(format->vk_aspect_mask)) { WARN("Multi-planar format %u
  not supported for tiled resources."); return E_INVALIDARG; }`.

So no D3D12 title through vkd3d asks for NV12 + `SPARSE_RESIDENCY`, and the
`FEATURE_NOT_PRESENT` that 0004's gate returns there (probe N2, measured again on
the p61 library - `results/test-release-2700.log`) is not reachable from it. A
raw-Vulkan application is told the same thing one call earlier: probe N3 shows
`vkGetPhysicalDeviceImageFormatProperties2` already answers
`FORMAT_NOT_SUPPORTED` for NV12 with the sparse bit, with and without
`MUTABLE`, while stock `vkCreateImage` succeeded for that shape - which is the
inconsistent half of the pair, and the state 0004 exists to prevent. The same N1
line on the p61 library reads back "bind partially effective", so NV12 sparse was
not a clean success even where it was permitted.

What is *not* settled is the other half of 0009's argument: with 0009 gone, a
mutable NV12 image is linear again, and "linear costs bandwidth for video" was
never priced - §18 of `docs/analysis.md` records `memreq 0x6000` for both, and the
RE4 runs had identical `ram_used`, meaning those windows carried no NV12 traffic at
all, so no frame-time difference was available to measure there. To bring it back,
the gate to pass is a byte-exactness check of a `R8`/`Y8` view over a *tiled* NV12
plane 0 on the sampling path (the class of bug is measured for another pair: the
`R32` view over `BGR8` diverges in 261 120 of 262 144 words), plus a traffic
measurement of the copy/sample path. Both would be an upstream change first: the
argument is that `force_linear_tile` in that branch is redundant next to
`ubwc_enabled = false`.

The gate passed on 2026-12-04, natively and without a game
(`tests/a740-nv12-bench.c`, `results/nv12-0009-ab.log`):

 - byte-exact plane views over a *tiled* NV12 with `MUTABLE_FORMAT`, on the
   candidate: per-plane `vkCmdCopyBufferToImage` + readback byte-exact, then
   sampling through the views byte-exact. One correction to the gate wording:
   the view class that matches what the driver builds is `R8_UNORM` (luma) and
   `R8G8_UNORM` (chroma - plane 1 is `PIPE_FORMAT_R8G8_UNORM`, `tu_image.cc`);
   integer views (`R8_UINT`, `R16_UINT`, `R16G16_*`) read `0xFFFF` back from a
   real NV12 image, tiled or not, so they cannot price anything.
 - traffic: 1920x1080, ABBA p61-vs-p61+0009, 3 rounds, all six runs dominant
   680 MHz: mutable phase -17.55% gpu_ns (delta 15x the candidate spread),
   layout-mismatch copy phase -53.75% (216x), the untouched plain control
   -0.91% (within noise); `mem_bytes` 3117056 -> 3133440 (+0.5%); sparse and
   layout suite unchanged at 94 EXACT / 0 MISMATCH on the candidate `.so`.

The upstream-first argument still stands and is unchanged: `force_linear_tile`
in that branch is redundant next to `ubwc_enabled = false`, and the bench above
is the measurement such a submission would carry.

Build and probe results for the 0009-less stack stay in
`results/test-ship-no0009.log`.

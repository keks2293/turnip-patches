# A740 optimization plan outside DGC

Date: 2026-11-29. Branch: `a740-opt` = `1b007224a0a` ("armada: the local ship stack
0001-0014, on top of Mesa 27"), no `tu/dgc` commits. Worktree: `/tmp/opencode/mesa27-a740-opt`.

Inputs: the `a740-opt` source, `VP_VULKANINFO_Turnip_Adreno_(TM)_740_26_99_99.json`,
the vkd3d-proton tree, the `turnip-patches` measurement record, and the Teardown run
logs in `dgc/results/raw/`.

Labels: `[measured]` = backed by an artifact in this workspace, `[code]` = verified in
source, `[hypothesis]` = needs a measurement before any code is written.

## 1. What is already closed (do not re-open)

* `[measured]` Driver knobs are exhausted on this hardware. Softfloat, FL 11_1, lower
  resolution, `prefer_gmem`, governor, autotune, `TU_MAX_DRAW_STATES`, inline-uniform
  preamble, gen3 props: zero effect; `big_gmem` -12 %, uncached-as-cache-coherent off
  -8 %, `enable_tp_ubwc_flag_hint` produces artifacts. `turnip-patches/docs/archive/findings-2026-11-19.md`
  §6.1, §13, §15.7.
* `[measured]` The RE4 wall is memory latency and L2 arbitration (UCHE 90 % busy, 39 %
  arbiter stall, ~220 ns to DRAM) at only ~30 % of DRAM bandwidth, with texture reads at
  81 % of traffic. `docs/fdperf-a7xx.md`.
* `[measured]` UBWC coverage is at its hardware ceiling for the ship stack: 44 of 72
  vkd3d format classes carry UBWC, none is linear any more (0005/0010/0011/0012/0014),
  the remaining 28 are cut by hardware (`ubwc_possible` on BC/planar, `has_8bpp_ubwc=false`
  for R8, 96-bit layouts) or by genuine cross-class reinterpretation.
* `[measured]` Gen2 cannot reinterpret UBWC metadata on a format change (exp-1..exp-5,
  exp-6, exp-10). Driver-side tricks for the mutable-format UBWC loss are proven dead;
  only a narrower format list from the application helps.
* `[code]` Turnip already answers the mutable-without-a-list case from the compatibility
  class of the base format (`tu6_mutable_format_list_ubwc_compatible`,
  `src/freedreno/vulkan/tu_image.cc:545-600`), so the remaining UBWC loss is not a
  missing-list artifact.
* `[code]` vkd3d-proton does not call `vkCmdExecuteCommands` anywhere in `libs/vkd3d`
  (only the `vulkan_procs.h` declaration). Bundles are replayed at the D3D12 API level
  (`libs/vkd3d/bundle.c`), and every command list is a primary command buffer
  (`command.c:180`, `:2199`, `:24967`, `memory.c:185`, `swapchain.c:2635`).
  Consequence: eliminating the secondary-command-buffer end flush in
  `tu_EndCommandBuffer` (`tu_cmd_buffer.cc:5465+`) buys nothing for DX12 titles.
  Rejected.
* `[code]` `TU_UBWC` does not exist in this tree. UBWC is decided per image at create
  (`tu_image.cc:488-760`); sizing the UBWC prize needs a temporary "force UBWC off" env
  probe, which is a measurement rig, not a ship feature.
* `[code]` vkd3d's D3D12 resource path never creates "MUTABLE without a format list"
  except for planar (NV12) formats and for the `DISABLE_SIMULTANEOUS_UAV_COMPRESSION`
  workaround, which only `witcher3.exe` carries (`resource.c:372-370`, `:795-852`,
  `device_workarounds.c:116`). The no-list images counted in RE4 therefore come from
  elsewhere (DXVK or imports), which is the still-open question in `findings` §9.4.
* Measured gains of the ship stack stay: 0008 -61..-65 % synthetic (0 % in game),
  0014 -2170 MiB of linear images in game, 0013 19 MISMATCH -> 94/94 EXACT.

## 2. Findings from the current logs that outrank any micro-optimization

1. `[measured]` Teardown has never had a vkd3d pipeline cache. The cache directory
   `build/vkd3d-cache/e6c65bfa78afb7d3/` is empty and every run since 2026-11-28 logs
   `Failed to map read-only cache: .../vkd3d-proton.teardown.exe.cache`, while the other
   titles in `build/vkd3d-cache/` have non-empty directories. Under FEX every shader is
   recompiled from DXBC on every launch, so all startup stutter and first-minute frame
   times in Teardown are a cache problem, not a driver problem. Fix costs nothing: leave
   the run long enough, terminate it so vkd3d flushes the archive, verify the file is
   non-zero, then re-measure. Note the cache key is the driver build id, so a rebuilt
   driver invalidates it again (`findings` §2.4).
2. `[measured]` Turnip fails a submit under Teardown memory pressure:
   `MESA: error: flush_submit_list:135: submit failed: -12 (Cannot allocate memory)`
   in `teardown-patched-20261128-195018.log:693`. This matches the RE4 picture (7.23 of
   7.32 GiB resident, multi-GB swap, the poisoned 1.86 fps runs). A -12 at submit is a
   lost batch, i.e. a visible hitch or corruption, and it is a robustness bug that no
   optimization will hide. Worth a look at the BO/submit-queue allocation path
   (`tu_queue.cc` `flush_submit_list`, `tu_knl_drm_msm.cc:975+`) before any fps work.
3. `[measured]` Teardown does not use DGC at all: `CreateCommandSignature` and
   `ExecuteIndirect` counts are zero in the latest session, so its ~40 fps is the plain
   D3D12/vkd3d path. The engine that does use `ExecuteIndirect` in these logs is
   Starfield (`dgc/results/raw/starfield-patched-*.log`). Any DGC claim must be measured
   there, not in Teardown.

## 3. Prioritized plan

### P0 - Make Teardown a measurement, not a guess

Teardown has never been profiled; every published A740 number is RE4. Needed, in this
order, all of them cheap:

1. Warm the vkd3d cache (item 2.1), then re-run so the measured session is a
   cache-hit session.
2. Same rig as RE4: `scripts/fdperf-sample.sh` with `tools/fdperf/fdperf.cfg-vertex`,
   MangoHud CSV with the p25/`fps < 30` protocol, and the `TU_IMG_INV=1` image inventory
   probe, warm pipeline cache, 40-50 s window, 5-7 min cap (powerd/OOM rule).
3. A CPU/GPU split: `perf_debug()` fallback census plus the existing `TU_DBG_RM_HIST`
   render-mode histogram (`tu_util.cc:668`, `tu_queue.cc:439`) to see gmem/sysmem and
   binning verdicts, plus a timer around `queue_submit` and the draw entry points to size
   the FEX-amplified CPU cost that native measurements put at 0.73 us per `vkCmdDraw`.

Decision gate: CPU-bound under FEX -> only P3 is worth anything; GPU-bound with the RE4
signature -> only texture traffic matters, which the ship stack has already taken as far
as the hardware allows; neither (stalls, faults, memory) -> P2.

### P1 - Fix the memory-pressure failure mode

`[code]`-adjacent to item 2.2. Deliverable: the cause of the -12 at
`flush_submit_list:135` and either a driver-side bound (fewer live BOs, earlier
eviction, respecting the memory budget) or an explicit statement that the kernel rejected
the submit and how the driver should recover. This is a stability win that also removes
the poisoned-run class of measurements.

### P2 - Cheap, bounded experiments, one afternoon each, all gated by P0

1. `[code]` `tu_enable_ssbo_emulation` / `tu_enable_texel_buffer_emulation`
   (`tu_device.cc:86-92`, `:1211-1218`; `TU_D3D12_MAX_STORAGE_BUFFER_RANGE_BYTES` = 2 GiB,
   texel buffer = 512 M elements). A740 advertises 128 MiB / 128 M elements today, which
   the dump confirms. The upstream drirc enables these only for engine-matched UE5
   titles (`00-turnip-defaults.conf:60-64`, plus per-game entries), so an idTech-style
   title never gets them. Test as an A/B only if the traces show vkd3d splitting a large
   `RWByteAddressBuffer`/structured buffer or Turnip logging fixups; the flag costs SSBO
   address math in every shader, so a global default must be measured, not assumed.
2. `[code]` `tu_independent_icache_miss` is a prop set only for FD750
   (`freedreno_devices.py`), so `TU_FORCE_PROPS` (patch 0007) plus drirc can A/B it for
   free. +2.4 % is on record for one gen3 title. Untested on gen2: watch for faults.
3. `[hypothesis]` UBWC prize sizing: a temporary env-forced `ubwc_enabled = false`
   (measurement rig, not shipped) A/B'd against the default, plus fdperf UCHE busy and
   arbiter stall. This is the only way to bound what the remaining 28 classes cost; it has
   never been run.
4. `[hypothesis]` MSAA resolve traffic: vkd3d resolves outside a render pass, so
   `vkCmdResolveImage` re-reads every sample from sysmem (`tu_clear_blit.cc:1147,1197`).
   At 4x MSAA that is a 4x re-read of the largest buffers. Count it with the `perf_debug`
   census first; a fix belongs in the vkd3d fork (resolve through the store op), not here.

### P3 - CPU-side per-call cost, only if P0 says CPU-bound

`[code]` inspection of `a740-opt` found the hot entry points already lean:
`vkCmdPushConstants` is a memcpy, `vkGetDescriptorEXT` writes pre-baked descriptors with
no layout lookup, descriptor-buffer binds are offset adds, occlusion queries are a single
`CP_EVENT_WRITE7`, and the msm submit path builds syncobj arrays without BO-list churn.
Remaining suspects are generic: full `cmd->state.dirty = ~0u` re-emission, the
subsampled apron malloc in `tu_cmd_render_tiles`, the global `bo_mutex` in
`tu_device_lookup_bo_by_iova`, and `WAIT_FOR_IDLE` placement around barriers. Only
profile data justifies touching these.

### P4 - Capability gaps (correctness or reach, not fps)

| Gap | Consequence | Assessment |
| --- | --- | --- |
| `VK_EXT_fragment_shader_interlock` | vkd3d `ROVsSupported = false`, so FL 12_1 is unreachable and ROV shaders fail PSO creation | the only thing capping this device at FL 12_0; per-pixel serialization on a tiler, no register basis in the tree; spike feasibility before any commitment |
| `VK_KHR_ray_tracing_pipeline` | DXR tier 0 although `KHR_acceleration_structure` and `KHR_ray_query` are exposed (A740 has `ray_intersection`) | the largest real driver gap over hardware; large feature, wrong shape for a fork |
| `VK_EXT_fragment_shader_barycentric` | `SV_Barycentrics` shaders fail PSO creation; vkd3d reports `BarycentricsSupported = false` | *not* mostly plumbing: ir3 emits only the vec2 interpolation sysvals, the extension's vec3 `load_barycentric_coord_*` is unhandled and no a7xx register names barycentrics; RADV needed its own lowering pass. Nothing else is gated here - we expose no mesh shaders, so vkd3d's UE5 "disable mesh shaders without barys" workaround never fires, and its emulation path is AMD-only. Reopen on a `VKD3D_DEBUG=warn` line from a game we actually want to run. Details: backlog row P3 |
| `VK_EXT_calibrated_timestamps` | vkd3d's `GetClockCalibration` and present pacing get nothing | on msm it needs both `has_persistent_counter` (gen3-only prop, `tu_device.cc:217`) and a `device_get_calibrated_timestamps` backend, which only kgsl implements (`tu_knl_kgsl.cc:2070`); not a two-line patch and negligible game payoff |
| `VK_EXT_depth_bias_control`, `VK_EXT_image_sliced_view_of_3d`, `shaderSharedInt64Atomics`, `KHR_maintenance10` | isolated artefacts, refused slice casts, one OPTIONS9 bit, one DR flag | opportunistic only |
| shader object, mesh shaders, 8x MSAA, wave32, f16/f64 details, depth-stencil resolve modes, external memory host | vkd3d degrades gracefully or the hardware has no path | do not pursue |

Baseline that needs no work: descriptor buffer, push and mutable descriptors, GPL, shader
module identifier, sync2, timeline, maintenance 1-9, dynamic rendering plus
local-read/unused-attachments/feedback-loop, EDS1-3, sampler filter minmax, depth clip,
BC1-BC7 sampled+filter, integer dot product. The device already reports FL 12_0 and
SM 6.6 through this driver.

## 4. Ordering

1. Warm the Teardown vkd3d cache and take the first real Teardown profile (P0).
2. Chase the `-12` submit failure (P1).
3. Run whichever P2 experiments the P0 profile justifies, one at a time, inside a single
   build, with the documented p25 protocol.
4. P3 and P4 stay parked until a measurement asks for them.

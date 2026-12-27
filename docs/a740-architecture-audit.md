# A740 architecture optimality audit (driver-only)

Scope: A740 / A7XX gen2, no DGC, no game/Wine runs, no FPS claims. The audit
asks whether Turnip's hardware-sensitive decisions are justified for this
specific GPU, using deterministic workloads and packet/geometry/timing
evidence. Gen3 behaviour is out of scope.

## Hardware facts used by this audit

- A740 is a tile-based renderer with GMEM. GMEM layout, tile geometry and
  binning decide where framebuffer traffic lands.
- The deterministic census observes `tile_align_w=96`, `tile_align_h=32`,
  `gmem_align=24576`. Attachments with `cpp=1` force `tile_align_w=192` and
  `block_align_shift=2`.
- `usable_gmem_size_gmem` and the `AVOID_CCU` layout are limited by
  `config_gmem.color_ccu_offset` / `depth_ccu_offset`.
- UBWC reinterpretation on gen2 requires one known
  `fd6_ubwc_compat_mode()` for both formats; the gen3
  `ubwc_all_formats_compatible` widening was reverted.
- CCU color/depth domains need explicit clean/invalidate/WFI semantics. WFI
  reduction was already closed as a negative result in `results/wfi-census.log`.
- fdperf characterization: UCHE/L2 arbitration and ~220 ns UCHE→VBIF latency,
  not a pure bandwidth ceiling. This makes load/store, resolve and tile/bin
  decisions more important than generic "less bandwidth" arguments.
- LRZ/fast-clear is correctness-sensitive and is audited by skip/dirty census
  only, not by speculative semantic changes.

## Decision map

| Decision | Code | Hardware reason | Audit evidence | Status |
|---|---|---|---|---|
| GMEM vs sysmem | `tu_cmd_buffer.cc:1419+`, `tu_autotune.cc:1795+` | GMEM avoids DRAM framebuffer traffic but adds tile/load/store/resolve work | mode, reason string, forced-mode GPU/CPU ns | measured below |
| HW binning | `tu_cmd_buffer.cc:1386+`, `tu_device.h:561+` | binning reduces repeated draws but has VSC/tile constraints | `binning_possible`, `binning_useful`, tile/pipe counts | measured below |
| FDM | `tu_pass.cc:1201+`, `tu_tile_config.cc` | FDM changes FS invocation count and tile geometry | forced `gmem,fdm` round, tile count | measured below |
| GMEM allocation | `tu_pass.cc:769+` | fixed GMEM blocks and CCU offsets | `results/gmem-alloc-census.log` | closed negative for current workloads |
| Staging copies / UBWC | `tu_clear_blit.cc`, `tu_image.cc` | gen2 UBWC storage compatibility is format-dependent | 0018 census and copy benchmark | no new generic census without a concrete change |
| CCU/WFI | `tu_cs.h`, `tu_cmd_buffer.cc` | CCU domains require coherent clean/invalidate | `results/wfi-census.log` | closed negative |

## Method

Builds used podman, `/tmp` build directory and ccache, `-j2`, and no game/Wine
process. Final `.so` and ICD were copied to persistent `out/` immediately after
the build, with the ICD `library_path` pointing to that persistent `.so`.

Scripts:

- `scripts/run-architecture-audit.sh` collects decision logs with
  `TU_DEBUG=arch_audit,gmem_alloc_census` and then runs timing rounds with the
  clean base driver.
- The timing workload is `tests/a740-candidates-bench.c`: 20 warmup and 200
  timed iterations, one ICD via `VK_DRIVER_FILES`/`VK_ICD_FILENAMES`, CPU
  `CLOCK_MONOTONIC_RAW` around submit+wait and GPU timestamp queries converted
  with `timestampPeriod`. Baseline/candidate or mode order alternates and is
  reversed on even rounds. Results are reported as GPU/CPU ns median/p5/p95.

Diagnostic log timings are not performance evidence. All performance statements
below are synthetic ns results, not FPS claims.

## Findings

Full numbers and artifact hashes are in `results/architecture-audit.log`; raw
logs are under `results/raw/architecture-audit/`.

- All three measured workloads selected **sysmem** with reason
  `Too few draws to tune`. This was correct for `clear` and `secondary`:
  forced GMEM is +110.61% and +56.33% GPU p5 respectively, and forced FDM is
  worse again. The autotuner's conservative small-renderpass rule is justified
  on those paths.
- FDM has no upside in this workload set. It is clearly worse on `clear` and
  `secondary`; on `cmdbuf` plain GMEM (-6.02% GPU p5) is better than
  `gmem,fdm` (-3.70%).
- Binning is not a bottleneck here: `nobin`/`forcebin` are within noise, and
  the observed VSC geometry is only `tile_count=1x4` or `1x1`.
- The only positive signal is `cmdbuf`: forced GMEM wins 4/4 rounds at -6.02%
  GPU p5 (666848 ns vs 709531 ns), while every tiny renderpass is sent to
  sysmem by the small-renderpass rule. This is a synthetic single-attachment
  clear/renderpass repeated 32 times per iteration, so it is a candidate for a
  narrow autotuner experiment, not a reason to change the global heuristic.
- `unaligned_store` has no measurable effect in the default sysmem workloads,
  as expected.

The packet-level follow-up is in `results/architecture-packet-diff.log`: the
`cmdbuf` win comes from an extra barrier-induced CCU invalidate pair that
sysmem pays on every repeated clear pass. `secondary` has no such barrier, so
forced GMEM only adds resolve packets and is much slower. The environment-knob
probe in `docs/a740-small-rp-autotune.md` shows that `profiled` / `profiled_imm`
plus `tune_small` capture about -4.5% GPU p5 on `cmdbuf` while leaving
`secondary` and `clear` at sysmem.

No semantic driver change was made by this audit. The follow-up was the narrow
opt-in autotuner change in `patches/candidate/0030-turnip-profiled-small-rp.patch`, with
CTS and deterministic A/B; no game/Wine run or FPS claim is implied.  That
candidate was deleted 2026-12-27 (+10.46% CPU p5 on its own target shape, tuner
direction closed); record in `patches/dropped/README.md`.

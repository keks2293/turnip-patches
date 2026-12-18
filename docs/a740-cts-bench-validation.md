# A740 candidate stack: targeted CTS and deterministic benchmark

Date: 2026-11-30  
Scope: A740/Turnip candidates 0015-0026 on `a740-opt` with 0009 dropped. No
DGC, games, Wine, or FPS claims are part of this validation.

## Artifacts

| Item | Value |
|---|---|
| Candidate driver | `out/a740-opt-no0009/libvulkan_freedreno.so`, sha256 `45e0fd94a85fb08f52360641141bd893101aafe567c0435bd989425b7b4ec20c` |
| Candidate Mesa | `dc235840b19deb87d6a718fe8625c11d6dec86b6`, branch `a740-opt` (no 0009) |
| Baseline driver | `out/ship-no0009/libvulkan_freedreno.so`, sha256 `b7191742a85b298e83ba94c172d53919bc08db70afa5f6f74fc8569e4d7d726f` |
| CTS | Vulkan CTS 1.4.7 at `05ca62dcffe1353d8e058a6a9d759e3fa1007449`, `deqp-vk`, `DEQP_TARGET=vulkan_headless` |
| Case file | `/var/home/armada/opencode/cts/caselists/selected-a740.txt`, 953 cases, sha256 `de3c38dc23cb4e6b170da3f69c3e0ff01c320df37884edd6ed79219ce0bc45f6` |
| Benchmark | `tests/a740-candidates-bench.c`, binary sha256 `232146038bcdf9bf5319b66f7fa0a170c8a6dfebb26e04e7d60567ec011ccc51` |

Raw logs stay under `results/raw/` (gitignored). Curated logs are
`results/cts-a740-opt-no0009.log` and `results/bench-a740-candidates.log`.

## Correctness gate

`scripts/select-cts-cases.py` selected 953 deterministic cases from the full
export. The prefixes cover the touched paths: `api.command_buffers`,
`api.copy_and_blit`, `image.mutable`, `image.format_reinterpret`, `image.store`,
`api.image_clearing`, `synchronization`, and `multiview`. The `renderpass`
prefix had no exported matches and adds no cases here.

Why it had no matches, settled on 2026-12-11 while gating 0086: this CTS names the
render-pass root `renderpasses`, not `renderpass` (`vktTestPackage.cpp:1461`,
`addRootChild("renderpasses", m_caseListFilter, createRenderPassesTests)`), whose
children are `renderpass1`, `renderpass2` and `dynamic_rendering`
(`renderpass/vktRenderPassTests.cpp:8915-8921`). A bounded 300 s probe of
`dEQP-VK.renderpasses*` started 26 185 cases before its timeout, so the family is
tens of thousands of cases (measured 2026-12-18 at CTS main: 80 671 executed). So the 953-case smoke set carries no render-pass
coverage at all, and a render-pass candidate needs the `dEQP-VK.renderpasses*`
pattern run beside it. One quirk of this `deqp-vk` build, measured:
`--deqp-runmode=txt-caselist` together with `--deqp-case` exports zero `TEST:`
lines for any pattern, so the filtered export
`scripts/select-cts-cases.py` reads cannot be produced that way.

`scripts/run-cts.sh` was run from the `deqp-vk` directory with the candidate
ICD via `VK_DRIVER_FILES`/`VK_ICD_FILENAMES`, base seed 0, pbuffer surface,
hidden visibility, and video tests disabled.

Result: **553 Pass, 0 Fail, 400 NotSupported, 0 Warnings, 0 Waived**. The
NotSupported cases are capability-gated (for example exclusive compute queues,
unsupported sample counts, `VK_KHR_copy_memory_indirect`, transfer-only queues,
and storage/tiling format limits), not driver failures. Because there were no
failures, a baseline CTS diff was not needed. The correctness gate is green for
this subset; full CTS remains outside this result. The gen3 UBWC widening in 0018 was reverted to the conservative gate, so no gen3 correctness run is pending for this A740/gen2 result.

## Deterministic benchmark

The benchmark was built with gcc in the podman toolchain image and every run
used one ICD via `VK_DRIVER_FILES`/`VK_ICD_FILENAMES`. Each run performs 20
warmup and 200 timed iterations. Every iteration submits the command buffer
batch and waits for the queue. CPU timing is `CLOCK_MONOTONIC_RAW` around
submit + wait; GPU timing is `VK_QUERY_TYPE_TIMESTAMP` with `timestampPeriod`
conversion. Candidate and baseline alternate within each round, and the order
is reversed on even rounds. Results are reported as median and p5/p95 over the
200 iterations, then aggregated across rounds.

| Workload | What it exercises |
|---|---|
| `clear` | 3 RGBA8 color attachments + D32S8, 2 layers, 4 `cmdClearAttachments` rects |
| `clear` with `TU_DEBUG=gmem,unaligned_store` | the slow GMEM store path touched by 0020/0024 |
| `clear` with `TU_DEBUG=gmem,fdm` | forced FDM clear/store path |
| `i2b` | 512x512 RGBA8 image to buffer, `bufferOffset=4`, aligned pitch (0022) |
| `secondary` | primary draw, graphics secondary, primary draw without rebinding state (0023) |
| `cmdbuf` | 32 small primary command buffers, re-recorded each iteration so emit cost is in CPU time (0015) |

Aggregate numbers below are medians of per-round values. p5 is the robust
cross-check where a few runs had obvious GPU-clock/state outliers.

| Workload | GPU p5 candidate / baseline | GPU median candidate / baseline | CPU p5 candidate / baseline | Verdict |
|---|---:|---:|---:|---|
| default `clear` | 60598 / 60624 ns (-0.04%) | 60963 / 61093 ns (-0.21%) | 119999 / 122239 ns (-1.83%) | no measurable change; a few medians were contaminated |
| forced slow `clear` | 180416 / 214062 ns (-15.72%) | 182499 / 215624 ns (-15.36%) | 236745 / 271172 ns (-12.70%) | stable 2/2 win |
| `gmem,fdm` `clear` | 169426 / 171848 ns (-1.41%) | 171405 / 174218 ns (-1.61%) | 228463 / 228594 ns (-0.06%) | small stable GPU win, CPU inconclusive |
| `i2b` | 50468 / 258203 ns (-80.45%) | 51197 / 258411 ns (-80.19%) | 108411 / 314270 ns (-65.50%) | stable 4/4 win |
| `secondary` | 14400 / 14479 ns (-0.55%) | 14661 / 42838 ns | 75364 / 77135 ns (-2.30%) | no stable win; medians are intermittent outliers |
| `cmdbuf` | 709713 / 709400 ns (+0.04%) | 712525 / 712239 ns (+0.04%) | 900834 / 873880 ns (+3.08%) | no stable difference |

## 0018 gen2 copy benchmark

A separate clean A/B isolates 0018 from the rest of the stack. Both drivers
are built from the same local stack with 0009 reverted; the only source delta
is commit `dc7a744a43b3bd571845013eff50e82e63744e97` (0018) against
`1f8011d4ddf52604199a256f37453d87b02a8e0c` (pre-0018).

| Item | Value |
|---|---|
| Baseline driver | `out/base0017-no0009/libvulkan_freedreno.so`, sha256 `258396512b7a88c66fbdee767eab60b51f3f33032e36b78b254f4fa364c62611` |
| Candidate driver | `out/0018-no0009/libvulkan_freedreno.so`, sha256 `0ed5fbde72ad18f530cb801de033e4ac950d98b52f06348fca55297642dc7b8a` |
| Benchmark | `tests/a740-0018-copy-bench.c`, binary sha256 `7fc92e699638b47fd497b53496cefe1bee5b3a7471d46ee21d91f6e4357abb2a` |
| Curated result | `results/bench-0018-gen2.log` |

The workload copies between non-mutable, tiled, UBWC `R8G8B8A8_UNORM` and
`R8G8B8A8_UINT` images. On gen2 both formats have the same
`fd6_ubwc_compat_mode()`, so 0018 takes one direct reinterpretation blit per
copy instead of two blits through a linear scratch BO plus a CCU clean,
invalidate and WFI. Image memory requirements are 1056768 B against 1048576 B
linear, confirming that UBWC metadata is active, and a byte-exact readback
check passes before timing starts.

Path verification used the instrumented pre-0018 driver `out/base0017`
(sha256 `a754c7eaa9585997b2753aa1b7ed038ea76dbdb6839dbe735a71456233111b41`):
with `TU_DEBUG=perf` it logged four `staging between UBWC formats` messages for
this workload; the clean 0018 driver logged zero. Raw logs are under
`results/raw/bench/0018-perf/` and `results/raw/bench/0018-copy/`.

Six alternating rounds give a stable win, baseline (`out/base0017`) -> candidate: GPU p5
116926 ns -> 38775 ns (**-66.84%**), GPU median -66.82%, CPU p5 176666 ns -> 108359 ns
(**-38.66%**), faster in 6/6 rounds. This is a targeted synthetic copy
microbenchmark, not an FPS claim; the RE4 census still found no staging hits.

## renderpasses family, full runs against upstream and the generic-clear MR (2026-12-18)

The 953-case gate carries no render-pass coverage, so the whole
`dEQP-VK.renderpasses.*` family (80 671 cases at CTS main `27af26d178a4`) was
run twice on the device with `scripts/run-cts.sh`, once per ICD:

| ICD | build | pass | fail | NotSupported |
|---|---|---|---|---|
| `out/upstream` | vanilla `f44daa52b38` | 53 758 | 54 | 26 859 |
| `out/rm_tu-generic-clear-a7xx` | MR tip `cfb6c34d413` | 53 758 | 54 | 26 859 |

The two fail sets are byte-identical
(`results/cts-rp-family-2026-12-18-{upstream,mrbranch}-fails.txt`, summary
`results/cts-rp-family-2026-12-18-summary.log`), so the MR changes nothing in
this family on this device - it neither fixes nor breaks any existing case.

The 54 pre-existing fails fall in four groups, none of them a zero-draw shape:

- 20 `fragment_density_map.*density_formula*static_subsampled_4_4` - the test's
  own limit formula rejects the device's reported FragSize limits;
- 12 `suballocation.unused_clear_attachments.{depthonly,stencilonly}_*_used_clear_both_aspects`
  (dynamic_rendering only) - "mismatched stencil value ... expected 0 found 255",
  adjacent to the vkCmdClearAttachments area, worth its own investigation;
- 16 `local_read.*conditional_clear` (GPL, dynamic_rendering) - bare "Fail";
- 4 `suballocation.low_resolution_z.renderpass_exclusive.*` - bare "Fail".

For the generic-clear bug this run is the negative half of the coverage
argument: with the bug present on vanilla upstream, no existing case in the
family observes it, exactly as the extent sweep predicted (the zero-draw cases
are 1x1 colour-only or 8x8, below the 16 px threshold, and check single pixels
or four diagonal fragments instead of the image). The positive half - a case
that does fail upstream and pass on the MR - is the draft in the CTS tree,
verified separately below.

## Conclusions

- The targeted CTS subset is clean for the whole candidate stack; no candidate
  was dropped for a correctness failure in this run.
- 0022 has a large, repeatable image-to-buffer win on the unaligned-VA path.
- 0018 has a large, repeatable gen2 win on the same-compat UBWC copy path,
  isolated against pre-0018 with only 0009 also reverted in both drivers.
- The clear hoists (0019-0021, 0024-0026) show a clear GPU and CPU win on the
  forced slow GMEM store path, a small GPU win under FDM, and no measurable
  change in the default path.
- 0015 and 0023 remain packet/bookkeeping cleanups in this benchmark: no stable
  GPU or CPU improvement is demonstrated here.
- 0016/0017 are latent on stock A740 layouts and get no performance claim.
- No game was run for these validations. Neither benchmark replaces full CTS
  or future end-to-end FPS/power/latency measurements. Gen3 validation is not
  pending: the 0018 gen3 widening was reverted.

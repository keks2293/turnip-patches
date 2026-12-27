# A740 small-renderpass autotune probe (driver-only)

Scope: A740 / A7XX gen2, no DGC, no game/Wine run, no FPS claim. This probe
asks whether the `cmdbuf` signal from `docs/a740-architecture-audit.md` can be
captured by existing autotuner controls rather than a new heuristic.

## Why this probe exists

`results/architecture-packet-diff.log` explains the signal: `cmdbuf` repeats 32
tiny clear render passes, each followed by a
`COLOR_ATTACHMENT_OUTPUT -> ALL_COMMANDS` / `COLOR_ATTACHMENT_WRITE ->
MEMORY_READ` barrier. Sysmem pays one extra CCU invalidate pair per pass;
GMEM trades it for extra resolve packets and wins 4/4 rounds at -6.02% GPU p5.
`secondary` has no such barrier and forced GMEM is +56.33% GPU p5. The default
`Too few draws to tune` sysmem rule is therefore correct for `secondary` but
not obviously optimal for repeated tiny clear passes.  (2026-12-03: with 0060 that rule no longer
applies to the bandwidth estimator; the estimator's answer for these three workloads is SYSMEM for
all of them, so the workloads above behave as before apart from the counter pair, audit 12.24.)

Turnip already has two opt-in knobs relevant here:

- `TU_AUTOTUNE_FLAGS=tune_small` enables the autotuner for render passes with
  fewer than five draws.
- `TU_AUTOTUNE_ALGO=profiled` / `profiled_imm` learn per-renderpass timings.

## Method

Clean driver: `out/gmem-alloc-base/libvulkan_freedreno.so`, sha256
`e09b0015c710c835fb540156e390edb599a9f7eae4e0ad3d8a3891b210630164`.
Benchmark: `out/bench/a740-candidates-bench`, sha256
`232146038bcdf9bf5319b66f7fa0a170c8a6dfebb26e04e7d60567ec011ccc51`.
Runner: `scripts/run-autotune-small-rp-ab.sh`.

Four alternating rounds, reversed on even rounds. Each run is 20 warmup and
200 timed iterations, CPU `CLOCK_MONOTONIC_RAW` around submit+wait, GPU
timestamps converted with `timestampPeriod`. Values below are medians of
per-round GPU medians and p5 values. Raw logs are in
`results/raw/autotune-small-rp/`. No game/Wine run and no FPS claim.

## Results (synthetic ns)

| workload | variant | GPU median ns | GPU p5 median ns | min GPU p5 ns | p5 wins vs default |
|---|---|---:|---:|---:|---:|
| cmdbuf | default | 712239 | 709505 | 709166 | - |
| cmdbuf | tune_small | 719296 | 715442 | 715312 | 0/4 |
| cmdbuf | profiled_tune_small | 681432 | 677291 | 677239 | 4/4 |
| cmdbuf | profiled_imm_tune_small | 681224 | 677187 | 676979 | 4/4 |
| cmdbuf | prefer_gmem_tune_small | 670989 | 666953 | 666874 | 4/4 |
| secondary | default | 42968 | 14400 | 14322 | - |
| secondary | tune_small | 29166 | 28880 | 14427 | 0/4 |
| secondary | profiled_tune_small | 29322 | 29166 | 14635 | 0/4 |
| secondary | profiled_imm_tune_small | 14999 | 14739 | 14687 | 1/4 |
| secondary | prefer_gmem_tune_small | 45260 | 22499 | 22447 | 1/4 |
| clear | default | 61041 | 60624 | 60572 | - |
| clear | tune_small | 61276 | 60807 | 60781 | 0/4 |
| clear | profiled_tune_small | 61380 | 60989 | 60937 | 0/4 |
| clear | profiled_imm_tune_small | 61250 | 60989 | 60937 | 0/4 |
| clear | prefer_gmem_tune_small | 128880 | 127578 | 127552 | 0/4 |

`secondary` has broad clock/state outliers in rounds 1 and 3, so its `min
GPU p5` column is the reliable cross-check. It shows no profiled win and
confirms that preferring GMEM is +56.8% GPU p5 there. `cmdbuf` and `clear` are
stable.

Mode histogram (`TU_DBG_RM_HIST=1`, one run per variant, not timed):

| workload | variant | sysmem | gmem |
|---|---|---:|---:|
| cmdbuf | default | 64 | 0 |
| cmdbuf | profiled + tune_small | 37 | 27 |
| cmdbuf | profiled_imm + tune_small | 37 | 27 |
| secondary | default / profiled / profiled_imm | 1 | 0 |
| clear | default / profiled / profiled_imm | 1 | 0 |

The profiler is not selecting GMEM for every tiny pass; it mixes decisions and
still captures -4.5% GPU p5 on `cmdbuf`. Plain `tune_small` with the default
bandwidth heuristic is slightly worse (+0.84% GPU p5) and does not capture the
win. This matches the code: the bandwidth estimate sees `gmem_bw=4`,
`sysmem_bw=4` and cannot distinguish the barrier pattern; measured profiling
can.

## Candidate change

`patches/candidate/0030-turnip-profiled-small-rp.patch` lets `PROFILED` and
`PROFILED_IMM` tune small render passes without requiring the separate
`tune_small` flag. Default bandwidth behaviour is unchanged. This is opt-in for
users who already select a profiled algorithm.  The patch file was deleted
2026-12-27 in the fiction/overhead cleanup (+10.46% CPU p5 on its own target
shape, tuner direction closed); the idea and the rejection are recorded in
`patches/dropped/README.md`.

Verification (`results/bench-0030-small-rp.log`, four alternating rounds):

| workload | base profiled GPU p5 | candidate profiled GPU p5 | delta | candidate CPU p5 delta |
|---|---:|---:|---:|---:|
| cmdbuf | 710390 | 677343 | -4.65% | +10.46% |
| secondary | 14322 | 14765 | +3.09% | -2.14% |
| clear | 60572 | 60989 | +0.69% | +0.40% |

Default-env controls are unchanged, and the mode histogram confirms the
candidate selects GMEM for 27/64 `cmdbuf` passes while leaving `secondary` and
`clear` at sysmem. Targeted CTS is green (553 Pass / 0 Fail / 400 NotSupported,
`results/cts-0030-profiled.log`). This is a narrow opt-in GPU/CPU tradeoff, not
a general win.

## Boundary

- This is a narrow, synthetic repeated-clear signal; no game-level or FPS
  conclusion is implied.
- Do not enable small-RP tuning for the default bandwidth algorithm.
  **Corrected 2026-12-03** (audit 12.24, candidates 0059/0060): this line was a guess about what
  opening the estimator to small passes would cost, and the cost turned out to be a per-pass
  sample-counter pair, measured at ~170 ns (+0.5% to +0.8% on a command buffer of 32 tiny clear
  passes that the estimator answers SYSMEM anyway) against 9% to 22% for a small pass whose mode
  was wrong.  `TU_AUTOTUNE_FLAGS=small_rp_decide` now does it for the bandwidth estimator by
  default (`results/rp-mode-small-rp.log`); the algorithms measured above (`profiled`,
  `profiled_imm`) still keep the refusal, which is what this document's identity argument is
  actually about.
- Any semantic change needs the targeted CTS clear/secondary/cmdbuf subset and
  deterministic A/B before it can be called a win.

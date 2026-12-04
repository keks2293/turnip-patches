# RE4 NV12 tiling A/B kit (0009 isolation)

Goal: decide whether the suspected RE4 cutscene regression after 0009 comes
from keeping NV12 + MUTABLE tiled (`TILE6_3`) or from the path being unavailable
before 0009. No FPS claim is made without the windowed MangoHud numbers below.

## Builds

All three ICDs are built from the pre-drop local ship stack `1b007224a0a`
(0001-0014, including 0009), not from the later optimization branch, so the
only differences are the ones listed here. Each ICD points to its own
persistent `.so` in the same directory. The working stack dropped 0009 at the time
(the drop note is in the 0009 patch header now), so `tiled` here describes the old p14 behavior, not the
current stack.

| variant | source change | expected NV12 + MUTABLE + SPARSE layout |
|---|---|---|
| `tiled` | ship stack as-is (0009 applied) | `TILE6_3`, UBWC off |
| `fallback` | 0009 reverted only | create rejected by 0004; game takes a different path |
| `linear` | 0009 reverted plus sparse-gate bypass | `TILE6_LINEAR`, UBWC off |

Diagnostic diffs: `patches/diag/nv12-ab-0009-revert.patch` and
`patches/diag/nv12-ab-0009-revert-linear-gate.patch`. They are diagnostic only.
The `linear` build knowingly violates the sparse-block addressing invariant,
because sparse bookkeeping describes a tiled layout; it exists only to measure
whether the old linear layout was faster on this one video surface.

Artifacts:

- `out/nv12-ab/tiled/freedreno_icd.hostout.json`
- `out/nv12-ab/fallback/freedreno_icd.hostout.json`
- `out/nv12-ab/linear/freedreno_icd.hostout.json`

Build recipe (already done): checkout `1b007224a0a`, apply the diagnostic diff,
build in podman with `-j2` and build/ccache under `/tmp`, copy the `.so` and the
host ICD into the corresponding `out/nv12-ab/` directory.

## Measurement protocol

`run-game.sh icd` with `HUDLOG=100 HUDINTERVAL=100` and `TAG=nv12ab-<variant>`.
The MangoHud config includes `ram,vram`; `elapsed` in the CSV is nanoseconds.

The intro is the first 40 s, but the startup stall ends around 15 s and its
length varies between runs. The scene-aligned video window is therefore
**15-35 s**; the raw **0-20 s** and **20-40 s** windows are only useful for
seeing where the stall ended. The **40-50 s** window (3D main menu) is the
control: it should not contain the NV12 video path and therefore should not
move with the layout change. Compare p25 fps, mean frametime with stalls
(>= 100 ms) excluded, `ram_used` and `gpu_vram_used` only within the same
window; do not compare a raw whole-run median.

Reproduce the analysis:

```sh
python3 scripts/nv12-ab-report.py results/raw
python3 scripts/nv12-ab-report.py results/raw -r2
# optional per-window detail:
python3 scripts/fps-window.py results/raw/nv12ab-tiled.csv 15 35
```

## Interpretation

- `linear` clearly faster than `tiled` in 20-40 s, with 40-50 s unchanged:
  tiling is ineffective or actively costly for this write-once video surface;
  0009 is a plausible cause of the cutscene drop.
- `linear` about equal to `tiled`, but `fallback` different: the change is
  mostly about which create/copy path is available, not about tiling itself.
- `linear` slower than `tiled`: tiling helps sampling and 0009 is not the cause.
- No difference in either window: the hypothesis is not supported; do not
  claim an FPS regression from 0009.

## Results

Two 100 s rounds were run, the second in reverse order to catch drift. All
three runs in each round loaded the intended ICD (checked from the curated
log) and used DirectX12. `scripts/nv12-ab-report.py` gives:

| round | variant | intro 15-35 s p25 | med fps | mean ft <100 ms | stalls | menu 40-50 s p25 | menu ft <100 ms |
|---|---|---:|---:|---:|---:|---:|---:|
| 1 | tiled | 50.38 | 81.69 | 16.99 ms | 10 | 26.40 | 27.46 ms |
| 1 | fallback | 59.38 | 87.13 | 13.70 ms | 4 | 26.05 | 34.89 ms |
| 1 | linear | 55.31 | 93.24 | 14.83 ms | 1 | 26.10 | 34.00 ms |
| 2 | tiled | 49.31 | 85.21 | 15.86 ms | 3 | 26.33 | 37.42 ms |
| 2 | fallback | 46.94 | 82.67 | 15.40 ms | 14 | 26.62 | 27.35 ms |
| 2 | linear | 43.97 | 68.98 | 17.56 ms | 5 | 25.89 | 37.57 ms |

Driver hashes (`results/raw/nv12ab-sha256.txt`):

- tiled `717c4bd80e181b39febec3f61425e562e690931b86b7633c9667cc3da6d9875e`
- fallback `c7221b82cb75361ed7ae89408d9535bdef7569e98bd5cf8570ecac789ded98f7`
- linear `18062fc149a59d4431bfd693815eecedd877a47c34d1639595d8013349048e00`

### Interpretation

The ordering is not reproducible. Round 1 puts `fallback` ahead of `linear`
and `tiled`; round 2 puts `linear` last and `tiled` first. The 40-50 s control
also flips (round 1 favours `tiled`, round 2 favours `fallback`), so the
difference is dominated by run-to-run variation in startup stalls, clocks and
scene timing, not by the NV12 layout. `ram_used` and `gpu_vram_used` are
identical (~0.01 GiB / 0.00 GiB) in all six runs.

**Conclusion:** this A/B does not support the claim that 0009's tiled NV12
causes the cutscene drop. Tiling may still be inefficient for write-once video
in principle, but no stable FPS cost was measured here. Do not report a 0009
regression from these numbers. A stronger test would need more repetitions or
a command-stream/traffic measurement of the NV12 copy/sample path; neither was
done in this series.

**Decision after the runs:** 0009 is dropped from the working stack anyway,
because it bought no measured FPS and the tiled NV12 + MUTABLE reinterpretation
was never proven byte-exact on the sampling path. This is a conservative
correctness choice, not an FPS result. See the header of `patches/0009-turnip-nv12-mutable-keep-tiling.patch`.

Raw CSVs, summaries and run logs stay in `results/raw` (gitignored). The
curated `results/game-icd-nv12ab-*.log` files are local-only as well; they are
not part of this commit.

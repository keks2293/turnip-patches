# Mesa 27.0-devel: migration and rebase of the 0001-0012 stack

**Archived.** The record of moving the 0001-0012 stack from Mesa 26.2 onto `27.0-devel`,
verified 17.11.2026. The ship line has moved on since; the release set is in
[`../../patches/INDEX.md`](../../patches/INDEX.md). What of this document was still
operative - the SD-card rules, the images, the driver and probe builds - lives in
[`../build.md`](../build.md). Kept here: the rebase matrix, which upstream symbol made each
patch conflict, and the dated reproductions.

Original verification date: 17.11.2026.

- Base: Mesa main, commit `6dfa32a85f91f2227e4003d13e51eb24be7892b8`
  (2026-11-17), `VERSION` = `27.0.0-devel`.
- Method: `git apply --check` of each patch in order on a clean tree,
  then applying the whole stack and comparing the resulting tree with the tree
  built by sequential commits (`git diff --quiet` -> identical).
- "Turnip 27" in the handheld community is exactly `27.0.0-devel` (builds from
  Banners-Turnip, StevenMXZ, etc.). These are Android/AdrenoTools packages; they
  must not be used on Linux/mainline-msm, the driver is built from source.

## Outcome

- **6 of 12** patches applied to 27.0-devel without edits:
  0003, 0006, 0009, 0010, 0011, 0012.
- **5 required a rebase**: 0001, 0002, 0004, 0005, 0008; one applied
  "cleanly" by context but broke the build and required an edit: 0007
  (the `TU_FORCE_PROPS` table referenced two props removed in 27).
- After the edits all 12 apply in order on a clean tree **and
  build**.
- Semantics did not change. The edits are context and names only, apart from three
  cases: 0002 (upstream already added one of the chip-ids), 0008 (upstream
  renamed the quirk) and 0007 (quirks became bitfields of `info->quirks`).

## Rebase matrix

| Patch | 27.0-devel | What changed in upstream | What was done |
|---|---|---|---|
| **0001** | rebase | the `extra_wait_count`/`extra_signal_count` block moved from `msm_queue_submit` 1257 -> 997; `vk_zalloc` is wrapped in `static_cast` | context line `(struct drm_msm_syncobj *) vk_zalloc(` -> `static_cast<struct drm_msm_syncobj *>(vk_zalloc(` |
| **0002** | rebase | upstream already added `GPUId(chip_id=0xffff44050001, name="Adreno (TM) 830v1")` | the duplicate was removed from the patch; one line remains - KGSL `0x44050000` |
| **0003** | clean | - | - |
| **0004** | rebase | `tu_format_linear_filtering_supported` became non-`static`; the tail of `tu_formats.h` changed; line shifts in `tu_device.cc`/`tu_image.cc` | context `static bool` -> `bool`; the declarations in `tu_formats.h` were inserted before the new function; the `tu_image.cc` hunks applied with an offset of 1-29 lines |
| **0005** | rebase | the same `static` rename | context `static bool` -> `bool` |
| **0006** | clean | - | - |
| **0007** | edit after the build | `cs_lock_unlock_quirk` -> the quirk `QCTDD08407086_cs_lock_unlock`, `r8g8_faulty_fast_clear_quirk` -> the quirk `QCTDD12766770_r8g8_fc_alignment`; quirks are bitfields of `info->quirks`, their address cannot be taken | both removed from the `props` table; handled separately in the `TU_FORCE_PROPS` loop under the new names |
| **0008** | rebase | `r8g8_faulty_fast_clear_quirk` was removed; instead there is the quirk `QCTDD12766770_r8g8_fc_alignment`; `has_resbase` was added to `a7xx_gen2` | insertion after `has_resbase`; `has_generic_clear = True` + `QCTDD12766770 = True` |
| **0009** | clean | - | - (later dropped from the working stack, 30.11.2026; see `docs/analysis.md` §18.6) |
| **0010** | clean (after 0005) | - | - |
| **0011** | clean | - | - |
| **0012** | clean | - | - |

Patches 0013 and 0014 were written later, directly against this same
27.0-devel tree, so they need no rebase: 0013 touches only the end of
`tu_copy_buffer_to_image()` (`tu_clear_blit.cc`), 0014 adds a function to
`tu_formats.cc`/`.h` and one block in `tu_image_init()`. Both apply on top of
0001-0012 in order and reverse-apply cleanly (`git apply --check -R`).

### 0008: quirk rename

In Mesa 26 the flag was called `r8g8_faulty_fast_clear_quirk` and lived in
`GPUProps`. In Mesa 27 it is gone: the logic moved into the common quirk
mechanism, `FD_QUIRK(info, QCTDD12766770_r8g8_fc_alignment)` in
`tu_clear_blit.cc:4465`. In the device table the quirk is written without a suffix:

```python
has_generic_clear = True,
QCTDD12766770 = True,
```

The meaning is the same: `use_generic_clear_for_image_clear()` returns
`has_generic_clear && !(quirk && image_is_r8g8(image))`, i.e. with the
quirk enabled R8G8 clears go the old way. The pair is still
enabled as a whole: `has_generic_clear` alone without the quirk gives a GPU fault on
R8G8.

## What to check after the build

- **0007.** The build passed; verify behavior by running with
  `TU_FORCE_PROPS=has_generic_clear` and the line `TU_FORCE_PROPS: has_generic_clear`
  in the driver log (`MESA_DEBUG=1`). The quirk names in the table are the new
  ones (QCTDD format).
- **0003.** The patch applies, but its header says "offsets for Mesa
  26.2.0". The hunk context is stable, however the offset values themselves in
  `ir3_nir_analyze_ubo_ranges.c` must be checked against 27.0: if upstream changed
  the UBO layout, the patch may apply and silently disable the wrong thing. The check is
  a run of `sparseResidencyImage2D` and feature level 12_0, as in `docs/analysis.md`.
- **0008.** Make sure R8G8 fast-clear does not fault: the synthetic
  `vkmark`/`repro-first-fill.c` + RE4. Expected: synthetic -61...-65 %,
  RE4 0 % (as on 26.2).
- **0004/0005/0010.** Repeat probes S/N/V from `docs/analysis.md`; on 27.0
  upstream may have changed `tu_image_init()` and `tu_get_image_format_properties()`.
- **0002.** Not testable on our A740: the patch is about A830.

## Building

The rules (cache and build directory in `/tmp`, `-j2`, never `git checkout` in a patched
tree, one worktree per line, artifacts off `/tmp` before a reboot), the pre-build check,
the space budget and the meson options are in [`../build.md`](../build.md). What was
new at the time of this rebase - the build directory in `/tmp` instead of `build/` on the
SD card - is simply the rule now.

## Trap: ninja "succeeds" but the .so is not relinked (meson PHONY)

Symptom (reproduced 17.11.2026, RUN 3): the tree is clean, the file
`build/PHONY` does not exist. Ninja shows a plan of 7 edges, but after the first edge
all 6 dependent ones are dropped from the plan - **RC=0, the .so is not relinked,
the mtime did not change**:

```
$ ninja -C /tmp/opencode/mesa27-build/build src/freedreno/vulkan/libvulkan_freedreno.so
ninja: Entering directory `/out/build'
[1/7] Generating src/git_sha1.h with a custom command
RC=0    # .so not relinked
```

**RC=0 and ninja's output are not proof of a build.**

The mechanism (ninja 1.13.2 + meson 1.11.2, worked out from the sources):

- In Mesa `src/meson.build` the target `git_sha1.h` is declared with
  `build_always_stale : true` (comment: "commit sha1 can change
  without having touched these files").
- The meson ninja backend (ninjabackend.py:1238) translates this into an order-only
  dependency on a service target: `if target.build_always_stale:
  deps.append('PHONY')`. In `build.ninja`:

  ```
  # Phony build target, always out of date         (line 61)
  build PHONY: phony                               (line 63)
  build src/git_sha1.h: CUSTOM_COMMAND | ... PHONY (line 806)
  ```

- Ninja compares the mtime of the order-only dependency against the output: the file
  `PHONY` does not exist (a fresh `meson setup`) or its mtime is newer than that of
  `src/git_sha1.h` -> the edge is "dirty" -> the plan picks up three .o files that include
  git_sha1.h (loader.c, freedreno_uuid.c, tu_device.c), two static
  archives and the .so - a plan of 7 edges.
- The generator (`bin/git_sha1_gen.py`) rewrites the file only when the contents
  change (write_if_different; there is no git in the container, the contents are
  stable at `#define MESA_GIT_SHA1 ""`) -> after a no-op the mtime does not change.
- The `CUSTOM_COMMAND` rule has `restat = 1`: ninja re-stats the output,
  sees that nothing changed, and drops the dependent edges from the plan
  right during the run. On the output this shows in the changing denominator:
  `[1/8] ... [2/3] ... [3/3]`.
- A genuinely dirty file does not get dropped (verified: touched
  `tu_image.cc` and `tu_device.cc` compile under the trap conditions and the .so
  is relinked) - but on a clean tree the whole 7-edge plan turns out to be a
  no-op: RC=0, nothing is built.

There is no configuration flag: `build_always_stale` is a property of a specific target in
Mesa's meson files and cannot be turned off from `meson configure`. It can only be
removed by editing `src/meson.build` (a 10th unrelated edit in the tree on top of a
stack of 9 files) - not worth it: the generator is a no-op anyway.

The fix (verified): a `PHONY` file with an mtime **older** than that of
`src/git_sha1.h`:

```sh
touch -d @0 /tmp/opencode/mesa27-build/build/PHONY
```

After a fresh `meson setup` (a new build directory) - repeat it.
A plain `touch PHONY` (current mtime) does not guarantee silence: the mtime
will be newer than that of git_sha1.h and the 7-edge plan remains.

Verification rule: after every build compare the mtime of the .so in the build tree
and in `build/out` (the driver is loaded from there); RC=0 by itself means nothing.
Optional reinforcement: build with
`MESA_GIT_SHA1_OVERRIDE=<tag>` (the generator reads this variable) -
the `<tag>` string lands in the .so, and `strings ... | grep <tag>` proves
"the loaded driver = the built one", stronger than mtime.

## Building the test

In the container via `scripts/build-test.sh`, with absolute mount paths only; the images
and the two rpm/podman pitfalls are in [`../build.md`](../build.md), which also carries the
BC format enum values recorded here (the vendored header 368 and vulkan-headers 1.4.341
agree on 131-146, and vkd3d maps DXGI BC1 to BC1_RGBA).

## A/B on RE4

- The same scene section, the `p25` fps metric, as in `docs/analysis.md` §13.
- Expectation: 13-15 fps +/-1. Stock 26.2 and patched 26.2 already give the same
  result, and the bottleneck is the 7.3 GiB of RAM and the shared LPDDR5, not the driver code.
- If possible - RE4's built-in benchmark instead of the manual scene
  (closes the open question about `softfloat32`).
- Per-block counters - done via `fdperf` (`meson -Dtools=freedreno`):
  methodology, domains/dividers, pitfalls and the RE4 result are in
  [`../fdperf-a7xx.md`](../fdperf-a7xx.md) (tools in
  `tools/fdperf/` + `scripts/fdperf-*.py`). Keep in mind:
  `TU_AUTOTUNE_FLAGS=preempt_optimize` occupies the last two
  CP counters and conflicts with `fdperf`.

### First measurement (17.11.2026)

Protocol §13: `HUDLOG=120 HUDINTERVAL=100 scripts/run-game.sh patched 150`,
DX12 (vkd3d -> Turnip), `p25` over frames `fps < 30`, one run.

| config | fps p25 | n |
|---|---|---|
| 26.2 stock | 13.0 | - |
| 26.2 patched (§13 baseline) | 13.9 | - |
| **27.0-devel, patched** | **14.57** | 700 |

p50 14.90, p95 17.36, mean 13.93. +0.7 fps over the baseline - within the expected
+/-1, slightly above zero: 27 does not break anything and possibly gives a small
gain, but there is no structural change (the bottleneck remains in memory/hardware). The nature of the
bottleneck was measured with per-block counters: L2/UCHE arbitration + DRAM latency ~220 ns
through the vertex path, not DRAM bandwidth - `docs/fdperf-a7xx.md`,
`results/fdperf-mesa27/`. The data is in
`results/mesa27/` (`fps-mesa27.csv`, the filtered and raw logs; the log
has the device signed: `Turnip Adreno (TM) 740 | sparseResidencyImage2D
true`). To conclude "27 is better" 2-3 repetitions are needed.

### A/B 0012 BC: methodology (the scene is the 3D menu) and current state (17.11.2026)

Compared are the **baseline** (0012-baseline, stack 0001-0011 without BC, .so sha256
`c9dad346f906...`) and **A+B** (stack + 0012 stage A+B, .so sha256
`704aa643f087...`). The drivers live in `build/out-base/` and `build/out-ab/`
(with their own ICD manifests); for a run the needed .so is copied into
`build/out/libvulkan_freedreno.so` (that is what
`build/out/freedreno_icd.json` points at, and `run-game.sh patched` reads it).

- Protocol: `HUDLOG=120 HUDINTERVAL=100 TAG=<name> scripts/run-game.sh patched 150`,
  DX12 (vkd3d -> Turnip), 2 runs per config, one at a time.
- Driver: **before every run** verify the sha256 of the .so in `build/out`;
  the raw log signs the device and `sparseResidencyImage2D` (stock 26.2
  does not have this - proof that the stack driver was loaded;
  base and A+B cannot be told apart by the flags - only by hash).
- Scene: the game starts through the intro (high fps - do not count it), then
  the **3D menu appears - this is the section with fps ~ 15**: the 3D scene saturates the GPU
  (`gpu_load` ~ 94-97 %, `gpu_core_clock` ~ 680 MHz - steady state).
  **Comparison window: [40, 60] s** from the first MangoHud sample (the menu
  appears at ~40 s). Metric: p25 + median over the window.
  (`elapsed` in the CSV is nanoseconds from process start; the first sample is ~0.1 s.)
  The old protocol from §13 ("p25 over all samples with fps<30" for the whole run) is
  equivalent for the mesa27 run: p25=14.57, n=700 reproduces exactly.
- Reference (mesa27, 14:21, baseline): window [40,60) s: med=15.0, n=198.

Pitfalls (17.11.2026): the game **does not always reach the 3D menu** - the run
ends on a static screen, and its numbers cannot be compared with the menu.
Three non-working states were recorded: ab-base1 - 49 fps,
`gpu_load` 28 % (the GPU is idle, static screen); ab-base2 - 171.5 fps for 60 s,
then fps 0 (the game is idling); ab-shot - 2.1 fps, `gpu_load` 0 %
(hung from ~20 s). The discriminator is `gpu_load` in the CSV: 3D menu 94-97 %,
any static screen <50 %. A run in a non-working state is invalid, repeat it.
Screenshot during a run: `scripts/shot.py`
(xdg-desktop-portal) - the portal **waits for user consent** in a dialog;
without a person at the machine it does not answer (30 s timeout). The reason for
the non-reproducible screens has not been established: there are no saves in the prefix,
`local_config.ini` has not changed since 05.11; both non-working runs were on
the same base driver as the reference one (hash verified) - the 0012 edits have
nothing to do with the difference.

State: **A/B paused** (17.11.2026) - until a reproducible 3D menu is
restored. The CEIL/roundtrip verification of stage A+B is
complete (logs `results/test-BCUBWC-stageA.log`,
`results/test-BCUBWC-stageAB.log`).

## Risks

- **devel branch.** 27.0.0-devel is not a release; there may be regressions that
  26.2 does not have. To roll back, return to 26.2.6 and the old stack (the 0001-0012 patches for 26.2
  are in the git history).
- **0003.** Offsets for 26.2.0 - the only patch where "applies" does not
  mean "does the same thing". Verify on hardware.
- **Memory.** A build in tmpfs eats RAM; with `-j8` an OOM is possible. `-j2` only,
  with the game closed.
- **Expected gain +/-1 fps.** The move is justified only as a test of the
  hypothesis "27 changes something", not as a way to raise FPS.
- Closed 18.11: BC+UBWC (exp-12 A+B) is retired as a lever and removed from the
  repo (`analysis.md` §21.9) - RE4's BC textures are sparse, UBWC is forbidden
  for them regardless. The A/B here stays on record as a control, not a lever;
  the verification thread became the r2d-readback bug fix (bugs-found Bug 2).

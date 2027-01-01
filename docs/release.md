# How a driver release is made here

A release here is a build of the driver plus the source bundle that reproduces
it. Nothing is published that was not run on the device first: the asset is the
exact binary that produced the log referenced in its notes.

## What goes into a release

The current release working set is the 44 files of `patches/RELEASE-STACK.txt` after the
2026-12-19 patch audit, the conformance drop of 0008, 0013, 0075 and 0077, the move of
`0051` (the local port of mesa!47479, whose gate lift left the release the same day as the
gate half of `0004`) to `patches/waiting-for-mr/`, the same-day restoration of 0011 and
0012 (see "The 44-patch line" below), the addition of `0095` - the estimator's `11/10`
per-pixel markup on the tiled path, removed on 2026-12-31 - and the removal of `0006` on
2027-01-01 (no client builds a list that needs `B8G8R8A8_INT`, its row was already out of
mesa!47708, and it never had a GPU probe). The 23 files retired from the release and
candidate sets are kept as records in `patches/dropped/` (see its `README.md`) and are in no
recipe or bundle.  The last published Linux release remains `27.0.0-devel-p65`; the 44-patch
line is not yet released on Linux.  Its first published artefact is the Android build
`27.0.0-devel-android-p87` (2027-01-01, rebuilt without `0006`), which carries `0095` and
the whole 44-file set; it is not executed on a device, and no Linux build, device probe or
CTS run exists for the 44-patch line yet -
`patches/0095-turnip-drop-gmem-pixel-markup.patch`, `results/ratemeter-markup-0095.log`,
`results/android-p87.log`.  The table below is the packaging contract.

| asset | contents |
|---|---|
| `Turnip_<ver>.zip` | `libvulkan_freedreno.so` (unstripped, the tested bytes) and `meta.json` (driver-manager metadata, `schemaVersion 1`, `libraryName` naming the `.so`). Nothing else: releases through p65 also carried `freedreno_icd.json`, `README.txt` and `SHA256SUMS`, and on 2026-12-04 the zip was cut to the two files an installer reads. A manual install without a manager writes the six-line ICD json itself (the shape is in `build.md`) and checks the `.so` against the hash the release notes carry |
| `turnip-<ver>-source-bundle.tar.gz` | the patch files of `patches/RELEASE-STACK.txt` (the set that is in the shipped line, written by `scripts/dump-patch-stack.py`) and that list itself, `patches/PATCHES.md`, `HOW-TO-APPLY.txt` (Mesa base commit, sha256 of the applied diff, build command, resulting `.so` hash), `SHA256SUMS-patches`. The list, not a glob over `patches/`: that directory also carries candidates that are not in the line (see `patches/INDEX.md`), and retired patches in `patches/dropped/`, so a glob is not a set one can apply. (The top-level `patches/*.patch` set is exactly the release list; the candidates and dropped files sit in subdirectories.) Inside the bundle the set is contiguous enough that the sorted glob in `HOW-TO-APPLY.txt` reproduces it, and `scripts/make-release.sh` installs the bundle that way before publishing. The ArmadOS image trio lives in `patches/armada/` since 2026-12-03, so no release carries a device-image workaround (0001 stops the graphics/sparse cross-sync, 0002 adds an A830 id, 0003 changes ir3 const lowering - none of them belongs in a driver a stranger installs). |

Naming follows the Vulkan driver releases people are used to comparing against
(`Turnip_v27.0.0-R2.zip` and friends). The tag carries the Mesa version and the
patch level: `27.0.0-devel-p14`.

### The 42-patch line, probed on the device (2026-12-19)

Built from `tmp-audit-drop` @ `571db2b26dd` (base `8be58d950fd`) into
`out/audit-conformance-42`, `.so` `fa019ce15989da357037ff42d0f3742763dd33090bee17aa2ebc1ed3471ad55d`,
identity read back `git-571db2b26d`. Probes, one workload at a time:

- `a740-lrz-tile-probe`: `PROBE-PASS`, 16/16 (`results/audit-conformance-42-lrz-tile.log`).
  The probe changed the same day: it used to chain render passes with no barrier
  between them, and the Specification defines no ordering there
  (`renderpass-multipassorderingnote`), so its three "failing" cases
  (`stale-lrz-tiles`, `clear-load-load`, `one-load-nodraw`) had undefined
  results and were not evidence of anything. It now records a full ordering
  barrier between passes (`AGENTS.md`, "Probes and defences stay inside the
  Specification"); the unordered-versus-barriered comparison stays in
  `results/gc-{trigger,barrier}-*.log` as the hardening evidence for
  `rm/tu-generic-clear-a7xx`.
- `a740-clear-attach-route-probe`: `RESULT: PASS` (64/64,
  `results/audit-conformance-42-clear-attach-route.log`).
- `a740-secondary-dirty-probe`: `RESULT: PASS`
  (`results/audit-conformance-42-secondary-dirty.log`).
- `rp6-vkd3d-sparse-test`: 90/90 roundtrip lines EXACT, 0 MISMATCH
  (`results/audit-conformance-42-vkd3d-matrix-fixedbarrier.log`). An earlier
  same-day run of the old probe version showed 18 MISMATCH lines and briefly
  looked like an upstream change; it was a probe error - the barrier into the
  readback declared `dstAccessMask=0`, so the fill's visibility to the readback
  was undefined. Upstream `f44daa52b38` fails the same lines with the old probe
  and passes them with the fixed one; a flipped build excluding `7a43431e65f`
  was ruled out on the way (`results/gc-flip-off-vkd3d-matrix.log` and the
  header of each log). The 0013 drop stands: its failing shapes are the
  missing-barrier ones, per `docs/analysis.md` §21.10-21.11.
- `dEQP-VK.sparse_resources.*`: 2144 Pass / 0 Fail / 17258 NotSupported
  (`results/raw/cts-audit-42-sparse-*`). This is the no-sparse baseline: the
  line no longer carries the gate lift or the sparse answer, so the sparse
  cases are NotSupported. The previously measured 6332 Pass with the sparse
  change in the line is the history of that work; the ~4188-case delta returns
  when mesa!47479 is in the base. Zero failures in both states.

Not run on this line: the CTS curated 953-case list, the game A/B, the
clear-family benchmarks. Those are release gates and belong to the release
procedure below, not to this status note.

Do not ship a stripped `.so` as the primary asset: the point of publishing a
devel build is that a bug report can be turned into a stack trace. Stripping
saves 1.5 MB of 11 MB and costs the symbols.

### The 44-patch line, probed on the device (2026-12-19)

The 42-patch line above plus 0011 (`82fc1c3da0c`) and 0012 (`363c68b596c`),
restored by the same day's provisional-drop review on branch
`tmp-audit-restore` (head `363c68b596c`, base `8be58d950fd`). Built into
`out/audit-conformance-44`, `.so` sha256
`eaadf78d7c3d620cd523...`, identity read back `git-363c68b596`. The bundle is
reproducible from the patch files: `scripts/apply-patch-stack.sh` over
`patches/RELEASE-STACK.txt` lays the 44 files onto the base and lands the
identical tree (`c65dcec5a70`).

The line was rebuilt the same day after a comment-only sync with the
!47617 MR text (the two generic-clear hoist commits carry the same code on
both sides; the fork's comments were tightened to the MR's). The disassembly
of the rebuilt `.so` against the pre-sync build differs only in nine
`__LINE__` immediates fed to `vk_errorf` (each -2, from the shortened
comment above them); the probes re-run on the rebuild pass
(clearval 5/5, lrz-tile 16/16), so the measurements below were taken on
byte-equivalent code.

The restoration criterion was a measured GPU/CPU win without conformance or
correctness compromise. Both halves hold:

- Correctness: the vkd3d roundtrip matrix verdict set is identical to the
  42-line's - same EXACT lines, 0 MISMATCH
  (`results/audit-conformance-44-vkd3d-matrix.log`, diffed against
  `results/audit-conformance-42-vkd3d-matrix-fixedbarrier.log`). The new
  clear-value gate `tests/a740-ubwc-list-clearval-probe.c` closes the stated
  fast-clear-metadata risk of keeping UBWC on a list: both clear paths
  (`vkCmdClearColorImage` and zero-draw render pass) land the exact format
  value on every case class, on this line (PASS 5/5) and on the no-patch line
  (PASS 5/5, control). `a740-format-list-base-probe` EXACT, `a740-copy-mutable-probe`
  0 FAIL / 0 SKIP; the full probe battery on the pre-restore build of the same
  two patches (`results/var-ubwc-battery.log`) had no regression - the two
  red entries there (`a740-sparse-layout-gate-probe` vkCreateDevice,
  `a740-sparse-unbind-probe` segfault) fail identically on the 42-line and
  predate these patches.
- Measured win: `tests/a740-ubwc-clear-bw-bench.c`, ABBA via
  `scripts/run-ab-bench.sh` at the top pstate, base vs the same two patches:
  -64.4% per 1024x1024 R32G32B32A32 list clear (0012's TYPELESS classes) and
  -33.6% per 4096x4096 R16 list clear (0011), 6.95x and 4.17x the run-to-run
  floor, all runs comparable
  (`results/raw/bench/ubwc-bw-case0b-*`, `results/raw/bench/ubwc-bw-case1-4096-*`).
  The memreq rows attribute each win to its own class list
  (`list=0x102000/0x82000` with the patches against linear without).

Not measured: any game or vkd3d-app A/B. The bench is a synthetic
clear-traffic proxy for the vkd3d gain, labelled as such everywhere it is
quoted; the -64.4%/-33.6% figures price clear traffic only, not a frame.

The same review re-measured the two other provisional drops and both drops
stand: 0023 (-0.9% gpu_ns, inside a 313 ns floor, verdict "same" -
`results/raw/bench/sec-dirty-0023-*`) and 0052 (RD census packet-identical
between base and patch-only build on this line; the flip branch the patch
optimises is not executed by the vehicle - see the patch header in
`patches/dropped/`).

### The line moved onto upstream `7b0e7e5b942` (2026-12-19, later)

`upstream/main` had moved again (`46414519dbf` -> `7b0e7e5b942`, +111 commits
past `8be58d950fd`, of which only 14 touch `src/freedreno/` and none touch
`tu_clear_blit.cc` or `freedreno_ubwc.h`), and the whole fork moved with it:
both audit lines rebased (`tmp-audit-restore` head `2a296d1008f`, rewritten
to `997701e281f` for commit messages on 2026-12-20 with the same tree,
`tmp-audit-drop` head `b2e2c53ce1f`) with zero conflicts, the sorted changed-line
set of each diff identical to the pre-rebase one, and the 44 re-exported patch
files landing the same tree (`fe471c5738c64a9c12f1ba1c2bf3a23d642b51f2`) under
`scripts/apply-patch-stack.sh`. All ten live `rm/*` branches re-cut onto
`7b0e7e5b942` and force-pushed with `--force-with-lease`; the release branch was
renamed with the base (`rm/release-stack-7b0e7e5b942` pushed,
`rm/release-stack-8be58d950fd` deleted). The new 44-line build is
`out/audit-conformance-44-newbase`, `.so` sha256
`21f9afeed0d4323bb5...`, identity read back `git-2a296d1008`. The measurements
quoted above were taken on the old base; the rebase changed no line of the
fork's diff, and the gate re-run on this build is recorded in
`docs/mesa-fork-branches.md` "Everything onto 7b0e7e5b942".

## What qualifies a change

Accepted, in the order they are believed: a **GPU** win, a **CPU** win, **less memory**, a **smaller
command stream**, and a **bug fix**. "Accepted" means the metric moved outside its own run-to-run
spread, or the packet/dword count went down while the time arms stayed flat.

One condition: **no compromise**. A change that buys one of the four by spending another is a candidate,
not a ship - faster on the CPU and slower in wall time, or smaller in packets and slower on the GPU,
stays in `patches/candidate/` with both numbers in its header.

The rule changed three verdicts on 2026-12-09; the first two were later reversed by the
2026-12-19 conformance drop (the calls are invalid usage, not spec gaps, so 0075 and 0077
are retired in `patches/dropped/`):

* 0075 (sparse unbind NULL deref) was rated a bug fix: no measured cost at all.
* 0077 (`vkBindImageMemory2` to `VK_NULL_HANDLE` dereferences a NULL swapchain) was rated the same way:
  a client that unbinds a sparse image stops dying, and an unbind records no packets.
* A cost smaller than its own noise floor is not a change. The image-create CPU family from the same
  sweep - the recomputed component swizzle, the throwaway `tu_image` behind
  `vkGetDeviceImageMemoryRequirements`, the mutable compatibility class scan - measures 215-519 ns a
  `vkCreateImage` and 113-379 ns a `GetDeviceImageMemoryRequirements`, with a same-side spread of up
  to 83 ns. Each fix is single-digit to tens of ns inside that, so no patch was written.
  `tests/a740-image-alloc-cpu-probe.c`, `results/image-alloc-cpu-0077.log`.
* A command-stream reduction with flat time now qualifies, where before it did not. That is 0069 (-194
  dwords on a 16-layer store, -38 at 4 layers), 0047 (`RB_CLEAR_TARGET` 9->2), 0039 (3->2), 0033
  (20->17 packets), and the retired 0052 (-59 dwords per pass), 0040 (five setup registers 16->1),
  0042 (4->1), 0038 (32->16 reset packets); the last four are kept in `patches/dropped/` and are
  not in a recipe. Each was measured null on time, none costs anything measurable.
* 0076's first form does **not** qualify: sleeping from the first read bought 87.9 ms of CPU on a long
  wait but cost 175 -> 179 us of wall and 0 -> 18 us of CPU on a nearly-finished one. Its second form
  spun only 200 us and still lost 52 us of wall on a wait of about a millisecond. The candidate form
  spins a millisecond first, and then waits under 1 ms are the old loop bit for bit: 4 MiB and 24 MiB
  copies measured flat, and an 87 ms wait went 87.9 -> 4.8 ms of CPU for +93 us of wall. It still
  stays a candidate - a core freed is not a frame time.

## Bisect releases

A behaviour change nobody can attribute - a stutter, a wrong tiling, a regression in a
game - is bisected by group, not by patch: the release set splits into the four subsystem
groups of `patches/INDEX.md`, and `scripts/patch-index.py --stacks patches/stacks` writes
one stack file per group (`clean.txt` is the empty stack, the base tree itself). Each file
is the group's members in release order, so `make-release.sh --stack patches/stacks/<slug>.txt`
bundles and verifies a one-group driver exactly the way it verifies the full line: the same
install-before-publishing check, the same `--line` comparison against a branch that holds
what the `.so` was built from.

A group must be **closed under the dependencies of `INDEX.md`**: every `after 00xx` of a
member has to be a member, otherwise the stack does not apply to a clean base and the build
stops halfway (it did, at `tu_autotune.cc:401`, with the first grouping). The grouping rules
in `patch-index.py` are therefore written so a patch lands in the group of the mechanism it
changes, which is also the only thing that makes a bisect result mean something: the autotune
default flips (0056/0058/0060, all of `tu_autotune.cc`) sit with the render-mode estimator
they switch on, not with the device properties where their defaults are stored, and the three
single-patch plumbing areas are one group. Check the closure after changing a rule:

```sh
for f in patches/stacks/*.txt; do
    git -C "$MESA_CHECK" checkout -f adb5358d556 -q && git -C "$MESA_CHECK" clean -qdf || break
    while read -r p; do [[ "$p" =~ ^#.*$ || -z "$p" ]] && continue
        git -C "$MESA_CHECK" apply "$PWD/patches/$p" || { echo "FAIL $f at $p"; break 2; }
    done < "$f"
done
```

These are debug artefacts, not driver recommendations: the published notes say so, the
releases are marked pre-release so the line's `Latest` stays the tested driver, and the
level is a label (`bisect-clean`, `bisect-g1-image-formats`) rather than a number - the
`p` prefix is only for numbered releases. `gh release create` needs an anchor tag, so one
tag per artefact exists (`27.0.0-devel-bisect-<slug>`); it points at the repository commit
that documents the series and carries no source of its own, and none of them enters the
`pNN` sequence a reader counts on. The identity of an artefact is what the notes carry: the
base commit, the group commit (branch `bisect-<slug>` in the Mesa worktree the library was
compiled from), the sha256 of the `.so` and the version string the driver itself reports -
plus `HOW-TO-APPLY.txt` in the bundle, which
rebuilds that tree from the patch files, so the provenance does not depend on any branch
being pushed.

The builds share one Mesa worktree and one build directory and run one at a time: check
the base out, apply one stack, commit the state as branch `bisect-<slug>` (that is what
`--line` compares against), and let ninja rebuild only the files that differ from the
previous group.

Every artefact has to say which group it is, or the person testing cannot tell five
identical files apart: `MESA_GIT_SHA1_OVERRIDE=<group commit>` is passed to the build, but
that alone does nothing - ninja skips the `git_sha1.h` custom target (the `PHONY`/`restat`
behaviour of `build.md`), so the header of the first build survives every later one and all
five libraries report the base commit. Delete the header before each build:

```sh
rm -f /tmp/opencode/mesa27-build/build/src/git_sha1.h
```

`bin/git_sha1_gen.py` keeps the first ten characters, so the check is
`strings <so> | grep git-<sha10>`, not the full commit; in a Vulkan-only freedreno build
the header's consumers are `tu_device.cc` and `freedreno_uuid.c`, which makes the whole
round about forty ninja edges. It also makes each artefact's pipeline-cache UUID its own,
so a cache written by one group is never reused by another - the first frames after a swap
warm the cache and should not be measured.

The set for the frame-drop triage on an A740, published 2026-12-04 as pre-releases
(`27.0.0-devel-bisect-<slug>`): `clean` plus `g1-image-formats` (11), `g2-copy-clear-resolve`
(13), `g3-render-mode-waits` (7) and `g4-device-init-state` (4) - 35 patches, every
release-set patch in exactly one group. The `.so` sha256 of each, all five carrying their own
version string so a wrong file cannot answer for another:

| artefact | `.so` sha256 | reports |
|---|---|---|
| `clean` | `50f5575a0c0c` | `git-adb5358d55` |
| `g1-image-formats` | `e765550ac09b` | `git-3b9434d301` |
| `g2-copy-clear-resolve` | `a05b0e8faa4a` | `git-9ffee6ab66` |
| `g3-render-mode-waits` | `b4e1bf012f2d` | `git-1a12d56164` |
| `g4-device-init-state` | `25475bd8f252` | `git-f0438c7976` |

The three small areas of the first split (`cb-prologue`, `cb-state`, `props-env`) never got a
build; their four patches are the whole of `g4` now. A rebuild is only honest if the group's
membership changed: prove it by applying the stack to the base in a scratch tree and
diffing against the branch the old `.so` came from - an empty diff means that library is
still exactly this group.

## Checklist before publishing

1. The tree that gets built is the ship tree: no measurement code in it. The
   experiment patches (`patches/diag/exp-14-image-inventory.patch`,
   `exp-15-b2i-sync-env-bundle.patch`) are what must NOT be there - exp-14
   prints one line per image created, so a log of a game session becomes
   several megabytes and the driver is doing I/O in `vkCreateImage`.
   Check the env knobs are gone from the tree:
   `grep -rn "TU_IMG_INV\|TU_B2I_SYNC" src/freedreno/` prints nothing.
2. The test suite runs on exactly this binary, on the device, with the game
   closed: `tests/rp6-vkd3d-sparse-test --ver <hash12> --checks` -
   94 EXACT / 0 MISMATCH, plus the layout probe verdicts. Log into `results/`.
3. Record the hashes, all of them, in `results/test-<patch>-ship.log` and in
   the release notes:
   - the `.so` sha256 (the primary identity - it is what a user can verify);
   - the Mesa base commit (`git -C <src> rev-parse HEAD`) and `meson-version`
     from `--buildinfo` in `vulkaninfo`;
   - `sha256` of `git diff <base>` over the applied tree - this pins the source
     of a build whose tree is not committed anywhere, and it lets a third party
     check that the published patches produce the published binary;
   - the sha256 of every patch file, so the bundle can be verified on its own.
4. Every number in the release notes must point at a file in this repository
   (a log, a script, a patch header). If a number came from a run whose raw log
   is not committed, say so and say how to re-measure it - see the "how to
   reproduce" block at the end of `results/test-0014-inventory-ab.log`.
5. The game A/B is not a gate for a release. It is not a usable signal on this
   device (GPU clock ramping dominates the frame time - `docs/fdperf-a7xx.md`),
   so the notes state the memory and byte-exactness results instead, and say
   what was not measured.
6. The bundle is installed before it is published, not after. Extract the
   source bundle somewhere and run its own `HOW-TO-APPLY.txt` loop against a
   clean clone of the base commit: every patch must pass `git apply --check`
   with no `--3way` and no fuzz, and the `git diff <base> | sha256sum` of the
   result is the number that goes into `HOW-TO-APPLY.txt`. A patch that was
   hand-assembled from a head and a body diff is the usual way this fails.
   Hashing the bench tree instead of the re-applied tree is the other one: the
   bench tree is what the compiler saw, but it is not reproducible by anyone
   else, and it drifts the moment a patch is re-exported.
7. State the artefact class in `meta.json` and in the notes, and check it on the
   binary rather than trusting the build options. `scripts/make-release.sh
   --android` writes the Bionic/KGSL description; without it an Android zip gets
   the Linux sentence, which is what the published `27.0.0-devel-android-p67`
   does. The check is `scripts/elf-undefined-symbols.py`: `HMI` defined (the HAL
   module symbol a loader opens), `__system_property_get` and `__android_log_write`
   undefined (Bionic), no `GLIBC_*`, no `drmGetVersion` (KGSL, not MSM). Note that
   the two classes are not two builds of one configuration: `freedreno-kmds` and
   the platform are compile-time choices, so a Linux gate says something about the
   source and nothing about the Bionic binary.

## Provenance of `27.0.0-devel-p14`

What shipped is the tested binary: `.so` `c17d02bcaae9a960a1350d98b81786dd75f1b5149cc79cb52b0409b59c345815`,
94 EXACT / 0 MISMATCH in `results/test-0014-ship.log`.

The tree hash recorded for the build tree at build time,
`70c46b7d9d97ab851328857a4fcba455214ccef489019a28fd4801ef0bd79177`, is **not**
reproducible from the published patches, and `HOW-TO-APPLY.txt` says so. It was
recorded before two corrections to the stack on 19.11:

* `0002` was re-exported from the Mesa 26.2.3 form (which upstream 27 rejects:
  `git apply --check` fails, and two of its three ids are already upstream)
  into the Mesa 27 form that adds only the KGSL base id `0x44050000`;
* `0014` carried one blank context line in the `tu_image.cc` hunk that
  `6dfa32a85f91` does not have and no patch of 0001-0013 adds, so the published
  file failed `git apply --check` on its own base - fixed, note in the patch
  header, added and removed lines untouched.

Re-applying the published bundle into a clean clone of `6dfa32a85f91` (14/14
patches pass `git apply --check`, 9 files change) gives
`93ab719ce512c622b75d5a8ae487392ea959de127677dfc57e12feb5a8d1e065`. Against the
applied-stack tree kept on the bench from that day the two trees differ in one
file of 11798: `freedreno_devices.py`, the A830 KGSL id line. So the driver
logic of the shipped binary is reproduced by these patches byte for byte; the
id-table row is what a rebuild would add, and an A740 never looks it up.

**After p14.** 0009 was dropped from the working patch set on 30.11.2026
(`docs/re4-nv12-ab-kit.md`). The published p14 and its
hashes are historical and unchanged; no new release has been published for
the 0009-less stack. A future release tag must not reuse the p14 note as if it
described the current stack. 0009 was restored on 04.12.2026 after
`tests/a740-nv12-bench.c` priced the layout natively (`results/nv12-0009-ab.log`, the header of
`patches/0009-turnip-nv12-mutable-keep-tiling.patch`); the p62 stack is the first one to carry it again.

## Provenance of `27.0.0-devel-p61`

Released 2026-12-03. `.so` `a4bf28990f8dd7643f288b2c718b8b35e0fda0090b749f8fd9bf663a8e76d835`,
base Mesa `27.0.0-devel` @ `adb5358d556acb53ac6891675b0dbc65a24d0fb7` (upstream `main` of
that day, 727 commits past the p14 base `6dfa32a85f91`), stack of 32 patches:
0004-0008, 0010-0026, 0048, 0050, 0051, 0053, 0056-0061. No ArmadOS image patch.

Published assets, as they sit on the release page (`sha256`, so a reader can tell whether
the file they downloaded is the file that was checked):

| asset | sha256 |
|---|---|
| `Turnip_27.0.0-devel_p61.zip` | `b278f4d99cf42ea4a859d7df7b0141dff6311a5fef9f96969db3a304b75093aa` |
| `turnip-p61-source-bundle.tar.gz` | `eb1714bd551f353391f8bec540e59e75807cc2196a81212b72587d8e55fbe71d` |

Both were re-downloaded after publishing and checked: `SHA256SUMS` inside the zip passes, the
library inside it is the `a4bf28990f8d...` above, and `VK_DRIVER_FILES` pointing at the
extracted zip gives `deviceName = Turnip Adreno (TM) 740` with `driverInfo = Mesa
27.0.0-devel` on the device.

For the first time the bundle reproduces the built tree rather than something close to it:
`scripts/make-release.sh` applies the staged patch files into a detached branch at the base
commit with plain `git apply`, hashes `git diff <base>`
(`26deecfbbbeb5c54676d272a3775309ef50b9bd370b0fa4104833684b91b90d4`, 17 files) and requires
that tree to be identical to the branch the library was built from (`git diff` empty)
before it writes an asset. So this release has no "what this bundle does not reproduce"
paragraph; the p14 one above stays as the history of the release it describes.

Gate: `rp6-vkd3d-sparse-test` on the shipped library, 94 EXACT / 0 MISMATCH, the layout
verdicts the same set p14 recorded - `results/test-release-2700.log`. The targeted Vulkan
CTS subset was **not** run for this release: a run was started and stopped on the
operator's decision, its raw logs are incomplete and are cited nowhere. The GPU-time numbers
of this stack were measured on the pre-rebase line (base `fc930002fc5`) and every patch
header points at its own log; none was re-measured on `adb5358d556`, so the release claims
no frame-time delta for this build. Re-measuring is `scripts/run-rp-bench-ab.sh` and
`scripts/msaa-store-bench.sh` under the rules of
`docs/a740-code-audit-2026-12-01.md` section 12.30.

What the rebase exposed, written down so it cannot repeat silently:
`patches/0014-*.patch` had not matched the shipped driver since 2026-11-25, and the measured
line carried the `exp-14` image-instrumentation block (`TU_IMG_INV`, one `getenv()` per
`vkCreateImage`) that was to be removed after its run. Both are described in
`patches/PATCHES.md`, and the release set is now generated from the shipped commits by
`scripts/dump-patch-stack.py` instead of being hand-edited.

## Provenance of `27.0.0-devel-p62`

Released 2026-12-04. `.so` `6041d017ab962292665fe04e0c2b2869346b54b4fd32a29cb1a1b6ca61a4151a`,
base Mesa `27.0.0-devel` @ `adb5358d556acb53ac6891675b0dbc65a24d0fb7` (the p61 base,
unchanged), stack of 33 patches: the p61 set plus `0009` restored into its numbered
position. No ArmadOS image patch, no measurement code.

The only content change against p61 is 0009: NV12 images created with
`VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT` keep `TILE6_3` and lose only UBWC, instead of
being dropped to linear. Priced natively before shipping - `tests/a740-nv12-bench.c`,
ABBA against the p61 library, 3 rounds, all six runs dominant 680 MHz
(`results/nv12-0009-ab.log`): mutable NV12 texel path -17.55% gpu_ns (the delta is 15x
the candidate's own spread), the plain-tiled <-> mutable layout-mismatch copy -53.75%
(216x), the untouched plain control -0.91% (inside noise), `mem_bytes` +0.5%. The
bench also checks the byte-exactness of the plane views (`R8_UNORM` luma, `R8G8_UNORM`
chroma) over the tiled mutable image on every run, which is the gate the drop note in the 0009
header set for the restore.

Two stack files moved for the round trip, each verified against the built tree rather
than asserted: `0009` is the original file unchanged (its hunk lives in the pre-0050
context at its sorted position), and `0050`'s `tu_image.cc` hunk lost the
`force_linear_tile = true;` context line that 0009 deletes. The line was rebuilt from
the 33 files rather than grown (`scripts/apply-patch-stack.sh`, branch
`release-27.0.0-p62` @ `14f9e7b569e708bde9e27d393372021b931fe544`), and its tree
`1dd0d09be2ead0396defe11251530a6fd51dfa7a` is the tree the compiler saw, byte for byte.

Assets, as they sit on the release page:

| asset | sha256 |
|---|---|
| `Turnip_27.0.0-devel_p62.zip` | `4ad3cdc37461c72ca1839959b4eab7425a5662f225aeccdb03af5955fb0d8c8c` |
| `turnip-p62-source-bundle.tar.gz` | `3f401a9ac01ad0f610943a4a4b31b32f96903461770a3542f69755f7694ea8b1` |

The bundle was installed before publishing: the staged files applied into a detached
branch at the base with plain `git apply` (no `--3way`, no fuzz, 33/33 pass),
`git diff <base>` of the re-applied tree is
`c2d7de442051fcdc07848e6fee42244169e1750a11f2b978bb191d1fd15ca801` (17 files), and that
tree is identical to `release-27.0.0-p62` (`git diff` empty, checked by
`scripts/make-release.sh --line`). The library was built twice from the same tree and
the two `.so` files hash identical (former checklist 2). Gate: `rp6-vkd3d-sparse-test` on
exactly this library, 94 EXACT / 0 MISMATCH - `results/test-p62-ship.log`. Targeted
Vulkan CTS: not run for this release. No game, and no frame-time claim: the numbers
above are gpu_ns medians of deterministic workloads.

Both assets were re-downloaded after publishing and checked: the zip hashes to the
`4ad3cdc37461...` above, `SHA256SUMS` inside it passes on all four files, and
`VK_DRIVER_FILES` pointing at the extracted zip gives `deviceName = Turnip Adreno
(TM) 740` with `driverInfo = Mesa 27.0.0-devel` on the device.

## Provenance of `27.0.0-devel-p63`

Released 2026-12-04. `.so` `4bbd4fb62879617efd27a97584ce45686d34dad43797c3eaa6ddb9b1f981660f`,
base Mesa `27.0.0-devel` @ `adb5358d556acb53ac6891675b0dbc65a24d0fb7` (the p61/p62 base,
unchanged), stack of 34 patches: the p62 set plus `0062`. No ArmadOS image patch, no
measurement code.

The only content change against p62 is 0062 (numbered 0043 while it was a candidate): in
a simple multi-layer single-plane slow GMEM store, `CCU_CLEAN_COLOR` is emitted once after
the layer loop instead of after every `CP_BLIT`. Priced on this base before shipping -
`tests/a740-cp-store-bench.c`, ABBA against the p62 library, `TU_DEBUG=gmem`, every run
dominant 680 MHz (`results/bench-0062-cp-store.log`): -0.96% gpu_ns at 8 layers/517x293
(5.5x the run-to-run floor), -1.04% at 16 layers/517x293 (7.7x), -7.63% at 16 layers/13x11
(3.0x), about 80-115 ns per deferred clean, and +2.14% (inside the floor) at 4
layers/13x11. The four control cells of the same shapes without `TU_DEBUG=gmem` are inside
their floors, which is what a path that is not entered looks like: the first pricing
attempt of this patch was run without that variable and was blind for exactly that reason
(no submit carried a `CP_BLIT`). Packet evidence on this base, decoded with a cffdump
built from the same source with `-Dtools=freedreno` (`results/rd-0062-counts.log`): 16
`CP_BLIT` on both arms, 16 in-render cleans in the baseline against 1 in the candidate,
sitting just before `RM6_BIN_RENDER_END`.

Two things moved for the renumber, each verified against the built tree rather than
asserted: the file was renamed `0043-...` -> `0062-...` because its hunk context is the
layer loop 0048 restructures, so the sorted apply order that `HOW-TO-APPLY.txt` uses has
to place it after 0048; `0049`, the number the sorted order would have offered next,
belongs to the deleted sparse-layout-gate candidate and is not reused. The patch body is
unchanged. The line was rebuilt from the 34 files rather than grown
(`scripts/apply-patch-stack.sh`, branch `release-27.0.0-p63` @
`fa0d73fd76efea949d363f59ba67be0bc05b7ea4`), and its tree
`fd1f7d9b1b676f2a4fccdf1d5a93f934f4bd4aef` is the tree the compiler saw, byte for byte.

Assets, as they sit on the release page:

| asset | sha256 |
|---|---|
| `Turnip_27.0.0-devel_p63.zip` | `e07aac8c010e8774edeed3b646978a3fad564d469bfbbde6c85c3b26d534a481` |
| `turnip-p63-source-bundle.tar.gz` | `ffd1b83b9859cbf41b95003376bd19d794e39b98022265178734861e28b6886e` |

The bundle was installed before publishing: the staged files applied into a detached
branch at the base with plain `git apply` (no `--3way`, no fuzz, 34/34 pass), `git diff
<base>` of the re-applied tree is
`d25342f4ee7f47a8346f483df340e91cfc3b2e08119d99f5acaaca31d0255d36` (17 files), and that
tree is identical to `release-27.0.0-p63` (`git diff` empty, checked by
`scripts/make-release.sh --line`). The library was built three times from that tree and
the three `.so` files hash identical (former checklist 2). Gate: `rp6-vkd3d-sparse-test` on
exactly this library, 94 EXACT / 0 MISMATCH - `results/test-p63-ship.log`. The store
paths 0062 changes are byte-checked by `tests/a740-gmem-store-layers-probe.c`
(`bad_bytes=0`) and `tests/a740-msaa-store-layers-probe.c` (`bad_bytes=0`, same colour hash
as the p62 baseline). Targeted Vulkan CTS: not run for this release. No game, and no
frame-time claim: the numbers above are gpu_ns medians of deterministic workloads.

Both assets were re-downloaded after publishing and checked: the zip hashes to the
`e07aac8c010e...` above, `SHA256SUMS` inside it passes on all four files, and
`VK_DRIVER_FILES` pointing at the extracted zip gives `deviceName = Turnip Adreno
(TM) 740` with `driverInfo = Mesa 27.0.0-devel` on the device. The same extracted
library also runs both layer stores byte-exact (`a740-gmem-store-layers-probe` and
`a740-msaa-store-layers-probe`, `bad_bytes=0`, the MSAA colour hash
`7eccacea860c9703` that the p62 baseline produces).

## Provenance of `27.0.0-devel-p64`

Released 2026-12-04. `.so` `304b3e86fee311cd0bad475ec7b272be5e68f327fc853c8da85e509e70f3f164`,
base Mesa `27.0.0-devel` @ `adb5358d556acb53ac6891675b0dbc65a24d0fb7`, the same 34-patch
set as p63, same membership. No ArmadOS image patch, no measurement code.

p64 changes no behaviour. It closes a defect that p63 shipped: 0009 deletes
`force_linear_tile = true;` from the planar NV12 branch, but the comment above the branch
still said "We have to fall back to linear always", and the `perf_debug()` in it still said
"Disabling UBWC and tiling" - both describe a demotion that no longer happens, and the
message would misreport a `TU_DEBUG=perf` log. The two texts now say what the code does:
the image loses UBWC, the plane geometry does not depend on the view, the tiles stay.

The p63 -> p64 diff is 5 insertions / 4 deletions in one file
(`src/freedreno/vulkan/tu_image.cc`). Two patches were re-exported only because their hunk
context touches that comment: `0014` and `0050`; their bodies are unchanged. The line was
rebuilt from the 34 files rather than grown (`scripts/apply-patch-stack.sh`, branch
`release-27.0.0-p64` @ `f3aac351dae`), tree
`82459a5b89c67a5ceb8c57e2ee19562e3bfbc011`, which is the tree the compiler saw.

Assets, as they sit on the release page:

| asset | sha256 |
|---|---|
| `Turnip_27.0.0-devel_p64.zip` | `2c762d65b996b669cabdf0a66f9c724ee813b1f3e9f5dc0bfb65185dff1d8f23` |
| `turnip-p64-source-bundle.tar.gz` | `4b45ae8890b20db508a98c914f9d53a28d6b876489b90492f2aa57fa41232283` |

The bundle was installed before publishing: the staged files applied into a detached
branch at the base with plain `git apply` (no `--3way`, no fuzz, 34/34 pass), `git diff
<base>` of the re-applied tree is
`840d87eaf9ef36e911eef406d48f2ee684352266c014f74e0e1558b6bc63722a` (17 files), and that
tree is identical to `release-27.0.0-p64` (checked by `scripts/make-release.sh --line`).
The library was built twice from that tree and the two `.so` files hash identical
(former checklist 2). Gate: `rp6-vkd3d-sparse-test` on exactly this library, 94 EXACT / 0
MISMATCH - `results/test-p64-ship.log`. Targeted Vulkan CTS: not run for this release.
No measurement was re-run, because comment and format string are the entire change; the
perf evidence for 0009 stays `results/nv12-0009-ab.log` and the 0009 header.

Both assets were re-downloaded after publishing and checked: the zip hashes to the
`2c762d65b996...` above, the bundle to `4b45ae8890b2...`, `SHA256SUMS` inside the zip
passes on all four files, `VK_DRIVER_FILES` pointing at the extracted zip gives
`deviceName = Turnip Adreno (TM) 740` with `driverInfo = Mesa 27.0.0-devel` on the
device, and the sparse/layout suite re-run on the extracted library gives 94 EXACT /
0 MISMATCH. So the published bytes are the bytes that passed.

## Provenance of `27.0.0-devel-p65`

The first release published on the squashed history: the repository is one commit,
and the tags, releases and assets of `p14`, `p61`, `p62`, `p63` and `p64` were removed
on 2026-12-04. Their numbers below stay as the record of those stacks; each of them is a
prefix of `patches/RELEASE-STACK.txt` minus the patches newer than it.

| asset | sha256 |
|---|---|
| `Turnip_27.0.0-devel_p65.zip` | `4ac65440ee1e2be7a6276440ae50573163165bd0d41176b205ed3d8ab44c2126` |
| `turnip-p65-source-bundle.tar.gz` | `c12bba3c988505fba549c42544429a54c78f0ea3d0085732c617e1b1b47b27b0` |

Library: `sha256 40859994d9c1d559a5b3478167cf2c9ec3d529b9a6c3dd9adca484eafa7df7c0`,
Mesa `27.0.0-devel` @ `adb5358d556`, Vulkan `1.4.368`, aarch64 + MSM KMD. Built twice
from the same tree (`out/p65-a`, `out/p65-b`; `/tmp/opencode/build-p65-a.log`,
`build-p65-b.log`) and the two `.so` files hash identical (former checklist 2). Ship line:
branch `release-27.0.0-p65` @ `5aabec2fcda`, tree `dd9bee7b7959fec33a2f2edd747832f0b7d791c3`.

What is on the line: the p64 stack plus `patches/0064-turnip-mutable-list-base-format.patch`,
35 files. 0064 is a correctness fix, not a perf change: the four format-list predicates
answer about `{base} U pViewFormats` instead of the list alone, and the single-member UBWC
bypass is gone. Measured on the device before shipping (`tests/a740-format-list-base-probe.c`,
`results/fmt-list-base-0064.log`): the same format set spelled without the base was tiled
and compressed and read back wrong - 1536/2048 words for `R8G8_UNORM+{R16_UNORM}`, 512/2048
for `R16_UNORM+{R8G8_UNORM}` - while the spelling with the base was linear and byte-exact;
with 0064 both spellings report the same memreq and 0/2048. The probe also catches the
opposite sign of the same bug, `NV12+{NV12}` 0x4000 against `NV12+{NV12,NV12}` 0x2000 on
p64, now both 0x4000.

The gen3 part of that change (A750 and a8xx answer format-independently, and this device
is gen2) is settled by enumeration rather than by hardware: `tests/host-format-list-gate-table.c`
runs the old and the new predicate over the compat table under both property sets and the
result is in `results/fmt-list-base-gate-table.log` - the gen3 branch is untouched, only
the set of lists reaching it changes, and no self-list loses the gate.

Bundle installed before publishing, as usual: 35/35 staged files pass plain `git apply
--check` on `adb5358d556` with no `--3way` and no fuzz, the applied diff is
`13f879f3c084ef3ee4b3793a8618053d980821082c6a78bca3c2a67d00ae9ea3` over 17 files, and that
tree is identical to `release-27.0.0-p65` (`scripts/make-release.sh --line`). Gate on
exactly this library: `rp6-vkd3d-sparse-test` 94 EXACT / 0 MISMATCH, `results/test-p65-ship.log`.
Targeted Vulkan CTS: not run for this release. No timing was taken for 0064: the release
claims no speed number, the line's number stays
`results/bench-p63-stack-vs-stock27.log` (-13.24% forced GMEM, -9.61% default tuner).

Both assets were re-downloaded after publishing and checked: the zip hashes to the
`4ac65440ee1e...` above and the bundle to `c12bba3c9885...`, `SHA256SUMS` inside the zip
passes on all four files and `SHA256SUMS-patches` on the bundle's 35 patches plus
`PATCHES.md` and `RELEASE-STACK.txt`, `VK_DRIVER_FILES` pointing at the extracted zip gives
`deviceName = Turnip Adreno (TM) 740` with `driverInfo = Mesa 27.0.0-devel` and
`apiVersion = 1.4.368`, and the sparse/layout suite re-run on the extracted library gives
94 EXACT / 0 MISMATCH, with the 0064 probe EXACT on it too. The downloaded bundle was
installed on its own: 35/35 files pass plain `git apply --check` on `adb5358d556` with no
`--3way` and no fuzz, and `git diff adb5358d556` of the result is
`13f879f3c084...`, identical to `release-27.0.0-p65` (`git diff release-27.0.0-p65` empty).
So the published bytes are the bytes that passed, and the published patches rebuild them.

**Refactor note (2026-12-04, after publishing).** The repository layout and the prose around
these patches changed later the same day: candidates moved to `patches/candidate/`, the
diagnostic builds to `patches/diag/`, `patches/INDEX.md` was added, and the patch headers gained
the measurement record they had been missing (`Measured:` / `Evidence:`, 14 candidates, a scope
note on 0004, a `Relations:` line on 0045 and 0046). No hunk was touched: the 35 files staged
from today's tree apply to the same applied diff `13f879f3c084...` over 17 files, verified again
after the move, and a `.so` built from that tree is the released
`40859994d9c1...`. What no longer reproduces is the **asset** hash: a bundle or zip built from
this tree now differs in text (patch headers, `HOW-TO-APPLY.txt`, `README.txt`), so `4ac65440ee1e...`
and `c12bba3c9885...` belong to the published files, not to a rebuild - measured today they are
`af7f64f84527bb62a5c1dfd893ca3c7fbaa2b76c201bca5ff688039f7071caae` and
`aef16a0d0f5b4c7838938f63e35e97396d13b891adb1f3b7691516b022fd0aa9`. The published assets were
left as they are: they are the bytes that passed the checks above, and re-uploading them would
replace a verified artefact to change no code. The next release carries the refactored text.

## Provenance of `27.0.0-devel-p67` (staged 2026-12-06, not published)

Staged with `scripts/make-release.sh`.  Nothing of it is on GitHub: no tag, no release, no
asset, so the line's `Latest` stays `p65`.

The line was rewritten on 2026-12-06 before publication: `0008` now carries a per-pass
gate on its `has_generic_clear` (see "correctness" below), folded in at review from what
was exported as candidate `0070`.  The first staging (`out/p67-g`, line `d06878772ab`,
tree `22eccfa8ea8`, zip `acc828de…`, library `d14a1892…`) is withdrawn; everything below
describes the shipped bytes.  No published release is affected by the rewrite itself -
but every published release through `p65` is affected by what the gate fixes.

| staged asset | sha256 |
|---|---|
| `Turnip_27.0.0-devel_p67.zip` | `366bb5f5d565b7c1258c4372a14bb8499c7ee3dff34c3cda2c982b764f0d7a20` |
| `turnip-p67-source-bundle.tar.gz` | `677ad4fcdc8483298d136fdf8d62b7610b3ed6341c0c43a91d9864b0bd0d5c95` |

Library: `sha256 ae55b8ca7c22f6170e6b5fd8ef663cc1a003c167e8bee77ee2a63ddb788f`, 11 228 144
bytes, Mesa `27.0.0-devel (git-602c61b221)` @ `adb5358d556`, aarch64 + MSM KMD.  Built
twice from the same tree (`out/p67-h`, `out/p67-h2`) and the two `.so` files hash
identical (former checklist 2).  Ship line: branch `release-27.0.0-p67` @ `602c61b2211`, tree
`50310c7592238a9d1733e3a982f3ed248de8a641`.  `vulkaninfo` on this library reports
`deviceName = Turnip Adreno (TM) 740`, `apiVersion = 1.4.368`, `driverVersion = 26.99.99`.

Bundle installed before publishing: 40/40 staged files apply with plain `git apply` on
`adb5358d556` with no `--3way` and no fuzz, the applied diff is
`b3e8ccd75cee67d759711160088fb1d2f420fe30b1b77d2fe67fe465dfa497fa` over 20 files, and
that tree is identical to `release-27.0.0-p67` (`--line`).  Both apply orders reproduce
it: the order of `patches/RELEASE-STACK.txt` (by `make-release.sh`) and the sorted order
(clean worktree at `adb5358d556`, 40/40 applied, `git write-tree` = `50310c75922`).

What is on the line: the p66 stack plus `0036` (copy_buffer), `0041` (blit), `0037`
(buffer to image and back) and `0068` (image copy, both paths), 40 files, and the
rewritten `0008`.  `0068` is a hand merge of `0034` and `0040`, which were exported
against different snapshots of `tu_clear_blit.cc` and no apply order takes both; `0034`,
`0040` and `0042` are records in `patches/dropped/` and must not be
applied with `0068`.

Correctness, and why this release matters beyond speed: `0008` set
`has_generic_clear` for `a7xx_gen2`, and the generic clear - the `CCU_RESOLVE`
`BLIT_EVENT_CLEAR` that replaces the `cp_blit` of a load-op clear - loses the bottom 48
rows of a 1024x1024 colour image in a render pass that fast-clears colour and LOADS an
attachment, exactly where nothing draws over the band (a culled subpass).  Stock Mesa
with the same two device-table lines reproduces it, so it is a7xx_gen2 hardware
behaviour, not a stack interaction; the full investigation, the falsifiers (mode tests,
reverts, emission order) and the paired prices are in
`results/lrz-stale-clear-probe.log`.  Every published release since `0008` entered the
line - including `Latest` `p65` - carries the corruption; `p67` fixes it by letting a
pass use the generic clear only when no attachment of it loads, keeping the `cp_blit`
path for passes that load, and keeping the device-wide flag for clears outside a render
pass, where the measured win lives.  The gate itself was priced at zero against the
ungated line (ABBA 7 rounds, every metric inside the same-arm floor: `gpu_ns` 6119 ->
6121, `record_ns` 144 218 -> 131 146), while removing the flag wholesale costs
`gpu_ns` +100.8%, `cclear_ns` +20.0% and `dclear_ns` +30.1%, 7 of 7 (`results/raw/`,
`gc-passgate` and `gc-revert`).  `tests/a740-lrz-tile-probe.c` now pins the shape with
the cases `one-load-nodraw`, `clear-load-load` and `stale-lrz-tiles`, all three of
which fail on the ungated line.

Price against the p66 library, re-confirmed on the shipped bytes - 5 ABBA rounds
(`results/raw/region-record/gc-fold`): `record_ns` -20.2% and `gpu_ns` -12.4%, both 5 of
5 outside their own floor.  Per command on the same run: `vkCmdCopyBuffer2` 2396 -> 1119
(-53.8%), `vkCmdCopyBufferToImage2` 5976 -> 4101 (-31.4%), `vkCmdCopyImageToBuffer2`
5716 -> 4192 (-26.7%), `vkCmdCopyImage2` 7630 -> 5794 (-24.1%), `vkCmdBlitImage2` 7643 ->
6042 (-20.5%), every one 5 of 5.  The 7-round run on the pre-fold bytes gave the same
verdict per family (`results/region-hoists-p67.log`,
`results/raw/region-record/p66-vs-p67g`).  On the staging path, where the batch also
collapses a clean/invalidate/wait chain into one, `a740-staged-copy-batch` `gpu_ns` falls
93 281 -> 61 692 (-33.86%, floor 1823) at grid 4 and 198 854 -> 109 114 (-45.13%, floor
4323); those grid numbers were taken on the pre-fold library, and the fold cannot move
them: it changes only clears inside a render pass, which that bench does not run.  The
stream facts behind the hoists, in the same file: a 16-region `vkCmdCopyImage2` setup
writes 247 -> 187 and submit 1373 -> 1223 dwords with `CP_BLIT` unchanged at 19, and the
staged grid 4 submit drops `CP_WAIT_FOR_IDLE` 4187 -> 872 and `CP_EVENT_WRITE` 11 953 ->
2008.  `cclear` and `dclear` are inside the floor and are claimed nowhere.

Gates on exactly these bytes (`/tmp/opencode/p67h-final.txt`, 2026-12-06): the 15
region, store, mutable, LRZ and depth-clear probes pass, stdout identical to the
pre-fold library except the timing line of `staged-copy-batch`;
`tests/a740-lrz-tile-probe.c` is 11/11, including the three cases that fail without the
gate; the tile-resolve gate against the p66 library is clean on both arms (2 880 000 000
pixels, 0 mismatches each); the sparse/layout suite prints stdout identical to the line's
earlier run (`results/test-p67-ship.log`, 94 EXACT / 0 MISMATCH); and `a740-rp-bench
RP_CHECK=1` frame hashes are unchanged at render areas 1, 225 and 899, 0 diffs of 6
lines at each area.  Targeted Vulkan CTS: not run for this release.

Two things were measured and did not make the line.  `0069`, the `CP_BLIT` store layer hoist,
shrinks the store blit's indirect buffer 452 -> 258 dwords at 16 layers and moves no time
(`gpu_ns` -104, -365, 0, -104 against floors of 573 on the four forms; paired `cpu_ns` +1458
inside a floor of 23 073), so it stays in `patches/candidate/`.  `0039`, `0047` and `0033`,
the clear-family hoists, are likewise inside the floor here (`cclear` -90 against 821,
`dclear` +273 against 1250).

**`27.0.0-devel-p66` (staged 2026-12-06, held, never published).**  Line
`release-27.0.0-p66` @ `9ef3e0f0dc0`, tree `e38304d0d43`, 36 files: the p65 stack plus `0066`,
which keeps LRZ after a depth clear whose render area covers only part of the image.
Library `sha256 3e5de4794f38a7dc997234c3043c258425cfd297cc0a1de6c9da3e5491638888`
(`out/p66-a`), staged zip `4dfbf9bbcca6e9711aacf70ae767640e88b89def701e7818c63a8723c278f114`,
bundle `09ed4068f216e1d3432683207429b8090f0da7767100ea928ad33112c43fc229`
(`/tmp/opencode/release-p66/`).  Held on request before publication.  Its one new file is in
this stack, so publishing `p67` publishes `0066` as well; `out/p66-a` is the baseline every
number above is measured against.

**Android artefact of the same stack (a build, not a release).**
`patches/stacks/android-both-p67.txt`, 42 entries (the 40 + `patches/android/0901` + `0902`),
`SDK=36 scripts/build-turnip-android.sh patches/stacks/android-both-p67.txt both-p67` ->
`out/android-both-p67/libvulkan_freedreno.so`, sha256
`8efea3cf37fa584e36437fb3d00b10e541e49e1bee8f85696103f0190d4d7e32`, 9 837 872 bytes, identity
`git-2444208e28`, android api 35 / platform sdk 36.  `tu_clear_blit.cc` and `tu_lrz.cc` are
byte-identical to the Linux line's, the difference to the cross-built tree is 11 files of
Android-side plumbing, and the undefined dynamic symbol set equals the p66 round's with
`__system_property_get` and `__android_log_write` as `UND FUNC`
(`results/android-both.log`, round 4).  **It has never been executed**: no Bionic runtime here,
no Android device attached, so no `vulkaninfo`, no `apiVersion`, no frame.  Every number in
this section was measured on the Linux/glibc MSM build of the same source, and none of it
transfers to that library until a device run says so.  After the fold this artefact was
rebuilt - `out/android-both-p67-fold`, published below as `android-p67`; the ungated build
of `git-2444208e28` was never handed out.

Before publishing, the checklist above still needs: the tag `27.0.0-devel-p67` on the ship-line
commit and `git push`, `gh release create` with both assets, and the post-publish re-download
verification (asset hashes, library hash, the sparse suite and the five region probes on the
extracted library, and installing the downloaded bundle on its own).  The release notes must
say the numbers were taken at the locked 680 MHz on a Linux/MSM A740 and that the Android build
of the same stack is untested.

## `27.0.0-devel-android-p67` - the line reset (published 2026-12-06)

At the maintainer's request **every published release was deleted** on 2026-12-06 - `p65`
(the former `Latest`, which carries the generic-clear wrong-colour bug of backlog item 10,
as did the `android-both` pre-release), the four `bisect-*` group artefacts, `bisect-clean`
and `android-both` - and one release was created from the folded line, for Android:
`27.0.0-devel-android-p67`.  The repository tags were kept; each deleted release is
reproducible from its tag and stack.  The Linux `p67` assets staged above exist locally and
are not published.

| asset | sha256 |
|---|---|
| `Turnip_27.0.0-devel_android-p67.zip` | `dd5cd46fe50f42b3aafff3bb4540d4358503625b9be65f02fd045e850c5f3d81` |
| `turnip-android-p67-source-bundle.tar.gz` | `bcb1a8988ec299b9786c70f933ccc8ba1135dc4d5f4dd512e11dc872742a938e` |

Library `sha256 ac1fcd942975cba883bfd348541eae59e135183a351c0499405deb1e69709855`
(`out/android-both-p67-fold`), identity `Mesa 27.0.0-devel (git-aed7a40979)`, Bionic +
KGSL, api target 35 / `-Dplatform-sdk-version=36`, `minApi` 28.  Built with
`SDK=36 scripts/build-turnip-android.sh patches/stacks/android-both-p67.txt both-p67-fold`:
the 40 files of the folded release set (so `0008` **with** the per-pass gate,
`tu_pass.h:165` `bool generic_clear` in the built tree) plus `android/0901` + `android/0902`,
stack commit `aed7a409792`, tree `03946d8da94`, on `adb5358d556`.  Bundle install: 42/42
files, applied diff `53df4ec40f80f44f9a117539523e88dcc098ddb1f11ae0c92fdda6cc3c9bdfc7`
over 30 files, `--line android-both-p67-fold` identical.  The install exposed a real bug in
`make-release.sh`: a patch that creates a new file left it untracked, `git diff` skips
untracked files, so both the applied hash and the `--line` check missed 0901's
`u_gralloc_aimapper.c` and the check died on a 619-line difference; fixed with `git add -N`
after the apply loop and a `git clean` in the cleanup (Linux releases never hit it because
no file of the release set creates a new source file).  The undefined dynamic symbol set
(240 `UND FUNC`, non-`vk*`) equals round 4's (`results/android-both.log` round 5).
**Not executed on a device** - no Bionic runtime here - and the release notes say so; the
first device run of this library is the user's own.

## Provenance of `27.0.0-devel-p68` (published 2026-12-07)

The first Linux release since the line reset.  `p67` was staged and never published, so this
is that line plus the fold, published under its own number rather than resurrecting a staged
artefact.

| staged asset | sha256 |
|---|---|
| `Turnip_27.0.0-devel_p68.zip` | `3b3fb41bf3a3056d231707d452c1c7762aa36899676f72864a870792cba2332f` |
| `turnip-p68-source-bundle.tar.gz` | `140b405672e76cad8781fb9b131cbd5cd06f1d7e5cca9b82c93ec767afec65c5` |

Library: `sha256 eb889f042d9a621d0acb9e93c7569ab31ec53ce1d2a417f9f2e44f08552b81f5`, 11 228 144
bytes, Mesa `27.0.0-devel (git-8629d43e6b)` @ `adb5358d556`, aarch64 + MSM KMD, built against a
Vulkan 1.4 header request.  Built twice from the same tree (`out/p68`, `out/p68-rebuild`) with
identical `.so` hashes (former checklist 2).  Ship line: branch `release-27.0.0-p68` @ `8629d43e6b3`,
tree `0dda762f8ef88a56d26bb6645a6751e06420063d`.  `vulkaninfo` on these bytes reports
`deviceName = Turnip Adreno (TM) 740`, `apiVersion = 1.4.368`, `driverVersion = 26.99.99`.

Bundle installed before publishing (checklist 6): the 40 files of
`patches/RELEASE-STACK.txt` - the list `scripts/build-line.sh ours` composes, which is
`patches/RELEASE-STACK.txt` exactly - apply to `adb5358d556` with plain `git apply`, no
`--3way` and no fuzz, and the applied diff is
`2cf2b7523ccd80eaf54691c45e8ce3a69a8bf6e3cd68a915bcce3207c2857790` over 20 files.  That is the
same hash as the tracked line diff `git diff adb5358d556 0ba8f0bd6e6`, so this bundle
reconstructs the ship line from the patches alone and not from a remembered tree.

What is on the line: the 35 files of `p65` plus five - `0066` (keep LRZ for the next renderpass
after a depth clear over a partial render area) and the four multi-region hoists `0036`
(`vkCmdCopyBuffer2`), `0041` (blit), `0037` (buffer to image and back) and `0068`
(`vkCmdCopyImage2`, both paths) - with `0008` re-exported to carry its per-pass gate on
`has_generic_clear`, folded in at review from what was exported as candidate `0070`.  `0068` is
a hand merge of candidates `0034` and `0040`, which were exported against different snapshots
of `tu_clear_blit.cc` and no apply order takes both; those two and `0042` are records in
`patches/dropped/` and must not be applied together with `0068`.  `0061`
on this line is the tile-end `CP_WAIT_FOR_IDLE` removed by default - the msm preemption
granularity argument, its trace and the risk it accepts are in the patch header and in
`docs/wait-tile-end-hazard.md` (both `0061` and `0070` are now in `patches/dropped/`).

These bytes are `patches/RELEASE-STACK.txt` verbatim: `scripts/build-line.sh ours` adds nothing
(`patches/stacks/extras/ours.txt` is empty), so neither the ArmadOS trio (`extras/armada.txt`)
nor the Android NDK cross-build patch (`extras/android.txt`) nor the withdrawn gralloc import
is in them.  The published `27.0.0-devel-android-p67` predates that split and still ships
`android/0901` + `android/0902`; the next Android release, built with
`scripts/build-line.sh android`, will not.

Difference from the staged `p67` bytes (`out/p67-h`, library `ae55b8ca7c22f617…`): one comment
block in `tu_cmd_buffer.cc` - the rationale for removing the tile-end wait, `0061` - 24 inserted
and 7 deleted lines, no code.  The two libraries differ in 136 bytes, 49 of them the immediate of an AArch64
`mov wN, #imm16`, each raised by exactly 17: those are the `__LINE__` constants of
`tu_locheader` (`tu_util.h:116`), shifted by the 17 net lines, plus the build-id note.  No
opcode changed.  Because the delta is comment-only, the whole `p67` gate set applies to these
bytes unchanged: the region-hoist prices (`results/region-hoists-p67.log`, 7/7), the LRZ tile
probe 11/11, `scripts/tile-resolve-gate.sh` in both `TU_CCU_FASTPATH` modes, and the RP_CHECK
render-pass hashes.

Gates run on `out/p68` directly:

- ship suite 94 cases, every line byte-identical to `results/test-p67-ship.log` apart from the
  driver path - `results/test-p68-ship.log`, with provenance in its header;
- the probe battery.  At ship time this reported 19 of 21, with `a740-clear-attachments-probe`
  case `d32s8/two-rects` among the FAILs; that reading was wrong and was corrected the same day:
  the probe read the attachment back after `vkCmdEndRenderPass` with no dependency, so it raced
  its own readback, on this line and on the unpatched baseline alike.  With the dependency in
  place the battery is 21 of 21 on `out/p68` (`results/probe-battery-p68.log`), 19 of 21 on the
  unpatched `out/stock27`, the two baseline FAILs being the shapes `0064` and `0004` fix.  The
  measurement, the shape table and the spec basis are in `results/d32s8-attach-clear-probe.log`;
- `grep -rn "TU_IMG_INV\|TU_B2I_SYNC"` on the tree: nothing (checklist 1).

Timings on this machine are taken with the GPU held at 680 MHz (`mobiclock` does not support
`--set-devfreq` on this kernel; `min_freq`/`max_freq` plus the `performance` governor do), so
clock numbers quoted from the benchmarks in the patch headers are 680-MHz numbers.

## Provenance of `27.0.0-devel-p69` (published 2026-12-08)

The p68 line plus exactly one patch: `0071`, the per-image "LRZ memory is initialised" memo -
`tu6_clear_lrz()` writes the whole LRZ image the first time a pass forfeits the fast clear on a
trusted image and skips it on every later forfeit of the same image.  Shipped with the risk
written down, at the maintainer's call: the gate cannot prove the memo's central claim (a stale
per-tile LRZ value after a forfeit is invisible to pixel tests in every shape tried, section 6
of `results/lrz-memo-0071.log` says why), so the mitigation is the usage whitelist with sparse
and alias exclusions, submit-time promotion, the A7XX gate, and `TU_DEBUG=no_lrz_memo` to turn
it off inside one library.  Decision text: `docs/a740-safety-review-2026-12-07.md`.

| staged asset | sha256 |
|---|---|
| `Turnip_27.0.0-devel_p69.zip` | `34f8058c954a3bcb76d9f4e8d41d3fb7fddf12ac5e01e7fa0a901709a21809e9` |
| `turnip-p69-source-bundle.tar.gz` | `d00adba46b73511ac2d3dd5c30ff3f0f4851b7aa4adc252990ab1e5162dd53ef` |

Library: `sha256 536513d314d32a2f094987f5502df8e0f179e8fb2f8504c654e9f189b695d1ac`, 11 228 248
bytes, Mesa `27.0.0-devel (git-7e2f136259)` @ `adb5358d556`, aarch64 + MSM KMD, Vulkan 1.4
header request.  Built twice from the same tree (`out/p69`, `out/p69-rebuild`) with identical
`.so` hashes (former checklist 2).  Ship line: branch `release-27.0.0-p69` @
`7e2f136259f4b11b17a1ba8cf4af1372ea208fcc`.  `tests/vkver.c` on these bytes reports
`deviceName = Turnip Adreno (TM) 740`, `apiVersion = 1.4.368`, `driverVersion = 26.99.99`.

Bundle installed before publishing (checklist 6): the 41 files of `patches/RELEASE-STACK.txt`
apply to `adb5358d556` with plain `git apply` - no `--3way`, no fuzz - and the applied diff is
`360be5897b101d1fe4aa9312953a0b2c2288672d053e6d3fd45a1af6160c106b` over 22 files, equal to the
`tree-diff-sha256` `scripts/build-line.sh` recorded, so the bundle reconstructs the ship line
from the patches alone.  The composed tree's diff to the already-gated candidate tree
(`d510bd366a8`, `out/cand-0071`) is 0 lines: the same source carries both sets of gates.

Gates re-run on `out/p69` bytes (`results/test-p69-ship.log`): probe battery 21 of 21;
`a740-lrz-clear-probe` and `a740-lrz-tile-probe` (13 cases, the three memo cases included)
PASS; `scripts/tile-resolve-gate.sh` against `out/p68` 12 cases / 0 FAIL in both forced modes;
`a740-rp-bench RP_CHECK=1` frame hashes identical to `out/p68` at render areas 1, 225 and 899,
0 diffs of 6 at each; ship suite 94 EXACT / 0 MISMATCH with stdout byte-identical to the p68
body.  `make-release.sh` refuses measurement code, and did not (checklist 1).

Price of the one patch, measured on this base (`results/lrz-memo-0071.log` section 7):
`a740-rp-bench` 1600x900, render area one pixel, `RP_CYCLES=24`, `ROUNDS=5`, ABBA against
`out/p68` - `gpu_ns` -20 469 ns, -2.9%, the only delta outside its own run-to-run spread
(5209 ns baseline, 3073 ns candidate); `cpu_ns` and `sync_ns` deltas sit inside their spreads
and are claimed nowhere.  Reproduces the -19 635 ns / -2.8% of the pre-p68 measurement.  GPU
held at 680 MHz.

## Provenance of `27.0.0-devel-p70` (published 2026-12-08)

The p69 line plus exactly one patch: `0072`, the end-of-command-buffer CCU clean narrowed by a
per-command-buffer dirtiness memo - the `CCU_CLEAN_COLOR|CCU_CLEAN_DEPTH` pair `tu_EndCommandBuffer`
pays "like the blob" upstream now emits only when a pipeline bind, a render pass begin or the r3d
blit/clear engine could have left lines dirty; secondaries hand their flag to the primary at
`ExecuteCommands`, pending cleans lifted by `tu_clean_all_pending` emit as before, generic clears
deliberately do not flag (they invalidate, they do not dirty). Upstream's own TODO at the site asks
for exactly this ("these flushes aren't required by Vulkan"); the kernel support the TODO mentions
is not needed for the userspace narrowing. Shipped with the risk written down - the residual risk
is the completeness of the writer list, mitigation is the conservative flag set, the full gate
suite on the ship bytes, and `TU_DEBUG=no_eocb_clean` inside one library, measured landing exactly
at the p69 time. Decision text: `docs/a740-safety-review-2026-12-07.md` addendum.

| staged asset | sha256 |
|---|---|
| `Turnip_27.0.0-devel_p70.zip` | `9807e5b3b969e8dfef79a8266c2c7248dc68c50de9644bd828eec33b142758fa` |
| `turnip-p70-source-bundle.tar.gz` | `93089be82201751b5f0f677d403cf1015c206d0773e9405ac7d03bda368e5c66` |

Library: `sha256 3817ca88fa17b1aeb4ccb6044f79bcf03a4be529adc7f553c42d0683402d0281`, 11 228 248
bytes, Mesa `27.0.0-devel (git-8a85c986d6)` @ `adb5358d556`, aarch64 + MSM KMD, Vulkan 1.4 header
request. Built twice from the same tree (`out/p70`, `out/p70-rebuild`) with identical `.so` hashes
(former checklist 2). Ship line: branch `release-27.0.0-p70`, stack sha256
`100e3af1257c772ada5d2b4e50816bacc9adeab55076317dd3946191aea1e092` (42 files). `tests/vkver.c` on
these bytes reports `deviceName = Turnip Adreno (TM) 740`, `apiVersion = 1.4.368`,
`driverVersion = 26.99.99`.

Bundle installed before publishing (checklist 6): the 42 files of `patches/RELEASE-STACK.txt`
apply to `adb5358d556` with plain `git apply` and the applied diff is
`f3b4d0ecb12898dd8099ea6da059a13084a676fbcc9b5e50936d2a50c9b4352d` over 22 files, equal to the
`tree-diff-sha256` `scripts/build-line.sh` recorded, so the bundle reconstructs the ship line from
the patches alone.

Gates re-run on `out/p70` bytes (`results/test-p70-ship.log`): probe battery 22 of 22 - the
battery grew to 22 with `a740-lazy-transient-probe` (results/lazy-transient-probe.log), which also
ran here; `a740-lrz-clear-probe` bad_words=0 and `a740-lrz-tile-probe` 13 cases PASS;
`scripts/tile-resolve-gate.sh` against `out/p69` 12 cases / 0 FAIL in both forced modes;
`a740-rp-bench RP_CHECK=1` frame hashes identical to `out/p69` at render areas 1, 225 and 899,
0 diffs of 6 at each; ship suite 94 EXACT / 0 MISMATCH with stdout byte-identical to the p69 body.
`make-release.sh` refuses measurement code, and did not (checklist 1).

Price of the one patch (`results/eocb-clean-0072.log`, raw ABBA rounds in
`results/raw/mcb-eocb/`): `a740-many-cb-bench` `MCB_EMPTY=1 MCB_COUNT=128`, ROUNDS=5, against
`out/p69` on the ship bytes - `gpu_ns` -32 865 ns, -3.73%, 17.5x the run-to-run floor, the arms
non-overlapping (candidate pre-knob build measured -36 041 ns / -4.08% at N=128 and -16 615 ns /
-3.70% at N=64; N=16/32 sit inside their floors and are claimed nowhere); the slope of the priced
points is -303 ns per empty command buffer. Null arm `MCB_EMPTY=0` -104 ns, inside the floor,
inert by construction. GPU held at 680 MHz.

## Provenance of `27.0.0-devel-p71` (published 2026-12-08)

The p70 line plus exactly one patch: `0073`, the render-mode decision for a pass with no draws.
`bandwidth_algo::get_optimal_mode` is asked at end of every render pass, and for
`drawcall_count == 0` every term of the model that is not a property of the render pass is zero
where it is guarded or multiplied by that count - `total_draw_call_bandwidth` (also the only
reader of the autotuner history), `coalesced_rmw_bandwidth`, `tile_replay_bandwidth`. What is
left is two multiplications of per-pixel constants the render pass computed at creation, so 0073
answers them and skips the key, the history entry, the attach and the sampling counter. The
answer is the estimator's own: the same order, the same 11/10 GMEM weight (reached identically
from both of the model's branches at `tu_autotune.cc:1273` and `:1280` once the draw traffic is
zero), the same `<=` tie-break at `:1328`. It is not a hard-coded SYSMEM - `clear-only`,
`resolve` and `depth-clear` go to GMEM, which is what the estimator picks for them. Escape:
`TU_DEBUG=no_zero_draw_fast`, which is also what makes the equivalence check run inside one
library.

| staged asset | sha256 |
|---|---|
| `Turnip_27.0.0-devel_p71.zip` | `a4b30c910ae7151d70c53cd3721ea33a66fa4198aef90c462b6e0ab84f94daa7` |
| `turnip-p71-source-bundle.tar.gz` | `5fad46020f4d686752b6c1118e9e1d386ae1191842f099f408f66fb716011ae0` |

Library: `sha256 7827334bf36a4385cb3fceefafbabe9e1598ee6e2fae86c0dd12e666df96bbd8`, 11 228 248
bytes, Mesa `27.0.0-devel (git-30fde7650e)` @ `adb5358d556`, aarch64 + MSM KMD, Vulkan 1.4 header
request. Built twice from the same tree (`out/p71`, `out/p71-rebuild`) with identical `.so` hashes
(former checklist 2). `tests/vkver.c` on these bytes reports `deviceName = Turnip Adreno (TM) 740`,
`apiVersion = 1.4.368`, `driverVersion = 26.99.99`. Ship line: branch `release-27.0.0-p71` @
`30fde7650ee973ef1e9128c628715fb883eada00`, tree `cb3685457315ffc4854fb0a9f30bda5c96228332` -
identical to the tree of the gated candidate `6a7644fefdb`, so the shipped library is the
measured one; stack sha256 `51648fdda2710f4fd40017895776599a67d1e950a61ce09d76655c42ad96c5e4`
(43 files).

Bundle installed before publishing (checklist 6): the 43 files apply to `adb5358d556` with plain
`git apply` and the applied diff is
`5c6abcac1efdcec88096e6ccebe32854f298065178517f58e42fefc47a06928b` over 22 files, equal to the
`tree-diff-sha256` `scripts/build-line.sh` recorded and to what `--line` compared against the
branch, so the bundle reconstructs the ship line from the patches alone. 0073 sorts last on
purpose: its `tu_util.h`/`tu_util.cc` hunks take the bit-41 line 0072 adds as context and its
`tu_autotune.cc` hunk sits inside the function 0059/0060 introduced.

Gates re-run on `out/p71` bytes (`results/test-p71-ship.log`): probe battery 25 of 25 - the
battery grew to 25 with `a740-zero-draw-rp-probe`, the seven draw-free shapes 0073 answers;
`scripts/tile-resolve-gate.sh` against `out/p70` 12 cases / 0 FAIL in both forced modes;
`a740-rp-bench RP_CHECK=1` frame hashes identical to `out/p70` at render areas 1, 225 and 899,
0 diffs of 6 at each; ship suite 94 EXACT / 0 MISMATCH with the stdout body byte-identical to the
`out/p70` run of the same session. `make-release.sh` refuses measurement code, and did not
(checklist 1).

The equivalence claim, checked twice rather than asserted once. Structurally: the fast arithmetic
equals `get_optimal_mode` at zero draw traffic line by line (`:1194`-`:1195` per-pixel terms,
`:1211` the only sysmem addition, `:1273`/`:1280` the two GMEM weightings, `:1325` the tile
replay charge, `:1328` the comparison). Empirically: `scripts/zero-draw-rp-mode-check.sh` runs
one library (`out/diag-0073`, cand-0073 with the two autotune log flags flipped) with and
without the escape and the decision is the same for all 21 submissions of 7 shapes - 12 SYSMEM,
9 GMEM.

Price of the one patch (`results/zero-draw-rp-autotune.log`): on the CPU record-cost census
(`tests/a740-cmd-cost-bench.c`, 5 ABBA rounds, pinned to cpu 3) a draw-free
`vkCmdBeginRenderPass`+`vkCmdEndRenderPass` pair costs 1919.3 ns on p70 and 635.4 ns on p71,
median of the per-round differences **-1286.4 ns**, against a same-driver spread of 179.7 ns, with
every other command kind inside its own floor; on the GPU, `a740-candidates-bench
workload=cmdbuf` (draw-free passes) is **-3802 ns of 716 093 ns = -0.53%** on a 156 ns floor;
the null arm `a740-rp-bench` with 8 draws per pass is +26 ns on a 2031 ns floor, i.e. inert when
the branch is not taken. GPU held at 680 MHz.

## Provenance of `27.0.0-devel-p72` (staged 2026-12-09, superseded by p73 before publishing)

The p71 line plus exactly one patch: `0075`, the sparse unbind that killed the client.
`tu_BindBufferMemory2` handles a bind to `VK_NULL_HANDLE` in a branch that sets `buffer->bo = NULL`
and then reports `buffer->bo->iova` unconditionally; the API allows that bind (VUID only requires
`VK_BUFFER_CREATE_SPARSE_BINDING_BIT`, and the driver advertises `sparseBinding`). A four-line probe
dies with SIGSEGV on p71 and on stock Mesa 27, with and without `VK_EXT_device_address_binding_report`
- C evaluates the report's arguments before its no-callback early return. On p72 bytes the same probe
exits 0 and marks `after-bind-null`, both modes. Price: none. A sparse bind records no packets, so
there is no GPU work and no command stream to move.

| field | value |
|---|---|
| library | `46570fe451313f85a38f97c8b11b52f604b837c5916dcce46979d4153cce6a04`, 11 228 248 bytes |
| identity | Mesa `27.0.0-devel (git-63328e86bc)`, base `adb5358d556`, aarch64 + MSM KMD |
| line | `release-27.0.0-p72` @ `63328e86bc3240afd38aafe7dc698291aa45dc2e`, tree `c9b919c43fd337caf0795303f4e9cc0076fad709` |
| stack | 44 files, sha256 `12420a72902b16902b6b960f3496b8d7367564003fc642313cf2ee1b28744515` |
| applied diff | `94caca71238b982b3ad7257c375a898270cce467fa10ba5b31c7438381eea614`, 23 files = the `tree-diff-sha256` `scripts/build-line.sh` recorded |

What was run on these bytes (`results/test-p72-ship.log`): the probe battery, 25 of 25, and the
0075 probe in four arms (p71 139/139, p72 0/0). What was **not** re-run on these bytes, by decision
of 2026-12-09: `scripts/tile-resolve-gate.sh`, the `a740-rp-bench RP_CHECK=1` frame hashes and the
94-case ship suite. The stack differs from the gated p71 one by a single patch that touches a path
that records no packets, and that patch ran its own gates before this build - CTS
`dEQP-VK.sparse_resources` 6332 Pass / 0 Fail / 13070 NotSupported (`results/sparse-unbind-crash-0075.log`).
The second clean build (former checklist 2) was not made either, so the library's reproducibility is
asserted for this stack only by the applied-diff equality above, not by a repeated build.

## Provenance of `27.0.0-devel-p73` (published 2026-12-09)

The p72 line plus exactly one patch: `0077`, the second NULL deref of the same family.
`tu_image_bind` reads a bind with `memory = VK_NULL_HANDLE` as the no-memory path: on Android it asks
the deferred ANB helper for a handle, elsewhere it looks for `VkBindImageMemorySwapchainInfoKHR` and
asserts it is there. An unbind carries no swapchain struct, so a release build drops the assert and
`wsi_common_get_memory()` reads a field of a NULL pointer. The bind is legal
(`VUID-VkBindImageMemoryInfo-memory-01054`) for an image created with
`VK_IMAGE_CREATE_SPARSE_BINDING_BIT`, which this driver advertises. Upstream code: the same lines are
at `tu_image.cc:1133` of the base commit `adb5358d556`. Grounds and both gates:
`results/sparse-image-unbind-crash-0077.log`.

| field | value |
|---|---|
| library | `f0bca7357cec719fe78fbf4ec265faf989c041b50b29a210fbe3d24d836a58fd`, 11 228 248 bytes |
| identity | Mesa `27.0.0-devel (git-9c5eee34b0)`, base `adb5358d556`, aarch64 + MSM KMD |
| line | `release-27.0.0-p73` @ `9c5eee34b0bf8c04ae913d4fe58af17f00cf54ae`, tree `331a3ba3d83f55d2ab3cd9ae02f32089a8247daa` |
| stack | 45 files, sha256 `e10782712555b56dccd384a4e83f2a1f8cd8dc21d402833335ae2e5eafecc0df` |
| applied diff | `ceb5885ed8e6e37506156c46e415894227d33e225e28961bf72cf387cd7f00f1`, 23 files, 3037 insertions, 574 deletions = the `tree-diff-sha256` `scripts/build-line.sh` recorded |

What was run on these bytes (`results/test-p73-ship.log`): the probe battery, now 26 of 26 - the
battery grew by `a740-sparse-unbind-probe`, the probe that reproduces 0075 and 0077 - and the 0077
probe in four arms (p72 139/139 at `mark=before-image-bind`, p73 0/0 with `result=0`, both with and
without `VK_EXT_device_address_binding_report`). Checklist 2 is closed for this stack: a second clean
build (`out/p73-rebuild`, fresh build dir, same tree) hashes to the same `.so`.

What was **not** re-run on these bytes, by decision of 2026-12-09: `scripts/tile-resolve-gate.sh`,
the `a740-rp-bench RP_CHECK=1` frame hashes and the 94-case ship suite. The stack differs from the
gated p71 one by two patches, `0075` and `0077`, and both sit on paths that record no packets; each
ran its own CTS gate before its build, `0077` on a source-identical tree (the candidate tree and the
line tree share the tree object `331a3ba3d83`): `dEQP-VK.sparse_resources.*` plus
`dEQP-VK.memory.binding.*` = 6444 Pass / 0 Fail / 13294 NotSupported of 19738 on both arms, no
shared-case status change.

The other thing the same sweep said about this path is a negative, recorded so it does not get
re-opened: the CPU cost of image creation is real but tiny and unmovable.
`tests/a740-image-alloc-cpu-probe.c` prices four calls per shape on the thread CPU clock; on p72 and
p73 a `vkCreateImage` is 215-519 ns, `vkGetDeviceImageMemoryRequirements` 113-379 ns (it rebuilds a
throwaway image because the answer *is* the layout), `vkGetImageMemoryRequirements2` on an existing
image 3-7 ns, and the widest same-side spread is 83 ns. The duplicated swizzle conversion and the
mutable-format class scan are single-digit to tens of ns inside that, so nothing on the path clears
its own floor. `results/image-alloc-cpu-0077.log`.

Both assets were re-downloaded after publishing and checked: the zip hashes to the `ee26bcbbb12d...`
above and the source bundle to `c6bca6086e4c...`, `sha256sum -c SHA256SUMS-patches` inside the bundle
passes on all 48 staged entries, the `libvulkan_freedreno.so` extracted from the zip hashes to the
`f0bca7357cec...` of the built library, and that extracted library reports
`deviceName = Turnip Adreno (TM) 740`, `apiVersion = 1.4.368` and passes
`a740-sparse-unbind-probe` (`result=0`, rc=0). `meta.json` says Linux/glibc and MSM KMD, which is
what this artefact is.

## Provenance of `27.0.0-devel-p74` (published 2026-12-10)

The p73 line plus exactly one patch: `0074`, the samples counter of the render-mode estimator. A pass
the bandwidth estimator decides pays a pair of `CP_EVENT_WRITE7` for a counter whose only route into
the model is the read-modify-write credit, and that credit carries a per-sample charge the pipeline
sets only for a blended or logic-op-read attachment. For a pass whose recorded draws never read their
destination the credit is zero for every value the counter can report, so the counter is dead traffic
and the mode answer cannot move. Grounds, the model argument and the decision census:
`results/samples-skip-rmw.log`.

| field | value |
|---|---|
| library | `b5ad7e55fc5afcbe664c3f8af5f156e7e110893b14e297dcadd50831e7dc04e0`, 11 228 248 bytes |
| identity | Mesa `27.0.0-devel (git-64682bfea6)`, base `adb5358d556`, aarch64 + MSM KMD |
| line | `release-27.0.0-p74` @ `64682bfea66196ab6fa8a7c8884491f8d2115249`, tree `6c974c6176b314189eef07700183b76f0d225382` |
| stack | 46 files, sha256 `e02727ec9372809fc25644348f5c1318adf63eb1f81074f7a3a13b0075fe6cc2` |
| applied diff | `5e35686e6b2a072977edc03f0051d70319e2f1937b5d96b13c9981c3ac82b464`, 23 files, 3124 insertions, 574 deletions = the `tree-diff-sha256` `scripts/build-line.sh` recorded |
| assets | zip `c50fe20155291aa0807b8322a5ad394efe114d361708d6345a5ddd4110b850cf`, source bundle `384ca76301dd2c469075aa3d6c783f5ad65788a9f0e45323406021dd4b7d3eb4` |

0074 sits between 0073 and 0075 in `patches/RELEASE-STACK.txt` because it edits the `tu_autotune.cc`
function 0059/0060/0073 touch and the `tu_util` bit-41 family 0072/0073 touch. The position is not
load-bearing: the recorded order and the sorted order were both applied onto `adb5358d556` in
`trees/apply-check` and both give the `5e35686e6b2a...` diff above, which is also what the bundle
install produces.

What was run on these bytes (`results/test-p74-ship.log`): the probe battery, 26 of 26 - one probe
(`a740-sparse-unbind-probe`) reported `VK_INCOMPLETE` out of `vkEnumeratePhysicalDevices` in the
battery run and passed twice afterwards on the same library and on p73, so the failure is the host's
enumeration at that moment; the curated 953-case CTS list on both lines, 572 Pass / 0 Fail /
381 NotSupported with `no shared-case status changes`; a command-stream census **across the two
builds** rather than through the environment, which is the mechanism proof on the shipped bytes:
`CP_EVENT_WRITE7` 70 to 60 (2 per pass x 5 passes) and total packets 291 to 281, no other class
moves; and a second clean build (`out/p74-rebuild`, fresh build dir) hashing to the same
`.so`.

The one timing claim, and it is the reason the patch is in: `a740-rp-bench` 320x256, shape 0, five
decided passes per cycle, 8 ABBA rounds x 60 cycles, GPU pinned to 680 MHz, every round reporting
`dominant_mhz=680 below_top_pct=0.00` - paired median gpu_ns **-1198 ns (-1.95%)**, cluster bootstrap
95% CI `[-1302, -1042]`, same-side spread 390 ns, 454 of 464 cycles faster, 8 of 8 rounds
(p = 0.0078). The same number was measured for the candidate against p71 (`[-1406, -1094]`, spread
416, `results/samples-skip-rmw.log` [4]), on a baseline two patches away; that the two agree is the
check that 0075 and 0077 did not disturb it. The single-pass shape measures -1.26%, inside its own
spread, and is not claimed. No game frame is claimed, and the pin is not the shipping condition.

What was **not** re-run on these bytes, by decision of 2026-12-10: `scripts/tile-resolve-gate.sh`, the
`a740-rp-bench RP_CHECK=1` frame hashes and the 94-case ship suite. The stack differs from the gated
p71 line by four patches; 0075 and 0077 record no packets and each ran its own sparse CTS gate, 0073
has `results/zero-draw-rp-autotune.log`, 0074 has the record above. No Android artefact was built for
p74: the patch is in code the Bionic build compiles, so an `android-p74` would carry it with only a
build behind it.

Both assets were re-downloaded after publishing and checked: the zip hashes to the `c50fe2015529...`
above and the source bundle to `384ca76301dd...`, `sha256sum -c SHA256SUMS-patches` inside the bundle
passes on all 49 staged entries with no failure, the sorted loop in `HOW-TO-APPLY.txt` takes all 46
patches with plain `git apply --check` (no `--3way`, no fuzz) and gives the `5e35686e6b2a...` diff with
`git diff release-27.0.0-p74` empty, the `libvulkan_freedreno.so` extracted from the zip hashes to the
`b5ad7e55fc5a...` of the built library, and that extracted library reports `deviceName = Turnip Adreno
(TM) 740`, `apiVersion = 1.4.368`, `driverVersion = 26.99.99` and passes `a740-sparse-unbind-probe`
(`result=0`) and `a740-zero-draw-rp-probe` (`RESULT: OK`). `meta.json` says Linux/glibc and MSM KMD,
which is what this artefact is.

## Provenance of `27.0.0-devel-p75` (published 2026-12-10)

https://github.com/keks2293/turnip-patches/releases/tag/27.0.0-devel-p75

The p74 stack plus exactly one patch, `0080`: `vkCmdBeginRendering` synthesises a framebuffer and
runs `tu_framebuffer_init_tiling_config()` over it, which walks every candidate tile width up to the
framebuffer width for each gmem layout and then builds the pipes and binning for the grid it picked -
what a static render pass pays once per `VkFramebuffer`. The dynamic framebuffer is a command-buffer
member, so inside one command buffer that walk repeats on inputs that have not moved. The patch
remembers those inputs next to it and skips the walk while they are unchanged. Grounds and the whole
argument: `results/dynamic-begin-tile-search-0080.log`.

| field | value |
|---|---|
| library | `f042d92fc090eb205710dfcfa5127d4af758e751f83adb4ec79a7835d5eb18a0`, 11 228 248 bytes |
| identity | Mesa `27.0.0-devel (git-5bb35d34cd)`, base `adb5358d556`, aarch64 + MSM KMD |
| line | `release-27.0.0-p75` @ `5bb35d34cd5a658bebcf8da12041466a401aaaf2`, tree `9b8b3288eff91e3de8612a3b051aea1c87314537` |
| stack | 47 files, sha256 `fe5aa826c4ddb05b8856c92cf7f7cef7f76c35d69b37e5c98db5dd63c195fe26` |
| applied diff | `3f78d274f39268d4ba9ce404ea0448b375a8aa487a858d7330c5d8d8109a06cb`, 24 files, 3175 insertions, 575 deletions = the `tree-diff-sha256` `scripts/build-line.sh` recorded |
| assets | zip `216132b30182c872aa5caa4cbe2efa56941c6d9850584b407851e77907413f4a`, source bundle `a6dacec8bf7b7185c3930d710952917c7d0931e9dd0f6b0123505fd4ac1129a9` |

`0080` is appended at the end of `patches/RELEASE-STACK.txt`, which is already in sorted order, so the
recorded order and the sorted loop of `HOW-TO-APPLY.txt` are the same sequence. It edits
`tu_setup_dynamic_framebuffer()` in `tu_device.cc`, which no other patch in the line touches, and adds
one field to `tu_cmd_buffer.h`.

What was run on these bytes (`results/test-p75-ship.log`): the probe battery, now 27 probes because
`a740-dyn-tiling-memo-probe` joined it - 26 of 27 in the battery run and 27 of 27 on these bytes, the
one failure again being `a740-sparse-unbind-probe` taking `VK_INCOMPLETE` from
`vkEnumeratePhysicalDevices`, which gives `rc=0` three times in a row against this library; the curated
953-case CTS list on both lines, 572 Pass / 0 Fail / 381 NotSupported with `no shared-case status
changes`; a second clean build (`out/p75-rebuild`, fresh build dir) hashing to the same `.so`; and two
proofs that the patch changes no command.

The command proof, because the patch decides geometry the commands are derived from:
`a740-rp-bench` with `FD_RD_DUMP`, shape 2, 16 draws, `TU_AUTOTUNE_ALGO=prefer_gmem`, sha256 of every
`.rd` in submit order, p74 against p75 - `52bf7df8dba181a1 225a423d23767080 e9772f7db4b69b95
e9772f7db4b69b95` at 1920x1080 on both arms, `e6c9b2c858b5e50b 948edc565eea5bbc 1799f0e1e74ca8fb
1799f0e1e74ca8fb` at 3840x2160 on both, census unchanged at 2410 dwords and 8044 dwords. And a
diagnostic build of the same patch (`trees/diag-0080eq`) that repeats the search into a copy on every
hit and compares the whole `tiling[]` table plus the divisor watermark: 222 equal, 0 different across
ten render-pass workloads. That comparison, not the pixel probe, is what carries the memo: a build
with the extent and the layer count dropped from the key, which is unsound, still paints every pixel
of the probe correctly, so the probe is a gate on the render passes and not the argument for the key
(`results/dynamic-begin-tile-search-0080.log`, "What the pixel gate does not settle").

The timing claim, and it is a CPU claim: `a740-cmd-cost-bench` kind `renderpass_dynamic`, one
`vkCmdBeginRendering` + `vkCmdEndRendering` pair over a 1920x1080 colour attachment, pinned to one CPU
core, 8 paired rounds, p74 against p75 - **1399.8 -> 796.9 ns per call pair, -602.9 ns (-43.1%), 8 of
8 rounds negative**, base-side spread 109 ns. Two candidate-stage runs agree: -579.4 ns and -582.0 ns,
8 of 8 each. In the same runs every other kind stays inside its own spread (`draw` 0.0,
`draw_bind_pipeline` +6.5, `set_viewport` -6.5, `copy_buffer` -3.9, `renderpass` +3.8, `dispatch`
+2.6 ns). The search being removed was priced before anything changed, by calling it twice in a
diagnostic build: +554.7 ns per begin, 8 of 8 rounds, which is most of the ~800 ns by which a dynamic
pair was costing more than a static one at the same area.

The GPU is asked for nothing different and the whole-cycle number agrees: `a740-rp-bench` shape 2 at
1920x1080 with 16 draws, GPU pinned to 680 MHz, 6 rounds, `gpu_ns 274270 -> 274296` (+26 ns against a
729 / 573 ns same-side spread) while `record_ns` goes 14818 -> 13490 and `begin_ns` 4115 -> 2995. In
that run nothing, including `gpu_ns`, exceeds its own same-side spread, so what it establishes is
"no GPU change"; the CPU number above is the one outside noise. No game frame is claimed.

What was **not** re-run on these bytes, by decision of 2026-12-10: `scripts/tile-resolve-gate.sh`, the
`a740-rp-bench RP_CHECK=1` frame hashes and the 94-case ship suite. The stack differs from the gated
p71 line by six patches, and each carries its own gate. No Android artefact was built for p75: the
patch is in code the Bionic build compiles, so an `android-p75` would carry it with only a build
behind it.

Both assets were re-downloaded after publishing and checked: the zip hashes to the `216132b30182...`
above and the source bundle to `a6dacec8bf7b...`, `sha256sum -c SHA256SUMS-patches` inside the bundle
passes on all 50 staged entries with no failure, the sorted loop in `HOW-TO-APPLY.txt` takes all 47
patches with plain `git apply --check` (no `--3way`, no fuzz) and gives the `3f78d274f392...` diff with
`git diff release-27.0.0-p75` empty, the `libvulkan_freedreno.so` extracted from the zip hashes to the
`f042d92fc090...` of the built library, and that extracted library reports `deviceName = Turnip Adreno
(TM) 740`, `apiVersion = 1.4.368`, `driverVersion = 26.99.99` and passes `a740-dyn-tiling-memo-probe`
(`RESULT: PASS bad_bytes=0`), `a740-zero-draw-rp-probe` (`RESULT: OK`), `a740-sparse-unbind-probe`
(`result=0`) and `a740-msaa-store-layers-probe` (`hash=7eccacea860c9703`). `meta.json` says Linux/glibc
and MSM KMD, which is what this artefact is.

## The two Android releases of 2026-12-08 (`android-p68`, `android-p71`)

The maintainer asked for an Android release as close as possible to what has been run on the device
and for one of the current line, so both were built and published, from one recipe each and two
different checkouts of this repository:

| `27.0.0-devel-p74` | 10.12.2026 | published: the p73 stack plus `0074` (the per-pass samples counter of the render-mode estimator is dead traffic for a pass whose recorded draws never read their destination; -1.95% gpu_ns on the five-pass vehicle at a pinned clock, `results/samples-skip-rmw.log`), 46 patches, `.so` `b5ad7e55fc5a`, gate `results/test-p74-ship.log`. |
| `27.0.0-devel-p75` | 10.12.2026 | published: the p74 stack plus `0080` (the tile-width search over the dynamic framebuffer ran on every `vkCmdBeginRendering`; memoized on every input the walk reads), 47 patches, `.so` `f042d92fc090`, -602.9 ns per dynamic `Begin`+`End` pair (-43.1%), GPU unchanged, command stream byte-identical, gate `results/test-p75-ship.log`. |
| | `27.0.0-devel-android-p68` | `27.0.0-devel-android-p71` |
|---|---|---|
| composed from | `RELEASE-STACK.txt` at the tag `27.0.0-devel-p68` + `extras/android.txt` | `patches/RELEASE-STACK.txt` + `extras/android.txt` |
| stack file | `patches/stacks/android-p68.txt` (41) | `patches/stacks/android-p71.txt` (44) |
| stack sha256 | `6618996e712d2e73a073a6c14b87aa817620fdce8d6832f3efb94506d2c5135d` | `fadfb690b2cdc6f24f73e5910be648f218a9bd98af035fee911079e205aebb08` |
| built tree | `9bf4eb80bf656a0c3cc112c4db3c9b5ac6ee035d` (`android-p68`) | `90ee0958f21b75c9013bd7ed679419d0da45015d` (`android-p71`) |
| applied diff | `d09f237bd209f42cff3c73bff82649985e477a444014558f81574c394c3057be` (24 files) | `1ca1b0e4684841d1e7f88e3cc3b753ae7ab154749c22bb0490650688ae4139fc` (26 files) |
| `.so` sha256 | `70030d62d7d08a150d98b21ce18c801378450fce802367fe97f5ace35483d2e0` | `77310c968ee000d4a666df800e75679af7bd89d0be11f9a4a0b5ac573fd0ed34` |
| record | `results/android-p68.log` | `results/android-p71.log` |

Three things worth writing down, because each one was found rather than assumed.

**`android-p68` is the published `android-p67` driver, minus the gralloc import.** The release sets
of the two tags are the same 40 files in the same order and `0008` is byte-identical between them;
the one release file whose content moved is `0061`, and it moved in comments only. So the driver-side
difference of the new artefacts against the one that was run on a device is the absence of `0901`,
and the check for it is the import table: 2170 undefined symbols in `android-p68` and `android-p71`
(identical sets, `diff` empty) against 2172 in `android-p67`, the two missing names being `dlopen`
and `dlsym`, which only the AIMapper backend of `0901` needed. That is as close as a device-free
statement gets to "the same driver".

**The p68 line had to be built from a worktree of this repository at the p68 tag** (`trees/tp-p68`,
`scripts/build-line.sh android 68`), not from master: the stack list, the patch files and the bundle's
`INDEX.md` must be the p68 ones. Every one of the 41 files is nevertheless byte-identical to the same
path on master today (hashed entry by entry against both trees: `identical=41 differs=0`), so the
distinction matters for the bundle's docs, not for the driver.

**`meta.json` lied on the published `android-p67`** ("Linux/glibc, MSM KMD ... NOT an Android/Bionic
build", on a Bionic/KGSL library, because the template had no second case) and a driver manager reads
that file. `scripts/make-release.sh` grew `--android`, which writes the Bionic/KGSL description and
the `A7xx Android` label. The two new zips carry the correct one; the `android-p67` zip was left as
published, since its library is the one people already installed.

Neither artefact was executed: no Bionic runtime and no Android device here. The class checks are the
four of `docs/build.md` plus `scripts/elf-undefined-symbols.py` (`HMI` `DEF OBJECT`,
`__system_property_get` and `__android_log_write` `UND FUNC`, 0 `GLIBC_*`, no `drmGetVersion`), and
the bundle install of checklist 6. Every performance number in the notes of either release is a Linux
measurement at the locked 680 MHz, and both sets of notes say so in those words.

## Publishing

The release is created over the API, so it needs a token; SSH alone can push
the tag but cannot create a release or upload assets.

On this host since 2026-12-20 that token exists: `gh` 2.108.0 (the `linux_arm64`
tarball, the host is aarch64) lives at `~/.local/bin/gh` and `gh auth login`
was completed over the device flow as `keks2293`, so the `gh release` commands
below run as written - the `android-p81` release was created and the sixteen
older ones deleted with it.

`scripts/make-release.sh <so> <mesa-tree> <base-sha> <level> --line <branch> --vulkan ...`
stages both assets, installs the bundle it just built (checklist 6)
and refuses to write anything if the tree still has measurement code or the re-applied tree
is not the built one; it prints the commands below with its paths filled in.

```sh
gh auth login --hostname github.com --git-protocol ssh --web   # device flow
git tag -a 27.0.0-devel-p14 -m "Turnip 27.0.0-devel, patch stack 0001-0014" <commit>
git push origin 27.0.0-devel-p14
gh release create 27.0.0-devel-p14 \
  --title "Turnip 27.0.0-devel + patch stack 0001-0014 (Adreno A7xx)" \
  --notes-file /tmp/opencode/release-notes.md \
  /tmp/opencode/release-bundle.zip#Turnip_27.0.0-devel_p14.zip \
  /tmp/opencode/turnip-p14-source-bundle.tar.gz
```

`gh release create` with an existing tag works; the tag must be pushed first so
that the release points at a commit that exists on the remote.

## History

| tag | date | note |
|---|---|---|
| `27.0.0-devel-p14` | 19.11.2026 | first release of this repository: stack 0001-0014 on Mesa 27.0.0-devel `6dfa32a85f91`, `.so` `c17d02bcaae9`, 94/94. The source bundle was rebuilt the same day: 0002 in its Mesa 27 form and 0014 with the context fixed, so the published stack installs clean on its stated base - see "Provenance" above. |
| `27.0.0-devel-p61` | 03.12.2026 | the stack rebased onto upstream `main` (`27.0.0-devel` @ `adb5358d556`) and re-exported from the shipped commits: 32 patches, 0004-0061 with the gaps, `.so` `a4bf28990f8d`, sparse and layout suite 94/94, CTS not run. No ArmadOS image patch (the trio moved to `patches/armada/`), no measurement code in the tree. First release whose bundle rebuilds the exact tree the library came from - see "Provenance of `27.0.0-devel-p61`". |
| `27.0.0-devel-p62` | 04.12.2026 | the p61 stack plus 0009 restored (NV12 + MUTABLE keeps its tiles): 33 patches, same base `adb5358d556`, `.so` `6041d017ab96` built twice byte-identical, sparse and layout suite 94/94 on exactly that library, CTS not run. 0009 priced natively before shipping: mutable NV12 -17.55% gpu_ns, layout-mismatch copy -53.75%, control phase neutral - `results/nv12-0009-ab.log`. Line rebuilt from the patch files, not grown - see "Provenance of `27.0.0-devel-p62`". |
| `27.0.0-devel-p63` | 04.12.2026 | the p62 stack plus 0062 (was candidate 0043): the multi-layer slow GMEM store defers its CCU clean to after the layer loop. 34 patches, same base `adb5358d556`, `.so` `4bbd4fb62879` built three times byte-identical, sparse and layout suite 94/94 on exactly that library plus both layer probes byte-exact, CTS not run. Priced on this base before shipping: -0.96% gpu_ns at 8 layers/517x293, -1.04% and -7.63% at 16 layers, neutral at 4 layers and in every SYSMEM control - `results/bench-0062-cp-store.log`, packets `results/rd-0062-counts.log`. Renumbered 0043 -> 0062 so the sorted apply order keeps it after 0048 - see "Provenance of `27.0.0-devel-p63`". |
| `27.0.0-devel-p64` | 04.12.2026 | the same 34 patches as p63, text-only: the NV12 comment and the `TU_DEBUG=perf` message in 0009 now describe what 0009 does (UBWC off, tiles kept), with 0014 and 0050 re-exported because their hunks sit in that comment's context. `.so` `304b3e86fee3` built twice byte-identical, 94/94 on exactly that library - `results/test-p64-ship.log`. No behaviour or measurement change. |
| `27.0.0-devel-p65` | 04.12.2026 | the p64 stack plus 0064 (a mutable image's own format counts in its format-list layout decision): 35 patches, same base `adb5358d556`, `.so` `40859994d9c1` built twice byte-identical, sparse and layout suite 94/94 on exactly that library, CTS not run, no timing claim - the gate is byte-exactness (`results/fmt-list-base-0064.log`, `results/test-p65-ship.log`). First release on the squashed history; the tags and assets of the rows above were deleted on 2026-12-04 and are not downloadable - see "Provenance of `27.0.0-devel-p65`". |
| `27.0.0-devel-android-p67` | 06.12.2026 | the line reset: at the maintainer's request every published release was deleted (`p65`, the four `bisect-*` groups, `bisect-clean`, `android-both`) and one release was created for Android from the folded line - 42 files, the 40 of the release set with the rewritten `0008` plus `android/0901` + `android/0902`, `.so` `ac1fcd942975`, Bionic + KGSL, api target 35, `minApi` 28. Not executed on a device, and the notes say so. The releases that carried the generic-clear wrong-colour bug (backlog item 10) are gone. |
| `27.0.0-devel-p68` | 07.12.2026 | first Linux release since the reset: the 40 files of `patches/RELEASE-STACK.txt` on `adb5358d556` - the 35 of `p65` plus `0066` and the four multi-region hoists `0036`/`0041`/`0037`/`0068`, with `0008` re-exported to carry its per-pass gate - and nothing else: `scripts/build-line.sh ours` adds no file, so no ArmadOS patch, no Android cross-build patch, no gralloc import. `.so` `eb889f042d9a`, built twice byte-identical; applied diff `2cf2b7523ccd`, the same hash as the tracked line diff, so the bundle rebuilds the shipped tree from the patches alone. Ship suite 94/94 byte-identical to the staged p67 log; probe battery 21/21 after the readback-dependency fix of 2026-12-07 (the battery reported 19/21 at ship time and the unpatched baseline fails the two the line fixes, `results/probe-battery-p68.log`); the only difference to the staged p67 bytes is the tile-end-wait comment. Timings taken with the GPU locked at 680 MHz. |
| `27.0.0-devel-p69` | 08.12.2026 | the p68 stack plus `0071` (per-image "LRZ memory is initialised" memo: the whole-LRZ write a forfeited fast clear pays happens once per image, not once per pass): 41 files, same base `adb5358d556`, `.so` `536513d314d3` built twice byte-identical, applied diff `360be5897b10`, probe battery 21/21, tile-resolve gate 12/12 in both forced modes, RP_CHECK hashes identical at render areas 1/225/899, ship suite byte-identical to the p68 body. Priced against `p68` on the one-pixel-render-area vehicle: `gpu_ns` -20 469 ns, -2.9%, the only delta outside its spread; the memo's unprovable-by-pixels risk ships written down with `TU_DEBUG=no_lrz_memo` - `results/lrz-memo-0071.log`, `docs/a740-safety-review-2026-12-07.md`. CTS not run. |
| `27.0.0-devel-p70` | 08.12.2026 | the p69 stack plus `0072` (end-of-command-buffer CCU clean only when a pipeline bind, a render pass begin or r3d could have dirtied the CCU; secondaries inherit; `TU_DEBUG=no_eocb_clean` restores): 42 files, same base `adb5358d556`, `.so` `3817ca88fa17` built twice byte-identical, applied diff `f3b4d0ecb128` (22 files), probe battery 22/22 (battery grew the lazy-memory probe the same day), tile-resolve gate 12/12 in both forced modes, RP_CHECK hashes identical at render areas 1/225/899, ship suite byte-identical to the p69 body. Priced against `p69` on the many-command-buffer vehicle at 680 MHz: `gpu_ns` -32 865 ns / -3.73% at 128 empty command buffers (17.5x the floor, arms non-overlapping), about -300 ns per quiet command buffer, null arm -0.02% inside the floor; the writer-list-completeness risk ships written down - `results/eocb-clean-0072.log`, `docs/a740-safety-review-2026-12-07.md` addendum. CTS not run. |
| `27.0.0-devel-p71` | 08.12.2026 | the p70 stack plus `0073` (a draw-free render pass answers from its own per-pixel traffic instead of asking the autotuner: -1286 ns of CPU per `vkCmdBeginRenderPass`+`vkCmdEndRenderPass` pair and -0.53% GPU on a draw-free command-buffer workload, inert where passes draw; the mode it answers is the mode the estimator picks, 21/21 on one library): 43 files on `adb5358d556`, `.so` `7827334bf36a` built twice byte-identical, battery 25/25 including the new `a740-zero-draw-rp-probe`, ship suite 94/94 with the stdout body byte-identical to p70, applied diff `5c6abcac1efd`. `TU_DEBUG=no_zero_draw_fast` restores the decision. |
| `27.0.0-devel-p72` | 09.12.2026 | superseded by p73 before publishing: the p71 stack plus `0075` (a legal `vkBindBufferMemory2` to `VK_NULL_HANDLE` reported a NULL `bo` and killed the client; probe 139 -> 0, no packets, no GPU work) |
| `27.0.0-devel-p73` | 09.12.2026 | published: the p72 stack plus `0077` (a legal `vkBindImageMemory2` to `VK_NULL_HANDLE` fell into the swapchain branch and dereferenced a NULL swapchain; probe 139 -> 0 in both modes, no packets, no GPU work): 45 files on `adb5358d556`, `.so` `f0bca7357cec`, battery 26/26 with the new `a740-sparse-unbind-probe`, CTS `sparse_resources` + `memory.binding` 6444 Pass / 0 Fail unchanged, second clean build byte-identical, assets re-downloaded and checked. `results/test-p73-ship.log` |
| `27.0.0-devel-android-p68` | 08.12.2026 | Android/Bionic build of the p68 line: the 40 release patches of that tag + `android/0902`, `.so` `70030d62d7d0`, KGSL, api 35, built from a worktree of this repository at the p68 tag. Its driver code equals the published `android-p67` (same 40 files in the same order, `0008` byte-identical, `0061` moved in comments only) minus the withdrawn gralloc import `0901` - two fewer imports, `dlopen` and `dlsym`. Not executed on a device; the notes say so and list the four class checks - `results/android-p68.log`. |
| `27.0.0-devel-android-p71` | 08.12.2026 | Android/Bionic build of the current line: 43 release patches + `android/0902`, `.so` `77310c968ee0`, KGSL, api 35, tree `90ee0958f21`. Against `android-p68`: `0071`, `0072`, `0073`, with their Linux prices quoted as Linux measurements and their three `TU_DEBUG` escapes named. `meta.json` of both new zips says Bionic/KGSL - `scripts/make-release.sh` grew `--android` because the `android-p67` zip says the opposite on a Bionic library. Not executed on a device - `results/android-p71.log`. |
| `27.0.0-devel-android-p79` | 11.12.2026 | Android/Bionic build of the p79 line: 52 release patches + `android/0902`, `.so` `9a6a7d4c805c` (9 836 864 bytes), KGSL, api 35 / platform-sdk 36, tree `b1d988231cb`, applied diff `4ba7ea127243` (30 files). Against `android-p71`: `0074`, `0075`, `0077`, `0080`, `0083`, `0086`, `0087`, `0089`, `0090`, priced as Linux measurements. Its tree is the Linux p79 tree plus 0902's four files, and its undefined-symbol set is identical to `android-p71` and `android-p68` (2 171 names, `diff` empty), so none of the nine reaches for an outside symbol. Not executed on a device - `results/android-p79.log`. |
| `27.0.0-devel-android-p80` | 12.12.2026 | Android/Bionic build of the p80 line: 54 release patches + `android/0902`, `.so` `e731caa5d887` (9 840 264 bytes), KGSL, api 35 / platform-sdk 36, tree `60d711ed82d`, applied diff `a9fdf9742207` (30 files). Against `android-p79`: `0091` (a render pass recorded in a secondary command buffer learns its render mode; -18.0% on its own shape, and the pair reads -21.0% and -17.8% on the cold rp-bench cells) and `0092` (while the samples counter is empty a pass is credited the scissor areas of its draws; -26.3% cold, escape `TU_DEBUG=no_static_samples`). Gated on the Linux library of the same source: battery 28/28, sparse 94 EXACT, 953-case CTS 572/0/381 with no status change, streams byte-identical at shapes 0 and 2 including a secondary-CB recording. Not executed on a device; `results/test-p80-android-ship.log`. |
| `27.0.0-devel-android-p81` | 20.12.2026 | Android/Bionic build of the 44-patch line: the 44 of `patches/RELEASE-STACK.txt` + `android/0902`, on upstream main `7b0e7e5b942` - the first Android build after the fork moved bases, and the first that proves 0902's now-conditional meson edit (the empty-initializer check stays for every platform except android) in a real cross-build; the probe never asks for the flag there. `.so` `6b1332664e93` (10 149 032 bytes), built twice byte-identical, KGSL, api 35 / platform-sdk 35 (the script default; p79/p80 used 36, a macro value no code reads a threshold at), tree `93dff1bab88`, applied diff `4f5ed93ec27c` (25 files), the same tree the bundle re-applies. Against `android-p80`: the base move and the audited stack (ten files retired 2026-12-19, `0051` waits for !47479). The Linux side of the same source is the 44-patch line gated on A740 (`out/audit-conformance-44-newbase`); no Linux release at this level, as at p80. Not executed on a device; `results/android-p81.log`. Published the same day, and at the maintainer's request the sixteen earlier releases (`p68`-`p71`, `p73`-`p79`, `android-p67`, `android-p68`, `android-p71`, `android-p79`, `android-p80`) were deleted with `--cleanup-tag`, their remote tags included - like the 2026-12-06 line reset this is the only release, the local clone keeps the tags and this table the record. |
| `27.0.0-devel-android-p82` | 20.12.2026 | Android/Bionic build of the 47-patch line: the 47 of `patches/RELEASE-STACK.txt` + `android/0902`, on upstream main `7b0e7e5b942` - the first Android build carrying the three setup hoists that joined the release set the same day (`0d25a44` here; the mesa commits `483091a7752`, `fa1e28ae316`, `8c2da312728` on `rm/release-stack-7b0e7e5b942-hoists`): 0039 (the LRZ slow-clear setup out of the buffer loop), 0047 (the generic clear range setup, the combined 0045+0046) and 0069 (the GMEM store layer setup, in the fixed PITCH-split form - the fused export wrote PITCH into BASE_lo and failed four legal CTS cases). All three re-gated on A740 the same day (`results/regate-hoists4-fixed.log`): CTS 1 133 cases 681/0/452 with verdicts identical to the base, RD store-IB 452 -> 259 at 16 layers and 128 -> 91 at 4 on 0069, battery 27/30 identical, cs-identity 25/25, 0069's timing inside its floor. `.so` `3d494141cc98` (10 152 672 bytes), built twice byte-identical, KGSL, api 35 / platform-sdk 35, tree `1e32c59e123`, applied diff `d4573cc1079a` (25 files), the same tree the bundle re-applies. Against `android-p81`: the stack is that of p81 plus the three hoists only; no fresh timing for 0039 and 0047 on the 47-line, and nothing on a device for this artefact. The Linux side of the same source is the 47-patch branch pushed to the fork the same day; no Linux release at this level, as at p81. Not executed on a device; `results/android-p82.log`. Published the same day; post-publish re-download: the zip comes back byte-identical (`037d43c11305...`), the bundle too, the library inside the zip hashes to `3d494141cc98...`, and `SHA256SUMS-patches` inside the bundle passes on all 48 entries. |

| `27.0.0-devel-p83` | 21.12.2026 | published Linux/glibc release: the 47-patch p82 line + `0093` (an idle suballocator rollover reuses its exhausted BO instead of closing it and allocating an identical one), 48 patches on `7b0e7e5b942`. `.so` `bba660d8ef74` (11 576 736 bytes), built twice byte-identical, line `57734a5dab`, applied diff `5cb3652a5b53`. Gates on the build bytes and on the zip-extracted library: battery 27/30 identical to p82, cs-ID 8/8, 8/8, 9/9 default and 9/9 natural flagged (gmem 6/9, stale tail only), sparse 94 EXACT / 0 MISMATCH, CTS 1 133 681 Pass / 0 Fail / 452 NotSupported with no shared-case status change. No end-to-end speedup claimed: results/vis-pool-rollover-0093.log; `results/test-p83-ship.log`. No Android p83 artefact. |
| `27.0.0-devel-android-p87` | 01.01.2027 | Android/Bionic build of the 44-patch line (rebuilt the same day): the 44 of `patches/RELEASE-STACK.txt` on upstream main `7b0e7e5b942`. The first publication of this tag carried 45 patches including `0006`; it was withdrawn the same day and its tag re-created on the rebuilt record, because `0006` left the release set (`patches/dropped/README.md`: no client builds a format list that needs `B8G8R8A8_INT`, its row had already been taken out of mesa!47708 on 2026-12-30, and it had never been probed on a GPU). Against `android-p86` (44 files with `0006`, without `0095`): `0006` leaves and `0095` joins - the bandwidth estimator's `11/10` per-pixel markup on the tiled path dropped from both branches of `get_optimal_mode`; its own measurement found no price either way (0 of 57 decidable cells change mode, 0 of 759 native decisions flip, gpu-ratemeter medians inside the same-arm floor - `results/rp-mode-markup.log`, `results/ratemeter-markup-0095.log`), so it ships as a magic-number removal on the owner's decision against that log's "No patch" verdict, with both costs in the patch header. Code delta between the built lines `git diff 31137cc23fb 330ef3c6c83`: 2 files, +11/-30 - `tu_autotune.cc` +3/-5 (`0095`), `freedreno_ubwc.h` +8/-25 (`0006` rows removed, plus `0012`'s comment trimmed after p86). `.so` `17d804c72055` (10 152 320 bytes), built once (no byte-identity claim), KGSL, api 35 / platform-sdk 35, tree `330ef3c6c83` (`4eaca692c5e6`), applied diff `b911896aa2ab` (21 files), the same tree the bundle re-applies. Not executed on a device; no Linux build or gates of this exact 44-patch line; no CTS, no timing. `results/android-p87.log`. |
| `27.0.0-devel-android-p86` | 30.12.2026 | Android/Bionic build of the 44-patch line: the 44 of `patches/RELEASE-STACK.txt` on upstream main `7b0e7e5b942`. Against `android-p85` (47 files): `0059`, `0060` and `0073` retired into the combined candidate `0094` (below three draws the estimator returns the refusal's own answer while `vkCmdEndRendering` still pays: +729 ns to +1 068 ns per pass, 10/10 rounds, `results/smallrp-cutoff-0059.log`), `0074` re-exported without `0073`'s two context lines, and `0012` without `R16G16B16A16_FLOAT` (half-float reads of integer-written RGBA16 UBWC came back wrong on A740 once a row spanned more than one 512 byte UBWC tile, while the raw bits and the integer view were correct and `noubwc` fixed it - `tests/a740-ubwc-list-roundtrip-probe.c`, `results/mr47708-roundtrip-a740-836d943dbf-*.log`, upstream mesa!47708). Code delta between the built lines: four files, +17/-92. `.so` `0d0ffcbcd8e1` (10 152 056 bytes), built once (no byte-identity claim), KGSL, api 35 / platform-sdk 35, tree `31137cc23fb` (`c5c5f7f22b7f`), applied diff `5b5b950765a9` (21 files), the same tree the bundle re-applies. Not executed on a device; no Linux build or gates of this exact 44-patch line; the `* 11 / 10` estimator markup change is not in this stack. `results/android-p86.log`. The superseded `27.0.0-devel-android-p85` release and its GitHub tag were deleted on 2026-12-31; its row and provenance stay. |
| `27.0.0-devel-android-p85` | 29.12.2026 | Android/Bionic build of the 47-patch line: the 47 of `patches/RELEASE-STACK.txt` (no `android/0902`, a no-op for the NDK r29 / container clang toolchain, `patches/dropped/README.md`), on upstream main `7b0e7e5b942`. Against `android-p84`: `0004` exports the one `tu_is_r8g8()` instead of a second static copy, comment hygiene in `0007`/`0073`/`0089`/`0090` (comment text only), the R32-view note in `0010`, evidence sections in `0010`/`0036`/`0048`/`0062`/`0068`/`0073`/`0092`, `0011` function name, `0012` quotes and the `0022`/`0066`/`0074` citations; patches re-exported against the audited line `7c88496a45e`. `.so` `81c2506022d2` (10 152 544 bytes), built once (no byte-identity claim), KGSL, api 35 / platform-sdk 35, tree `a56314d457f`, applied diff `49b9cf18f679` (21 files), the same tree the bundle re-applies. Not executed on a device; no Linux build or gates of this exact audited line. `results/android-p85.log`. |
| `27.0.0-devel-android-p84` | 24.12.2026 | Android/Bionic build of the 47-patch line: the 47 of `patches/RELEASE-STACK.txt` + `android/0902`, on upstream main `7b0e7e5b942`. Against `android-p82`: `0072` dropped (`patches/dropped/README.md`; the 115-sample census priced its upper bound at 0.0008% of benchmark time, `results/vksamples/eocb-census.log`), `0093` added (an idle suballocator rollover reuses its exhausted BO instead of closing it and allocating an identical one; gated on the Linux p83 bytes, `results/test-p83-ship.log`), internal-reference/measurement prose trimmed from generated code comments (comment text only), and the `0011`/`0012` new UBWC compat rows gated on `ubwc_unorm_snorm_int_compatible` so older chips keep them UNKNOWN (no A740 change); the Vulkan-Samples 115-sample matrix found no regression (`results/vksamples/summary-*.tsv`, `docs/vulkan-samples-matrix.md`). `.so` `d07eea8d2a58` (10 152 848 bytes), built once (the second rebuild check was dropped from the checklist on 2026-12-24, so no byte-identity claim), KGSL, api 35 / platform-sdk 35, tree `1fa77c5ac88`, applied diff `beda6318d574` (25 files), the same tree the bundle re-applies. Not executed on a device; no Linux build or gates of this exact 47-patch line. `results/android-p84.log`. Published the same day; post-publish re-download: the zip comes back byte-identical (`55d8a7783329...`), the bundle too (`4cc8431490c4...`), the library inside the zip hashes to `d07eea8d2a58...`, `SHA256SUMS-patches` passes on all 51 entries, and the 48 files applied with plain `git apply` onto `7b0e7e5b942` reproduce the built tree (`beda6318d574...`). |

## Provenance of `27.0.0-devel-p76` (published 2026-12-10)

https://github.com/keks2293/turnip-patches/releases/tag/27.0.0-devel-p76

The p75 stack plus exactly one patch, `0083`: every render pass the autotuner tunes took its own
64-byte reservation from the autotune suballocator - one `tu_suballoc_bo_alloc` and one
`tu_suballoc_bo_free`, each under two mutexes. An in-driver map of the region prices that pair at
200-240 ns of the ~670 ns the autotune machinery adds to one tuned pass
(`results/autotune-pass-map-p75.log`). The batch that already groups a command buffer's entries now
owns chunks of that space (512 B, doubling to 32 KiB) and hands each entry a 16-byte-aligned slot;
the chunks go back in `process_entries()`, where the per-pass reservations used to be released.
Grounds: `results/autotune-chunk-0083.log`.

| field | value |
|---|---|
| library | `e49970aa5eff9f079a07f81d3cd9a35d968c68f9d196b64186efb8829a0228e6`, 11 228 416 bytes |
| identity | Mesa `27.0.0-devel (git-d1d3dae954)`, base `adb5358d556`, aarch64 + MSM KMD |
| line | `release-27.0.0-p76` @ `d1d3dae9546`, tree `fee4182accc87fbcbf9c546adaf66f3acac69f99` |
| stack | 48 files, sha256 `70f64555eedfaf0764106bfbb9d4a57fd439108aed4296ab2313273328d68c1f` |
| applied diff | `69a788c8594538b993919ea16263ed3d92bd8304dd452ba9348ade34a3022cf5`, 24 files, 3296 insertions, 607 deletions |
| assets | zip `31a85348366cf890ac736b78b3aa4e4b0bd6bba90536d9fef5fdf0e452a33bcc`, source bundle `3e045fcb651781773de1018068b9f5c6a9bb6b47a28d31ebd2795bc86f3c0cdc` |

`0083` is appended at the end of `patches/RELEASE-STACK.txt`, which stays sorted, so the recorded
order and the sorted loop of `HOW-TO-APPLY.txt` are the same sequence. It edits `tu_autotune.cc` and
`tu_autotune.h`, which no other patch in the line touches.

What was run on these bytes (`results/test-p76-ship.log`): the probe battery, 27 of 27, against the
library extracted from the zip; the curated 953-case CTS list on both lines, 572 Pass / 0 Fail / 381
NotSupported with no shared-case status change, the p76 arm being the extracted release library; and
a second clean build (`out/p76-line2`, fresh build dir) hashing to the same `.so`.

One build-identity trap was found while gating this release and is worth carrying forward: a build of
`trees/cand-0083` bakes that tree's commit into `MESA_GIT_SHA1_OVERRIDE`, so the `.so` reports
`git-37b612a528` and hashes differently from a build of the line branch. The release artefact is the
one built from `release-27.0.0-p76`, which reports `git-d1d3dae954`; the candidate build was gated
first and re-gated from the zip.

The timing claim, and it is a CPU claim: `a740-cmd-cost-bench` kind `renderpass_draws` (begin a pass,
record viewport, scissor, pipeline, descriptor set, push constants, 4 draws, end = 11 calls), pinned
to one CPU core, 8 paired rounds, p75 against p76 - **2615.9 -> 2024.7 ns, median of the paired
deltas -622.4 ns (-23.8%), 8 of 8 rounds negative**, base-side spread 516 ns. An earlier pair of the
same patch read -628.9 ns (-21.6%), 8 of 8. The neighbours stay inside their own spread:
`renderpass` -18.2 ns, `renderpass_dynamic` -32.6 ns, and the remaining kinds flat to a few ns.

No memory, no commands. The suballocator makes the same two 128 KiB BOs (2 requests, 192 bytes on p75
against 640 bytes on p76, both served by the default BO), and the atexit census of GEM objects is
identical row for row: 20 objects, `vkAlloc()` 10 x 74104 KiB, `autotune_suballoc` 1 x 128 KiB. RD
dumps of `a740-rp-bench` at shapes 0/2/5, 1080p and 4K: shapes 0 and 2 gzip-identical 8/8; shape 5
decompressed size equal with 136 differing bytes in 96 single-byte runs at offsets 162213 and 162325,
which are the autotune metric IOVAs. Recorded in the log because it cost a day: the first RSS reading
of this patch was +9.97 MiB, and it was not the patch - two builds of the same p75 source differ by
3-4 MiB of RSS, and the step survives `TU_AUTOTUNE_ALGO=prefer_gmem`, where the new code never runs.

What was **not** re-run on these bytes, by decision of 2026-12-10: `scripts/tile-resolve-gate.sh`, the
`a740-rp-bench RP_CHECK=1` frame hashes and the 94-case ship suite. No Android artefact was built for
p76: the patch is in code the Bionic build compiles, so an `android-p76` would carry it with only a
build behind it.

Both assets were re-downloaded after publishing and checked: the zip hashes to the `31a85348366c...`
above and the source bundle to `3e045fcb6517...`, `sha256sum -c SHA256SUMS-patches` inside the bundle
passes on all 51 staged entries with no failure, the sorted loop in `HOW-TO-APPLY.txt` takes all 48
patches with plain `git apply` (no `--3way`, no fuzz) and gives the `69a788c85945...` diff with
`git diff release-27.0.0-p76` empty, the `libvulkan_freedreno.so` extracted from the zip hashes to the
`e49970aa5eff...` of the built library, and that extracted library reports `deviceName = Turnip Adreno
(TM) 740`, `apiVersion = 1.4.368`, `driverVersion = 26.99.99`, `driverInfo = Mesa 27.0.0-devel
(git-d1d3dae954)` and passes the 27-probe battery.

## Provenance of `27.0.0-devel-p77` (staged 2026-12-11)

The p76 stack plus exactly one patch, `0086`: a render pass whose recorded draws add nothing to the
autotuner's read-modify-write credit cannot have its mode changed by the samples counter, and the one
number the history supplies, `mean_samples`, multiplies the draw term that cancels - so the lookup,
the node and the entry such a pass carries are work that cannot change its answer.  The patch answers
it with `bandwidth_algo::model()` at `mean_samples` 0 and skips all three; a new per-image
`autotune_draw_reads_dst` keeps the fast path off identities that blend in some of their instances,
the key is still generated so the salts after it do not move, and `TU_DEBUG=no_unsampled_fast` puts
the history path back, so one `.so` carries both arms.  Grounds:
`results/autotune-unsampled-0086.log`.

| field | value |
|---|---|
| library | `a991650eddc2d392b8f76ce3fdb7e74f1f62973a23b0346058f1ce20d61c05fa`, 11 228 416 bytes |
| identity | Mesa `27.0.0-devel (git-38f33f321a)`, base `adb5358d556`, aarch64 + MSM KMD |
| line | `release-27.0.0-p77` @ `38f33f321a3fda82adf16f48bf71277fa50ca614` |
| stack | 49 files, sha256 `9cb17535780d75fc570ef06e7dd704decd12c0f8659bbc1fc7cd7c910bdf2ff6` |
| applied diff | `a8b484e9e7bc0c3689e1ebca8277ab6a1da2d225d0b2360d065d52c6eb07cc10`, 24 files, 3428 insertions, 609 deletions |
| assets | zip `707e86a5b63f77ebbac6858b4ad8cd006b2984e27ba803b4485c3b1bf6911c19`, source bundle `5811ef0c62a12c24010347767f5245e797caf4f0d215b80348254baefad7c517` |

`0086` is appended after `0083` at the end of `patches/RELEASE-STACK.txt`, which stays sorted, so the
recorded order and the sorted loop of `HOW-TO-APPLY.txt` are the same sequence.  It edits
`tu_autotune.cc`, `tu_cmd_buffer.cc`, `tu_image.h`, `tu_util.cc` and `tu_util.h`; `0083` also touches
`tu_autotune.cc`, in a different region.

What was run on these bytes (`results/test-p77-ship.log`): the probe battery, 28 of 28, against the
library extracted from the zip; the curated 953-case CTS list on both lines, 572 Pass / 0 Fail / 381
NotSupported with no shared-case status change; `rp6-vkd3d-sparse-test --ver 38f33f321a --checks` at
94 EXACT / 0 MISMATCH; and a second clean build (`out/p77-rebuild`, fresh build dir) hashing to the
same `.so`.  The render-pass family was gated wider before this release, on the candidate bytes:
`results/cts-rp-0086.log`, 462 181 cases against the shipped p76 bytes, no status change and the same
two failure sets on both arms; the release library differs from that candidate library in the baked
identity string only.

The timing claim, and it is a CPU claim: `a740-cmd-cost-bench` kind `renderpass_draws`, one library,
`TU_DEBUG=no_unsampled_fast` on one arm, pinned to one CPU core, 8 paired rounds - **-513.0 ns
(-24.9%), 8 of 8 rounds negative**, base-side spread 216.2 ns, and -606.8 ns against the shipped p76
bytes.  Every other command kind stays inside its own base spread; `gpu_ns` is flat at three shapes.

The assets were re-checked from the staged copies: the zip hashes to `707e86a5b63f...` and holds
exactly two files, `libvulkan_freedreno.so` (hashing to the `a991650eddc2...` above) and `meta.json`
(Linux/glibc, MSM); the source bundle hashes to `5811ef0c62a1...`, `sha256sum -c SHA256SUMS-patches`
passes on all 52 staged entries, and its sorted `git apply` loop takes all 49 patches with no `--3way`
and no fuzz, giving the `a8b484e9e7bc...` diff with `git diff release-27.0.0-p77` empty.  The
extracted library reports `deviceName = Turnip Adreno (TM) 740`, `apiVersion = 1.4.368`,
`driverVersion = 26.99.99`, `driverInfo = Mesa 27.0.0-devel (git-38f33f321a)` and passes the
28-probe battery.

Both assets were re-downloaded after publishing and checked: the zip hashes to the `707e86a5b63f...`
above and the source bundle to `5811ef0c62a1...`, `sha256sum -c SHA256SUMS-patches` inside the bundle
passes on all 52 staged entries with no failure, the `libvulkan_freedreno.so` extracted from the zip
hashes to the `a991650eddc2...` of the built library, and that extracted library passes the 28-probe
battery.

## Provenance of `27.0.0-devel-p78` (published 2026-12-11)

https://github.com/keks2293/turnip-patches/releases/tag/27.0.0-devel-p78

The p77 stack plus exactly one patch, `0087`: a graphics bind builds its `CP_SET_DRAW_STATE`
packet entry by entry - a header, the ten program-owned groups, one entry per dynamic group
`pipeline->set_state_mask` names (20 entries, 61 dwords for the pipelines these vehicles build) -
and every value in it depends only on the pipeline and the device.  So the packet is built once at
pipeline creation with the same emitter and kept in `struct tu_graphics_pipeline`; a bind whose
computed mask still equals the pipeline's mask copies the dwords, and a bind that has to drop a bit
(depth or stencil test on with no such attachment, or bound outside a pass) rebuilds it through the
same helper, byte for byte as before.  `TU_DEBUG=no_pipeline_draw_state` (bit 45) forces the rebuild,
so one `.so` carries both arms.  Grounds: `results/pipeline-draw-state-block-0087.log`.

| field | value |
|---|---|
| library | `d2d52c98319a400dbdc5ed9a471d1b94c62d9588fd10fb9fc5773d2123340780`, 11 228 608 bytes |
| identity | Mesa `27.0.0-devel (git-fc650e50e8)`, base `adb5358d556`, aarch64 + MSM KMD |
| line | `release-27.0.0-p78` @ `fc650e50e8b34d90e9ab71440a5a4b0a87149226` |
| stack | 50 files, composed stack `trees/stacks/release-27.0.0-p78.txt` sha256 `4f272f872f882cf20edb8cd2b365b937e987b24d7cdd0268b7eeaca83631a3f5` |
| applied diff | `54f7c9c0c85ef8f2c45a8cd9407d37067d277466a34bc425e92c60e89339a5bf`, 24 files, 3545 insertions, 623 deletions |
| assets | `Turnip_27.0.0-devel_p78.zip` `3a3d0b54b29ac0da1c682d5007838803f8f154f9f62d05ea7a67b7c37f331941`, `turnip-p78-source-bundle.tar.gz` `a915ca56a120404d73089510fc5dc47a15f12a75d373d5bbd2effd8bce5caaa7` |

`0087` is appended after `0086` at the end of `patches/RELEASE-STACK.txt`, which stays sorted, so the
recorded order and the sorted loop of `HOW-TO-APPLY.txt` are the same sequence.  It edits
`tu_cmd_buffer.cc`, `tu_cmd_buffer.h`, `tu_pipeline.cc`, `tu_pipeline.h`, `tu_util.cc` and
`tu_util.h`; `0073`/`0086` touch the debug-flag table in the last two, `0087` adds bit 45 after bit 44.

What was run on these bytes (`results/test-p78-ship.log`): the probe battery, 27 of 28 against the
bench bytes - the one failure is `a740-sparse-unbind-probe` asking for exactly one physical device,
so a second visible ICD makes `vkEnumeratePhysicalDevices` return `VK_INCOMPLETE` and the probe's
`CHECK` treats that success code as fatal.  The shipped p77 bytes reproduce the same line in the same
battery, and the probe now asks for the count first, accepts `VK_INCOMPLETE` and prints `devices=N`
(`results/sparse-unbind-probe-vk-incomplete.log`); against the library extracted from this zip the
battery reads 28 of 28, with the old probe and with the fixed one.  The curated 953-case CTS list,
572 Pass / 0 Fail / 381 NotSupported with no shared-case status change against p77, run twice against
the zip-extracted library as well (`results/raw/cts-953-rel-p78-zip/`,
`cts-953-rel-p78-zip-fixed/`); `scripts/cs-identity-check.sh` with p77 as base and p78 as candidate,
8/8, 8/8, 9/9 dumps byte-identical at shapes 0, 2 and 5; `rp6-vkd3d-sparse-test --ver fc650e50e8
--checks` at 94 EXACT / 0 MISMATCH; and a second clean build (`out/p78-rebuild`, fresh build dir)
hashing to the same `.so`.  Not run for this release: a wide CTS family run of the kind gated before
p77 (462 181 cases).  `0087` changes what a pipeline carries and how a bind emits a packet whose
bytes were proven identical at three shapes, so the coverage here is the 953-case list plus that
byte-identity pair, and that is what the notes say.

The timing claim, and it is a CPU claim: `a740-cmd-cost-bench` kind `draw_bind_pipeline`, one library,
`TU_DEBUG=no_pipeline_draw_state` on one arm, pinned to one CPU core, two independent 8-round paired
runs - **-66.4 ns and -62.5 ns per command, 16 of 16 rounds negative**, base-side spread 26.1 and
31.2 ns, identical-arms control -1.25 ns.  The counters in `trees/diag-0087-count` are what make the
number mean anything: that kind reaches the packed block on 171 of its 198 binds, and a render pass
that binds before its first draw never reaches it (0 emissions out of 20, 4 and 64 binds on
`a740-rp-bench` at shapes 0, 2, 5), which is why no GPU gain is claimed and why the render-pass
vehicle cannot price this patch at all.

The same measurement across the two builds - `out/p77` as base, `out/p78` as candidate, no environment
knob, so it is the number a user of the release buys - agrees: **-58.6 ns and -59.85 ns per command**,
16 of 16 rounds negative, base spread 26.0 and 28.6 ns, with the unreachable control kind
`renderpass_draws` at +5.15 ns inside its own 127.5 ns spread.
`results/raw/cmd-cost/p78-cross-r1/`, `p78-cross-r2/`, `p78-cross-ctl/`.

## Provenance of `27.0.0-devel-p79` (published 2026-12-11)

https://github.com/keks2293/turnip-patches/releases/tag/27.0.0-devel-p79

The p78 stack plus exactly two patches, `0089` and `0090`, both about what creating a graphics
pipeline costs the CPU and the kernel driver.  `0087` packs a pipeline's `CP_SET_DRAW_STATE` block at
pipeline creation, but it built those dwords by running them through a `TU_CS_MODE_GROW` command
stream - a grow-mode stream allocates a GEM object and maps it into the GPU page table, the builder
then memcpy's the dwords into host memory and finishes the object again - while the block never
reaches the GPU as an object of its own, since a bind copies its dwords into the command stream.  0089
emits into a stack buffer through an external stream instead, and the object disappears: the census
counts `pipeline_draw_state_block` 1 152 new on p78 for 1 152 pipeline creations, and absent on the
stack.  `0090` is the other per-pipeline family: the pool that backs pipeline allocations recycled one
BO at a time, so a device creating pipelines in a row kept asking the kernel for new ones; it keeps a
short list now, and `pipeline_suballoc` went 32 new / 4 096 KiB to 7 new / 896 KiB.  With both in one
build a process that creates 1 152 pipelines carries 9 GEM objects, all of them pool objects.  The
composition record shows the two halves interacting exactly once - 0089 removes an object per
pipeline, so fewer objects reach the pool 0090 recycles - and prices the stack as one arm:
`results/stack-0089-0090-composition.log`.  Grounds for each half: `results/pipe-create-no-bo-0089.log`,
`results/pipe-suballoc-cache-0090.log`.

| field | value |
|---|---|
| library | `3bb79edf70d79b108ef326cd376c6a7ddf122560ceafdb01318ca4ac40515dca`, 11 228 704 bytes |
| identity | Mesa `27.0.0-devel (git-7194f5261b)`, base `adb5358d556`, aarch64 + MSM KMD |
| line | `release-27.0.0-p79` @ `7194f5261b17303ef626e32599d292cc7e42fc45` |
| stack | 52 files, composed stack `trees/stacks/release-27.0.0-p79.txt` sha256 `01d911eea9f6fa8b44fc373fa8ce431faecd08190b0382ae7754e42f250b43b7` |
| applied diff | `f1493e4d6cf84d5ea656deb12afae78a9049a603efd4d0d62062534e8f4d8fac`, 26 files, 3652 insertions, 644 deletions |
| assets | `Turnip_27.0.0-devel_p79.zip` `b6aa6bbec53f91ff8134dd7572311823e7510fbdd05a46f58c5c5e470c74ab91`, `turnip-p79-source-bundle.tar.gz` `1d7f47168b3a23dbb0bf8cca07939e8ad3f1bcc5853dab189f139d1a881cd5a4` |

`0089` and `0090` are appended after `0087` at the end of `patches/RELEASE-STACK.txt`, which stays
sorted, so the recorded order and the sorted loop of `HOW-TO-APPLY.txt` are the same sequence.  0089
edits `tu_cmd_buffer.cc` (whose 0087 hunk is its context, which is why the file was exported against
the p78 line); 0090 edits `tu_device.cc`, `tu_suballoc.cc` and `tu_suballoc.h`.  Neither carries a
`TU_DEBUG` knob: both remove work that has no second behaviour to fall back to.

The line's tree equals the gated candidate stack: `git diff release-27.0.0-p78..release-27.0.0-p79`
is, hunk for hunk, `git diff fc650e50e8b..9b725ef592b` of `trees/cand-0089-0090` (diffed with the
`index` lines removed: identical).  That is what lets the gates run on that candidate arm count as
evidence about these bytes, and it is also why the ship gates were still run on them.

What was run on these bytes (`results/test-p79-ship.log`): the probe battery, 28 of 28 against the
build bytes and 28 of 28 against the library extracted from the zip; the curated 953-case CTS list
against both, 572 Pass / 0 Fail / 381 NotSupported with `no shared-case status changes` against
p78 and none against the build arm; `rp6-vkd3d-sparse-test --ver 7194f5261b --checks` at 98 EXACT /
0 MISMATCH with its verdict lines diffing empty against the same run on the p78 bytes;
`scripts/cs-identity-check.sh` with p78 as base, 8/8, 8/8 and 9/9 dumps byte-identical at shapes 0, 2
and 5 at 1920x1080; and a second clean build (`out/p79-rebuild`, fresh build dir) hashing to the same
`.so`.  Not run: a wide CTS family run of the kind gated before p77, `scripts/tile-resolve-gate.sh`,
the `RP_CHECK=1` frame hashes, any game, and any Android build.
An Android/Bionic artefact of the same 52-file stack was built and published the same evening as
`27.0.0-devel-android-p79`; it is a separate artefact class (Bionic, KGSL, `platforms=android`), its
gate set is `results/android-p79.log`, and the sentence above means only that no Android build sat
behind the Linux release bytes.

The timing claim, and it is a CPU claim: `scripts/run-cmd-cost-ab.sh` with
`tests/a740-pipe-create-probe`, p78 against p79, ABBA on one pinned core.  At `PC_PIPELINES=128
PC_REPEATS=9` (1 152 pipelines per arm): `pipeline_create` **56 197.7 -> 4 430.1 ns, median of the
paired deltas -51 767.6 ns (-92.1%), 6 of 6 rounds negative** against a base minmax of 1 801.8 ns,
and `pipeline_destroy` -396.3 ns against a 259.6 ns floor.  At `PC_PIPELINES=1500 PC_REPEATS=3`:
**-47 895.4 ns (-85.4%), 4 of 4 rounds negative**, destroy inside its floor.  The recording kinds are
inert - the one that had read outside its floor for 0090 in the candidate round, `renderpass_dynamic`,
reads -23.45 ns against a 101.6 ns floor on the release bytes, with a same-library control at -7.85
ns.  The GPU row is flat: a pinned-clock `a740-rp-bench` frame pair at +1 120 ns against a 3 542 ns
floor, all 12 runs at the top pstate.

Candidate `0091` (a command buffer that executes a secondary hands that secondary's autotune batch to
the queue; `results/secondary-cb-autotune-0091.log`, -18.02% of a frame where render passes are
recorded in secondaries) is **not** in this release, by the operator's decision of 2026-12-11: it is
gated on its own arm and it composes cleanly with this stack, but no client measured in this
repository records passes in secondary command buffers, and a release here ships what is gated on the
combination it is.

Both assets were re-downloaded from the release page after publishing and hashed: the zip to
`b6aa6bbec53f…` and the source bundle to `1d7f47168b3a…`, equal to the staged files; the zip holds
exactly `libvulkan_freedreno.so` (11 228 704 bytes) and `meta.json`, and the library inside it hashes
to the `3bb79edf70d7…` above; `sha256sum -c SHA256SUMS-patches` inside the bundle passes on all 55
entries.  The bundle's own `HOW-TO-APPLY.txt` loop was then run from the downloaded files in a fresh
worktree at `adb5358d556`: 52 applied, 0 check failures, `git diff adb5358d556 | sha256sum` =
`f1493e4d6cf8…`, 26 files, and `git diff release-27.0.0-p79` empty - the number the bundle carries.
Raw commands and output: `results/test-p79-ship.log` section 7.

## Provenance of `27.0.0-devel-p83` (published 2026-12-21)

https://github.com/keks2293/turnip-patches/releases/tag/27.0.0-devel-p83

Tag `27.0.0-devel-p83` points at `7091afd`; the tag and `master` were pushed to GitHub, and both
assets were uploaded to that release. This is the 47-patch p82 line on `7b0e7e5b942` plus one patch:
`0093` restarts a suballocator's linear allocation at offset 0 when its running BO is exhausted,
idle (`refcnt == 1`), the recycled cache is empty and the BO size equals a fresh allocation's,
instead of closing that BO and creating an identical GEM object. The census, the 28.9 us GEM
alloc+free price, the ceiling of 0.29/0.61 ms per 64-cycle run and the negative A/B verdict are in
`results/vis-pool-rollover-0093.log`. The release claim is the removal of counted kernel work with
an unchanged retained BO set and no gate regression, not a frame-time win.

| field | value |
|---|---|
| library | `bba660d8ef7490d2f7a90220a7e444b3f134b661495ded5398ea1948016961a2`, 11 576 736 bytes |
| identity | Mesa `27.0.0-devel (git-57734a5dab)`, base `7b0e7e5b942`, aarch64 + MSM KMD |
| line | `release-27.0.0-p83` @ `57734a5dab18679ad7dc90ed33940b051523db2c`; the same tree as the manually committed `rm/release-stack-7b0e7e5b942-p83` @ `9c3094ec509` |
| stack | 48 files; composed `trees/stacks/release-27.0.0-p83.txt` sha256 `fe3b894ce402f2f4741fce568b69f3bb6a0eb2b74bc471403bc2db8acde7dbb4`; `patches/RELEASE-STACK.txt` sha256 `16dc1c38bfb73b06241a3d646b352267bb8251ea97d26838c2b4c97b636bf13a` |
| applied diff | `5cb3652a5b5326ca4fac04b607d14db7d8b7eb5710c73004d85e0b949c960133`, 21 files changed against the base |
| patch | `patches/0093-turnip-suballoc-recycle-idle-rollover.patch` sha256 `c4bf598bd2c12eae14ecabc1f9a15ba6de06374589bc28c3cb525fc621b59855` |
| assets | `Turnip_27.0.0-devel_p83.zip` sha256 `ff452a10934c771fc3baa1842ab0100a20f9e31b3e35e131e84cef9f2583f9c1`; `turnip-p83-source-bundle.tar.gz` sha256 `0836ec11f5df5a295109566319f5f4f3d10249bbc9bb031d421718224fe80920` |

`0093` sits after `0069` in `patches/RELEASE-STACK.txt`, in the order the ship commits sit in; its
Mesa commit subject is `tu: recycle an idle suballocator BO at rollover`, with `Assisted-by: LLM`
and `Signed-off-by: rusmitkov <rusmitkov@gmail.com>`. The line's tree differs from the p82 line in
one file, `src/freedreno/vulkan/tu_suballoc.cc` (+16 lines). `scripts/make-release.sh` re-applied
all 48 staged files at the base with plain `git apply`, checked the re-applied tree against
`--line release-27.0.0-p83` and printed the applied-diff hash above. The zip holds the library and
`meta.json`; its extracted library hashes to the build library's sha256.

`results/test-p83-ship.log` records the gates: no measurement knobs in the tree; a second clean
build (`out/p83-rebuild`) hashing identically; probe battery 27/30 with an empty diff against the
p82 arm; cs-identity 8/8, 8/8, 9/9 on shapes 0/2/5 and 9/9 on flagged natural shape 5, with the
flagged gmem 6/9 attributable only to stale unwritten tail bytes of the reused dumpable BO;
`rp6-vkd3d-sparse-test --ver bba660d8ef74 --checks` 94 EXACT / 0 MISMATCH on both arms with empty
verdict diff; the targeted 1 133-case CTS list 681 Pass / 0 Fail / 452 NotSupported on the p82 arm,
the build bytes and the zip-extracted bytes, with `no shared-case status changes`. Not run: an
Android/Bionic p83 artefact, a game trace, a wider CTS family, the tile-resolve gate, or a pixel
`RP_CHECK` on the release bytes.

Both assets were re-downloaded from the release page after upload and hashed: the zip to
`ff452a10934c…` and the source bundle to `0836ec11f5df…`, equal to the staged files; the zip holds
`libvulkan_freedreno.so` (11 576 736 bytes) and `meta.json`, and the library inside hashes to
`bba660d8ef74…`; `sha256sum -c SHA256SUMS-patches` inside the bundle passes on all 51 entries. The
bundle's own `HOW-TO-APPLY.txt` loop was then run from the downloaded files in a fresh worktree at
`7b0e7e5b942`: 48 applied, 0 check failures, `git diff 7b0e7e5b942 | sha256sum` =
`5cb3652a5b53…`, 21 files, and `git diff release-27.0.0-p83` empty - the number the bundle carries.

## Provenance of `27.0.0-devel-android-p84` (published 2026-12-24)

https://github.com/keks2293/turnip-patches/releases/tag/27.0.0-devel-android-p84

Tag `27.0.0-devel-android-p84` points at the commit that records this release; the tag and
`trim-code-comments` were pushed to GitHub, and both assets were uploaded to that release. This
is the 47-patch line on `7b0e7e5b942` plus `android/0902`: the 47 files of
`patches/RELEASE-STACK.txt` (android-p82's 47 minus `0072`, plus `0093` and the 2026-12-23
comment trim and UBWC gating) and the four Bionic/NDK cross-build edits.

`0072` was dropped after the end-of-command-buffer clean census over the 115 Vulkan-Samples
(`results/vksamples/eocb-census.log`, `patches/dropped/README.md`): 808 clean command buffers
of 3 193 skipped 1 069 CCU clean event writes, an upper bound of 0.245 ms over 29.65 s of
40-frame benchmarks (0.0008%). `0093` was gated on the Linux p83 bytes
(`results/test-p83-ship.log`): battery 27/30 identical to p82, cs-ID 8/8, 8/8, 9/9 default and
9/9 natural flagged, sparse 94 EXACT / 0 MISMATCH, CTS 1 133 681 Pass / 0 Fail / 452
NotSupported with no shared-case status change. No end-to-end speedup is claimed for `0093`
(`results/vis-pool-rollover-0093.log`). The Vulkan-Samples 115-sample matrix on the five MR
branches found no regression (`results/vksamples/summary-*.tsv`,
`docs/vulkan-samples-matrix.md`).

| field | value |
|---|---|
| library | `d07eea8d2a5898e8cc86f25ffdc2a1c4c2c726594f20e2bb95dcd631579f8a5d`, 10 152 848 bytes |
| identity | Mesa `27.0.0-devel (git-1fa77c5ac8)`, base `7b0e7e5b942`, aarch64 + Bionic, KGSL |
| line | branch `android-p84` @ `1fa77c5ac88e516886e6642620830d0f5337ff5f`, tree-diff sha256 `beda6318d574f96a5a39c042e1d5016deaf93763b7cfefcf30d7c90c5e44f080` (25 files) |
| stack | 48 files; composed `trees/stacks/release-27.0.0-p84-android.txt` sha256 `b5645292a042ce92a5d7efc6f458cae9df3e0710d49591d6b65391ce5e632bfc`; committed `patches/stacks/android-p84.txt` sha256 `f4009fd3d0e1ab14b05874788c7d7ffc29f20e1f9d72738d6382e3486d1a3ecc` |
| patch set | the 47 files of `patches/RELEASE-STACK.txt` sha256 `fe2b96ad0425a3fe4c9343927e429f45215623fae10c2dae0953681c902e62a5` + `android/0902` |
| assets | `Turnip_27.0.0-devel_android-p84.zip` sha256 `55d8a77833295b882a5598fccd78ffd4d882427689e26a5c75948290f46b1a05` (2 972 123 bytes); `turnip-android-p84-source-bundle.tar.gz` sha256 `4cc8431490c4ed5d8e717de82df1c4632f6e8ffb114045cc8b98c914ed9dda00` (124 068 bytes) |

`scripts/make-release.sh` re-applied all 48 staged files at the base with plain `git apply`,
checked the re-applied tree against `--line android-p84` and printed the applied-diff hash
above. `results/android-p84.log` records the build, the class checks (AArch64, Bionic, KGSL,
`HMI` exported, `__system_property_get` and `__android_log_write` imported, no `GLIBC_*`, no
`drmGetVersion`), and the bundle. The library was built once: the second rebuild check was
dropped from the checklist on 2026-12-24, so no byte-identity claim is made. Not run: a device
load, a Linux build of this exact 47-patch line, and fresh timings for `0093` on Android.

Post-publish re-download into `/tmp/opencode/p84-verify`: the zip came back byte-identical
(`55d8a7783329...`) and the bundle too (`4cc8431490c4...`); the library inside the zip hashed to
`d07eea8d2a58...`; `sha256sum -c SHA256SUMS-patches` passed on all 51 entries; the 48 sorted
`patches/0*.patch` files of the downloaded bundle re-applied with plain `git apply` onto a clean
`7b0e7e5b942` tree gave diff sha256 `beda6318d574...` and tree
`a2c7aaabd5aa0563f1a93af787a69a85d33e27ee`, identical to the `android-p84` branch tree.

## Provenance of `27.0.0-devel-android-p85` (published 2026-12-29)

https://github.com/keks2293/turnip-patches/releases/tag/27.0.0-devel-android-p85

Tag `27.0.0-devel-android-p85` points at the commit that records this release; the tag and
`trim-code-comments` were pushed to GitHub, and both assets were uploaded to that release. This
is the 47-patch line on `7b0e7e5b942` without `android/0902`: the 47 files of
`patches/RELEASE-STACK.txt` after the audit batch (0004 dedup, comment hygiene in
0007/0073/0089/0090, evidence/patch prose fixes), the same 47 patches as android-p84 without
the `android/0902` cross-build fix, which is a no-op for the NDK r29 / container clang
toolchain and was dropped 2026-12-27 (`patches/dropped/README.md`). The patches were
re-exported against the audited line `7c88496a45e`.

| field | value |
|---|---|
| library | `81c2506022d28097d41338200a2bc51443f81c502f322a230787b702126c2e50`, 10 152 544 bytes |
| identity | Mesa `27.0.0-devel (git-a56314d457)`, base `7b0e7e5b942`, aarch64 + Bionic, KGSL |
| line | branch `android-p85` @ `a56314d457f0737305dd55d96715dad88713d914`, tree `96ff0446e17711ab48f8be2909ada911ec50ebf2`, tree-diff sha256 `49b9cf18f679aca439570b068eb218fd9c6d1ddb2c5a81a714bec63f21f7f692` (21 files) |
| stack | 47 files; composed `trees/stacks/release-27.0.0-p85-android.txt` sha256 `68706da1c76ad2c9333d465aa2793e2fe83a9bff9373d41a959685eab7d3e9f8`; committed `patches/stacks/android-p85.txt` sha256 `f1e80c54d925e4c84cdfaf03a1c8ce9e163dce59a98976fdb3631d9167e4e759` |
| patch set | the 47 files of `patches/RELEASE-STACK.txt` sha256 `6822a3d0049f721d47e6b36fdb60d3f692e9d4c10cf993861fef5639fd8c5c48` |
| assets | `Turnip_27.0.0-devel_android-p85.zip` sha256 `504a727a535162e2da2f9b1ceb622be0281481a24c5bbabb09bcd76b126615c6` (2 972 029 bytes); `turnip-android-p85-source-bundle.tar.gz` sha256 `395f091e6bcef5cfbf22ca15491233e7739bf684453cc31bb882a1157944367c` (124 031 bytes) |

`scripts/make-release.sh` re-applied all 47 staged files at the base with plain `git apply`,
checked the re-applied tree against `--line android-p85` and printed the applied-diff hash
above. `results/android-p85.log` records the build, the class checks (AArch64, Bionic, KGSL,
`HMI` exported, `__system_property_get` and `__android_log_write` imported, no `GLIBC_*`, no
`drmGetVersion`, same 2 179 dynamic symbols / 2 178 undefined as p84), and the bundle. The
library was built once: the rebuild check was dropped from the checklist on 2026-12-24, so no
byte-identity claim is made. Not run: a device load, a Linux build of this exact audited
47-patch line, or the 0014 no-list tiled probe.

Post-publish re-download into `/tmp/opencode/p85-verify`: the zip came back byte-identical
(`504a727a5351...`) and the bundle too (`395f091e6bce...`); the library inside the zip hashed to
`81c2506022d2...`; `sha256sum -c SHA256SUMS-patches` passed on all 50 entries; the 47 sorted
`patches/0*.patch` files of the downloaded bundle re-applied with plain `git apply` onto a clean
`7b0e7e5b942` tree gave diff sha256 `49b9cf18f679...` and tree
`96ff0446e17711ab48f8be2909ada911ec50ebf2`, identical to the `android-p85` branch tree.

## Provenance of `27.0.0-devel-android-p86` (published 2026-12-30)

https://github.com/keks2293/turnip-patches/releases/tag/27.0.0-devel-android-p86

Tag `27.0.0-devel-android-p86` points at the commit that records this release; the tag and
`trim-code-comments` were pushed to GitHub and both assets were uploaded to that release. This is
the 44-patch line on `7b0e7e5b942`: the 44 files of `patches/RELEASE-STACK.txt` and nothing else
(`patches/stacks/extras/android.txt` has been comments-only since `android/0902` left on
2026-12-27).

Two things changed against `android-p85`, and both are decisions with a number behind them.

`0059`, `0060` and `0073` left the release on 2026-12-30 into the combined candidate `0094`
(`patches/dropped/README.md`): below three draws the estimator returns the refusal's own answer
while `vkCmdEndRendering` still pays, +729 ns to +1 068 ns per render pass and 10/10 rounds worse
(`results/smallrp-cutoff-0059.log`), and the saving `0059` exists for measures -7.3% to -11.1% at
four draws here against the -20.2% of the `0058` line. `0073`'s own saving stands (-1 286 ns of
recorded render pass, `results/zero-draw-rp-autotune.log`) but it sits under `0059`'s lift, so on
its own it is dead code; `0074` is re-exported without the two context lines `0073` supplied.

`0012` lost its `R16G16B16A16_FLOAT` row. `tests/a740-ubwc-list-roundtrip-probe.c` writes and
reads one image through pairs of typed views of a single mutable list, writer and reader in
separate submissions, and on A740 every half-float read of integer-written RGBA16 data came back
wrong once a row spanned more than one 512 byte UBWC tile (64 texels at 8 bytes per texel): 8x8,
16x16, 32x32, 40x40, 48x48 and 32x64 passed, 64x16, 64x32, 128x64 and 512x256 failed, on both mip
levels, while the blit readback of the raw bits and the integer view were correct and
`TU_DEBUG=noubwc` made the float reads correct too. `fd6_ubwc_compat_mode()` is read in exactly
one place, `tu6_mutable_format_list_ubwc_compatible()`, so its value never reaches a sampler or
blit descriptor and the wrong texels belong to the hardware path of that cast, not to driver
metadata. Records:
`results/mr47708-roundtrip-a740-836d943dbf-{64x32,512x256,512x256-noubwc,sizes,threshold}.log` for
the failure, `results/mr47708-roundtrip-a740-fad0a3d87c-{64x32,128x64,512x256,threshold}.log` and
`results/mr47708-r16-float-a740-fad0a3d87c.log` for the narrowed change, which passes every shape
with the RGBA16 lists back to linear, and
`results/mr47708-roundtrip-a740-stock-{64x32,512x256}.log` for the same probe with no patch at
all. The upstream form of the same change is mesa!47708.

| field | value |
|---|---|
| library | `0d0ffcbcd8e1215f1d20c605959d2f0b411f4aef121610bdfee25759b93d374a`, 10 152 056 bytes |
| identity | Mesa `27.0.0-devel (git-31137cc23f)`, base `7b0e7e5b942`, aarch64 + Bionic, KGSL |
| line | branch `android-p86` @ `31137cc23fbf8cf96f944526dba49b975e106f5a`, tree `c5c5f7f22b7fe8cc7cba9f464240860e17db5491`, tree-diff sha256 `5b5b950765a9bb0339376530c097ec4beff43f5d91f24b625201a7bedc1e65a7` (21 files) |
| stack | 44 files; composed `trees/stacks/release-27.0.0-p86-android.txt` sha256 `e62b4b867b98639644e714877c8f30d255c05bfb952be9871d4713610bc0996d`; committed `patches/stacks/android-p86.txt` sha256 `16425fe5d79f3d006d73b0de9cfc600ecbe7f3a16ad676d671a9edc19f6ba82e` |
| patch set | the 44 files of `patches/RELEASE-STACK.txt` sha256 `39a119780c5e5c40a35f3e2f17fbbfacdbadcd750df3b30c6247233bfa630080` |
| code delta vs `android-p85` | `git diff a56314d457f 31137cc23fb`: 4 files, +17/-92 - `freedreno_ubwc.h`, `tu_autotune.cc`, `tu_util.cc`, `tu_util.h` |
| assets | `Turnip_27.0.0-devel_android-p86.zip` sha256 `8cc2b6457b1a6f88dbf209ee6f7b4c21521e5751f406e7e949e9c1bb333cf5cd` (2 971 533 bytes); `turnip-android-p86-source-bundle.tar.gz` sha256 `28bae3316d631ff0a375449549254a7b163642e735a83df37b5d2b6a80b2a4ec` (121 093 bytes) |

`scripts/make-release.sh` re-applied all 44 staged files at the base with plain `git apply`,
checked the re-applied tree against the line commit and printed the applied-diff hash above.
`results/android-p86.log` records the build, the class checks and the bundle, including the
same-command comparison against `out/android-p85` (AArch64, 0 `GLIBC_*`, no `drmGetVersion`, 243
dynamic `FUNC`/`OBJECT`, 2 177 undefined, `HMI` exported, `__system_property_get` and
`__android_log_write` imported, `kgsl-3d0` present). The library was built once, so no
byte-identity claim is made. Not run: a device load, a Linux build of this exact 44-patch line,
CTS, timings. The bandwidth estimator here is upstream's, `* 11 / 10` markup included.

When this release was published the superseded `27.0.0-devel-android-p85` release and its tag were
deleted from GitHub on the owner's instruction. Its row above and its own provenance section stay,
the built library remains in `out/android-p85/`, and the line branch `android-p85` remains in the
Mesa repository.

Post-publish re-download into `/tmp/opencode/p86-verify`: both assets came back byte-identical to
what was uploaded (`8cc2b6457b1a...` and `28bae3316d63...`); the library inside the downloaded zip
hashed to `0d0ffcbcd8e1...`; `meta.json` inside it is the Android/Bionic case (KGSL wording,
`minApi` 28, `libraryName` naming the `.so`); `sha256sum -c SHA256SUMS-patches` passed on all 47
entries; and the 44 sorted `patches/0*.patch` files of the downloaded bundle re-applied with plain
`git apply --check` + `git apply` onto a clean `7b0e7e5b942` worktree gave diff sha256
`5b5b950765a9bb0339376530c097ec4beff43f5d91f24b625201a7bedc1e65a7` over 21 files with
`git diff 31137cc23fb` empty, identical to the branch the library was built from. This paragraph
was committed after the tag, so it is not part of the tagged commit.

## Provenance of `27.0.0-devel-android-p87` (published 2027-01-01)

https://github.com/keks2293/turnip-patches/releases/tag/27.0.0-devel-android-p87

Tag `27.0.0-devel-android-p87` points at the commit that records this release; the tag and
`trim-code-comments` were pushed to GitHub and both assets were uploaded to that release. This is
the 44-patch line on `7b0e7e5b942`: the 44 files of `patches/RELEASE-STACK.txt` and nothing else
(`patches/stacks/extras/android.txt` has been comments-only since `android/0902` left on
2026-12-27).

The first publication of this tag, earlier on 2027-01-01, carried 45 patches including `0006`.
Later that day `0006` left the release set on the owner's instruction: the patch added
`FD6_UBWC_B8G8R8A8_INT` and merged the B8G8R8A8 UNORM/SRGB/SNORM/UINT/SINT formats into one UBWC
class in `src/freedreno/common/freedreno_ubwc.h`, the 2026-12-30 review had already taken its
row out of mesa!47708 because no client builds a format list that needs `B8G8R8A8_INT`, it never
had a GPU probe, and `0011`/`0012` edit other rows of the same file and apply on `7b0e7e5b942`
without it (`patches/dropped/README.md`). The patch file moved to `patches/dropped/`, the release
set became 44 files, `android-p87` was rebuilt without it, the first GitHub release and tag were
removed, and the tag was re-created on the new recording commit. The withdrawn build remained in
`out/` only until the rebuild overwrote it; its record (`49cfd0e79e7`, `.so` `24329e982304`,
assets `b235fd22d17e...`/`54fc7551204f...`) is kept in this history.

Two things changed against `android-p86`:

- `0095` joins the line and drops the bandwidth estimator's `11/10` per-pixel markup on the
  tiled path from both branches of `get_optimal_mode` (`src/freedreno/vulkan/tu_autotune.cc`).
  It is the first file to join the release set by hand rather than by
  `scripts/dump-patch-stack.py`, and its own measurement says it is worth nothing in either
  direction: 0 of 57 decidable cells of the crossover map and feature matrix change mode and
  the regret against the measured winner stays 0 ns at 11/10 and at 1
  (`scripts/rp-mode-rmw-rule.py --markup N/M`, `results/rp-mode-markup.log`); 0 of 759
  decisions of a native client under the diagnostic build flip
  (`results/rp-mode-markup-native.log`); and on gpu-ratemeter at the pinned 680 MHz the two
  libraries that differ only in this constant sit at +0.0% median on `vk.prim`, `vk.bufbw`,
  `vk.cs_launch`, `vk.latency` and `vk.pix.noaa.fs_empty`, with `vk.imgbw.clear` (1142 rows)
  candidate medians of 0.14-0.17% against a same-arm repeatability of 0.20-0.28%
  (`results/ratemeter-markup-0095.log`, `scripts/ratemeter-repeat.py`). It ships as a
  magic-number removal on the owner's decision of 2026-12-31, against the verdict of
  `results/rp-mode-markup.log` ("No patch: the constant stays"). Both costs of that are written
  into `patches/0095-turnip-drop-gmem-pixel-markup.patch`: the band the markup alone decides has
  never been observed on any capture, and its nearest measured neighbours (a blended pass whose
  depth test rejects the readers, 19-65% SYSMEM-faster; a pass that never reads its destination,
  10-21%, `results/rp-mode-feature.log`) measure faster on the side the removal moves a pass away
  from; and 168 of 712 steady-state decisions now sit within 1% of the crossover instead of at
  least 10% away (`results/rp-mode-stability.log`). Not one of the four accepted metrics moves.
- `0006` leaves, as above, restoring the base code for the B8G8R8A8 formats.

| field | value |
|---|---|
| library | `17d804c72055e04b00c37de965c3c1fec9c16432446c442f917e9145201c5fe2`, 10 152 320 bytes |
| identity | Mesa `27.0.0-devel (git-330ef3c6c8)`, base `7b0e7e5b942`, aarch64 + Bionic, KGSL |
| line | branch `android-p87` @ `330ef3c6c839c2387e7cfab52629a251548bca3a`, tree `4eaca692c5e6baee52f7613ed5ed806fb87b632e`, tree-diff sha256 `b911896aa2abb785967822ba0e89ae8f6a7cbce0746eb51c1e983e2895f218a7` (21 files) |
| stack | 44 files; composed `trees/stacks/release-27.0.0-p87-android.txt` sha256 `1cb28f9de33f6d4eaa5bb96b41ec925a15543003198ddaffd4f98eba5bc59771`; committed `patches/stacks/android-p87.txt` sha256 `19f90b0c090fe69c8ae310d7623d474606d6cb4f6026cb93a276c1f1e4c44162` |
| patch set | the 44 files of `patches/RELEASE-STACK.txt` sha256 `7856e2ab98fadc65857a4d023c24dd8f612b1161754146ac94a59c17a8b0d268` |
| code delta vs `android-p86` | `git diff 31137cc23fb 330ef3c6c83`: 2 files, +11/-30 - `tu_autotune.cc` +3/-5 (`0095`), `freedreno_ubwc.h` +8/-25 (`0006` rows removed, plus `0012`'s comment trimmed in `e268777` after p86 was built) |
| code delta vs the withdrawn first build | `git diff 49cfd0e79e7 330ef3c6c83`: one file, `freedreno_ubwc.h` +3/-16 - the removal of `0006` |
| assets | `Turnip_27.0.0-devel_android-p87.zip` sha256 `d648759643eced61bfa730f785ee34d46c0017ab0528b0200e843ebe35c9827f` (2 971 908 bytes); `turnip-android-p87-source-bundle.tar.gz` sha256 `4376e9a1fe5a6c54a2498f857fe3243f62a13d1a58b85495d80d54572d9d3e76` (123 353 bytes) |

`scripts/make-release.sh` re-applied all 44 staged files at the base with plain `git apply`,
checked the re-applied tree against the line commit and printed the applied-diff hash above.
`results/android-p87.log` records the build, the class checks and the bundle, including the
same-command comparison against `out/android-p86` (AArch64, 0 `GLIBC_*`, no `drmGetVersion`, 243
dynamic `FUNC`/`OBJECT`, 2 177 undefined, `HMI` exported, `__system_property_get` and
`__android_log_write` imported, `kgsl-3d0` present). The library was built once, so no
byte-identity claim is made. Not run: a device load, a Linux build of this exact 44-patch line,
CTS, timings.

Post-publish re-download into `/tmp/opencode/p87-verify2`: both assets came back byte-identical
to what was uploaded (`d648759643ec...` and `4376e9a1fe5a...`); the library inside the downloaded
zip hashed to `17d804c72055...`; `meta.json` inside it is the Android/Bionic case (KGSL wording,
`minApi` 28, `libraryName` naming the `.so`); `sha256sum -c SHA256SUMS-patches` passed on all 47
entries; and the 44 sorted `patches/0*.patch` files of the downloaded bundle re-applied with
plain `git apply --check` + `git apply` onto a clean `7b0e7e5b942` worktree gave diff sha256
`b911896aa2abb785967822ba0e89ae8f6a7cbce0746eb51c1e983e2895f218a7` over 21 files with
`git diff 330ef3c6c83` empty, identical to the branch the library was built from. This paragraph
was committed after the tag, so it is not part of the tagged commit.

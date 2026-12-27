# Building and running on the device

Everything a build or a run needs to know: where files may be written, which image
compiles, how a driver is handed to the loader, and the traps that produce a silently
wrong result. The release procedure itself - what must be built, hashed and published - is
[`release.md`](release.md); how a number is measured once you have a driver is
[`measurements.md`](measurements.md).

Device: Retroid Pocket 6, aarch64, Fedora 44, **Adreno 740 (FD740, a7xx gen2)**, 7.3 GiB
RAM shared with the GPU, `/var` on an SD card (`mmcblk0p3`, btrfs). There is no compiler on
the device: the driver and every probe are built in podman.

## The rules

The card is the thing that wears out and the RAM is the thing that OOMs, so these are not
style points.

1. **ccache and the build directory in `/tmp` (tmpfs)** - not one `.o` on the card:
   `CCACHE_DIR=/tmp/opencode/ccache`, `CCACHE_MAXSIZE=1G`, `CCACHE_COMPRESS=true`,
   `BUILD=/tmp/opencode/mesa27-build`. Sources live on the card, once (~1 GB).
2. **`-j2`, never `-j$(nproc)`.** 8 threads with 7.3 GiB of RAM and zram goes into swap and
   can hang the system.
3. **Never build or benchmark while a game runs, and only one GPU workload at a time.**
   `scripts/build-turnip.sh` refuses when it sees `re4.exe`/`wine`. A build plus a game is
   an OOM, a frozen cursor and a reboot.
4. **`git checkout` is forbidden in a patched tree** - it destroys the uncommitted stack
   (that is how 0005-0010 were lost once). Roll back with `git apply -R`.
5. **One working tree per built line, made with `git worktree add`, never `cp -a`.**
   `/var/home/armada/opencode/mesa27-src` is the only repository; a line is a branch there
   and a worktree. A copied tree keeps its parent's `.git` *file*, so copies share HEAD and
   index and `git status` then describes a different tree than the directory it runs in.
   The unit of comparison is the artifact in `out/<name>` (`.so` + ICD + sha256).
6. **Everything meant to be measured twice goes on the card.** Benchmarks, probe binaries
   and driver artifacts under `/var/home/armada/opencode` (`out/<name>/`); `/tmp` holds only
   the build directory, the ccache and raw logs. `/tmp` is wiped by a reboot: on 2026-12-01
   two driver binaries that the docs cite by sha were lost with it. Copy the `.so` and its
   ICD into `out/<name>` straight after linking, and keep the measured source state as a
   commit in `mesa27-src`. Back up the ccache before a reboot:
   `tar -C /tmp/opencode -cf /var/home/armada/opencode/backups/ccache-a740.tar ccache`
   (~190 MB; without it a turnip rebuild is 40-60 min at `-j1`).
   Worktrees are cheap - removing ten of them on 2026-12-03 returned 0.5 GB, not their `du`
   total, because btrfs shares extents with the origin. What fills the card is output:
   `results/raw` (~8 GB of deqp and game logs against 16 MB of committed results), `out/`,
   the container store. Raw logs are text and gzip ~30x, so keeping a full CTS run costs a
   few hundred MB compressed; `git ls-files results` lists the ones the docs cite by name.
7. **Clean up**: `rm -rf $BUILD` after a session, `ccache -C` plus
   `ccache --trim-max-size 512M` when the cache overflows.
8. **No reboot is ever needed to try a driver**: it is handed to the loader through
   `VK_DRIVER_FILES` and its own ICD manifest. `/usr` is not touched, `sudo` needs a
   password anyway (`docs/analysis.md` §7).

Pre-build check:

```sh
df -h /tmp                                  # >= 2.5 GB free
free -h                                     # >= 2 GB available
pgrep -af 're4\.exe|wine' || true           # must be empty
```

## Images

`localhost/mesa-build-fedora44-wsi-glslang`, built from the two Containerfiles in
`container/`. The `-wsi-glslang` variant is the one that links: the older
`mesa-build-fedora44-full` (a `podman commit`, `docs/analysis.md` §19) lacks the WSI-devel
packages and ninja fails at link time. `localhost/mesa-build-fedora44-wsi-glslang-vulkan`
additionally has gcc + vulkan-headers + vulkan-loader-devel, so the probes build without
dnf. If an image has to be pulled again, keep its layers off the card:

```sh
podman --root /tmp/opencode/containers/storage --runroot /tmp/opencode/containers/run ...
```

Two pitfalls from building that image, kept because they recur: `podman start` without `-a`
does not wait for dnf, and committing mid-transaction corrupts the rpm DB; dnf pulls weak
dependencies (~150 MB of mesa-vulkan-drivers + llvm-libs), harmless because the container
never runs Vulkan.

## Build the driver

Both the driver and the probes expect the same three mounts - the Mesa tree at `/src`, the
build directory at `/out`, this repository at `/repo` - and **absolute paths only**: a
relative `-v tests:/work:Z` starts the container and fails on `/work`.

```sh
REPO=/var/home/armada/opencode/turnip-patches
WORK=/var/home/armada/opencode/build
IMG=localhost/mesa-build-fedora44-wsi-glslang
source $REPO/scripts/env.sh          # paths, ICD, VK_DRIVER_FILES

scripts/build-turnip.sh              # Mesa + the release set, turnip only, KMD=msm
scripts/build-turnip-mesa27.sh       # same for 27.0-devel, build dir and ccache in /tmp
scripts/rebuild-turnip-msm.sh        # incremental, when only flags changed

# or by hand, e.g. to measure one patch:
cd $WORK/mesa-rp6
git apply $REPO/patches/<patch>.patch
podman run --rm -v "$PWD":/src:Z -v "$WORK":/out:Z -v "$REPO":/repo:Z \
    $IMG bash /repo/scripts/rebuild-turnip-msm.sh
git apply -R $REPO/patches/<patch>.patch
```

The meson options are in `scripts/build-turnip.sh`, whose header states the three that must
not change and why: `freedreno-kmds=msm`, a non-empty `platforms=` (without WSI the driver
fails `vkCreateInstance` under proton, `docs/analysis.md` §9) and `--prefix=/usr` (the
driconf path is baked in from the prefix; a `/out/usr` prefix means the driver never reads
`/usr/share/drirc.d`, which is what made RE4 refuse the device, §10).

Output is `$WORK/out/libvulkan_freedreno.so` + `freedreno_icd.json` - copy both to
`out/<name>/` and point the ICD's `library_path` there. Look for the result in `out/`, not
in the build root: a stale copy is indistinguishable from "the patch was not applied"
(`docs/analysis.md` §6). The json is six lines, and since 2026-12-04 a release zip carries
no ICD json (`docs/release.md`), so for a manual install of one write it by hand, next to
the `.so`:

```json
{
    "file_format_version": "1.0.1",
    "ICD": {
        "library_path": "./libvulkan_freedreno.so",
        "api_version": "1.4.368",
        "library_arch": "64"
    }
}
```

A manual setup, when a build directory must be created from scratch:

```sh
meson setup /tmp/opencode/mesa27-build --buildtype=release --prefix=/usr \
    -Dopengl=false -Dplatforms=x11,wayland -Dgallium-drivers= \
    -Dvulkan-drivers=freedreno -Dfreedreno-kmds=msm -Dvulkan-layers= \
    -Dshared-glapi=disabled -Dllvm=disabled -Dvalgrind=disabled \
    -Dlibunwind=disabled -Dbuild-tests=false
ninja -C /tmp/opencode/mesa27-build -j2 src/freedreno/vulkan/libvulkan_freedreno.so
nm -D --undefined-only /tmp/opencode/mesa27-build/src/freedreno/vulkan/libvulkan_freedreno.so \
  | grep -q drmGetVersion && echo "KMD=msm, ok"
```

## Three build paths, one patch list

The driver ships three ways and they differ only in which extras go on top of the release set:

| path | extras | artefact | recipe |
|---|---|---|---|
| `ours` | none | glibc/MSM `.so`, the release line | `scripts/build-line.sh ours 68` |
| `armada` | `patches/stacks/extras/armada.txt`: the three device-image patches | glibc/MSM `.so` with the image workarounds | `scripts/build-line.sh armada 68` |
| `android` | none - `patches/stacks/extras/android.txt` is comments only since 2026-12-27 | Bionic/KGSL library | `scripts/build-line.sh android 68` |

`scripts/stack-compose.sh <path>` prints the list - `patches/RELEASE-STACK.txt`, then the extras -
and `build-line.sh` lays it onto a worktree of its own under `/var/home/armada/opencode/trees/`,
builds it, and writes `BUILD.txt` next to the artefact with the stack file, the sha256 of the
stack, the sha256 of `git diff <base>` of the applied tree, and the sha256 of the `.so`: the four
numbers that tie a library to patch files (`docs/release.md`, "Provenance"). The glibc paths get
one commit per patch file, so `git log` on the line reads as the patch list.

Two rules the design encodes:

- **The release set is written once.** `patches/stacks/android-both.txt` carried its own copy of
  the 40 files and had fallen behind the release set by five of them - 0066 and the four
  multi-region hoists - without anything noticing. A full copy belongs only in a per-release
  snapshot (`patches/stacks/android-both-p66.txt`, `-p67.txt`), because a snapshot is meant to stop
  moving; those two stay as the record of two published artefacts, and `android-both.txt` and its
  p68 twin were replaced by the composed path.
- **Nothing but the extras differs, and that is checkable in seconds.** `--apply-only` lands a
  path's list in the shared scratch tree and stops. Run after touching any patch file. The first
  run found two things: `armada/0002` had stopped applying to the base and to the line alike
  (upstream added the `0x44050100` 831 KGSL row that was the hunk's trailing context; re-anchored,
  content unchanged), and the composed `ours` list reproduces the ship line exactly - the diff of
  the applied tree equals `git diff adb5358d556 0ba8f0bd6e6`, sha256
  `2cf2b7523ccd80eaf54691c45e8ce3a69a8bf6e3cd68a915bcce3207c2857790`.

`build-line.sh` gates nothing: the gates of `docs/release.md` apply to whatever the path changed,
and the commands to run next are printed at the end.

### Re-exporting the release set onto a new base

The patch files are the source (`scripts/apply-patch-stack.sh` applies them as one commit per
file).  When upstream's base moves, apply the current files in `RELEASE-STACK.txt` order onto
the new base, commit each conflict resolution (no fixups), update the subject strings in the
`STACK` table of `scripts/dump-patch-stack.py` if a subject changed, then run
`scripts/dump-patch-stack.py <tree> <new-base> patches <line-ref>`.  Regenerate
`patches/INDEX.md` with `scripts/patch-index.py --mesa <clean-tree> --base <new-base>`, and
check the tree with `BASE=<new-base> scripts/build-line.sh ours <level> --apply-only`.
Re-export refreshes hunk context and the base note; the prose and its measured numbers keep
the base they were measured on.

## Android build (a different artefact class)

`scripts/build-turnip-android.sh` produces the library that an Android Vulkan loader opens.
It is not a variant of the Linux build: the C library is Bionic, the kernel driver is KGSL
(`-Dfreedreno-kmds=kgsl`, MSM is the Linux side, chosen at compile time), and
`-Dplatforms=android -Dandroid-stub=true` is what pulls in the AHB/gralloc WSI. That last
point is why `patches/android/*` cannot be tested by adding them to a Linux build: without
those options the gralloc and AHB-usage hunks are not compiled at all.

Toolchain, and the reason the compiler is not the NDK's: the host is aarch64 and the NDK
ships its clang only as linux-x86_64 (`toolchains/llvm/prebuilt/linux-x86_64/bin/clang` is an
x86-64 ELF). FEX is registered on the host, so the NDK clang runs there, but not inside a
podman container: binfmt needs FEXServer plus its squashFS rootfs and fails with
`Couldn't execute: FEXServer`. So the image `localhost/mesa-build-fedora44-android-cross`
(`image-build/Containerfile.android-cross`) installs the distro aarch64 clang and points
`--sysroot` at the NDK, which supplies the Bionic headers, libc++ and the android
`libclang_rt.builtins` - that last one only by symlink into a copy of clang's resource
directory, because clang has no option to add a search path for it. clang 22 against libc++
headers from clang 21 works; the script proves the pair compiles and links a shared object
before meson runs.

```sh
scripts/build-line.sh android 68          # = build-turnip-android.sh <composed list> p68
# tree android-p68 at <sha>, android api 35, ~8 min cold at -j2, out/android-p68/
```

The NDK is a host directory the scripts expect at `/var/home/armada/opencode/android-ndk-r29`
and it is not in git: it had been removed from the host by 2026-12-20 and was fetched again from
`https://dl.google.com/android/repository/android-ndk-r29-linux.zip` (783 549 481 bytes) and
unpacked to that path; the container images `localhost/mesa-build-fedora44-wsi-glslang-vulkan`
(`podman run` + `dnf install gcc vulkan-headers vulkan-loader-devel` + `podman commit`, waited
with `podman wait` before committing) and `localhost/mesa-build-fedora44-android-cross`
(`podman build -f image-build/Containerfile.android-cross`) were rebuilt the same day.

The path has been `patches/RELEASE-STACK.txt` alone since 2026-12-27; from 2026-12-07 to that
date it was the release set plus `android/0902`, and before that it also carried `0901` (the
imported gralloc and AHB-UBWC work of Adreno-Tools-Drivers v40) and `0903` (the import checks
written against it); no difference was seen on the device with them, so the artefact now
contains no forked gralloc code, only upstream's AHB path. The files, the branches
`android-both*` and the tag `27.0.0-devel-android-p67` are kept as built, and what the import did
to safety is recorded in `docs/a740-safety-review-2026-12-07.md`. Two artefacts of this path are
published, `27.0.0-devel-android-p68` and `27.0.0-devel-android-p71`
(`docs/release.md`, `results/android-p68.log`, `results/android-p71.log`). To build an older line,
run the script from a worktree of this repository at that tag rather than from master, so the stack
list, the patch files and the bundle's docs are that line's:

```sh
git worktree add --detach ../trees/tp-p68 27.0.0-devel-p68
cd ../trees/tp-p68 && scripts/build-line.sh android 68 --fresh
```

`android/0902` was that path's only extra until 2026-12-27: four edits to upstream files
(`buffer_handle_t` as `void*` in the stub header, two casts, and skipping
`-Werror=gnu-empty-initializer` on Android for NDK clang r29). It came off on 2026-12-27 after
the claim was tested against this repo's toolchain and turned out to be a no-op: the warning
does not exist in the NDK r29 clang 21 or in the container's clang 22 (both answer "unknown
warning option"), the NDK r29 sysroot does not define `buffer_handle_t` at all, and the two
cast files compile clean without the casts. A full build of the release stack without it: tree
`ef1c9b3e8b`, `.so` `out/android-no0902/libvulkan_freedreno.so` (sha256 `f7b99469b832…`),
2026-12-27. The record is `patches/dropped/README.md`; the file stays in git history for a
build that uses the NDK's own clang.

The meson edit became conditional on 2026-12-20 (the flag stays in `_trial_msvc` for every
non-Android platform, matching upstream), and the composed line was rebuilt to prove the
condition holds in a real Bionic build: `BASE=7b0e7e5b942 scripts/build-line.sh android 81`,
45 entries, tree `93dff1bab88` (branch `android-p81`), `.so` sha256
`6b1332664e9383bb4876696793d6b233750f1810c451d1cb60c408bbdcf139a0`, identity `git-93dff1bab8`,
"built: android api 35, kgsl, HMI exported" and all four class checks green
(`/tmp/opencode/build-line-android-81.log`). The flag appears nowhere in that log: with
`-Dplatforms=android` the probe never asks for it. The level is 81, not a reused public name:
`p68`/`p71`/`p79`/`p80` are published artefacts whose `out/` bytes must keep matching their
`results/` logs.

The API level is the highest one the NDK has a clang wrapper for (r29: 35 for aarch64) and is
also `-Dplatform-sdk-version`. Flags otherwise match upstream's recipe (`-Degl=disabled`,
`-Dandroid-libbacktrace=disabled`, `-Dvideo-codecs=`, `-Dvulkan-beta=true`), with one
deliberate difference: `-Dstrip=false`, because docs/release.md keeps symbols so a crash
report can become a stack trace.

Three checks in `scripts/build-turnip-android-container.sh` decide whether the result is an
Android driver rather than a `.so` with a plausible name, and each one encodes a fact:

| check | fact |
|---|---|
| `readelf -h` says AArch64, `readelf --dyn-syms` has no `GLIBC_` | the cross file was honoured, not the container gcc |
| `nm -D --undefined-only` has no `drmGetVersion` | KGSL, not MSM |
| `strings` contains `kgsl-3d0` and `git-<sha10>` | the device node is the KGSL one, and the identity of the tree is baked in |
| `nm -D --defined-only` has `HMI` | Mesa links an Android build with `src/vulkan/vulkan-android.sym`, which exports only `HMI` (a `struct hwvulkan_module_t`, `HAL_MODULE_INFO_SYM`). The three desktop ICD entry points (`vk_icdGetInstanceProcAddr` and friends, from `vulkan.sym`) are deliberately absent, so an Android driver must be opened as a hardware module; if this is missing no loader can open it |

Every check reads a file rather than piping into `grep -q`: `grep -q` exits at the first
match, `strings` then dies of SIGPIPE, and under `set -o pipefail` that 141 is reported as a
failed test - it killed a round after a clean 691/691 link.

The identity header rule of the next section applies here too, and the script deletes
`<builddir>/build/src/git_sha1.h` before ninja for that reason.

## A build that did not happen (meson PHONY)

`RC=0` and ninja's output are not proof of a build. On a clean tree ninja reports a 7-edge
plan, runs the first edge, and drops the other six: the `.so` is not relinked, its mtime
does not change. Cause: Mesa declares `git_sha1.h` with `build_always_stale: true`, meson
turns that into an order-only dependency on `PHONY`, the generator writes nothing when the
contents are unchanged (no git in the container), and the rule's `restat = 1` drops the
dependents mid-run - visible as a shrinking denominator, `[1/8] ... [3/3]`.

```sh
touch -d @0 /tmp/opencode/mesa27-build/build/PHONY   # mtime must be OLDER than git_sha1.h
```

Repeat after every fresh `meson setup`. A plain `touch PHONY` does not help: the order-only
dependency is still newer. Verification rule: compare the `.so` mtime in the build tree
against the one the loader points at.

Stronger: build with `MESA_GIT_SHA1_OVERRIDE=<commit>` so the driver carries its own tree
identity. `src/bin/git_sha1_gen.py` reads that variable, but the target is the one ninja
skips, so the variable alone changes nothing and the library keeps the identity of whatever
build generated the header first - visible as two builds of different trees reporting the
same `git-<sha>`. Delete the header to make the generator run:

```sh
rm -f /tmp/opencode/mesa27-build/build/src/git_sha1.h
```

The generator keeps the first ten characters (`" (git-adb5358d55)"`), so the check is
`strings <so> | grep git-<sha10>`; grepping the full commit always fails. The header is
included by `tu_device.cc` and `freedreno_uuid.c` in this configuration, so the rebuild is
small - and it gives every build its own pipeline-cache UUID.

## A candidate build, and its incremental form

A measurement needs a tree and a library that provably match, so
`scripts/build-candidate.sh` is the host half of `scripts/build-turnip-mesa27.sh`: it decides
the mounts once (build directory on tmpfs, ccache on disk, artefacts to `OUT`), passes
`MESA_GIT_SHA1_OVERRIDE=<commit>`, and reads the identity back out of the copied `.so` before
printing anything - in python, because this host has no `nm`, `strings`, `readelf` or `zip`
(`scripts/elf-undefined-symbols.py` is the same trick for undefined symbols). It refuses when
the baked identity is not the commit it passed: that is the failure above, and no other output
distinguishes it from an edit that never compiled.

```sh
SRC=/var/home/armada/opencode/mesa27-amble0065 OUT=out/amble0065 \
  scripts/build-candidate.sh                            # ~12 min cold at -j2
SRC=... OUT=... EXTRA_MESON_OPTS='tools=freedreno' \
  scripts/build-candidate.sh src/freedreno/decode/cffdump   # cffdump in the same run
```

Pass extra meson options through `EXTRA_MESON_OPTS` rather than running `meson configure`
afterwards: a reconfigure runs without the override, and ninja then rewrites `git_sha1.h` from
git and relinks, so the `.so` ends up carrying the tree's real sha instead of the pinned one.

For a one-line edit `scripts/rebuild-candidate.sh` reruns ninja in the existing build directory
(a minute rather than nine). It does the `touch -d @0 PHONY` and the `git_sha1.h` deletion
itself, warns when the tree is dirty (then `git-<sha>` does not describe the bytes), prints the
identity it found, and reports `unchanged` when the sha256 did not move.

## Probes and tests

```sh
podman run --rm -v "$REPO/tests":/work:Z -v "$WORK":/out:Z -v "$REPO":/repo:Z \
    $IMG bash /repo/scripts/build-test.sh          # installs missing devel packages itself
source $REPO/scripts/env.sh
$REPO/scripts/run-test.sh ""                $REPO/results/test-stock.log
$REPO/scripts/run-test.sh "$RP6_TURNIP_ICD" $REPO/results/test-patched.log
```

`tests/` holds one probe per mechanism, named for it (`a740-copy-mutable-probe.c`,
`a740-lrz-tile-probe.c`, `a740-rp-bench.c` with its `a740-rp-*.glsl` shaders, ...); the
probe named in a patch header is the one that gate was built from. Runs take seconds and
write the log in full - do not filter it. `results/` keeps the logs the docs cite;
`results/raw/` is gitignored.

GPU-time benchmarks: `scripts/run-ab-bench.sh` (ABBA, clock-wrapped),
`scripts/run-rp-bench-ab.sh` (the many-tile vehicle), `scripts/run-bench.sh` and
`scripts/summarize-bench.py`. Their rule is in [`measurements.md`](measurements.md): the
clock state is part of the number.

CTS: `scripts/run-cts.sh` with `scripts/select-cts-cases.py` and
`scripts/summarize-cts.py`; the curated case list and the gate its results are read
against are described in `docs/a740-cts-bench-validation.md`.

## Without hardware

The gate model computes the layout of all 72 vkd3d format classes straight from the Mesa
sources, and the 0064 predicate change is enumerated the same way for both gen sets:

```sh
python3 scripts/fmt-list-gate-check.py --stack              # 0004-0010 + 0012: 36/0/36
python3 scripts/fmt-list-gate-check.py --stack --exp-0011    # + 0011: 44/0/28
python3 scripts/fmt-list-gate-check.py --no-list <imginv-log>
gcc -o /tmp/table tests/host-format-list-gate-table.c && /tmp/table   # gen2 vs gen3
python3 scripts/patch-index.py --check                      # index current, no dead paths
```

## Diagnostic patches

Every file in `patches/diag/` follows the same loop, apply - rebuild - run - revert; what
each one isolates and what it answered is in
[`../patches/diag/README.md`](../patches/diag/README.md):

```sh
cd $WORK/mesa-rp6
git apply $REPO/patches/diag/<patch>.patch
# rebuild (see above), run the probe it names, then:
git apply -R $REPO/patches/diag/<patch>.patch
```

A diagnostic file is never added to a release tree and never to
`patches/RELEASE-STACK.txt`.

## Games

Only for the questions a driver cannot answer, and never together with a build:

```sh
$REPO/scripts/run-game.sh patched 300      # RE4 (DX12) on the built driver
$REPO/scripts/run-game.sh stock 300        # RE4 on the packaged driver
$REPO/scripts/run-game-ab.sh               # alternating ICD rounds
$REPO/scripts/run-wtno.sh 180              # WNO (OpenGL, turnip not involved)
```

`CWD` must be the game folder, otherwise RE4 writes an empty `local_config.ini` to the wrong
place and shows a black screen (`docs/analysis.md` §8). `run-game-ab.sh` writes the
`so_sha256` next to every CSV it keeps, because a game round without the driver's hash is
not attributable. Frametime tail: `scripts/stutter-report.py`,
`scripts/stall-cause-{sampler,report}.py`, `scripts/game-menu-ab-report.py` (fixed-window
A/B with scene, clock and memory gates); run any of them under
`scripts/with-agent-off.sh` so a background agent is not the confounder.

## Reference

GPU counters (`docs/fdperf-a7xx.md`, needs root): `scripts/fdperf-sample.sh 140 1000 out
[fdperf.cfg]`, `scripts/fdperf-analyze.py <file> [tsv]`, `scripts/fdperf-align.py <tsv>
<freq> <csv> <epoch>`.

BC format enum values, recorded because the probes and the driver must agree on them: the
vendored `mesa27-src/include/vulkan/vulkan_core.h` (VK_HEADER_VERSION 368) and the system
vulkan-headers 1.4.341 (341) name them identically - `BC1_RGB_{UNORM,SRGB}` 131/132,
`BC1_RGBA_{UNORM,SRGB}` 133/134, BC2 135/136, BC3 137/138, `BC4_{UNORM,SNORM}` 139/140,
`BC5_{UNORM,SNORM}` 141/142, `BC6H_{UFLOAT,SFLOAT}` 143/144, BC7 145/146. There is no name
without the `_BLOCK` suffix, no `*_SFLOAT_BLOCK` for BC4/5 and no `BC6H_*_SRGB_BLOCK`; vkd3d
maps DXGI BC1 to **BC1_RGBA** (`tests/vkd3d-fmt-classes.h`).

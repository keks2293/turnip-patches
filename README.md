# turnip-patches

Patches for Turnip (the Freedreno Vulkan driver) on **Adreno 740 / FD740, a7xx gen2**,
started because DX12 games would not reach D3D12 feature level 12_0, and continued as a
measurement programme: every change on the line is priced in GPU time on a deterministic
workload, and every number names the log it came from.

It works on a Retroid Pocket 6 (aarch64, Fedora 44, 7.3 GiB RAM shared with the GPU), against
Mesa `27.0.0-devel` @ `8be58d950fd`. Not an Android build: Linux/glibc with the MSM KMD.

## The result, briefly

Turnip exports `sparseResidencyImage2D` only when `info->props.ubwc_all_formats_compatible`
is set, i.e. on gen3 (A750) and newer. gen2 has no such property, so the feature is never
exported, vkd3d gets `TiledResourcesTier::TIER_1` instead of `TIER_2`, and 12_0 is
unreachable - although the hardware and the kernel are fine: VM_BIND and PRR exist on the
device and the driver detects them. The only obstacle was feature exposure.

Lifting that gate exposes the legal linear sparse image, which the driver answers as
mesa!47479 (Danil) does: the whole image goes into the sparse mip tail and the query reports a
non-standard block size, with no create or query refusal. From there the stack grew:
the format-list rules that decide whether a mutable image stays tiled (`0005`-`0010`,
`0064`), and the render-mode and wait work measured on a many-tile vehicle (`0053`-`0060`).
The gate lift and the sparse answer now live upstream: Danil's mesa!47479 carries them, and
the local copies (`0051`, and the gate half of the old `0004`) moved to
`patches/waiting-for-mr/` on 2026-12-19 instead of shipping a duplicate beside the MR; `0004`
stays in the release as the pure predicate move it also was
(`tu: move the mutable format-list predicates to tu_formats`), which `0005`/`0010`/`0014`/`0064`
build on. The release set is `patches/RELEASE-STACK.txt`; the 2026-12-19 audit and the
following conformance drop reduced it from 54 to 42 patches, and the same day's
provisional-drop review restored `0011` and `0012` (measured UBWC compat wins), so the
set is 44 patches (18 dropped files are kept as
records in `patches/dropped/`, reasons in `patches/dropped/README.md`; `0051` waits in
`patches/waiting-for-mr/`). The last published asset is `27.0.0-devel-p65` (35 files).

Against a clean no-patch build of the same base commit, the p65 line as a whole is
**-13.24% `gpu_ns` with the render mode forced to GMEM and -9.61% under the default tuner** on
a five-pass 1080p chain (`results/bench-p63-stack-vs-stock27.log`, audit 12.32). The single
largest item in that line was one line of the driver: the per-tile wait in front of
`RM6_BIN_RENDER_END`, worth 8-18% of a GMEM frame (`0061`, audit 12.19-12.26); the audit
retired `0061` to `patches/dropped/` because its risk was only argued for the measured A740
configuration, so that win is not in the reduced 44-patch set.

## Get the driver

Releases: <https://github.com/keks2293/turnip-patches/releases>

| asset | what it is |
|---|---|
| `Turnip_27.0.0-devel_p65.zip` | `libvulkan_freedreno.so` (tested, unstripped), `freedreno_icd.json`, `meta.json` for driver managers, `README.txt`, `SHA256SUMS` |
| `turnip-p65-source-bundle.tar.gz` | the 35 patch files of `patches/RELEASE-STACK.txt` + `HOW-TO-APPLY.txt`: the base commit, the sha256 of the applied diff, the build command |

The library is `sha256 40859994d9c1d559a5b3478167cf2c9ec3d529b9a6c3dd9adca484eafa7df7c0`. Run
it without installing anything:

```sh
unzip Turnip_27.0.0-devel_p65.zip -d turnip-p65
export VK_DRIVER_FILES=$PWD/turnip-p65/freedreno_icd.json
vulkaninfo --summary | grep -E 'deviceName|driverInfo'
```

Both assets were re-downloaded after publishing and checked on the device: the hashes match,
the extracted library reports `Turnip Adreno (TM) 740` / `Mesa 27.0.0-devel`, the 94-probe
matrix gives 94 EXACT / 0 MISMATCH (`results/test-p65-ship.log`), and the downloaded bundle
re-applies onto `adb5358d556` to the applied diff
`13f879f3c084ef3ee4b3793a8618053d980821082c6a78bca3c2a67d00ae9ea3` (17 files) - the tree it
was built from, branch `release-27.0.0-p65` @ `5aabec2fcda`.

What is not claimed for this release: targeted Vulkan CTS was not re-run on this base, the
per-patch numbers in the headers were measured on the pre-rebase branch (the line was re-priced
as a whole), and no number here is an FPS claim. The pipeline cache UUID comes from the build
id, so the first run after swapping the driver rebuilds `vkd3d-proton.cache`.

The tags and assets of the earlier stacks (`-p14`, `-p61` … `-p64`) were removed on 2026-12-04,
when the history was squashed to one commit. Their composition, hashes and verdicts stay in the
History table of [`docs/release.md`](docs/release.md), and each of them is a prefix of this
patch set: `patches/RELEASE-STACK.txt` minus the patches newer than it.

## Where things are

| | |
|---|---|
| [`patches/INDEX.md`](patches/INDEX.md) | **the map**: every `.patch` file, its set, the apply constraint measured with `git apply --check`, the numbers its own header names, its evidence logs. Generated by `scripts/patch-index.py` |
| `patches/*.patch` | the release set - exactly the files of `patches/RELEASE-STACK.txt`, so a glob over `patches/` reproduces a shipped library |
| `patches/candidate/` | 9 patches that were measured and are in no release; each header says what it measured and which line it was written against |
| `patches/dropped/` | 20 patches retired from the release and candidate sets by the 2026-12-19 audit and the conformance drop (0008, 0013, 0075, 0077), kept as records and applied by no recipe; reasons in `patches/dropped/README.md` |
| [`patches/diag/`](patches/diag/README.md) | 28 instrumented builds - a `TU_DEBUG` knob, an arm guard, a print - each with what it isolated and what it answered |
| `patches/armada/` | the device-image patches (`0001`-`0003`), substituted into a distro's mesa recipe; never in a driver release (`patches/PATCHES.md`) |
| `tests/` | one probe per mechanism, named for it (`a740-format-list-base-probe.c`, `a740-rp-bench.c` + its shaders, `a740-tile-resolve-probe.c`, `host-format-list-gate-table.c` for the hardware-free enumeration). The gate named in a patch header is built from these |
| `scripts/` | builds, benchmark runners, census tools, report generators. `scripts/patch-index.py` is also the linter that keeps the paths a claim points at real |
| [`docs/`](docs/README.md) | the documents, split into live and archived; [`docs/measurements.md`](docs/measurements.md) is the index of every measurement |
| [`docs/build.md`](docs/build.md) | how a driver and a probe are built here, and the traps: `/tmp` for caches, `-j2`, one GPU workload at a time, the ninja build that silently does nothing |
| `container/`, `image-build/` | the toolchain image (there is no compiler on the device) and the copy of the mesa package recipe |
| `results/` | the filtered logs the docs cite by name; `results/raw/` holds full run output and is gitignored, so it is a working area and not the record - it gets pruned when the disk needs it, and the citation stays the filtered log. Pruned so far: the 6 728 879 689-byte `results/raw/cts-0030-full/cts-0030-full.qpa` of the 0030 full-CTS run, removed 2026-12-10 (a `.qpa` carries per-case result images; the arm it records predates the line reset). Its case lists and summaries stay: `results/cts-0030-full-fail-cases.txt`, `results/cts-0030-full-summary.log`, `results/cts-0030-fullfail-summary.log`, and the per-case text log stays in `results/raw/cts-0030-full/` |

## How to check a claim

The chain is short and every step is a file:

1. the **patch header** - why the change, what was measured, `Relations:` (what it needs),
   `Evidence:` (the logs);
2. **`patches/INDEX.md`** - the same pointers as a table, plus the apply constraint measured on
   the base commit;
3. **[`docs/measurements.md`](docs/measurements.md)** - one row per finding with the headline
   number, and the audit or analysis section that explains the method;
4. **[`docs/a740-code-audit-2026-12-01.md`](docs/a740-code-audit-2026-12-01.md)** (cited as
   "audit N.NN") and **[`docs/analysis.md`](docs/analysis.md)** (§N) - the workloads, arms,
   spreads and negative results;
5. **the log in `results/`** - the record.

Two rules make a number mean something: the GPU clock state is recorded with it, and the floor
is the same-arm spread, so a delta inside that spread is not a result (audit 12.6, 12.29,
12.32). To check that the pointers still resolve:

```sh
python3 scripts/patch-index.py --check --mesa <mesa-tree> --base 8be58d950fd
```

It fails when `patches/INDEX.md` is stale or a path in the shipped line does not exist.

## Apply the stack yourself

Sorted file name order is the release order:

```sh
cd <mesa-tree> && git checkout 8be58d950fd
for p in patches/0*.patch; do git apply "$p"; done
```

`scripts/apply-patch-stack.sh <mesa-tree> patches --list` prints that order; with numbers given
it lays the files on as one commit each, using each file's own header as the message. No
`--3way` and no fuzz: a stack that applies with fuzz is a tree nobody else can rebuild. The
result of the 35 files on `adb5358d556` is the applied diff `13f879f3c084…` over 17 files. The
release procedure - the tree that must be built, the hashes, the gates - is
[`docs/release.md`](docs/release.md); building for the device is
[`docs/build.md`](docs/build.md).

## Scope

Driver work only: `VK_EXT_device_generated_commands` is a separate line (branches `dgc` and
`dgc-27` of the mesa fork, its documents and game logs live outside this repository), a8xx is
out of reach, and gen3 (A750) behaviour cannot be measured on this bench - where a gen3 answer
matters it is enumerated from the property tables instead
(`tests/host-format-list-gate-table.c`, audit 12.36). Games are used to answer whether the
driver is reachable at all, not to price a patch.

The `00NN` numbering is this repository's queue and is never reused, so the sequence has gaps;
[`patches/INDEX.md`](patches/INDEX.md) explains each one. In the mesa fork the same work
carries no numbers and follows the usual subsystem style:

| here | mesa commits (`fix-auth` -> `fix-auth-en`) | mesa-style subject |
|---|---|---|
| `0001`-`0003` (image) | `3bb596f` -> `f16b56c` | `armada: stock image patches 0001-0003` |
| `0004` | `4ca598f` -> `9ad3ab7` | `turnip: sparse: relax sparse residency gating and refine linear/sparse image creation checks` |

Everything else on the line has not been moved to the fork; that table is the whole mapping.
On 2026-12-19 the `sparseResidencyImage2D` gate half of `0004` left the release set to wait
for mesa!47479 to carry it upstream (`patches/waiting-for-mr/README.md`); `0004` stays in the
release as the pure predicate move, which is not yet in the fork.

## Status on the device

`12_0` is achieved in a live application: `sparseResidencyImage2D=1` by measurement on the
p65 line, which shipped the old `0004` gate lift and `0051`; the current audit line no longer
carries the lift itself - mesa!47479 does - so it returns once that MR is in the base. The
running game's log shows the device created at 12_0 with the `0xc000 is not supported`
rejection gone (only `0xc100` remains - 12_1 needs
`VK_EXT_fragment_shader_interlock`, which Turnip does not implement). The rejection the gate
lift first appeared to cause was a different defect: the game needs SM 6.6, which vkd3d grants
via `shaderDenormPreserveFloat32`, which Turnip takes from the driconf option
`tu_enable_softfloat32`, enabled for the `vkd3d` engine only - and our build had
`prefix=/out/usr`, so it never read `/usr/share/drirc.d`. Building with `--prefix=/usr` removed
the cause; the interim workarounds were deleted rather than kept, because they masked it
(`docs/analysis.md` §9-10).

The game runs. Its 13 fps is a GPU limit, not vsync and not CPU: `gpu_load` 85-99% at 680 MHz,
68-71 °C without throttling (`docs/analysis.md` §11).

vkd3d sets `MUTABLE_FORMAT_BIT` broadly and not always together with a format list; such an
image is compatible with everything and must be accepted, not refused (`AGENTS.md`, from the
review of mesa!47454), and the current line does not refuse it - the create-time refusals of
the old `0051` port left with it, and the gate lift now comes from mesa!47479.

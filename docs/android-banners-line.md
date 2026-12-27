# The Android line after p80: Banners-Turnip's recipe, re-derived

2026-12-13. The Android artefact stops being the 54-patch Linux release set in Bionic/KGSL form.
It follows Banners-Turnip (`The412Banner/Banners-Turnip`) instead: the **Standard** recipe and the
part of **Banners-AIO** that changes an A740. OneUI is excluded - it turns on
`enable_tp_ubwc_flag_hint` for devices whose stock system driver sets it, which is a Samsung
concern, not this one.

The Linux line (release set, p80) is untouched. The published `27.0.0-devel-android-p80` stays
published and reproducible from `patches/stacks/android-p80.txt`; this starts a new Android line
rather than moving p80.

## Base

Mesa `cad5ef5553b` (2026-12-13), the commit Banners-Turnip published as `v27.0.0-20261213-r2`.
Banners builds from `main`; a pin is what makes a round reproducible here. The two stacks are
explicit lists onto that commit, not `patches/RELEASE-STACK.txt` plus extras:

| stack | contents | what it is |
|---|---|---|
| [`../patches/stacks/android-banners-standard.txt`](../patches/stacks/android-banners-standard.txt) | (empty since 2026-12-27) | Banners Standard, i.e. upstream Mesa for an A740; its only addition, the NDK r29 cross-build fix `0902`, came off every stack on 2026-12-27 - a no-op for this repo's toolchain (`patches/dropped/README.md`) - leaving bare upstream at this base |
| [`../patches/stacks/android-banners-aio.txt`](../patches/stacks/android-banners-aio.txt) | `android/0904` | the AIO recipe reduced to the one change that reaches an A740: the NIR 32-bit offset wrap (`0902` came off on 2026-12-27, as above) |

Build entry point, already able to take any patches-relative list:

```sh
BASE=cad5ef5553b scripts/build-turnip-android.sh \
    patches/stacks/android-banners-aio.txt banners-aio
```

## Why Standard is almost empty

Banners' Standard recipe is Mesa `main` with no GPU-specific patch that reaches an A740. Checked at
`cad5ef5`:

| item in their Standard recipe | reaches an A740? |
|---|---|
| `patches/mr46926_d32s8_narrow.py` | no: `CHIP == A6XX` only |
| `patches/common/mr46551_vpc_typos.py` | no: edits the A8xx VPC cache values |
| MIO and UNCHARTED `tu_enable_ssbo_emulation` entries from `apply_common.sh` | already in Mesa's `00-turnip-defaults.conf` at this commit |
| KGSL zero-timeout poll and syncobj merge (their README's two KGSL fixes) | already upstream (MR 44838, 2026-10-08); `kgsl_poll_timestamp()` and the `tu_device` form of `kgsl_syncobj_merge()` are in this base |

So the A740 Android driver under Standard is upstream Turnip plus the cross-build fix. That is
the point of the change: no forked driver behaviour on the Android side.

## What AIO contributes, and what is left out

Banners-AIO is the A8xx recipe plus A710/A720/A722 plus a set of DroidDeck fixes, with runtime
gates (`one_gpu_gates.py`) so each part acts only on its chip. Read at `cad5ef5`, the only entry
that changes an A740 is DroidDeck's `nir/0001`, carried here as `android/0904`.

| AIO entry | decision at `cad5ef5` |
|---|---|
| `dd/tu/0001` flush at a suspended render-pass chain | already upstream: `tu_cmd_buffer.cc` flushes when `!state.pass` or the chain is still suspended ("A suspended chain is rendered after cs...") |
| `dd/nir/0001` 32-bit offset wrap | **kept as `0904`**; not upstream at this base |
| `dd/scripts/add_aimapper_gralloc.py` | out: on the A740 the qcom `u_gralloc` backend reads the `gmsm` word correctly, and trying AIMapper first is a regression to linear-imported UBWC - `a740-safety-review-2026-12-07.md`, finding 6 |
| `dd/scripts/add_ubwc_swapchain_usage.py` | out: the vendor usage bit is A8XX-only in effect and cannot be gated here - same review, finding 7; it was part of the `0901` import withdrawn on 2026-12-07 after a device round showed no difference |
| `a8xx_gen8.patch`, `a825_entry.py`, `a850.py`, `apply_a710-720.py`, `a8xx_no_double_threadsize.py`, `mr46926`, `mr46551` | other chips (A8xx, A850, A710/A720/A722, A6xx) |

`0904` is a re-derivation, not a copy: the six lines are the arithmetic the bug requires, with
their own header, attribution to K11MCH1's report and test, and a note that the test numbers are
theirs. No GPL-3.0 text from either external repository is reproduced.

## What is claimed, and what is not

`results/android-banners-line.log` has the check: both patches pass `git apply --check` against
the raw files at `cad5ef5` in a scratch tree. That is a context check, not a build. There was no
Mesa checkout, compiler, NDK or Android device on this host, so:

- no library was built, so the four class checks of `docs/build.md` (AArch64, HMI, Bionic
  imports, no glibc/drm symbols) have not run for this line;
- no import diff against `android-p80` exists yet;
- no device has loaded it; `0904`'s effect is the original report's, not a number taken here;
- no release tag or level number is assigned. The stacks are `banners-standard` and `banners-aio`;
  a tag scheme is for `release.md` once a build exists.

The gates to run next, in order: `build-turnip-android.sh` on each stack, the four class checks,
the undefined-symbol diff against `out/android-p80/libvulkan_freedreno.so`, and a device round
(display, a D3D12 title, the LOF/UE5 cluster-store case for `0904`, then CTS). Only the device
round can justify publishing.

## Open points

1. **Release naming.** The p-line counter no longer describes this base. Pick the tag only after
   the first build, so the name records a real artefact.
2. **Build flags.** Banners' Android leg sets `-Dvulkan-beta=true`, `-Dandroid-libbacktrace=disabled`
   and `-Dplatform-sdk-version=36`; `build-turnip-android.sh` has its own set. Compare before the
   first round and record the difference, or the artefact is not their recipe.
3. **Upstream `0904`.** If the device round confirms it, send the masked-shift version to Mesa
   with the compute-store test and the LOF capture; then drop the local patch.
4. **Re-check the AIO list on every Banners base bump.** The upstream items above can move; the
   stack is short only because `cad5ef5` already has them.

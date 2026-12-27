# Android/KGSL patch sources: DroidDeck and Banners-Turnip

2026-12-13. A survey of two external Turnip patch sets, prompted by the question whether the
Android patch stack should be switched to DroidDeck's. The narrower question was whether either
set carries a KGSL patch that our Android line lacks.

**Result: no missing A740 KGSL fix in either set.** One Android candidate remains -
`u_gralloc` UBWC detection - and it is not applied here. The Android line was later moved to
Banners-Turnip's Standard/AIO recipes (see [`android-banners-line.md`](android-banners-line.md));
that move did not need a KGSL patch either.

Pin for every comparison below: Mesa `adb5358d556`, the base of the p80 line. Our release set is
the 54 files of [`../patches/RELEASE-STACK.txt`](../patches/RELEASE-STACK.txt); the Android extras
are `patches/android/0902` only ([`../patches/stacks/extras/android.txt`](../patches/stacks/extras/android.txt)) - 0902 came off that path on 2026-12-27, a no-op for this repo's toolchain (`patches/dropped/README.md`); the survey describes the repo as of its date.
The external files were read from their repositories on the date above, the Mesa files from
GitLab at the pin. No local Mesa tree, compiler, or Android device was available, so nothing
below is a build or a device result.

## 1. What the Android build already is

Our Android artefact is built with `-Dfreedreno-kmds=kgsl` (Bionic, `platforms=android`,
`android-stub`), as recorded in [`release.md`](release.md) and `results/android-p79.log`. The
last two Android releases are therefore KGSL builds of the same source as the Linux line, plus
`0902`. There is no separate Android driver stack to replace: switching would replace the
release set, not a KGSL-specific part of it.

## 2. DroidDeck

Repository: `Droid-Deck/Drivers`, branch `main`, GPL-3.0. Its Android build also selects KGSL
(`scripts/build_android.sh`, `-Dfreedreno-kmds=kgsl`). The series in `patches/series.json` has 38
entries. The entries that name KGSL are all either Linux-only or A8xx-only:

| entry | target | why it is not an A740 Android fix |
|---|---|---|
| `patches/linux/0005-tu-kgsl-a8xx-ib-virtual-alias.patch` | linux | gated on `chip >= A8XX`; A8xx command-stream free workaround |
| `patches/linux/0008-tu-kgsl-allow-khr-display.patch` | linux | removes the `KHR_display` rejection in the KGSL load; the Android WSI does not use that extension |
| `patches/scripts/linux_kgsl_wsi.py` | linux | reports the KGSL fd's major/minor for dma-buf feedback, a Linux WSI concern |
| `patches/scripts/apply_a8xx_gpus.py`, `fix_a8xx_dev_info.py` | android, linux | A8xx chip IDs and the A8xx `disable_gmem` fallback; A740 support is already in `freedreno_devices.py` |
| `patches/tu/0005-tu-a8xx-a2-alpha-precision.patch` | android, linux | A8xx A2B10G10R10 sampling |
| `patches/scripts/linux_gralloc_exports.py` | android, linux | exports display buffers to the DroidDeck compositor socket; a no-op when that socket is absent |

None of them edits `src/freedreno/vulkan/tu_knl_kgsl.cc` for a7xx.

## 3. Banners-Turnip

Repository: `The412Banner/Banners-Turnip`, branch `A8xx`, GPL-3.0. It builds Android, Wayland and
Linux drivers from Mesa `main` and carries more KGSL work than DroidDeck. Its `A6xx/A7xx` branch
has 11 files and no KGSL entry at all. Checked against the pin:

| item | status at `adb5358d556` |
|---|---|
| KGSL zero-timeout poll (`docs/KGSL_ZERO_TIMEOUT_POLL.md`, `patches/common/kgsl-zero-timeout-poll.patch`) | fixed upstream (MR 44838, 2026-10-08, credited to The412Banner). Our `tu_knl_kgsl.cc` has `kgsl_poll_timestamp()` and does not send a zero timeout to `IOCTL_KGSL_DEVICE_WAITTIMESTAMP_CTXTID`. No patch needed. |
| calibrated timestamps on KGSL (`patches/linux/kgsl-no-calibrated-timestamps.patch`) | already conditional: the KGSL load sets `device->has_gpu_timestamp = kgsl_read_calibrated_ts(fd, &ts) == 0`, and `tu_device.cc` enables `KHR_calibrated_timestamps` only on `has_persistent_counter && has_gpu_timestamp`. No patch needed. |
| mixed timestamp/fd syncobj merge (`patches/common/kgsl-syncobj-merge-ts-fd.patch`) | our `kgsl_syncobj_merge()` converts the aggregate `ret` from timestamp to fd before merging, and converts `sync` only when it is a timestamp. The external patch targets an older form of the same function. No patch needed. |
| A8xx command streams through a virtual BO alias (`patches/a8xx-winnative/0005-tu-kgsl-Fetch-A8XX-command-streams-through-a-virtual.patch`) | gated on `chip >= A8XX`; not A740. |
| KGSL DRM node for dma-buf feedback (`patches/linux/kgsl-drm-node.patch`) | Linux WSI only; same change as DroidDeck's `linux_kgsl_wsi.py`. |
| `u_gralloc` UBWC detection (`patches/710-720/01-u_gralloc-always-use-ubwc-detection.patch`) | **still missing at the pin**; see section 4. |

## 4. The one candidate: `u_gralloc` UBWC detection

`src/util/u_gralloc/u_gralloc_fallback.c` at the pin initialises
`out->modifier = DRM_FORMAT_MOD_INVALID` and only reads the UBWC flag when the handle still
carries the legacy Qualcomm `gmsm` magic:

```c
uint32_t gmsm = ('g' << 24) | ('m' << 16) | ('s' << 8) | 'm';
if (hnd->handle->numInts >= 2 && hnd->handle->data[hnd->handle->numFds] == gmsm) {
   bool ubwc = hnd->handle->data[hnd->handle->numFds + 1] & 0x08000000;
   out->modifier = ubwc ? DRM_FORMAT_MOD_QCOM_COMPRESSED : DRM_FORMAT_MOD_LINEAR;
}
```

Both external sets report that newer Qualcomm gralloc no longer writes `gmsm`: the condition
never succeeds, the UBWC bit is never read, and the modifier stays `INVALID`. On the devices that
reported it the result was a heavily distorted picture. DroidDeck removes the magic comparison
and keeps `numInts >= 2` (`patches/scripts/gralloc_ubwc_detect.py`); Banners-Turnip does the same
and says so in the patch subject. The safe form is the one that keeps the `numInts` bound, since
the fallback cannot otherwise tell whether the extra ints are present.

This is the only borrowable item, and it is still a candidate rather than a fix here:

- It is Android-gralloc behaviour. Nothing in the Linux line exercises it, so the Linux gates
  cannot price or prove it.
- It is not known whether the RP6's Android gralloc writes `gmsm`. A device round has to show
  the distortion without the change and `DRM_FORMAT_MOD_QCOM_COMPRESSED` on a UBWC buffer with
  it, before the patch is worth carrying.
- Both surveyed repositories are GPL-3.0 (their `README.md` / `LICENSE`). This repository has no
  license file. Copying their diff text would carry that license with it; a port should be
  written against the pinned source with its own rationale and audit, or the license accepted
  explicitly.

## 5. Decision

**Changed later the same day.** The Android line now follows Banners-Turnip's Standard and AIO
recipes, re-derived onto Mesa `cad5ef5553b`; see
[`android-banners-line.md`](android-banners-line.md). The 54-file set stays the Linux line. The
reason not to import either external stack wholesale is unchanged: the set here is the measured
one, every entry has a price and a gate in [`measurements.md`](measurements.md) and
[`../patches/INDEX.md`](../patches/INDEX.md), while both external sets track Mesa `main` and are
built around other chips.

The `u_gralloc` candidate above is not part of the new line. On the A740 the qcom backend reads
`gmsm` correctly and AIMapper-first is a regression
([`a740-safety-review-2026-12-07.md`](a740-safety-review-2026-12-07.md), finding 6), and the
vendor UBWC usage bit is A8XX-only in effect (finding 7). The KGSL runtime decision is also
unchanged: [`wait-tile-end-hazard.md`](wait-tile-end-hazard.md) section 8 keeps the tile-end wait
on kgsl because that backend does not state its preemption level.

## Sources

- `https://github.com/Droid-Deck/Drivers`, branch `main`: `patches/series.json`,
  `patches/linux/`, `patches/scripts/`, `patches/tu/`, `scripts/build_android.sh`. Read 2026-12-13.
- `https://github.com/The412Banner/Banners-Turnip`, branches `A8xx` and `A6xx/A7xx`:
  `docs/KGSL_ZERO_TIMEOUT_POLL.md`, `patches/common/`, `patches/linux/`, `patches/710-720/`,
  `patches/a8xx-winnative/`. Read 2026-12-13.
- Mesa at `adb5358d556`: `src/freedreno/vulkan/tu_knl_kgsl.cc`, `src/freedreno/vulkan/tu_device.cc`,
  `src/util/u_gralloc/u_gralloc_fallback.c` (`https://gitlab.freedesktop.org/mesa/mesa`).

Generated-by: LLM

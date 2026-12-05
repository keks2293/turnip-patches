# Imported patches, kept verbatim

Nothing in this repository applies the files here. They are a copy of another project's patch
set, so that an import can be re-diffed against what it came from and so that "we do not do
that part" is a statement about a file rather than about a memory.

`adreno-tools-v40/` is https://github.com/StevenMXZ/Adreno-Tools-Drivers, tag `v40` (on branch
A8xx, commit `4b796491db77b896852354e5484a0ac839e63adc`, fetched 2026-12-05), copied with
`cp -r patches` and untouched. `FILES-SHA256.txt` in that directory is the identity of every
file; `CREDITS.md` is upstream's own attribution list.

What we took from it is one file, `../android/0901-android-gralloc-aimapper-ahb-ubwc.patch`,
which is the state the three python editors in `adreno-tools-v40/patches/android/` write, plus
`../android/0902-android-ndk-r29-cross-build.patch` for upstream's `apply_android_ndk_fixes()`.
What we did not take, and why, is stated in 0901's header: the mutable-image file conflicts
with our measured version of the same decision, the OneUI hint is for a configuration this
device is not, and the a6xx/a8xx sets are generations nothing here is measured on.

That set builds Android/Bionic + KGSL with the NDK. The comparable artefact here is
`scripts/build-turnip-android.sh`; see `docs/build.md`, "Android build".

# Toggling driver debug flags on an Android device

Live document. It says how to change a `TU_DEBUG` flag in a running Android app, what has been
verified about that path, and what it cannot prove. Everything here was checked against
`release-27.0.0-p65` and the published artefact `Turnip_27.0.0_android-both.zip`; the evidence is
[`../results/android-wait-tile-end-toggle.md`](../results/android-wait-tile-end-toggle.md).

## Why not an environment variable

An Android app inherits its environment from `zygote`, so `TU_DEBUG=... game` is not available.
Mesa falls back to the system property system: `os_get_option("TU_DEBUG")` finds nothing and
`os_get_android_option()` (`src/util/os_misc.c:182-219`) builds the key from the variable name -
prefix `mesa.`, lowercase, `_` to `.` - and searches `debug.` first, then `vendor.`.

    adb shell setprop debug.mesa.tu.debug wait_tile_end

The third, unprefixed key (`mesa.tu.debug`) is compiled only for `ANDROID_API_LEVEL < 33` and this
artefact is built with `-Dplatform-sdk-version=36`, so two keys exist and no third one.
`vendor.mesa.tu.debug` is searched by the driver but is the wrong key for this procedure: `vendor.`
maps to `vendor_default_prop` and the `shell` domain has no write rule for it, so the `setprop`
itself is refused.

`scripts/device-tu-debug-ab.sh` wraps this and is the recommended path; the rest of this page
explains what it checks.

## Three failure modes that look like success

1. **A wrong option name is silent.** `parse_debug_string()` (`src/util/u_debug.c:449`) sets a bit
   for each token that matches a known name and says nothing about the ones that do not. Measured:

       TU_DEBUG=startup                  -> TU_DEBUG=0x1
       TU_DEBUG=startup,wait_tile_end    -> TU_DEBUG=0x8000000001
       TU_DEBUG=wait_tile_edn            -> nothing, flag off

   So ask for `startup` alongside the flag under test. `TU_DEBUG_STARTUP` is bit 0 and makes the
   driver print its own mask at init, which `os_misc.c:139-142` sends to logcat as well as stderr:

       adb shell setprop debug.mesa.tu.debug startup,wait_tile_end
       adb shell am force-stop <package>       # then start the app again
       adb logcat -d | grep -o 'TU_DEBUG=0x[0-9a-f]*'

   A line means the property reached the app process. Bit 39 in it means `wait_tile_end` parsed.
   If `startup` produced no line, the property is not arriving and no A/B run should be believed.

2. **Flags are read once per process.** `tu_env_init()` is called at device creation behind a
   `call_once` (`tu_device.cc:2122`) and `wait_tile_end` is not in `tu_runtime_debug_flags`
   (`tu_util.cc:70-80`), so `setprop` without `am force-stop` changes nothing.

3. **Whether the app may read the property is a policy question.** In the AOSP-derived policy,
   `debug.` is `debug_prop` (`private/property_contexts:34`), declared `system_public_prop`
   (`public/property.te:225`), and `get_prop(domain, debug_prop)` (`private/domain.te:523`) lets
   every domain read it, `untrusted_app` included. `set_prop(shell, debug_prop)`
   (`private/shell.te:181`) is not inside `userdebug_or_eng`, so a **user** build accepts the write
   from adb shell. An OEM can narrow this; the `startup` check above is how to find out before
   interpreting any frame time.

## The A/B

Both arms are the same library, so nothing but the property changes:

```sh
PKG=<package> scripts/device-tu-debug-ab.sh --probe wait_tile_end   # proves the path, then
PKG=<package> scripts/device-tu-debug-ab.sh --set  wait_tile_end    # arm A: tile-end WFI back
PKG=<package> scripts/device-tu-debug-ab.sh --set  ""               # arm B: as shipped
PKG=<package> scripts/device-tu-debug-ab.sh --latency 20            # frame intervals, per arm
```

`--latency` reads SurfaceFlinger's present timestamps for the app's layer, which exist for a Vulkan
swapchain; `dumpsys gfxinfo` does not see a game that presents through its own swapchain.

What the flag is worth, measured on this driver (`a740-rp-bench`, five-pass chain, 1600x900, 16
tiles, ABBA, top clock state, same library both arms):

| arm | gpu_ns median | delta | same-arm spread |
|---|---|---|---|
| `TU_DEBUG=none` -> `wait_tile_end` | 711 302 -> 776 197 | **+64 895 (+9.1%)** | 1 250 / 417 |
| `prefer_sysmem` control, no tiles | 653 020 -> 653 593 | +573 (+0.1%) | 781 / 469 |

A flag that changes nothing is not a test, and a flag worth 9% of a tiled frame is: the control
arm is what says the 9% belongs to the tiles rather than to the environment.

## What this page cannot settle

The toggle proves where a cost is, not which setting is correct. The open question for 0061 is
whether the per-tile wait before `RM6_BIN_RENDER_END` is required for correctness on **KGSL**, the
Android driver; the mainline msm read in
[`a740-driver-optimization-backlog.md`](a740-driver-optimization-backlog.md) covers a different
driver. Correctness on the device is judged by what the picture looks like over a full session -
tile-sized artefacts after a background switch, not by frame numbers.

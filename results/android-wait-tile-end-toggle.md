The `wait_tile_end` toggle is verified end to end on the shipping Android library, except on a device (2026-12-06)

Question.

Candidate 0061 (per-tile WFI before `RM6_BIN_RENDER_END` removed by default) ships in the
Android artefact, and the only test left for it was an A/B on the phone through the property
fallback: `adb shell setprop debug.mesa.tu.debug wait_tile_end` was said to restore the wait, and
that procedure was handed to the user as something only they could run. This log checks every part
of it that does not need a device, so that a device run cannot fail for a reason that was knowable
here: the wrong property key, a property the app cannot read, a flag that is not compiled into
this `.so`, a misspelling that is silently ignored, or a flag that turns out to be a no-op.

What is not here, and why: no device is attached to this machine. `adb devices -l` lists nothing;
`adb` and `fastboot` exist (`/usr/bin`), the USB bus carries only a hub, a video adaptor and an
SSD, and the four hosts in the neighbour table do not answer on 5555. This host also has no KGSL
(`ls -d /sys/class/kgsl` is empty, the GPU is mainline `3d00000.gpu`), so the Android library
cannot be executed here at all.

1. The property key, from the source rather than from habit

`tu_util.cc:133` reads `os_get_option("TU_DEBUG")`. On Android `os_get_option` falls back to
`os_get_android_option()` (`src/util/os_misc.c:182-219`), which prefixes `mesa.` unless the name
already starts with `MESA_`, lowercases the result and turns every `_` into `.`, then searches the
prefixes `debug.` and `vendor.`, and the empty prefix only when `ANDROID_API_LEVEL < 33`.
So `TU_DEBUG` becomes:

    debug.mesa.tu.debug      searched first
    vendor.mesa.tu.debug     searched second
    mesa.tu.debug            only when ANDROID_API_LEVEL < 33

`meson.build:1144` sets `-DANDROID_API_LEVEL=` from `platform-sdk-version`, and this artefact was
configured with `-Dplatform-sdk-version=36` (`results/android-both.log`), so the unprefixed third
key is not in the shipped binary. Two keys, not three.

2. The fallback is compiled into the shipping library

`scripts/elf-undefined-symbols.py` on the two artefacts (this is a `.dynsym` walk, not `strings`):

    out/android-both-sdk36/libvulkan_freedreno.so   __system_property_get  UND (func)
                                                    __android_log_write     UND (func)
    out/p65/libvulkan_freedreno.so                  __system_property_get  absent

The Android library can read a system property and the Linux one cannot, which is the expected
shape and the check that the fallback was not compiled out. The Android image also carries the
option name `wait_tile_end` (one occurrence), and `os_misc.c:139-142` routes every Mesa log line
to logcat as well as stderr, so the driver can be made to report its own flag mask on the device.

3. SELinux allows exactly the procedure that was given

From `LineageOS/android_system_sepolicy` at `lineage-24.0`, the AOSP-derived policy, which is the
reference an OEM policy is written against:

    private/property_contexts:34   debug.   u:object_r:debug_prop:s0   (prefix, so debug.mesa.* matches)
    public/property.te:225         system_public_prop(debug_prop)
    private/domain.te:523          get_prop(domain, debug_prop)        every domain, untrusted_app included
    private/shell.te:181           set_prop(shell, debug_prop)         not wrapped in userdebug_or_eng

Two things follow. The game process may read the property, which was the open hazard: without
`get_prop(domain, debug_prop)` no amount of `setprop` would reach the driver. And adb shell may
write it on a **user** build - the `userdebug_or_eng` guards in that file are on the neighbouring
rules (`shell.te:245`, `:288`), not on this one. The earlier note in this repository, "debug.*
writable from shell on userdebug, root otherwise", was wrong and is corrected here.

The other key is the wrong one for an adb-shell procedure: `vendor.` maps to
`vendor_default_prop` (`property_contexts:291`) and `shell.te` has no `set_prop` rule for it, so
`setprop vendor.mesa.tu.debug ...` is the one that will be denied.

4. A misspelling is silent, so the procedure needs a positive check

`parse_debug_string()` (`src/util/u_debug.c:449-472`) walks the option table and sets a bit when a
comma-separated token matches a name by length and content. It has no else branch: an unknown name
sets nothing and prints nothing. Measured here on the shipping Linux library:

    TU_DEBUG=startup                  -> TU_DEBUG=0x1
    TU_DEBUG=startup,wait_tile_end    -> TU_DEBUG=0x8000000001
    TU_DEBUG=wait_tile_edn            -> nothing printed, flag off
    TU_DEBUG=none                     -> nothing printed

`startup` is bit 0 and `wait_tile_end` is bit 39 (`tu_util.h:40,78`), and `tu_env_init_once` prints
`TU_DEBUG=0x%...` when bit 0 is set, so the device run can be made self-checking by asking for
`startup,wait_tile_end` and reading the mask back out of logcat: `0x8000000001` means the property
reached this process and the right bit arrived, and the absence of the line means the property did
not. Flags are read once per process at device creation (`tu_device.cc:2122` calls `tu_env_init()`,
`call_once`) and `wait_tile_end` is not in `tu_runtime_debug_flags` (`tu_util.cc:70-80`), so the app
must be force-stopped and restarted after each `setprop`.

5. The flag is not a no-op: +9.1% to put the wait back, measured on the shipping library

The 2026-12-02 price of this candidate came from a diag build with the inverse flag
(`results/rp-tile-end-wfi.log`). Now the default is the one in the shipping p65 library, so the
same A/B can be run with only the environment differing, both arms
`out/p65/freedreno_icd.hostout.json`, `a740-rp-bench`, ABBA, `RP_SHAPE=0 RP_W=1600 RP_H=900`:

| arm | baseline | candidate | delta | same-arm spread |
|---|---|---|---|---|
| chain, `prefer_gmem`, `none` -> `wait_tile_end` | 711 302 | 776 197 | **+64 895 (+9.1%)** | 1 250 / 417 |
| chain, `prefer_sysmem` (control, no tiles) | 653 020 | 653 593 | +573 (+0.1%) | 781 / 469 |

The control is what makes the first row a measurement: with no tiles there is no tile-end wait to
restore, and the flag moves that arm by 0.1% on a 781 ns floor. In the tiled chain, 16 tiles x
5 passes x ~0.8 us of pipeline drain is what the 64 895 ns is. This is the same 65 us that
2026-12-02 measured from the other side (777 968 -> 712 916, -8.36%), on a different library and
the same shape. Each of the ten rounds in both rows reports `dominant_mhz=680 top_mhz=680`, with
`below_top_pct` at or below 1.28.

6. A second probe, calibrated, for when logcat is not available

`syncdraw` waits after every draw, so if a property is reaching a driver at all, this shows up as a
large frame-time change with no log reading. On the same library and shape (`RP_CYCLES=400`):

    gpu_ns  711 093 -> 911 562  (+200 469, +28.2%), spreads 260 / 2 031
    cpu_ns  858 958 -> 1 262 552 (+47.0%)

So on a device: `syncdraw` must slow the game down a lot; if it does not, the property is not
arriving and no conclusion should be drawn from a `wait_tile_end` run.

Verdict.

- The procedure is verified as far as this machine can verify it: the key is `debug.mesa.tu.debug`
  (and only the two prefixed forms), the shipped `.so` has the property path compiled in, the
  policy lets shell write it and the app read it, the flag exists in that table and is worth ~9%
  of a 16-tile chain frame. `scripts/device-tu-debug-ab.sh` turns the sequence into one command per
  step, with the mask check built in; it has not been run against a device because there is none
  here, and every adb call it makes is echoed.
- What this does not settle is unchanged and only the device can: whether removing the wait is
  *correct* on KGSL, which is a different driver from the mainline msm read in the backlog entry,
  and whether the user's reported frame skip moves with it. The measurement above says the flag
  has a large effect on GPU time, which is what makes the A/B worth running, not that either
  setting is right.

Reproduce:

    # 1 and 2: the key and the imports
    sed -n '178,220p' ../mesa27-src/src/util/os_misc.c     (branch release-27.0.0-p65)
    python3 scripts/elf-undefined-symbols.py ../out/android-both-sdk36/libvulkan_freedreno.so \
            --want __system_property_get --want __android_log_write
    # 4: the mask
    VK_DRIVER_FILES=$PWD/../out/p65/freedreno_icd.hostout.json RP_CYCLES=2 \
      TU_DEBUG=startup,wait_tile_end ../out/bench/a740-rp-bench 2>&1 | grep TU_DEBUG=
    # 5 and 6: the prices
    RP_BIN=$PWD/../out/bench/a740-rp-bench BASE_ICD=$PWD/../out/p65/freedreno_icd.hostout.json \
      CAND_ICD=$BASE_ICD ROUNDS=5 RP_SHAPE=0 RP_CYCLES=4000 RP_W=1600 RP_H=900 \
      BASE_ENV='TU_AUTOTUNE_ALGO=prefer_gmem TU_DEBUG=none' \
      CAND_ENV='TU_AUTOTUNE_ALGO=prefer_gmem TU_DEBUG=wait_tile_end' \
      OUTDIR=results/raw/rp-bench/tileend-p65-gmem scripts/run-rp-bench-ab.sh
    # (same with prefer_sysmem for the control, and with TU_DEBUG=syncdraw for the probe)

Raw: results/raw/rp-bench/{tileend-p65-gmem,tileend-p65-sysmem,syncdraw-probe}

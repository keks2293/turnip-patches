#!/bin/bash
# glmark2 (through Zink) A/B of the shipped p84/p85 stack against its own kill switches.
#
# Same library on both sides: the pair differs only by TU_DEBUG / TU_AUTOTUNE_FLAGS, so a
# difference cannot come from a rebuild.  Native glmark2 cannot carry Turnip - the freedreno
# gallium driver does not load it - so every number here is Zink over Vulkan, i.e. the driver
# under a GL frontend, not Turnip under a native Vulkan client.
#
#   SCENES="ideas build" ROUNDS=3 scripts/run-p85-switch-glmark2.sh
set -uo pipefail

repo=/var/home/armada/opencode/turnip-patches
glmark=/tmp/opencode/glmark2-rpm/usr/bin/glmark2
data=/tmp/opencode/glmark2-rpm/usr/share/glmark2
icd=${ICD:-/var/home/armada/opencode/out/p85/freedreno_icd.hostout.json}
out=${OUTDIR:-/var/home/armada/opencode/results/raw/glmark2/p85-switches}
rounds=${ROUNDS:-3}
scenes=${SCENES:-"ideas build shadow terrain"}

# name  environment of the arm that turns the shipped behaviour OFF
switches=${SWITCHES:-"small-rp:TU_AUTOTUNE_FLAGS=no_small_rp_decide unsampled:TU_DEBUG=no_unsampled_fast samples-skip:TU_DEBUG=no_samples_skip static-samples:TU_DEBUG=no_static_samples"}

[[ -x $glmark ]] || { echo "glmark2 not found at $glmark" >&2; exit 1; }
[[ -f $icd ]] || { echo "no ICD at $icd" >&2; exit 1; }

cd "$repo"
scripts/gpu-clock-pin.sh on
trap 'scripts/gpu-clock-pin.sh off >/dev/null 2>&1' EXIT

one() {  # extra_env scene -> fps
   local env_extra=$1 scene=$2
   # glmark2 prints one line per benchmark: "[ideas] duration=2.0: FPS: 987 FrameTime: 1.013 ms",
   # and the score line must not be mistaken for a scene result, so the scene name is anchored
   # inside its brackets.
   env -u VK_DRIVER_FILES -u VK_ICD_FILENAMES MESA_LOADER_DRIVER_OVERRIDE=zink \
       VK_DRIVER_FILES="$icd" VK_ICD_FILENAMES="$icd" ${env_extra} \
       "$glmark" --data-path "$data" -b "$scene:duration=2.0" --off-screen 2>/dev/null \
      | grep -oE "\[$scene\][^:]*: FPS: [0-9]+" | grep -oE '[0-9]+$' | head -1
}

echo "== icd $icd"
env -u VK_DRIVER_FILES -u VK_ICD_FILENAMES MESA_LOADER_DRIVER_OVERRIDE=zink \
    VK_DRIVER_FILES="$icd" VK_ICD_FILENAMES="$icd" \
    "$glmark" --data-path "$data" -b "ideas:duration=1.0" --off-screen 2>/dev/null |
   grep -E "GL_VERSION|GL_RENDERER"

for spec in $switches; do
   name=${spec%%:*}; off=${spec#*:}
   d=$out/$name
   mkdir -p "$d"
   tsv=$d/fps.tsv
   : > "$tsv"
   echo "=== $name  off-arm env [$off]  ($(date +%H:%M:%S))"
   for r in $(seq 1 "$rounds"); do
      for s in $scenes; do
         if (( r % 2 )); then fb=$(one "$off" "$s"); fa=$(one "" "$s")
         else              fa=$(one "" "$s"); fb=$(one "$off" "$s"); fi
         printf '%s\ton\t%s\t%s\n'    "$s" "$r" "${fa:-0}" >> "$tsv"
         printf '%s\toff\t%s\t%s\n'   "$s" "$r" "${fb:-0}" >> "$tsv"
      done
      echo "  round $r done ($(date +%H:%M:%S))"
   done
done

scripts/gpu-clock-pin.sh off >/dev/null
trap - EXIT

python3 - "$out" <<'PY'
import os, sys, statistics, collections, glob
root = sys.argv[1]
for d in sorted(glob.glob(os.path.join(root, "*"))):
    tsv = os.path.join(d, "fps.tsv")
    if not os.path.exists(tsv):
        continue
    runs = collections.defaultdict(lambda: collections.defaultdict(list))
    for line in open(tsv):
        scene, arm, r, v = line.split()
        runs[scene][arm].append(int(v))
    print(os.path.basename(d))
    for scene in sorted(runs):
        on, off = runs[scene]["on"], runs[scene]["off"]
        if not on or not off:
            continue
        mo, mf = statistics.median(on), statistics.median(off)
        floor = max(max(on) - min(on), max(off) - min(off))
        delta = mo - mf
        mark = "*" if abs(delta) > floor else " "
        print(f"   {scene:12s} off {int(mf):6d} -> on {int(mo):6d}  {delta:+6.0f} "
              f"({100 * delta / mf if mf else 0:+.1f}%) {mark} floor {floor}")
PY

#!/bin/bash
# Install the Khronos validation layer (VVL) where the host probes can load it.
#
# The test host has no vulkan-validation-layers package and the OSTree layout does not
# take one, so the layer is extracted from the build container instead.  Two things the
# naive copy gets wrong and this script fixes:
#
#   1. the Fedora manifest's layer/library_path is not resolvable outside the container,
#      so it is rewritten to the absolute path of the copied .so;
#   2. the layer NEEDEDs libSPIRV-Tools*.so, which the host has only in its own versions,
#      so the container's copies come along and LD_LIBRARY_PATH picks them first.
#
# Usage:
#   scripts/install-vvl.sh                       # installs to /var/home/armada/opencode/vvl
#   VVL=/some/dir scripts/install-vvl.sh
#
# Run a probe under it:
#   VK_LAYER_PATH=$VVL VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation \
#   LD_LIBRARY_PATH=$VVL VK_DRIVER_FILES=out/<x>/freedreno_icd.hostout.json <probe>
#
# Settings go in vk_layer_settings.txt in the probe's CWD; validate_sync=true turns on
# sync validation.  What sync validation does NOT catch: a read of an attachment after a
# render pass instance with no dependency.  There is no VUID for a missing availability
# operation (spec 1.4: only *available* memory is made visible by a layout transition),
# so VVL stays silent on exactly the shape that fooled a740-clear-attachments-probe once -
# results/d32s8-attach-clear-probe.log has the measurement and the citation.  VVL is also
# CPU-intercepted: never run it during a timing measurement.
set -euo pipefail

VVL="${VVL:-/var/home/armada/opencode/vvl}"
IMG="${IMG:-localhost/mesa-build-fedora44-wsi-glslang-vulkan}"

mkdir -p "$VVL"
podman run --rm -v "$VVL":/out:Z "$IMG" bash -c '
  dnf -y -q install vulkan-validation-layers >/dev/null 2>&1
  cp -a /usr/share/vulkan/explicit_layer.d/VkLayer_khronos_validation.json /out/
  cp -a /usr/lib64/libVkLayer_khronos_validation.so /out/
  for l in /usr/lib64/libSPIRV-Tools*.so*; do
      [ -e "$l" ] || continue
      cp -aL "$l" "/out/$(basename "$l")"
  done'

python3 - "$VVL/VkLayer_khronos_validation.json" "$VVL/libVkLayer_khronos_validation.so" <<'PYEOF'
import json, sys
manifest, so = sys.argv[1], sys.argv[2]
d = json.load(open(manifest))
d["layer"]["library_path"] = so
json.dump(d, open(manifest, "w"), indent=1)
print("library_path ->", so)
PYEOF

# Self-test: the loader must insert the layer into a real instance.  tests/vkver.c only
# creates an instance and prints the identity, which is all this needs.
if [ -x "${VKVER:-/var/home/armada/opencode/build/vkver}" ]; then
   # Not `vkver | grep -q`: grep -q exits at the first match, vkver then dies of SIGPIPE,
   # and with pipefail the pipeline reports failure on exactly the success path.
   loader_log="$(VK_LOADER_DEBUG=layer \
      VK_LAYER_PATH="$VVL" VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation \
      LD_LIBRARY_PATH="$VVL" \
      "${VKVER:-/var/home/armada/opencode/build/vkver}" 2>&1 || true)"
   printf '%s\n' "$loader_log" \
      | grep 'Insert instance layer "VK_LAYER_KHRONOS_validation"' >/dev/null \
      && echo "selftest: layer inserted" \
      || { echo "selftest: layer NOT inserted - check the loader lines above" >&2; exit 1; }
fi
echo "installed: $VVL ($(ls "$VVL" | wc -l) files)"
echo "selftest:  VK_LAYER_PATH=$VVL VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation LD_LIBRARY_PATH=$VVL <probe>"

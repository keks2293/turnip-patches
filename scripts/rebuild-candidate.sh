#!/bin/bash
# Incremental rebuild of a candidate driver in an existing build directory.
#
# scripts/build-candidate.sh configures from scratch (~9 min here). For a one-line edit the
# shortcut is ninja in the existing directory, and that shortcut has a documented trap: Mesa
# declares git_sha1.h build_always_stale, meson turns it into an order-only dependency on
# PHONY, and ninja then drops the rest of the plan without relinking - so a candidate that
# still reports the previous build's git-<sha> cannot be told apart from an edit that never
# compiled (docs/build.md, "A build that did not happen"). This does the two deletions, the
# copy, and reads the identity back; it also refuses to pretend when nothing was relinked.
#
# Usage:
#   SRC=/var/home/armada/opencode/mesa27-amble0065 scripts/rebuild-candidate.sh
# Env: BUILD_DIR, OUT, CCACHE_DIR, IMG, BUILD_JOBS, EXTRA_TARGETS as in build-candidate.sh.
set -euo pipefail

work="${WORK:-/var/home/armada/opencode}"
src="${SRC:?SRC=<absolute path of the Mesa tree>}"
out="${OUT:-$work/out/candidate}"
build_dir="${BUILD_DIR:-/tmp/opencode/$(basename "$src")-build}"
ccache_dir="${CCACHE_DIR:-$work/ccache}"
image="${IMG:-localhost/mesa-build-fedora44-wsi-glslang}"
[[ -d "$build_dir/build" ]] || {
   echo "no configured build dir at $build_dir/build - run scripts/build-candidate.sh first" >&2
   exit 1; }
case "$out" in /*) ;; *) out="$work/$out" ;; esac

sha="$(git -C "$src" rev-parse HEAD)"
if [ -n "$(git -C "$src" status --porcelain)" ]; then
   echo "note: $src is dirty, so git-$(printf %.10s "$sha") does not describe the built bytes" >&2
fi
so="$out/libvulkan_freedreno.so"
before="$(sha256sum "$so" 2>/dev/null | cut -c1-12 || echo none)"

podman run --rm \
   -v "$src":/src:Z \
   -v "$build_dir":/out:Z \
   -v "$ccache_dir":/ccache:Z \
   -v "$out":/hostout:Z \
   -e "MESA_GIT_SHA1_OVERRIDE=$sha" \
   -e "CCACHE_DIR=/ccache" \
   "$image" bash -c "
      set -euxo pipefail
      touch -d @0 /out/build/PHONY
      rm -f /out/build/src/git_sha1.h
      ninja -C /out/build -j'${BUILD_JOBS:-2}' src/freedreno/vulkan/libvulkan_freedreno.so ${EXTRA_TARGETS:-}
      cp -v /out/build/src/freedreno/vulkan/libvulkan_freedreno.so /hostout/libvulkan_freedreno.so"

after="$(sha256sum "$so" | cut -c1-12)"
want="git-$(printf %.10s "$sha")"
python3 - "$so" "$want" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read()
i = data.find(sys.argv[2].encode())
if i < 0:
    sys.exit("FAIL: %s not baked - ninja skipped git_sha1.h, this is not the tree you edited"
             % sys.argv[2])
start = data.rfind(b'\0', 0, i) + 1
print("identity: %s" % data[start:data.find(b'\0', i)].decode(errors='replace'))
PY
echo "sha256 $before -> $after $(if [ "$before" = "$after" ]; then echo '(unchanged)'; fi)"

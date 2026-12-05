#!/bin/bash
# Build one driver candidate from a Mesa tree on this host and pin what it is.
#
# This is the host half of scripts/build-turnip-mesa27.sh (the in-container half), and it
# exists because of the two things that half does not do and a candidate needs:
#
#   1. Identity. A candidate whose baked git_sha1 is some other tree's cannot be told apart
#      from a patch that did not apply, so the commit is passed as MESA_GIT_SHA1_OVERRIDE and
#      the resulting .so is read back for "git-<sha10>" before anything is measured with it.
#      (docs/build.md: the override alone is not enough in an existing build directory -
#      ninja skips the git_sha1.h target - which is why the build directory is fresh here and
#      why EXTRA_TARGETS rides along inside the same container run.)
#   2. The mounts, decided once. Build directory on tmpfs (docs/build.md, "rules so the SD
#      card survives"), ccache on disk so the second candidate from a tree is minutes and not
#      an hour, artifacts to OUT on disk (a few MB).
#
# Usage:
#   SRC=/var/home/armada/opencode/mesa27-amble0065 OUT=out/amble0065 \
#     scripts/build-candidate.sh [extra ninja targets...]
#
# Env:
#   SRC     Mesa tree to build, absolute, must be a git checkout (required)
#   OUT     where the .so + ICD manifest go, relative to $WORK or absolute (default
#           $WORK/out/candidate)
#   BUILD_DIR  build directory on tmpfs (default /tmp/opencode/<src-basename>-build)
#   CCACHE_DIR persistent ccache (default $WORK/ccache)
#   EXTRA_TARGETS  passed through to ninja, space separated
#   EXTRA_MESON_OPTS  passed through to meson setup, space separated. Use this rather than
#       `meson configure` afterwards: a reconfigure runs without MESA_GIT_SHA1_OVERRIDE and
#       ninja then rewrites git_sha1.h from git and relinks (docs/build.md), so the .so you
#       measured would not carry the identity you checked. cffdump needs -Dtools=freedreno
#       (docs/a740-packet-count-evidence.md).
#   BUILD_JOBS  ninja -j (default 2: 7.3 GiB of RAM are shared with the GPU)
#   IMG       container image (default localhost/mesa-build-fedora44-wsi-glslang)
#   SKIP_IDENTITY_CHECK 1 to build without reading the .so back (not for measurement)
set -euo pipefail

work="${WORK:-/var/home/armada/opencode}"
src="${SRC:?SRC=<absolute path of the Mesa tree>}"
out="${OUT:-$work/out/candidate}"
image="${IMG:-localhost/mesa-build-fedora44-wsi-glslang}"
repo="$(cd "$(dirname "$0")/.." && pwd)"
[ -d "$src" ] || { echo "no such tree: $src" >&2; exit 1; }
case "$out" in /*) ;; *) out="$work/$out" ;; esac

sha="$(git -C "$src" rev-parse HEAD)"
if [ -n "$(git -C "$src" status --porcelain)" ]; then
   echo "WARNING: $src is dirty; the built bytes are HEAD ($sha) plus uncommitted changes." >&2
   echo "         Commit them, or this candidate cannot be reidentified. Continuing." >&2
fi

build_dir="${BUILD_DIR:-/tmp/opencode/$(basename "$src")-build}"
ccache_dir="${CCACHE_DIR:-$work/ccache}"
mkdir -p "$build_dir" "$ccache_dir" "$out"

echo "== $src @ ${sha:0:10} -> $out (build dir $build_dir, ccache $ccache_dir)"

podman run --rm \
   -v "$src":/src:Z \
   -v "$build_dir":/out:Z \
   -v "$repo":/repo:Z \
   -v "$ccache_dir":/ccache:Z \
   -v "$out":/hostout:Z \
   -e "MESA_GIT_SHA1_OVERRIDE=$sha" \
   -e "BUILD_JOBS=${BUILD_JOBS:-2}" \
   -e "HOSTOUT=/hostout" \
   -e "EXTRA_TARGETS=${EXTRA_TARGETS:-}" \
   -e "EXTRA_MESON_OPTS=${EXTRA_MESON_OPTS:-}" \
   "$image" bash /repo/scripts/build-turnip-mesa27.sh

# The manifest the build script writes points at $WORK/build/out, which is the release
# location. Write the one a bench needs: an absolute path to the .so built here, under the
# name run-*.sh and *-census.sh scripts take as ICD.
cat > "$out/freedreno_icd.hostout.json" <<EOF
{
    "file_format_version": "1.0.1",
    "ICD": {
        "library_path": "$out/libvulkan_freedreno.so",
        "api_version": "1.4.354",
        "library_arch": "64"
    }
}
EOF

so="$out/libvulkan_freedreno.so"
want="git-${sha:0:10}"
if [ "${SKIP_IDENTITY_CHECK:-0}" != "1" ]; then
   # No strings/nm on this host; read the bytes. A miss means ninja did not rebuild
   # git_sha1.h, i.e. the .so is not this tree (docs/build.md).
   python3 - "$so" "$want" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read()
want = sys.argv[2].encode()
i = data.find(want)
if i < 0:
    sys.exit("FAIL: %s not baked into %s - the driver is not this tree" % (want, sys.argv[1]))
start = data.rfind(b'\0', 0, i) + 1        # the printable run that carries the sha
end = data.find(b'\0', i)
print("identity: %s" % data[start:end].decode(errors='replace'))
PY
fi
sha256sum "$so"
ls -l "$out"

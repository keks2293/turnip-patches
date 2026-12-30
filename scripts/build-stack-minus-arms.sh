#!/bin/bash
# Build the release stack minus one candidate each, so the candidates that have no
# benchmark number (0086, 0092, 0059+0060, 0074) can be A/B'd against the shipped p85.
#
# One worktree at a time: each is ~300 MB on /var and the build dir is tmpfs, and the
# measurement runs must never overlap a build.
set -uo pipefail

repo=/var/home/armada/opencode/turnip-patches
mesa=/var/home/armada/opencode/mesa27-bisect
trees=/var/home/armada/opencode/trees
base=7b0e7e5b942
manifest=/var/home/armada/opencode/results/raw/arms-stack-minus.log
cd "$repo"

mapfile -t ALL < <(grep -vE '^[[:space:]]*(#|$)' patches/RELEASE-STACK.txt | sed -E 's#^([0-9]{4}).*#\1#')
echo "== full list (${#ALL[@]}): ${ALL[*]}"

build_arm() {
   local name=$1; shift
   local excl="$*"
   local nums=()
   for n in "${ALL[@]}"; do
      case " $excl " in *" $n "*) continue ;; esac
      nums+=("$n")
   done
   local tree=$trees/$name
   echo "=== $name (excluding: ${excl:-none}, ${#nums[@]} patches)"
   git -C "$mesa" worktree remove "$tree" --force >/dev/null 2>&1
   rm -rf "$tree"
   git -C "$mesa" worktree add -B "$name" "$tree" "$base" >/dev/null 2>&1 || { echo "FAIL worktree $name"; return 1; }
   if ! scripts/apply-patch-stack.sh "$tree" "$repo/patches" "${nums[@]}" > /tmp/opencode/apply-$name.log 2>&1; then
      echo "FAIL apply $name:"; tail -8 /tmp/opencode/apply-$name.log; return 1
   fi
   if ! SRC=$tree OUT=out/$name BUILD_DIR=/tmp/opencode/$name-build bash scripts/build-candidate.sh > /tmp/opencode/build-$name.log 2>&1; then
      echo "FAIL build $name:"; tail -8 /tmp/opencode/build-$name.log; return 1
   fi
   git -C "$mesa" worktree remove "$tree" --force >/dev/null 2>&1
   {
      echo "$name  base=$base  excluded=[${excl}]  applied=${#nums[@]}"
      grep -E '^identity:' /tmp/opencode/build-$name.log | tail -1
      ( cd /var/home/armada/opencode/out/$name && sha256sum libvulkan_freedreno.so )
   } | tee -a "$manifest"
}

build_arm p85-no0086 0086
build_arm p85-no0092 0092
build_arm p85-no059-060 0059 0060
build_arm p85-no0074 0074
echo "=== done"

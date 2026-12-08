#!/usr/bin/env bash
# Price one MSM_VM_BIND_OP_MAP as a function of how many ops one ioctl carries.
#
#   scripts/bind-batch-bench.sh
#
# Needs the diagnostic build (out/diag-bo: p70 plus patches/diag/0036-bo-recycler-and-bind-bench.patch).
# The ship line maps every object with its own ioctl (tu_map_vm_bind() sends .nr_ops = 1); the uapi
# takes an array and the sparse path already uses it.  The bench binds 64 objects the driver never
# uses, in groups of N ops per ioctl, and unmaps them again, so it prices the array form without
# changing the driver's own binding path.  It runs at the first successful object allocation of the
# process, which is why any workload that creates a device works; a740-mem-alloc-cost with one
# iteration is the cheapest host for it.
#
# Two layouts, because the kernel pre-allocates page-table memory from an estimate that is tight
# only when neighbouring ops are contiguous (the reason for the qsort in tu_submit_cmd_streams):
# "contig" slices one iova range - the best a batch can get - "scatter" takes an iova per object
# from the allocator, which is what churn does.
#
# Env: DIAG_ICD (default ../out/diag-bo), PROBE (default ../build/a740-mem-alloc-cost),
#      SIZES (default "4" - the probe's own size-class selector, kept small so the host workload
#      is one allocation; the bench's object sizes, 16 KiB and 64 KiB, come from the diagnostic
#      code, not from the probe).
set -euo pipefail

repo="$(cd "$(dirname "$0")/.." && pwd)"
diag="${DIAG_ICD:-$repo/../out/diag-bo/freedreno_icd.hostout.json}"
probe="${PROBE:-$repo/../build/a740-mem-alloc-cost}"
sizes="${SIZES:-4}"

[[ -f "$diag" && -x "$probe" ]] || { echo "diag ICD or probe missing: $diag $probe" >&2; exit 1; }

for mode in 1 scatter; do
    taskset -c 3 env VK_DRIVER_FILES="$diag" BO_CENSUS_BATCH="$mode" \
        MAC_ITERS=1 MAC_SIZES="$sizes" "$probe" 2>&1 >/dev/null
done | grep "^bind-bench:"

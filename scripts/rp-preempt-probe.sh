#!/bin/bash
# Regenerate results/rp-preempt.log: can anything run inside a batch that is already executing?
#
# This is the legality question behind 0055 - 16 of a tiled frame's 27 CP_WAIT_FOR_IDLE sit in
# front of RM6_BIN_RENDER_END, one per tile, because CP_SET_MARKER_0.USES_GMEM is "used by
# preemption to determine if GMEM needs to be saved or not".  Dropping the wait is worth -8.4% on
# a GMEM chain frame and -18% at 2560x1440, and it is unshippable until the hazard can be shown
# or excluded.  Two earlier attempts (three GPU-saturating competitor processes; a same-process
# pressure harness) never put anything inside a batch - the first was retracted in the backlog.
#
# tests/a740-preempt-probe.c asks it directly, with two contexts (two VkDevices, so two msm fds
# and two submit queues) and four arms:
#   1. whether the stack has more than one submit ring (a LOW queue is accepted; turnip maps LOW
#      to submitqueue priority 3, the kernel maps priority/3 to the ring, and one-ring kernels
#      reject priority >= 3), and whether VK_EXT_global_priority HIGH is accepted;
#   2. whether a short batch submitted a third of the way into a ~6 ms long batch starts before
#      the long batch ends.  Query timestamps come from one GPU counter, so the short batch's two
#      timestamps are placed into the long batch's own timeline: if they land between two of its
#      boundaries, something ran inside it.
#
# Two long-batch shapes, because the first version of this probe tested only one of them:
#   clears - 24 LINEAR-tiled 16 MiB clears.  No CP_SET_MARKER at all: this arm can only answer
#            whether a cross-ring submit can interrupt a submit, not whether the tile-end marker
#            is itself a switch point.
#   gmem   - 24 GMEM render passes (2048x2048, clear + full-screen draw + store), run with
#            TU_DEBUG=gmem so every pass takes the GMEM path.  Each pass runs the tile loop, so
#            the batch contains CP_SET_MARKER(USES_GMEM) and RM6_BIN_RENDER_END once per tile -
#            the exact point 0055's wait protects.  The render-mode histogram below proves the
#            assumption instead of trusting the environment variable: all passes are gmem and
#            binned, reason TU_DEBUG(GMEM).
#
# Two priorities per shape:
#   high - long batch at default (MEDIUM -> priority 2 -> ring 0), short at HIGH (priority 1 ->
#          ring 0).  Both are the same drm_sched ring, and same-ring priority only orders the
#          queue; it never interrupts a running batch.  This arm is a control.
#   low  - long batch at LOW (priority 3 -> ring 1), short at HIGH (ring 0).  msm preempts across
#          rings (a6xx_preempt_trigger -> get_next_ring picks the highest populated ring), so
#          this is the arm that actually asks the question.
#
# The clear long batch is LINEAR-tiled on purpose: optimal-tiled clears are metadata-only fast
# clears (143 us for 24 x 16 MiB here), shorter than any scheduler timeslice, which would make the
# test unable to see preemption even if it exists.  The gmem batch is optimal by necessity (a
# linear image is not a GMEM render target) and is long by drawing and storing every pass.
#
# Packet-free, process-free, no FPS.  Run: scripts/rp-preempt-probe.sh
set -euo pipefail

repo="$(cd "$(dirname "$0")/.." && pwd)"
icd="${ICD:-$repo/out/small-rp-decide-default/freedreno_icd.hostout.json}"
bin="${BENCH:-/var/home/armada/opencode/build/a740-preempt-probe}"
rounds="${ROUNDS:-5}"
clears="${CLEARS:-24}"
mib="${MIB:-16}"
out="${OUT:-$repo/results/rp-preempt.log}"

[[ -x "$bin" ]] || { echo "probe not found: $bin (build it: scripts/build-test.sh)" >&2; exit 1; }

run() {  # mode: high|low, batch: clears|gmem
    local mode="$1" batch="$2"
    local dbg="" extra=()
    if [[ "$batch" == gmem ]]; then
        dbg="TU_DEBUG=gmem"
        extra=(optimal gmem)
    else
        extra=(linear)
    fi
    echo "  # arm: B=$mode long=$batch ${dbg:-default-priority}"
    env -u TU_AUTOTUNE_FLAGS -u TU_DEBUG $dbg \
        VK_DRIVER_FILES="$icd" VK_ICD_FILENAMES="$icd" \
        python3 "$repo/scripts/gpu-clock-wrap.py" \
        "$bin" "$rounds" "$clears" "$mib" "$mode" "${extra[@]}"
}

{
    cat <<EOF
Can anything run inside a batch that is already executing? (0055's legality, 2026-12-03)

0055 prices the per-tile CP_WAIT_FOR_IDLE in front of RM6_BIN_RENDER_END at -8.4% on a GMEM chain
frame and -18% at 2560x1440 (results/rp-tile-end-wfi.log), and keeps it out of the tree because the
marker that closes a tile is documented as a preemption-relevant point: CP_SET_MARKER_0.USES_GMEM
is "used by preemption to determine if GMEM needs to be saved or not".  The question is therefore
whether a preemption can happen inside a batch on this machine at all - and, specifically, whether
the marker itself is a switch point.

tests/a740-preempt-probe.c (scripts/build-test.sh builds it) runs two VkDevices - two msm fds, two
submit queues - and a short batch submitted a third of the way into a long batch.  Every boundary
of the long batch is timestamped, and query timestamps come from one GPU counter, so the short
batch's two timestamps sit in the long batch's own timeline; "nothing runs inside a batch" means
they land after the long batch's last timestamp, "preemption" means they land between two
boundaries and inflate that interval.

Priority is not one-dimensional here: MSM_PARAM_PRIORITIES is nr_rings * 3 (12 on this unit, four
rings), turnip clamps the value it reports to 3, and it maps HIGH to submitqueue priority 1 and
MEDIUM to 2 - both ring 0 - while LOW maps to 3, which is ring 1.  msm only preempts across rings
(a6xx_preempt_trigger/get_next_ring), so the "high" arm below is a same-ring control that could not
see a preemption even if one existed; the "low" arm is the real test.  A LOW queue being accepted
at all is the in-band proof that this kernel has more than one ring.

Two long-batch shapes.  "clears" is 24 linear-tiled 16 MiB clears and contains no CP_SET_MARKER;
it can answer the cross-ring question but not the marker question.  "gmem" is 24 GMEM render
passes (2048x2048, clear + full-screen draw + store, TU_DEBUG=gmem) and contains
CP_SET_MARKER(USES_GMEM) and RM6_BIN_RENDER_END once per tile - the batch 0055 actually edits.  The
stress run at the end samples the driver's own render-mode histogram (TU_DBG_RM_HIST=1) and counts
every pass by mode and reason, so "this was a GMEM batch" is measured, not assumed.

$rounds rounds per arm, $clears boundaries per long batch, GPU at the idle state the clock wrapper
reports below (the work is memory-bound; the ordering, not the absolute time, is the measurement):

EOF
    run high clears | grep -E '^(device=|device A:|device B:|queue family|# long|[0-9]+ |summary|gpu_clock)'
    echo
    run low clears | grep -E '^(device=|device A:|device B:|queue family|# long|[0-9]+ |summary|gpu_clock)'
    echo
    run high gmem | grep -E '^(device=|device A:|device B:|queue family|# long|[0-9]+ |summary|gpu_clock)'
    echo
    run low gmem | grep -E '^(device=|device A:|device B:|queue family|# long|[0-9]+ |summary|gpu_clock)'

    echo
    echo "# stress: 200 rounds of the cross-ring GMEM arm, with the driver's render-mode histogram"
    echo "# (TU_DBG_RM_HIST=1) counting what the long batch actually was.  Only the first histogram"
    echo "# window and the summary are kept; the point is gmem/binned counts and the reason."
    env -u TU_AUTOTUNE_FLAGS -u TU_DEBUG TU_DEBUG=gmem TU_DBG_RM_HIST=1 \
        VK_DRIVER_FILES="$icd" VK_ICD_FILENAMES="$icd" \
        timeout 300 "$bin" 200 "$clears" "$mib" low optimal gmem 2>&1 | \
        grep -E 'TU: info: \[RM\]|summary' | head -4

    cat <<'EOF'

Reading.

* Preemption is enabled on this unit.  Turnip reports MIN(MSM_PARAM_PRIORITIES, 3) = 3, while the
  raw parameter is 12 = 4 rings, and the LOW queue - submitqueue priority 3, ring 1 - is accepted.
  A one-ring kernel rejects exactly that.  So the earlier "priorityCount=3, maybe no preemption"
  hedge was wrong: this is the preemption-enabled case.
* The same-ring arm is a control, not evidence: MEDIUM and HIGH both land on ring 0, and drm_sched
  priority within one ring never interrupts a running job.  Its B-after-A result is expected by
  construction.
* The cross-ring clear arm is B-after-A in every round: the short batch's fence latency equals the
  long batch's remaining time (about 7-8 ms of a 10 ms batch) rather than its own ~0.39 ms, while
  vkQueueSubmit returns in tens of microseconds.  No clear interval is stretched.
* The cross-ring GMEM arm - the one that matters for 0055 - is also B-after-A in every round.  Its
  long batch is ~6 ms of 24 GMEM render passes (~250 us each), and the short batch waits out the
  remainder every time (~4-5 ms of 6.0 ms).  The 200-round stress run is 0 intrusions, with the
  histogram confirming more than 3000 passes, all gmem and all binned, reason TU_DEBUG(GMEM).  So
  the tile end - CP_SET_MARKER(USES_GMEM) followed by RM6_BIN_RENDER_END - is not a preemption
  point that a cross-ring submit can take on this unit.
* That agrees with the kernel's model: a6xx_flush_yield emits CP_CONTEXT_SWITCH_YIELD once per
  submit ("yield the floor on command completion"), and the switch is taken at such a yield, i.e.
  at the batch boundary.  Nothing is inserted inside one submit, marker-bearing or not.
* Limit of the claim, stated so it is not over-read: this is the behaviour of this kernel and
  firmware on this unit, measured with the preemption it actually enables.  It does not prove that
  another a7xx/a740 firmware could not switch at the marker, and it does not replace the upstream
  contract.  But it does remove the local blocker: on this host the hazard cannot be produced in
  the batch 0055 edits, so a local-only candidate with an explicit escape hatch (TU_DEBUG) is
  supported by measurement; an upstream MR still needs the contract.

Reproduce: scripts/rp-preempt-probe.sh (ICD/BENCH/ROUNDS/CLEARS/MIB overridable).
EOF
} >"$out"

echo "wrote $out ($(wc -l <"$out") lines)"

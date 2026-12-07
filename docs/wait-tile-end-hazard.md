When is it dangerous to remove the per-tile wait before RM6_BIN_RENDER_END?

2026-12-07.  Written for 0061, but it is the general decision rule: it says which fact has to
hold for the removal to be safe, which component owns that fact, and how to check it on a new
backend or a new kernel.

1. What the wait is for (provenance, not inference)
---------------------------------------------------
The wait and the marker were added in one hunk by b6432a6c66e (MR 30544, 2022-12-01):

  Add USES_GMEM flag to indicate that GMEM is in use, so that preemption can know it needs
  save and restore GMEM contents.  The missing BIN_RENDER_END markers are also added, their
  purpose is to clear the USES_GMEM flag once GMEM is no longer in use.

So the pair means: "GMEM is live from here", ... "GMEM is free from here", and the wait makes
sure the tile's stores have landed before the flag says "free".  There is exactly one opener and
one closer in the driver (checked by grep over src/freedreno/vulkan):

  tu_cmd_buffer.cc:1663  RM6_BIN_RENDER_START, uses_gmem = true   (opens, once per tile)
  tu_cmd_buffer.cc:2261  RM6_BIN_RESOLVE,      uses_gmem = true   (re-asserts inside the window)
  tu_cmd_buffer.cc:3944  RM6_BIN_END_OF_DRAWS, uses_gmem = true   (re-asserts, just before stores)
  tu_cmd_buffer.cc:3996  RM6_BIN_RENDER_END                       (closes, unconditional)

Turnip never writes CP_CONTEXT_SWITCH_YIELD and never writes CP_CONTEXT_SWITCH_CNTL; both are
the kernel's (grep over src/freedreno: only register definitions and a qrisc doc mention them).

2. The hazard, in one sentence
------------------------------
GMEM or its in-flight stores are lost, and the next context bins into memory that still belongs
to the previous context's tile.

That needs all three of:

  D1  the kernel can request a switch at a point inside the GMEM-live window;
  D2  the hardware honours that request there instead of deferring (or drains the stores);
  D3  the switch does not preserve GMEM (SKIP_SAVE_RESTORE, or save/restore disabled).

The wait is what makes the last event of a tile (its stores) retire before the first two
conditions can ever meet: without it, the CP can reach a switch point while the 3D pipe is
still writing the tile out.

3. Who owns each condition
--------------------------
  D1  kernel: the LEVEL field of CP_CONTEXT_SWITCH_CNTL, i.e. the preemption granularity, and
      where the kernel puts its yield packets / write to CNTL.  Userspace cannot see it.
  D2  hardware: not observable from userspace, and not needed to decide the driver's behaviour.
  D3  kernel: USES_GMEM | SKIP_SAVE_RESTORE in a6xx_preempt_init() (a6xx_preempt.c:377-379,
      "TODO: make this configurable?"), plus RB_CONTEXT_SWITCH_GMEM_SAVE_RESTORE_ENABLE
      (a6xx_preempt.c:160).  Setting both fields for every chip with more than one ring, on
      a6xx, a7xx and a8xx alike (a8xx_gpu_funcs.init is a6xx_gpu_init).

Only D1 can vary without the driver noticing, and only D1 decides whether the window is
reachable at all.

4. Why msm is safe today: the granularity, not the chip
-------------------------------------------------------
The a7xx preemption series says what LEVEL 1 is (e7ae83da4a, 2024-10-03):

  A6XX hardware as such supports multiple levels of preemption granularities, ranging from
  coarse grained (ringbuffer level) to a more fine grained such as draw-call level or a bin
  boundary level preemption.  This patch enables the basic preemption level, with more fine
  grained preemption support to follow.

msm sets preempt_level = 1 (a6xx_preempt.c:377), the ringbuffer level, for every generation.
The switch points that follow from it are all outside the window:

  - the yield packet is appended to the submit's tail (a6xx_flush_yield, a6xx_gpu.c:199-217,
    called at :632 and :896), i.e. after the batch, not inside a binned pass;
  - the kernel triggers from that submit path (a6xx_gpu.c:632-638) and again when the retire
    interrupt arrives (CP_CACHE_FLUSH_TS, a6xx_gpu.c:1949-1952);
  - a completed switch is followed by another trigger to not lose a higher-priority ring
    (a6xx_preempt_irq, a6xx_preempt.c:110-127) - still at those same points.

Measured on A740 with msm 7.2.6: 5 s idle emits no drm_msm_gpu:msm_gpu_preemption_trigger, one
probe run emits one, and it never lands inside a binned batch - 0 intrusions in 8 runs over
batches of 8 and 24 passes, with the short batch starting after the long batch's last pass
(results/rp-tile-end-0061-trace.log).

Therefore, on msm, D1 is false for every ring count: with one ring nothing can switch, with
four rings the switch points are at submit boundaries.  Both values of has_preemption are safe,
and the wait is removable on all of them - which is what the preempt_info_known field expresses.

5. What would make it dangerous
-------------------------------
  a) a kernel that enables a finer level: bin-boundary or draw-call preemption would put a
     switch point inside the window, which is exactly what the wait was added to cover;
  b) an out-of-tree or vendor kernel that sets skip_save_restore = 0 and enables GMEM
     save/restore: safe only if that path is correct (a8xx had a preempt_record_size fault of
     its own while saving GMEM, so "the kernel saves it" is not self-evidently safe);
  c) a driver path that closes the window early, or clears the flag before the last store.
     Today the closer is unconditional and last in the tile (tu_cmd_buffer.cc:3996); any new
     exit path out of tu6_render_tile() has to preserve that.

None of these is visible from userspace.  That is the residual risk of the removal: it trusts
the kernel's level for as long as the kernel keeps it at ringbuffer granularity.

6. What the measurement does and does not cover
-----------------------------------------------
It covers: switches do happen (idle control 0, run 1), they do not land inside a binned batch,
and the store->load pixel gate passes with the wait removed, in GMEM and SYSMEM.

It does not cover: a switch taken between the last store packet of a tile and its retirement.
At ringbuffer granularity that interval exists only at the batch's own end, and the trace shows
the observed switch there produced no pixel damage in the gate; it is one event per run, not a
stress.  On a backend that can switch mid-batch the same measurement would be meaningless,
because the event we look for is exactly the one this kernel cannot produce.

7. How to classify a new backend or kernel
------------------------------------------
Ask, in this order:

  1. What granularity does it request, and where are the switch points?  If any of them can be
     reached while CP_SET_MARKER(USES_GMEM) is set, the wait is load-bearing.
  2. Does it preserve GMEM on a switch?  skip_save_restore = 1 means it does not, and then
     (1) must be false.
  3. Can userspace see the answer?  Today no MSM param exposes the level (grep of
     include/drm-uapi/msm_drm.h: only MSM_SUBMITQUEUE_ALLOW_PREEMPT), so a backend that cannot
     state it gets the wait: that is the kgsl case and the reason the condition is positive.
  4. Stress, if (1) or (2) is doubtful: many tiles (short windows), a high-priority competing
     submitqueue, pixel comparison of the binned chain against the same chain with
     TU_DEBUG=wait_tile_end, and the tracepoint count per run.  A negative result at ringbuffer
     granularity proves nothing about bin granularity, so the stress must be repeated if the
     kernel ever changes level.

8. Consequence for 0061
-----------------------
Remove the wait where the backend reports that it asked the kernel (msm, virtio), keep it where
it did not (kgsl).  On msm this is justified by D1 being false at ringbuffer granularity, not by
the chip and not by measuring one board: the same answer holds for one ring and for four.

If the kernel ever enables bin or draw-call preemption, this decision has to be revisited.  The
only durable fix is a UAPI that states the granularity, e.g. MSM_PARAM_PREEMPT_GRANULARITY; until
then TU_DEBUG=wait_tile_end is the operator's way back, and the preemption probe belongs in the
release gate so a change in kernel policy is noticed on the next device run.

Generated-by: LLM

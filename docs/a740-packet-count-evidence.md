Packet-level confirmation for 0020, 0022 and 0024 (A740, 2026-11-30)
======================================================================

Method
------

RD command-stream dumps were captured from the existing probes with:

  FD_RD_DUMP=enable
  FD_RD_DUMP_PATH=/tmp/opencode/rd-<case>
  FD_RD_DUMP_TESTNAME=<base|cand>

The driver writes one .rd stream per submit (gzip-compressed internally).  They were decoded with:

  RNN_PATH=/tmp/opencode/mesa27-a740-opt/src/freedreno/registers \
    /tmp/opencode/mesa27-a740-opt/build-a740/src/freedreno/decode/cffdump \
    --no-color --no-pager /tmp/opencode/rd-<case>/*.rd

cffdump was built in the podman Mesa worktree with
`meson configure build-a740 -Dtools=freedreno` and
`ninja -C build-a740 -j2 src/freedreno/decode/cffdump`.
The small .rd streams are copied to `results/rd/` next to this summary.

Counts are actual register writes (`write NAME`), events (`event NAME`) or
opcodes (`opcode: NAME`) in the decoded command streams for the whole probe
process.  cffdump's register-state annotations are excluded.  Event names are
the A7xx register-database names: FD_CACHE_INVALIDATE decodes as
CACHE_INVALIDATE7 and FD_CCU_CLEAN_BLIT_CACHE as CCU_RESOLVE_CLEAN.  Raw .rd
streams are regenerated from `results/raw/` and are not committed.

0020: clear-attachments probe, TU_DEBUG=gmem,unaligned_store
------------------------------------------------------------

Driver                    CACHE_INVALIDATE7  CCU_RESOLVE_CLEAN  CP_WAIT_FOR_IDLE
out/clearcs-0019/         13                 14                 31
out/storesync-0020/        8                  9                 26

Delta: -5 of each packet.  The probe has five slow-path GMEM store calls
(two RGBA8 attachments, three multiview layers, and depth+stencil); 0020
emits the sync triplet once per store call instead of once per layer.

0022: unaligned-i2b probe
------------------------

Driver                    CP_BLIT
out/clearids-0021/        514
out/unaligned-i2b-0022/   259

Delta: -255 CP_BLIT packets.  The probe's 256-row unaligned-VA copy, which
previously used one blit per row, is now one multi-row blit.

Both probes still report 0 mismatches in these exact runs.  This is command
stream evidence only; no FPS claim is made.

0024: clear-attachments probe, TU_DEBUG=gmem,unaligned_store
------------------------------------------------------------

Driver                       CACHE_INVALIDATE7  CCU_RESOLVE_CLEAN  CP_WAIT_FOR_IDLE
out/secondary-dirty-0023/     8                  9                 26
out/storebatch-0024/          7                  8                 25

Delta: -1 of each packet over the whole probe.  The reduction comes from the
two-RGBA8-attachment case, where the per-attachment sync becomes one sync for
the batch.  The multiview case has one store, and the D32S8 case keeps its
conditional per-store sync, so neither changes.  The probe reports 0
mismatches on both drivers.

The driver was rebuilt after adding the GMEM->GMEM resolve guard and rerun;
the counts and probe result above are from that rebuilt artifact.

0025: clear-attachments probe, TU_DEBUG=gmem,unaligned_store
------------------------------------------------------------

Counter                       0024 candidate  0025 candidate
----------------------------  --------------  --------------
CACHE_INVALIDATE7             7               7
CCU_RESOLVE_CLEAN             8               8
CP_WAIT_FOR_IDLE              25              25
CP_BLIT                       22              22
RB_RESOLVE_CLEAR_COLOR_DW0    24              24
RB_RESOLVE_OPERATION          30              30
RB_RESOLVE_SYSTEM_BUFFER_INFO 34              34
CCU_RESOLVE                   42              42

0025 only moves CPU-side resolve-ID/format/mask computation out of the loops,
so unchanged packet counts are the expected result. The probe reports 0
mismatches on both drivers.

0026: clear-attachments probe, TU_DEBUG=gmem,unaligned_store
------------------------------------------------------------

Counter                        0025 candidate  0026 candidate
-----------------------------  --------------  --------------
CACHE_INVALIDATE7              7               7
CCU_RESOLVE_CLEAN              8               8
CP_WAIT_FOR_IDLE               25              25
CP_BLIT                        22              22
RB_RESOLVE_CLEAR_COLOR_DW0     24              16
RB_RESOLVE_OPERATION           30              22
RB_RESOLVE_CNTL_0              30              22
RB_RESOLVE_GMEM_BUFFER_INFO    28              20
RB_RESOLVE_SYSTEM_BUFFER_INFO  34              34
CCU_RESOLVE                    42              42

The setup packets drop for single-plane multiview layers; per-layer image
refs, GMEM bases and CCU_RESOLVE events are unchanged. D32S8 setup stays
per layer. Both probes report 0 mismatches.

0033: clear-attachments probe, TU_DEBUG=gmem,unaligned_store
------------------------------------------------------------

Counter                          base   D32S8 hoist
-----------------------------  ------  ------------
RB_RESOLVE_GMEM_BUFFER_INFO        20            17
RB_RESOLVE_CNTL_0                  22            19
RB_RESOLVE_CLEAR_COLOR_DW0         16            16
RB_RESOLVE_OPERATION               22            22
RB_RESOLVE_SYSTEM_BUFFER_INFO      34            34
CCU_RESOLVE                        42            42

The D32S8 hoist removes only the plane-invariant GMEM buffer info and CNTL_0
writes.  The per-plane clear color/operation and per-layer system-buffer/CCU
work are unchanged, and the probe still reports 0 mismatches.

0034: staged-copy batch probe, GRID=8 WARMUP=0 ITERS=1
------------------------------------------------------

Counter                  base   staged batch
---------------------  ------  -------------
CP_BLIT                  2820           2820
CCU_CLEAN_COLOR          1435             49
CCU_INVALIDATE_COLOR     1432             46
CACHE_INVALIDATE7        1436             50
CP_WAIT_FOR_IDLE         1462             76

The blit count is unchanged.  The clean/invalidate/cache/WFI chain is emitted
once per copy command instead of once per region, with byte-exact readback in
the same probe.  Raw decoded streams are not committed; the extracted counts
and hashes are in `results/rd-0033-0034-counts.log`.

0036: copy-buffer region probe, REGIONS=16 REGION_SIZE=4096 OFFSET=0
--------------------------------------------------------------------

Counter                  base   setup hoist
---------------------  ------  ------------
RB_A2D_PIXEL_CNTL          16             1
RB_A2D_BLT_CNTL            16             1
GRAS_A2D_BLT_CNTL          16             1
TPL1_A2D_BLT_CNTL          16             1
SP_A2D_OUTPUT_INFO         16             1
CP_BLIT                    16            16
CCU_CLEAN_COLOR             1             1
CCU_INVALIDATE_COLOR        1             1
CACHE_INVALIDATE7           1             1
CP_WAIT_FOR_IDLE            2             2

The common block size is already computed once for the whole command, so the
five A2D setup writes move out of the region loop.  The blit and cache/WFI
counts are unchanged; byte-exact readback passes on both drivers.  Extracted
counts and hashes are in `results/rd-0036-counts.log`.

0037: buffer<->image region probe, REGIONS=16 UNALIGNED=0
--------------------------------------------------------

Counter                  base   setup hoist
---------------------  ------  ------------
RB_A2D_PIXEL_CNTL          32             2
RB_A2D_BLT_CNTL            32             2
GRAS_A2D_BLT_CNTL          32             2
TPL1_A2D_BLT_CNTL          48            18
SP_A2D_OUTPUT_INFO         32             2
CP_BLIT                    32            32
CCU_CLEAN_COLOR            17             2
CCU_INVALIDATE_COLOR        2             2
CACHE_INVALIDATE7           2             2
CP_WAIT_FOR_IDLE           18             3

The four common setup registers and SP_A2D_OUTPUT_INFO drop from one write per
region per direction to one write per direction.  TPL1_A2D_BLT_CNTL keeps its
16 per-image-to-buffer destination-buffer writes, hence 48 -> 18.  CP_BLIT and
the invalidate/cache counters are unchanged.  UNALIGNED=1 reports the same
counts and byte-exact readback.  Extracted counts and hashes are in
`results/rd-0037-counts.log`.

0038: query reset probe, QUERIES=16 (reset submit only)
------------------------------------------------------

Counter                       base   coalesced
--------------------------  ------  ----------
CP_MEM_WRITE total              32          16
CP_MEM_WRITE 5 dwords            32           0
CP_MEM_WRITE 7 dwords             0          16

The timestamp write submit is unchanged at 16 x 5-dword CP_MEM_WRITE on both
drivers.  The reset submit replaces two 4-data-dword packets per query with one
8-data-dword packet.  cffdump includes the opcode, so the packet sizes are 5
and 7 dwords respectively.  Extracted counts and hashes are in
`results/rd-0038-counts.log`.

0039: LRZ slow-clear probe, TU_DEBUG=nolrzfc (clear submit only)
---------------------------------------------------------------

Counter                  base   setup hoist
---------------------  ------  ------------
RB_A2D_PIXEL_CNTL           3             2
RB_A2D_BLT_CNTL             3             2
GRAS_A2D_BLT_CNTL           3             2
TPL1_A2D_BLT_CNTL           3             2
SP_A2D_OUTPUT_INFO          3             2
RB_A2D_CLEAR_COLOR_DW0      3             2
RB_A2D_DEST_BUFFER_INFO     4             4
CP_BLIT                     4             4
CCU_CLEAN_COLOR             3             3
CCU_INVALIDATE_COLOR        2             2
CACHE_INVALIDATE7           2             2
CP_WAIT_FOR_IDLE            5             5

The clear submit has one non-LRZ A2D setup for the depth image clear and two
LRZ setups on A740.  Hoisting the shared state removes one of the three setup
blocks.  The four destination-buffer writes and four CP_BLITs remain because
both LRZ buffers are still cleared.  Extracted counts and hashes are in
`results/rd-0039-counts.log`.

0040: image-copy region probe, 16 regions (image-copy submit only)
----------------------------------------------------------------

Counter                  base   setup hoist
---------------------  ------  ------------
RB_A2D_PIXEL_CNTL          16             1
RB_A2D_BLT_CNTL            16             1
GRAS_A2D_BLT_CNTL          16             1
TPL1_A2D_BLT_CNTL          16             1
SP_A2D_OUTPUT_INFO         16             1
CP_BLIT                    16            16
CCU_CLEAN_COLOR             2             2
CCU_INVALIDATE_COLOR        1             1
CACHE_INVALIDATE7           2             2
CP_WAIT_FOR_IDLE            3             3

The five shared setup registers drop from one write per region to one write
for the command.  CP_BLIT remains per region; no flush state was hoisted.
Extracted counts and hashes are in `results/rd-0040-counts.log`.

0041: blit region probe, 16 regions (blit submit only)
-----------------------------------------------------

Counter                  base   setup hoist
---------------------  ------  ------------
RB_A2D_PIXEL_CNTL          16             1
RB_A2D_BLT_CNTL            16             1
GRAS_A2D_BLT_CNTL          16             1
TPL1_A2D_BLT_CNTL          16             1
SP_A2D_OUTPUT_INFO         16             1
GRAS_A2D_DEST_TL           16            16
GRAS_A2D_SRC_XMIN          16            16
CP_BLIT                    16            16
CCU_CLEAN_COLOR             2             2
CCU_INVALIDATE_COLOR        1             1
CACHE_INVALIDATE7           2             2
CP_WAIT_FOR_IDLE            3             3

The five shared setup registers drop from one write per region to one write
for the command.  Coordinates and CP_BLIT remain per region; the cache and WFI
counters are unchanged.  Extracted counts and hashes are in
`results/rd-0041-counts.log`.

0042: slow GMEM store probe, 4 layers (render-pass submit only)
--------------------------------------------------------------

Counter                  base   setup hoist
---------------------  ------  ------------
RB_A2D_PIXEL_CNTL           4             1
RB_A2D_BLT_CNTL             4             1
GRAS_A2D_BLT_CNTL           4             1
TPL1_A2D_BLT_CNTL           4             1
SP_A2D_OUTPUT_INFO          4             1
TPL1_A2D_SRC_TEXTURE_INFO   4             1
RB_A2D_DEST_BUFFER_INFO     4             4
CP_BLIT                     4             4
CCU_CLEAN_COLOR             6             6
CCU_INVALIDATE_COLOR        2             2
CACHE_INVALIDATE7           3             3
CP_WAIT_FOR_IDLE            9             9

Six invariant setup registers drop from one write per layer to one write for
the plane.  The per-layer source base is now its own packet instead of being
folded into the INFO/SIZE/PITCH packet, but the same four bases are written in
both streams.  Extracted counts and hashes are in `results/rd-0042-counts.log`.

0043: slow GMEM store probe, 4 layers (render-pass submit only)
--------------------------------------------------------------

Counter                  base   clean hoist
---------------------  ------  ------------
RB_A2D_PIXEL_CNTL           4             4
SP_A2D_OUTPUT_INFO          4             4
TPL1_A2D_SRC_TEXTURE_INFO   4             4
RB_A2D_DEST_BUFFER_INFO     4             4
CP_BLIT                     4             4
CCU_CLEAN_COLOR             6             3
CCU_INVALIDATE_COLOR        2             2
CACHE_INVALIDATE7           3             3
CP_WAIT_FOR_IDLE            9             9

Four per-layer store CCU cleans become one deferred clean; the other two
events come from the load/clear path.  Extracted counts and hashes are in
`results/rd-0043-counts.log`.

0045: generic image clear probe, 8 ranges (clear submit only)
--------------------------------------------------------------

Counter                       base    setup hoist
--------------------------  ------  -------------
RB_CLEAR_TARGET                  9              2
RB_RESOLVE_CNTL_0                8              1
RB_RESOLVE_OPERATION             8              8
RB_RESOLVE_CLEAR_COLOR_DW0       8              8
RB_RESOLVE_CNTL_1                8              8
CCU_RESOLVE                      9              9
CCU_END_RESOLVE_GROUP            1              1

The extra RB_CLEAR_TARGET write is emitted by the cache flush outside the
clear loop.  Extracted counts and hashes are in `results/rd-0045-counts.log`.

0046: generic depth/stencil image clear probe, 8 ranges (clear submit only)
---------------------------------------------------------------------------

Counter                       base    setup hoist
--------------------------  ------  -------------
RB_CLEAR_TARGET                  9              2
RB_RESOLVE_CNTL_0                8              1
RB_RESOLVE_OPERATION             8              8
RB_RESOLVE_CLEAR_COLOR_DW0       8              8
RB_RESOLVE_CNTL_1                8              8
CCU_RESOLVE                      9              9
CCU_END_RESOLVE_GROUP            1              1

The extra RB_CLEAR_TARGET write is emitted by the cache flush outside the
clear loop.  Extracted counts and hashes are in `results/rd-0046-counts.log`.

0047: combined generic color+depth/stencil clear probe, 8 ranges
----------------------------------------------------------------

Counter                       base    setup hoist
--------------------------  ------  -------------
RB_CLEAR_TARGET                  9              2
RB_RESOLVE_CNTL_0                8              1
RB_RESOLVE_OPERATION             8              8
RB_RESOLVE_CLEAR_COLOR_DW0       8              8
RB_RESOLVE_CNTL_1                8              8
CCU_RESOLVE                      9              9
CCU_END_RESOLVE_GROUP            1              1

Same reduction in both `vkCmdClearColorImage` and `vkCmdClearDepthStencilImage`
clear submits.  Extracted counts and hashes are in `results/rd-0047-counts.log`.

0048: four-layer 4x MSAA slow GMEM store probe, whole stream
------------------------------------------------------------

Counter                          base    setup hoist
-----------------------------  ------  -------------
CACHE_INVALIDATE7                   7              4
CP_WAIT_FOR_IDLE                   13             10
CP_REG_TO_SCRATCH                   8              2
CP_SCRATCH_TO_REG                  12              3
RB_CNTL                             5              2
GRAS_SC_BIN_CNTL                    5              2
RB_BUFFER_CNTL                      6              3
CCU_CLEAN_COLOR                     8              5
RB_MRT[0].BUF_INFO                  4              4
RB_MRT[0].CONTROL                   4              1
SP_PS_MRT[0].REG                    4              1
RB_PS_MRT_CNTL                      4              1
GRAS_LRZ_MRT_BUFFER_INFO_0          4              4
CP_DRAW_INDX_OFFSET                 4              4

Four per-layer setup/teardown sequences become one setup and one teardown.
Destination MRT buffer info, LRZ MRT buffer info, source texture writes and
CP_DRAW_INDX_OFFSET stay per layer.  Extracted counts and hashes are in
`results/rd-0048-counts.log`.

All counts here are command-stream evidence only; no FPS claim is made.

Per-tile CP_SET_DRAW_STATE: what the reload is worth in the stream (A740, 2026-12-04)
=====================================================================================

One library, four environment arms, so the dword counts are directly comparable:
`scripts/rp-drawstate-arm-census.sh` with
`TU_DEBUG=price_draw_state` (one reload more per tile),
`TU_DEBUG=hoist_draw_state` (the reload once per pass, before the tile loop) and
`TU_DEBUG=hoist_draw_state_first` (the reload inside the first tile's render
region, skipped in every later tile).  Decoded steady-state frame, 1600x900,
`TU_AUTOTUNE_ALGO=prefer_gmem`, dumps in `results/raw/rp-bench/cs-census/ds062d/`:

  arm            dwords  SET_DRAW_STATE  share  groups  state KiB  tiles
  hoist             7853            1183  15.1%     344       14.7     16
  hoist_first       7853            1183  15.1%     344       14.7     16
  off              10766            2366  22.0%     734       34.7     16
  price            12438            3822  30.7%    1214       59.2     16

The reload is the `CP_SET_DRAW_STATE` packet with `3 * (TU_DRAW_STATE_COUNT - 2)`
= 91 payload dwords that the `TU_CMD_DIRTY_DRAW_STATE` branch of
`tu_emit_draw_state()` emits.  The frame runs 16 tiles over three GMEM passes, so
`off` holds 16 reloads (2 016 draw-state dwords inside `RM6_BIN_RENDER_START`),
`price` 32 (3 472), `hoist_first` 3 (833) and `hoist` none (560).  Full numbers,
the pixel-exactness gate (`RP_CHECK=1`) that shows both hoists change what is
drawn, and the gpu_ns measurement that prices one reload per tile at -0.0% are in
`results/rp-drawstate-hoist.log`.

Counts and structure only: the performance statement is in the results file, and
the lever is closed there, not here.

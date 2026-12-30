# A740 / Turnip Driver Optimization Backlog (non-DGC)

Date: 2026-11-29  
Scope: general Turnip (freedreno Vulkan) optimization opportunities for Adreno A740 / A7xx gen2, excluding `VK_EXT_device_generated_commands` / DGC implementation work.  
Baseline inspected: `/tmp/opencode/mesa27-a740-opt`, branch `a740-opt`, commit `1b007224a0a` ("armada: the local ship stack 0001-0014, on top of Mesa 27").  
Evidence labels: `[measured]` = artifact/measurement in workspace, `[code]` = verified in source, `[hypothesis]` = plausible but not measured.

## Goals

- Improve A740 driver performance, robustness, and capability coverage in general, not for one title.
- Prefer changes that can be measured with repeatable A/B runs and/or packet/counter deltas.
- Keep DGC separate. Do not mix DGC commits or debug instrumentation into this branch.

## Already Closed / Do Not Re-open

| Area | Status | Evidence | Why closed |
|---|---|---|---|
| Generic driver drirc/env knobs | `[measured]` closed | `turnip-patches/docs/archive/findings-2026-11-19.md` §6.1, §13, §15.7; `turnip-patches/results/series-*.txt` | softfloat off, FL 11_1, prefer_gmem, governor, autotune, `TU_MAX_DRAW_STATES`, inline-uniform preamble, gen3 props: ~0; `big_gmem` ~-12%; uncached-as-cache-coherent off ~-8%; `enable_tp_ubwc_flag_hint` caused artifacts. |
| RE4 memory-latency wall characterization | `[measured]` closed as diagnosis | `turnip-patches/docs/fdperf-a7xx.md` | UCHE 90% busy, 39% arbiter stall, ~220 ns UCHE→VBIF, DRAM read ~15.1 GB/s (~30% peak), texture reads 81% of DRAM reads. Not a pure bandwidth wall. |
| UBWC format coverage | `[measured/code]` mostly at HW ceiling | ship stack 0005/0010/0011/0012/0014; `tu_image.cc:396-468`, `:545+` | 44/72 vkd3d classes have UBWC, no class is linear. Remaining 28 blocked by HW/layout/real reinterpretation: BC/planar cut by `ubwc_possible`, R8 by `has_8bpp_ubwc=false` (memreq ceiling exists but content corrupted), 96-bit by `!util_is_power_of_two_or_zero(cpp)`. |
| Gen2 UBWC reinterpretation | `[measured]` closed | exp-1..5, exp-6, exp-10 in `patches/diag/README.md`, `docs/analysis.md` | Driver-side UBWC metadata reinterpretation on format change is not viable on gen2; MUTABLEEN tricks are harmful or ineffective. Narrower app-supplied format lists are the only remaining path. |
| A740 full-WFI reduction | `[diagnostic]` closed | `results/wfi-census.log`, `patches/diag/0027-wfi-census.patch`, `docs/a740-flush-copy-audit.md` §0027 | Packet-level census confirms one emitted WFI per reverse-wait request; the heavy `cmdbuf` WFIs are renderpass start/external dependencies and an explicit `ALL_COMMANDS` memory-read barrier. No safe narrow reduction exists without new evidence. |
| GMEM allocation algorithm | `[diagnostic]` closed for current workloads | `results/gmem-alloc-census.log`, `patches/diag/0028-gmem-alloc-census.patch` | The TODO mixed-cpp example is not reproduced by the deterministic workloads; all GMEM blocks are consumed and the clear bottleneck is the color allocations. Reopen only with a concrete mixed-cpp render pass showing unused blocks or higher achievable min-pixels. |
| DGC as general Teardown win | `[measured]` not applicable | `dgc/results/raw/teardown-patched-20261128-224234.log` | In that session: `DGCDBG: instance init` present, `CreateCommandSignature` count 0, `ExecuteIndirect` count 0. Teardown path there did not exercise DGC. |
| GEM object reuse cache in the Vulkan path | `[measured]` closed 2026-12-08 | `results/bo-cache-census.log`, `scripts/bo-census.sh`, `tests/a740-mem-alloc-cost.c`, `trees/diag-bo` | Two separate findings. (a) `fd_bo_cache` was never in this path and nothing turned it off: `grep -rc fd_bo src/freedreno/vulkan/` is 0 today and at 2021-06/2022-06/2023-06/2024-06/2025-06, and `git log -S bo_cache -- src/freedreno/vulkan` is empty; the allocation has always been one `msm_common_gem_new()` (2021: `tu_drm.c:288`, now `tu_knl_drm_msm.cc:683`). The recycler for the one place turnip needs one already exists and is commented: `tu_suballoc.h:29` `cached_bo`, "Optional BO cached for recycling as the next suballoc->bo, instead of having to allocate one". (b) A general cache would remove nothing measurable: over 1800 command-buffer lifecycles, 64 five-pass frames and 200 x 32 re-recorded buffers the churn is 0 objects per unit and `gem_close` is 0 in every row - the totals are warmup - while one pair costs 28.9-33.2 us at 16 KiB and 293.7 us at 1 MiB. Its price would be paid on the memory axis (a GEM object owns its pages) against the current `rss_kib=0` return inside `vkFreeMemory`. Where an object really is created, the cost is not the allocator: 3.5 us is `GEM_NEW`, 0.1 us the iova allocator, 0.8 us the name ioctl, and 24.1 us (85%) `tu_bo_init()`, which on this `has_vm_bind=1` kernel is the `MSM_VM_BIND_OP_MAP` bind. |
| Game fps as the surface for driver work | `[measured]` closed as an instrument | `results/game-re4-menu-line-vs-stock.log`, audit 12.30 | RE4 main menu, memory precondition satisfied (agent stopped, /tmp emptied, ~4.0 GiB MemAvailable at launch): the line vs the packaged Mesa 26.2.6 gives p25 25.72 vs 25.37 fps, inside a widest same-side spread of 0.46 fps, and the rows say why - `gpu_load` 97-99% at 680 MHz with `below_top` 0.0%, GPU 65-70 C. A driver that deleted all of its per-frame work would add no frames to a scene that occupies the whole top clock. Price driver work on the deterministic benches; expect a game delta only where the GPU is not saturated. **Corrected 2026-12-08**: the memory precondition of that series was not actually satisfied - the `clean` rounds of `results/raw/re4menu-line` are marked `clean (memory unproven: no-memory-data)`, and the 40-50 s window in a series that does carry a sampler shows 40-76 k pages of direct reclaim per round (`results/re4-lrz.log`). The conclusion survives (the GPU holds the top clock, so CPU-side wins cannot add frames there), but the instrument does not: use `WIN=90:160`, which is reclaim-free and 5.5x tighter. |
| L2 arbitration speed, bank skew, LRZ cost | `[measured]` closed 2026-12-08 | `docs/fdperf-a7xx.md` ("What the arbitration stall is against"), `results/re4-lrz.log`, `tools/fdperf/fdperf.cfg-arbiter`, `fdperf.cfg-banks`, `fdperf.cfg-lrz`, `scripts/fdperf-env-ab.sh` | Three separate dead ends, all measured on a740 in the RE4 menu with root. (a) Speeding the arbiters is not a driver action: the tree writes no arbitration, QoS or client-priority state at all (`RBBM_VBIF_CLIENT_QOS_CNTL`, `RBBM_GBIF_CLIENT_QOS_CNTL`, `UCHE_MODE_CNTL` are defined in `registers/adreno/a6xx.xml` and never written; the only `UCHE_*` writes are the static init values in `a740_raw_magic_regs`), and the block is clocked by the GPU clock, already at the top bin (`below_top` 0.0%). (b) Bank skew is not the cause: `UCHE_BANK_REQ0..7` split 12.4-12.6% each, max/min 1.01x, while UCHE is 89% busy and DRAM read is 15.1 GB/s of ~51 GB/s, so the IOVA layout / suballocator-packing line closes without a patch. (c) LRZ is neither a lever nor a cost: `TU_DEBUG=nolrz` takes primitives killed by LRZ from 45 654 per frame (3.1% of those that survive it) to exactly 0, and nothing else moves - L2 busy 89.0% on both sides, arbiter stall share 47.3% vs 46.9%, DRAM read 15.12 vs 15.08 GB/s (+/-0.4%), frames -0.02 fps p25 (-0.1%) against a 0.11 fps same-side floor. It also retires a number this table used to reason with: `LRZ_BUSY_CYCLES` is 507.3 vs 507.8 M/s with killing off, so "LRZ 82.6% busy" never meant work removed. |
| Per-pass samples-counter cost of the render-mode estimator | `[measured/code]` closed on the synthetic vehicles 2026-12-08 and on a native client 2026-12-09; the markup question closed with it | `results/rp-samples-skip-score.log`, `scripts/rp-samples-usefulness.py`, `tu_pass.cc` (`tu_render_pass_bandwidth_config`), `tu_autotune.cc:136` | The cost is priced: a decided pass carries a pair of `CP_EVENT_WRITE7` (24 to 26 packets per pass), +0.5% to +0.8% gpu_ns on a command buffer of 32 tiny passes and at most +312 ns of a 33.4 us single pass (`results/rp-mode-small-rp.log` sec. 6, `results/rp-cs-census-smallrp.log`), and with `algorithm::BANDWIDTH` the metric is enabled for every pass of every frame. Removing it where it cannot change the answer is provably safe: in the shipping arm the draw term cancels between the two sides and the coalesced credit only lowers the GMEM side, so the counter can move SYSMEM to GMEM and nothing else, and a pass already in GMEM without it stays there for any value it can read. The skip condition is `S > 1.1 G + TR`, i.e. `sysmem_bandwidth_per_pixel > 1.1 * gmem_bandwidth_per_pixel`, which `tu_render_pass_bandwidth_config` makes reachable only through a cleared-and-discarded attachment (it charges GMEM for load and store, sysmem only for clears and MSAA resolves). Over 880 decided passes of the map, tile-count and feature grids, 0 qualify and the maximum of the ratio is 0.909 = 1/1.1, with mixes 8:8, 0:8, 4:4 and 20:20: the vehicles never build a transient attachment, so this closes the vehicles, not the idea. Reopen against decisions from a real render pass, with the autotune-log diagnostic ICD (`trees/diag-autotune-log-p71`, branch `diag-autotune-log-p71`, `out/autotune-log-p71`). Also recorded: a rule that stopped sampling once a decision settled cannot be priced from the existing captures, which are seven decisions long and spend three of them on the blind frames. **2026-12-09 update; shipped in `27.0.0-devel-p74` on 2026-12-10: the other direction.** The counter is useless in a second, wider case that does not need a transient attachment: in the shipping arm the credit is `C = MIN2(2 * (mean_samples - pixels) * rmw_per_sample, D)` and `rmw_per_sample` is a pipeline property, charged by `tu_calc_bandwidth` only for a blended or logic-op-read attachment, so a pass whose recorded draws never read the destination has `C == 0` for every value the counter can return. `patches/0074-turnip-drop-the-samples-metric-when-no-draw-reads-destination.patch` drops `metric_flag::SAMPLES` for those passes (sticky per identity, and only with `GMEM_RMW_COALESCE` on, where `D` does not cancel). Priced: 2 fewer `CP_EVENT_WRITE7` per pass with every other packet and the whole per-draw register state identical across 8 of 8 submits, coverage 100% of a non-blending grid and 0% of the blended one, `-1.95%` gpu_ns on a five-pass frame at a pinned clock (outside the same-side spread, 8 of 8 rounds) against no resolvable delta at one pass per frame, CTS 953 cases unchanged. Re-measured on the shipped line against its parent (`out/p73` vs `out/p74`), the same `-1198 ns (-1.95%)`, CI `[-1302, -1042]`, 8 of 8 rounds, and a census across the two builds gives `CP_EVENT_WRITE7` 70 -> 60 with no other class moving: `results/samples-skip-rmw.log`, `results/test-p74-ship.log`. **2026-12-30: the frame-time price no longer holds on the shipped line.** Re-measured on `out/p85` against itself with `TU_DEBUG=no_samples_skip` as the only difference, at this patch's own cell (shape 0, d8, 320x256, five passes, clock pinned, `scripts/clock-matched-ab.py`): 8 rounds paired median **+52 ns (+0.09%)**, CI `[-52, +157]`, 3 of 8 rounds; 10 rounds paired median **-52 ns (-0.09%)**, 5 of 10; same-side spread 287 ns. The `-1.95%` of the p71/p74 lines is not there, and it is not that the cell got slower - both arms sit at 55.7 us. The command-stream half of the claim (two fewer `CP_EVENT_WRITE7`) is unchanged, so what is lost is the assertion that dropping the pair makes a frame faster on the current line, and what would explain it is a decision log for the two arms, which was not captured. `results/p85-switch-matrix.log` sections 1 and Reading. **Still open on the same counter:** the `11/10` markup itself. Where `C == 0` its test is exact - it flips a decision only in `G + TR < S <= 1.1 G + TR` - and that band is empty on every capture so far (0 of 120 new decisions scored from the `rmw_bandwidth_per_sample` field, 0 of 384 older ones, 0 of the 57 cells of `results/rp-mode-markup.log`). Scored 2026-12-09 on a native client stream: Vulkan CTS 1.4.7 under the diagnostic build, 759 decisions from 751 identities, the credit zero for every one of them, and the markup flips 0 of 759. That closes it as a no-op on everything captured (0 flips on 1320 decisions and on the 57 measured cells of `results/rp-mode-markup.log`), and it stays anyway: emptiness on measured shapes is not emptiness in general, and the nearest measured neighbours of the band say removal moves passes to the side that measures slower - `p2` blends with the readers rejected and is 19% to 65% faster in SYSMEM, `p5` never reads its destination and is 10% to 21% faster in SYSMEM (`results/rp-mode-feature.log`). The same stream also says the other direction is worth 0.7%: 5 of 759 native passes sit in GMEM before the counter is read, where the synthetic vehicles produced none. What would reopen the markup is a client that lands in the band, and then the fix is a charged quantity that fits the matrix, as 0053 and 0057 made for the other two terms, not a deletion; `scripts/rp-samples-usefulness.py` prints the flip count for any stream carrying `rmw_bandwidth_per_sample`, so the test costs one diagnostic run per new application. `results/rp-mode-markup-native.log`. |
| Render-mode estimator reach in DX titles, and prefer_sysmem for vkd3d | `[measured]` closed 2026-12-08 | `results/re4-autotune-algo.log`, `/usr/share/drirc.d/00-turnip-defaults.conf:40`, `trees/diag-autotune-log-p71` | Which algorithm a DX title runs is measured now instead of inferred from `algorithm::DEFAULT = BANDWIDTH`: in RE4 every one of 10 624 logged decisions is the early `using SYSMEM (early)` branch, i.e. PREFER_SYSMEM, set by the installed upstream drirc entry for DXVK and VKD3D-Proton engines, not by the environment, the prefix or the user drirc. Consequence for reach: under vkd3d the estimator never runs, so the model changes on the ship line (0053 tile-replay charge, 0057/0058 read-modify-write credit, 0059/0060 small-pass deciding, 0073 draw-free fast path) and the per-pass samples counter are all absent, and 0061 removes a wait inside a per-tile loop that a SYSMEM pass does not have. Turning the estimator on by environment costs frames rather than gaining them: p25 -0.11 fps (-0.4%) against a 0.05 fps same-side spread, median -0.08 fps (-0.3%) against 0.06, four clean rounds with one .so on both sides. So upstream's default is defended for this title and there is nothing to price here. Reopen only with a criterion stricter than the model's own answer, on a client where the estimator runs (Vulkan-native). |
| VKD3D shader-shape compiler ideas: GPL varyings, binning-VS DCE, BDA to const registers | `[measured]` two closed, one needs a different instrument, 2026-12-09 | `results/re4-shader-shape-census.log`, `scripts/ir3-program-census.py`, audit IR-2/IR-4/IR-5/IR-6 | Scored on the programs RE4 actually compiles (p71, shader cache off, `IR3_SHADER_DEBUG=disasm,vs,fs`, 1 117 native programs). **BDA to const registers: closed**, zero `ldg`/`lddf` in 316 vertex and 313 fragment programs, all 153 global loads in the capture are turnip's own `CL` clear programs; the game's constants already arrive as UBO ranges resident in `c` registers (10 551 `ldc`, 228.7 const reads per VS body). **Binning-VS DCE: closed on reach**, 9 of 10 same-key VERT/BVERT pairs are byte-identical so the residue exists, but a DX title on this host never runs a binning pass (`prefer_sysmem`, 10 624 of 10 624 decisions), so the GPU price is zero and the remaining cost is IR-6 compile time. **GPL varyings: closed 2026-12-09 by a diag** (`results/gpl-link-census.log`) - RE4 makes 831 graphics pipeline creates in 90 s: 807 complete pipelines, 24 library creates (all with RETAIN_LINK_TIME_OPTIMIZATION_INFO, none with the LTO bit) and **0 creates linking libraries**, and `vs_out - fs_bary` is exactly 1 on every pair, which is `gl_Position`. Where the cross-stage pass runs it leaves nothing to remove, and no link reuses library binaries. Had it been open, IR-2's 18 instructions x 786 432 vertices = about 32 ns caps it. |

## Corrections / Non-candidates

These were considered during audit and should not be planned as wins without new evidence:

- **Secondary command buffer end-flush elimination for vkd3d/DX12** — rejected `[code]`. vkd3d-proton records primary Vulkan command buffers (`libs/vkd3d/command.c:180,2199,24967`, `memory.c:185`, `swapchain.c:2635`) and does not call `vkCmdExecuteCommands` (`vulkan_procs.h` declares it; no use in `libs/vkd3d`). Bundles are replayed at D3D12 API level (`libs/vkd3d/bundle.c`). Turnip secondary-CB flush work may still matter for other clients, but not for the vkd3d/DX12 path.
- **`TU_UBWC` env toggle** — absent by that name, but `TU_DEBUG=noubwc` exists and is the probe `[code, 2026-12-08]`. In 27.0.0-devel UBWC is decided during image creation: the gate is `ubwc_possible()` (`src/freedreno/vulkan/tu_image.cc:318`), the layout chooser is `fdl6_layout_image()`, and `TU_DEBUG(NOUBWC)` clears the decision at `tu_image.cc:681`. What is forced off by that flag is the whole image path, not one format, so it measures the prize rather than a shippable choice. The older names in this line (`tu_ancillary_row_alloc`, `tu6_*.cc`) belong to earlier Mesa trees.
- **SSBO/texel buffer emulation policy** — not an active optimization target `[code]`. A740 advertises 128 MiB/128M elements; emulation can raise limits to 2 GiB-1/512M-1 but adds shader address-math/bounds lowering. Keep existing app/engine-specific drirc matches only; revisit only for a concrete oversized-buffer repro.
- **"Calibrated timestamps on msm are two lines"** — not accurate `[code]`. `VK_EXT_calibrated_timestamps` is exposed only when `has_persistent_counter && device->has_gpu_timestamp` (`tu_device.cc:217`). KGSL implements `device_get_calibrated_timestamps` (`tu_knl_kgsl.cc:2070`); MSM/virtio set `has_gpu_timestamp` but have no calibrated-timestamps backend. MSM path also needs the right time-domain/query support.

## Prioritized Backlog

| Priority | Item | Type | Evidence | Expected benefit | Risk | First measurement / gate |
|---:|---|---|---|---|---|---|
| P0 | **Render-mode decision quality (PS-11): decide GMEM vs SYSMEM from measured time** - *space closed in both directions on the shipped line 2026-12-11; reopening needs a client trace* (`results/rp-mode-pinned-optimum-p78.log`) | perf | `[measured/code]` 60-cell crossover map (`results/rp-mode-map.log`, `scripts/rp-mode-map.sh`): same driver, forced modes, area x draws, two shapes - with a depth-tested forward pass SYSMEM is 7-116% faster, with a blended pass whose attachment is loaded GMEM is 5-37% faster, and the default `BANDWIDTH` estimator answers **GMEM in all 48 cells where it decides** (`tu_autotune.cc:1025-1080`, per-pixel terms from `tu_pass.cc:905-931`, which has no SYSMEM term for a loaded attachment at all). Mechanism in the command stream: 48 `CP_DRAW_INDX_OFFSET` for 8 draws at 5 tiles (cffdump), i.e. per-tile draw re-emission worth ~7.8 us/tile. Candidate **0053** charges exactly that - `gmem_bandwidth += (vsc_tile_count - 1) * drawcall_count * 2 MiB` - behind `TU_AUTOTUNE_FLAGS=tile_replay`, **and since 2026-12-03 on by default via 0056**; in a same-build A/B it is **-24.7% GPU and -46% CPU on the five-pass chain** (landing on its forced-SYSMEM time; the default was worse than *both* forced modes), -6..-36% on the forward pass with every multi-tile cell at the forced optimum, and no cell of the blended shape moving by more than 0.9% (`results/rp-mode-tile-replay.log`, `results/rp-mode-patch-check-k2m.log`, `scripts/rp-mode-patch-check.sh`). The chain's -24.7% is one decision: the depth-only shadow pass, read out of the per-pass logs (`scripts/rp-chain-passes.py`). `TU_AUTOTUNE_ALGO=profiled` reaches the same modes (-29.8% on the forward pass, +0.05% where the default is already right). The older "prefer_gmem ~0" in the closed table is RE4-specific, not a general closure. | Measured -24.7% GPU and -46% CPU on the chain, -6..-36% on the depth-tested shape, both at the forced-mode optimum; the eight 1-tile cells that a per-tile charge cannot reach are closed by 0057/0058 (-39.5% and -15.0% as a default, -0.50% on the frame of sixteen identities). No FPS claimed - GPU/CPU time of a synthetic vehicle. | Shipped default since 0056; `TU_AUTOTUNE_FLAGS=no_tile_replay` returns every behaviour described here to the pre-0053 driver (measured +0.01% against it). The coefficient is still fitted on one a740 from three workload kinds inside a 3.0x window (1.22e6 < k < 3.69e6), but the decisions that window feeds were bounded: the closest blended cell survives k 2.14x too large and the loosest flipped cell 0.17x too small, so no decision moves anywhere inside the window (`scripts/rp-tile-replay-sensitivity.py`, `results/rp-many-hash.log` sec. 5). | Step 1, **closed 2026-12-03 (audit 12.22, `results/rp-many-hash.log`, candidate 0056): flipped.** New `RP_SHAPE=5` in `tests/a740-rp-bench.c` records 16 renderpass identities per command buffer (distinct attachment images, which is what `rp_key` hashes, `tu_autotune.cc:826-880`), a product of four extents and four draw counts with the depth-tested and blended kinds alternating, and it is additive - the sum of the map's per-cell medians is within 0.28% of the measured cycle - so each decision has a measured optimum to be scored against. Result: the uncharged default converges to GMEM for all twelve decided identities (equal to `prefer_gmem` to -0.08% on a 13.8 us floor); with the charge five depth cells move to SYSMEM where the map says 31-51% faster, zero blended cells move out of GMEM, no cell oscillates (one transition each, at the frame the samples counter arrives), and the frame is **-320 755 ns (-5.29%)** against the old default on a 22.6 us floor - where the map predicts -5.81% from the five flipped cells alone. Flip cost is one transition per cell at startup, which the uncharged default also pays in the other direction. The remaining P0 here is no longer a measurement but the 1-tile family and the startup transient below. Step 2, **closed 2026-12-02 (audit 12.18, `results/rp-profiled-lock.log`, backlog 0054)**: the profiled route was built (`FAST_LOCK`, an absolute `max_avg - min_avg` difference behind `TU_AUTOTUNE_FLAGS=fast_lock`) and measured on runs long enough to contain a lock (`RP_CYCLES` 90 000-200 000). It is rejected: the ceiling of any lock is 0.03-0.54% of median / 0.8-1.1% of mean gpu_ns (measured against forced modes, i.e. exploration off), and locking on the tuner's own comparison - which pits an average sampled 99 of 100 renderpasses against one sampled 1 of 100 - stranded one shape-0 round permanently on the slower mode at +18.2%. `profiled` remains the better procedure for *deciding*; it must not commit. 0053 stays the cheaper fix for the same decisions. Not to do: re-tune the byte-count terms - 12.13 and `scripts/rp-mode-map-fit.py` rule both forms the code uses out by 3.2x and 9x. Closed 2026-12-02 (audit 12.16, `results/rp-mode-term-limit.log`): the whole family `k * (tiles + alpha) * draws` - which is what charging the binning pass as well as the render passes would mean - admits exactly one alpha, -1, the term 0053 already ships; `exec` (alpha 0) needs k > 9.22e5 against k < 5.00e5, and two-term forms have no feasible point. The reason is in the same log: differencing the map's draw counts gives ns per draw, and the GMEM/SYSMEM ratio is 0.84-1.05x at 3+ tiles (the extra executions are free) but 1.6-3.3x at one tile, so the eight small cells are not a missing coefficient - they need a per-draw cost that depends on what the draw writes to, which the model does not have. First candidate for it, LRZ, measured and rejected: `TU_DEBUG=nolrz` moves a 640x512 GMEM frame by -0.3% and its per-draw slope by -4.5%, against a mode gap of 3.32x. **Step 3, closed 2026-12-03 (audit 12.23, `results/rp-mode-feature.log`, `results/rp-mode-rmw-rule.log`, candidates 0057/0058): the 1-tile family closed on a feature of the draw, not on a coefficient.** Probe rev 4's `RP_PIPE=0..5` forces both modes over pipelines that differ in one state each and finds the tiled path ahead only where samples both survive *and* read the destination - blending alone loses 19-65%, eight surviving samples per pixel alone lose 10-21%, both together win 23-28%. So the `/10` discount on the draw traffic (`gmem = (gmem_pp * pixels * 11 + D) / 10`, its own comment calls 11 and 10 randomly chosen) is keyed on the wrong feature; `D` was never missing. `coalesced = 2 * (mean_samples - pixels) * rmw_bandwidth_per_sample` (the read-modify-write part `tu_calc_bandwidth` already computes, now reported as `color_rmw_bandwidth_per_sample`) replaces the discount, and scored over the 57 cells whose own spread decides the sign it is wrong in 0 where the discount is wrong in 31 (7.34% regret) and the discount plus this patch's own charge in 15 (2.33%). `scripts/rp-mode-map-fit.py` reaches the same place algebraically: a term charging the draw traffic of passes whose samples exceed their pixels is feasible with k_min 0.833 and no upper bound. Step 4, **closed 2026-12-03 (audit 12.24, `results/rp-mode-small-rp.log`, candidates 0059/0060)**: the draw-count cutoff is lifted for the bandwidth estimator. `get_optimal_mode` returned SYSMEM for any pass below five draws before the algorithm dispatch (`ignore_small_rp`, "Too few draws to tune"), and its stated reason - a small pass is hard to hash so a tuner can recognise it across command buffers - describes a tuner that learns, not the estimator, which keeps no history. Priced first with `TU_AUTOTUNE_FLAGS=tune_small` on one build (the behaviour minus the patch): a blended pass with a loaded colour attachment and four draws is **-22.0% at 1280x720** (172 708 -> 134 687 on an 11 406 ns floor, its forced-GMEM time in the map being 134 374), -12.1% at 2560x1440, -15.4% and -5.5% at 640x512 and 1920x1080 inside their floors, the 16-identity frame -0.7%; scored offline over the twelve d=4 cells of the crossover map, the model as it ships is right in twelve of twelve; identity by identity inside the frame, the two blended d=4 identities go to GMEM, the two depth-tested ones are asked and stay SYSMEM, no already-decided identity moves, each crossing once. Shipped as `SMALL_RP_DECIDE` (0059, off) and on by default (0060), the flip gated on two builds and no environment difference: **-0.8% on the frame** (-44 687 ns, floor 12 396), the four blended cells -9.4% to -17.3%, the passes that keep SYSMEM +53..+261 ns, three controls inside their spread; the flag reproduces `tune_small` and `no_small_rp_decide` is the previous default name for name. What the refusal actually saved is now measured too: the estimator's input is a per-pass GPU counter, so deciding a pass emits a pair of `CP_EVENT_WRITE7` (24 -> 26 per render pass, every render packet identical, `results/rp-cs-census-smallrp.log`), and on a command buffer of 32 tiny clear passes that all answer SYSMEM either way that costs +0.8% between builds / -0.5% recovered by the flag. **2026-12-09: both remaining decision-quality items are closed with no code change (`results/rp-mode-startup-transient.log`).** The no-read cell is answered SYSMEM in 9 of 9 cells (3 areas x 4/8/16 draws, `RP_PIPE=5`), which is the measured optimum, because the credit is zero for a pass that never reads the destination and the counter gate added with 0057/0058 stops programming the counter there - the printed terms say `coalesced_rmw_bandwidth=0` against `51609600` for the blending twin. The transient is exactly **three frames**, independent of area (640x512..1920x1080) and of frame length (`d=4..128`), because the counter's first read-back lands on frame 4; price is 3 x the mode gap, and the gap on this build is -31.6% (410 468 -> 280 729 ns, spreads 9 427 and 105), so about 390 us once per identity at 1280x720 - 2.3% of one frame for three frames, once. Priming the credit from the draw count instead would lose 19-65% on `RP_PIPE=2`, blending whose depth test rejects the later samples, which is the pair the counter exists to separate; and below four draws the two modes tie inside 0.3% (`d=1..4`), so the region where nothing is credited has no price. **Left in the row: one item, the coefficient's absolute value**, which needs a second a740 or the `fdperf` counter census. |
| P0 | **Barrier/flush audit and reduction** - *the attributed site is shipped off; the row's remainder is open* | perf | `[code]` `tu_EndCommandBuffer` always cleans CCU color+depth and emits flush/WFI (`tu_cmd_buffer.cc:5465-5515`, TODO at 5472). `CmdExecuteCommands` sets `cmd->state.dirty = ~0u` and reinitializes caches conservatively (`tu_cmd_buffer.cc:6726+`). `tu6_emit_*`/draw state re-emission is coarse. | Fewer unnecessary CCU cleans, WFI, cache invalidates, and state packets on barrier-heavy / secondary-heavy / ExecuteCommands-heavy workloads. | Medium-high: visibility/correctness regressions. | Count `CCU_CLEAN_*`, `WFI`, cache flush packets, and draw-state emits per frame before/after. Start with read-only packet accounting; only then change semantics. **Attributed and priced 2026-12-02** (audit 12.19, `results/rp-tile-end-wfi.log`, backlog `0055`): the 0028 site census (label taken from the macro's expansion point, so no call site can be missed - 0027 tagged 13 of the driver's 35 `tu_cs_emit_wfi()` sites by hand, which is why these read `site=unknown`) puts **16 of a GMEM chain frame's 27 `CP_WAIT_FOR_IDLE` on one line**: `tu_cs_emit_wfi(cs)` in `tu6_render_tile()` immediately before `RM6_BIN_RENDER_END`, one per tile per pass. The same census in SYSMEM counts 12 and none of them here, so the tiled path's extra waits are this line plus the binning pass. Cost, by guarding that single emit (`out/tile-end-nowait`, `TU_DEBUG=nowait_tile_end`, so both arms are the same `.so`): **-8.36% gpu on the 16-tile chain (777 968 -> 712 916 ns on a 4 505 ns floor), -8.34% at 640x512, -17.99% at 2560x1440**, 3.5-8.0 us per tile, with the SYSMEM control unmoved (+312 ns on a 1 146 ns floor). **That win is on the ship line since 0061** (`patches/0061-turnip-tile-end-wfi-default-off.patch`, `results/` and the comment at the site): the wait is not emitted by default and `TU_DEBUG=wait_tile_end` restores upstream, with the hazard and the decision rule written down in `docs/wait-tile-end-hazard.md` - the wait only matters if a preemption can be taken inside the `CP_SET_MARKER(USES_GMEM)`..`RM6_BIN_RENDER_END` window, `preempt_level` is 1 (ringbuffer) on msm, finer levels are documented as not yet implemented for a7xx, and 0 intrusions were observed in 8 runs of 8 and 24 pass batches (`results/rp-tile-end-0061-trace.log`); kgsl remains the open case, stated at the site rather than gated. The per-tile store->load many-tile gate passes with the wait removed, in GMEM and in SYSMEM. `results/wfi-census.log` closed full-WFI reduction for clears/blits/secondaries/command-buffer workloads, none of which renders passes in a loop, and stays closed for those. The 0072 gate (`state.ccu_dirty` on the end-of-command-buffer CCU cleans, -3.73% on a many-command-buffer workload) took the `tu_EndCommandBuffer` half of this row, and **0023** (`patches/0023-turnip-narrow-secondary-dirty.patch`, on the line since p23, this file's own section on it) took the `CmdExecuteCommands` half: a fixed mandatory dirty mask is ORed onto the primary's pending bits instead of replacing everything with `~0u`. What is left here is the coarseness of `tu6_emit_*` re-emission, not yet measured (counted 2026-12-11 on p78 bytes with `scripts/draw-state-inventory.py`, dumps in `results/raw/cs-id-p78/`: 360 draws of shape 5 carry 334 `CONST` and 26 `INPUT_ATTACHMENTS` sets and every group reads `dirty% 0`, so on these workloads no group is re-executed with a DIRTY flag and what is left of this row needs a client trace, not a bench census); the per-tile `CP_SET_DRAW_STATE` reload that looked coarse is closed - it is required and costs nothing measurable (`results/rp-drawstate-hoist.log`). **Packet accounting done 2026-12-11** (`results/cs-packet-census-p78.log`, new `scripts/cs-packet-census.py`): on p78 bytes shape 0 runs 42.25 cache events, 10.5 waits and 18.25 counter-read packets per submit (21.75 draws), shape 5 runs 128.9 / 12.6 / 69.8 (213.3 draws); the suspect list - two cache events with no draw between - flags 300 of 368 and 1023 of 1294 cache events, and reading every large pair in the source shows each is one operation in two packets (`CCU_CLEAN_COLOR`+`CCU_CLEAN_DEPTH` are the two halves of the flush at `tu_cmd_buffer.cc:438-447`; `CCU_RESOLVE -> CCU_RESOLVE` is one resolve per resolve-group buffer, `tu_clear_blit.cc:2403`/`:5744`), while the pairs that *would* be removable - the same event twice - do not occur at all. So the read-only first step the row asks for is done for every workload this host can run and names nothing to delete; the row stays open only for the client-trace piece named above. |
| P0 | **Submit robustness under memory pressure** | robustness/perf stability | `[diagnostic]` `flush_submit_list:135: submit failed: -12` in `dgc/results/raw/teardown-patched-20261128-195018.log:693`; source-line match identifies `src/freedreno/drm/msm/msm_ringbuffer_sp.c:135`, not the turnip Vulkan submit. Instrumentation in `patches/diag/0031-submit-failure-diag.patch`; controlled repro failed to reproduce -12 (`results/submit-oom-diagnostic.log`). | Avoid lost submits/hitches/corrupted runs; reduce noisy perf measurements. | Medium-high: kernel/BO lifetime interactions. | Gated: capture `FD_DBG_SUBMIT=1` plus `TU_DEBUG=submit` in a future failing run. No semantic fix until the failing nr_bos/cmd/errno/MemAvailable shape is observed. |
| P1 | **Hot-path CPU overhead audit** | perf | `[code]` `tu_cmd_render_tiles` has subsampled apron malloc/free concern in optimization notes; global `bo_mutex` around BO/iova tables; submit/queue paths allocate and lock. One piece is taken and priced: **0073** removes the autotuner record path for draw-free render passes, -1286 ns of a 1919 ns `vkCmdBeginRenderPass`+`vkCmdEndRenderPass` pair (`results/zero-draw-rp-autotune.log` sec. 2), which is also where the `CmdExecuteCommands`/`~0u` concern used to sit (taken by 0023, see the P0 row). Native DGC probes showed small per-call costs, but FEX/DX12 translation amplifies CPU overhead `[measured/hypothesis boundary]`. | Lower driver CPU overhead in draw/submit-heavy workloads, especially under translation layers. | Low-medium if isolated. | Profile `queue_submit`, draw dispatch, state emit, and lock contention; count allocations/locks per frame. No change without profile. **2026-12-09 calibration to price this row against:** the command-stream side of state re-emission measured at 103 ns a boundary (CI [+49, +137]) and 91 redundant dwords at +156 ns on a five-pass frame, so a CPU-side hoist has to be claimed in `cpu_ns` and not in packets (`results/draw-state-reload-price.log`, `docs/measurements.md`). PS-7 stays open as a CPU-side item: the eight per-subpass state computations rebuild content that is byte-identical between frames, **2026-12-09: the CPU ceiling is measured, which closes this row as a lever.** The record-cost census ran for the first time (`results/cmd-cost-census.log`, pinned core, ABBA against upstream): a draw is 109 ns, a `Begin`+`End` pair 638 ns, a barrier 70 ns, a clear 352 ns, and 445 ns of the 554 ns `BindPipeline`+draw unit is the bind itself. A heavy DX12 frame's whole recording path is about 0.66 ms against a 25-33 ms frame, so roughly 2% on the big cluster and 1% where a game thread runs: halving per-call cost wins under 1%, below RE4's 0.4% resolution. Against upstream the line costs +30 ns per `CmdClearColorImage` (sign-symmetric under an arm swap, outside the noise floor) and 24-40 ns per render-pass pair, and gains about 10 ns per dispatch triple; 9 of 14 kinds are indistinguishable. **Verdict: regression defence, not a win** - run the census on every line touching `tu_cmd_buffer.cc`, `tu_cs.cc` or `tu_descriptor_set.cc`, and take GPU work per draw or pass for the actual levers. **2026-12-11: 0087 took one piece and priced it** - the bind's draw-state packet packed once at pipeline creation, -62.5 and -66.4 ns on `draw_bind_pipeline` (two 8-round runs, 16/16 rounds negative, identical-arm control -1.25 ns, streams byte-identical).  It also showed the census's framing needs a counter, not a clock: only a bind whose `TU_CMD_DIRTY_DRAW_STATE` is clear emits that packet - 171 of 198 binds on that kind, 0 emissions out of 20, 4 and 64 binds on `a740-rp-bench` shapes 0, 2 and 5 (`results/pipeline-draw-state-block-0087.log`). |
| P1 | **UBWC/tiling staging copies in blits** - *census and price done 2026-12-08, no ship* (`results/nv12-plane1-copy-probe.log`): the census is `TU_DEBUG=perf` (0018 replaced the upstream TODO with a message naming both formats and both tile modes, so the reason is now readable per copy), the shape is NV12 plane 1 (`R8G8`) against `R16_UNORM`, and the price of the staging path measured against itself on one `.so` is **+19 844 ns (+207.08%)** on a submit of two 131 072 B copies, 47.70x its own 416 ns floor, splitting into ~3.1 us fixed (the CCU clean + CCU invalidate + cache invalidate + WFI between the two blits, `tu_clear_blit.cc:4111-4114` and 4329-4333 in 0068's batched path) and a traffic part that grows with the extent (2 KiB +122%, 32 KiB +203%, 512 KiB +162%). Not taken up, for two separate reasons: the fixed part is 15% of the penalty and removing it is a synchronisation change, and the traffic part needs `R8G8_UNORM` and `R16_UNORM` declared to share UBWC storage, which is a claim about the hardware's compression records that nothing in-tree or in the blob table supports (`fd6_ubwc_compat_mode` answers `FD6_UBWC_R8G8_INT` and `FD6_UBWC_R16_INT`) and that a blit-and-compare probe cannot falsify, because the probe never reads through a sampler. Same run closes the safety review's NV12 plane-1 claim as a measured negative: `layout[0].is_mutable` is false for every image on gen2 (`tu_image.cc:771` and its comment), so 0018's `is_mutable` clause is identical to upstream's here, the driver takes the same branch on both arms for these shapes, and 21/21 plane-0/plane-1 copy rows are byte-exact on stock27, p69 and p70 with the validation layer quiet. The mutable-`NV12` layout difference that does exist (upstream linear, ours tiled, +4 KiB at 64x64 to +90 KiB at 3840x2160) belongs to 0014/0064, not 0018. | perf | `[measured]` `tests/a740-nv12-plane1-copy-probe.c` (21 rows, both directions, mixed tile classes, 0 validation errors, `scripts/probe-battery.sh` since 2026-12-08, battery 24/24) and `tests/a740-nv12-plane1-copy-bench.c` (two shapes, one inert control, byte-exact verification before timing). | Avoid extra readback/copy bandwidth and memory traffic in blit-heavy paths - bounded now at the ~3.1 us fixed part, since the traffic part is refused. | Medium-high: UBWC decompression/reinterpretation is subtle; the compat table is the guard being asked to move. | Closed for this device on the measurement above. Reopen only with a source that says which UBWC metadata families the hardware may read for each other, or with a workload that measurably takes this copy shape; the census line to rerun is `TU_DEBUG=perf` on the client. |
| P1 | **Clear attachment command-stream size** - *closed 2026-12-06 on packets, no GPU number* (`results/clear-rect-cost.log`): one rectangle is 40 dwords, 31 of A2D setup plus a closing `CP_EVENT_WRITE7` and `CP_WAIT_FOR_IDLE`; about 25 of the 31 are re-emitted unchanged per extra rectangle, which is the whole prize, while the wait is required to reprogram the A2D and rectangles cannot be merged into one blit. 26 times below the smaller of the two packet-level measurements already priced, at the rectangle counts this pattern produces here (two). | perf | `[code]` `tu_clear_gmem_attachments` emits per-rect/per-attachment packets and logs `TODO: Swap tu_clear_gmem_attachments() loop for smaller command stream` when `rect_count > 1` (`tu_clear_blit.cc:5073-5110`). | Smaller command streams and less CPU emit in multi-rect clears. | Low-medium. | Count clear packets/bytes in traces; synthetic multi-rect clear benchmark. |
| P2 | **Per-object GPU bind cost (`MSM_VM_BIND_OP_MAP`)** - *closed 2026-12-08 on a measured ceiling* | perf | `[measured]` `results/bo-cache-census.log` sec. 3: on this host `has_vm_bind=1`, `tu_bo_init()` starts with `msm_allocate_vm_bind()` -> `tu_map_vm_bind(MSM_VM_BIND_OP_MAP)`, and that one call is 24.1 us of a 28.5 us `vkAllocateMemory` at <=16 KiB and 265.6 us of a 270.2 us one at <=1 MiB, i.e. 85% of the allocation. Sec. 5 then prices the array form directly (`scripts/bind-batch-bench.sh`, `patches/diag/0036-bo-recycler-counts-and-bind-bench.patch`, 64 objects, best of 5, GPU 680 MHz, pinned to cpu 3): 22 946 ns per map at 16 KiB with `nr_ops=1` against 17 377 ns at `nr_ops=64`, flat from N=8 on, and the two iova layouts (one range, one per object) agree within noise. The flat ends at 4 pages (17.4 us) and 16 pages (29.0 us) give 0.98 us per 4 KiB page plus 13.7 us fixed per op, and that model predicts the measured 1 MiB row - 13.7 + 256 x 0.98 = 264.6 us against 265.6 us - to 0.4%. `BO_CENSUS_BATCH=nofence` prices the fence: 21 360 ns against 25 220 ns at 16 KiB (0.3 us difference at `nr_ops=64`, one fence per ioctl amortised), and the fence is load-bearing - `tu_map_vm_bind()` keeps the returned fd in `dev->vm_bind_fence_fd` (`tu_knl_drm_msm.cc:461`) and the submit passes it as its in-fence (`:1084`, `:1155`, `:1256`). | The whole prize of routing the eager MAP into the array form is the per-ioctl part - about 7 us of a 25 us map at 16 KiB - because the per-op part (13.7 us + ~1 us per page, kernel side) is charged whether the ops share an ioctl or not. | Closed on three independent grounds. (a) The eager path cannot batch: `vkAllocateMemory` must return bound memory and binds one object, so batching means deferring binds or pre-binding a pool, i.e. an object-lifetime change in a mode where the kernel does not try to recover from GPU faults and `tu_map_vm_bind()` already declares the device lost on a failed map. (b) The ceiling is 7 us of a 25 us map. (c) There is no volume: churn is 0 objects per unit with `gem_close` 0 on all three workloads (sec. 2), so the saving would be load-time only. Sec. 6 closes the other shape of the same idea from the inside - the recycler's counters show `too_small` 0 and `slot_full_lost` 0 everywhere, so a bucketed free list would recover 0 objects; the existing one-slot recycler already catches 2 of the 3 rollovers of the only workload that churns. | Reopen only on a measured bind burst (objects bound back to back), which none of the shapes we have shows; `scripts/bo-census.sh` counts objects per kind and `scripts/bind-batch-bench.sh` re-prices the ioctl. |
| P2 | **Dynamic/renderpass state re-emission granularity** - *the command-stream half is closed 2026-12-09 at ~103 ns a boundary; what is left is CPU work, and that is the P1 row* | perf | `[measured/code]` priced by paying for the mechanism twice: `patches/diag/0037-draw-state-dup-arms.patch` adds a second full 30-group draw-state reload at the first draw of a pass (behaviour-neutral: CTS 953 cases, no verdict changed) and a second arm with the `DISABLE_ALL_GROUPS` on top. Measured 103 ns per boundary, CI [+49, +137], on a 16-boundary frame; +156 ns and +0 ns on the 5- and 1-boundary frames, all inside their same-arm spread (`results/draw-state-reload-price.log`). `scripts/rp-draw-state-census.py` scores the droppable share from decoded streams at 81% best case, and `TU_DRAW_STATE_CONST` rotates on every draw so no boundary ever disappears (`results/rp-draw-state-census.log`). The code is as first read: per-state draw-state objects, conservative ExecuteCommands and dirtying (`tu_cmd_buffer.cc:6726`, `8863+`). | Ceiling 25..85 ns a boundary: 0.2..0.7% of a five-pass 61.5 us frame, 0.01..0.02% of the 16-identity frame. No game-frame claim. | Medium-high, unchanged and now with a concrete blocker: the reload is 30 of the 32 groups on purpose, so dropping the disable means the two input-attachment groups have to be reloaded or tracked, and `tu_set_input_attachments()` builds them at pass begin and keeps them nowhere (`dEQP-VK.multiview.input_attachments.no_queries.1_2_4_8` fails when they are disabled a second time mid-pass). | Closed on the command-stream side, audit PS-2. To reopen the CPU side, claim `cpu_ns` per frame with the state computations skipped - dwords are not the currency, see `docs/measurements.md`. **Two forms of the no-op-entry census priced 2026-12-10, both candidates, both deleted 2026-12-27 as CPU-for-nothing overhead (record: `patches/dropped/README.md`)**: `patches/candidate/0078-turnip-draw-state-noop-groups.patch` takes all seven entries for -6.10%/-6.53% of a frame and +108 ns a draw-and-bind (`results/draw-state-noop-0078.log`), `patches/candidate/0079-turnip-draw-state-shader-groups.patch` takes the one that is a program property, with a link-time mask and no header deferral, for -0.87%/-0.93% and +40 ns (`results/draw-state-shader-groups-0079.log`); GPU time is inside the same-side spread in both. The census also corrected itself: of the four absent-shader-stage entries only GROUP_ID 6 is empty, because `tu_pipeline.cc:2074-2090` installs `empty_tcs`/`empty_tes`/`empty_gs` state for the other three. |
| P3 | **GPL link: does the final link ask for link-time optimization, and what does it leave in the VPC** | `[measured]` closed 2026-12-09 | `results/gpl-link-census.log`, `patches/diag/0038-gpl-link-io-census.patch`, `scripts/gpl-link-census.py`, audit IR-2. | **Nothing on this client.** RE4: 807 of 831 creates are complete pipelines (VS and FS compiled together, so the pass runs), 24 are libraries carrying RETAIN, none ask for LTO, and **no create links a library**. The vertex stage's output slots minus the fragment's fetched varyings are exactly 1 - `gl_Position` - on all 829 pairs, so there is no residue to remove; the VPC component counts are not padded either (6 varyings occupy 23 components). | None now; a code change here would touch shared linking code for a measured-zero gain. | Closed. To re-check a longer session or real gameplay: one census run, and rows with `libs > 0` and `recompiled=0` are the residue case. Any finding is priced by IR-2's 18 instructions per vertex = about 32 ns before code. |
| P2 | **UBWC prize sizing instrumentation** | measurement | `[code]` the knob is `TU_DEBUG=noubwc` (`tu_image.cc:681`), not `TU_UBWC`. `[measured]` the compressed share is measured since 2026-12-08: 3.5% of TP read requests are UBWC (`READ_REQUESTS_TP_UBWC` against `READ_REQUESTS_TP`, per-sample 3.4-3.6%), UBWC read beats 25.9 M/s against 1.877 G/s uncompressed (`docs/fdperf-a7xx.md`, `tools/fdperf/fdperf.cfg-arbiter`); `[measured 2026-12-08]` the switch itself has been run: `TU_DEBUG=noubwc` costs ~1% of RE4 menu frames (-0.28 fps median, beyond the same-side spread; p25 -1.1% inside its spread) and raises the L2 arbitration stall by 4.5% of the block's busy cycles (`results/re4-ubwc.log`). That is the prize of the whole traffic axis in this scene, so the remaining format/tiling work is bounded at about a percent, not at what the 12 GB/s texture stream suggests. | Gives an upper bound for remaining texture-compression work before investing in risky changes. | Low if debug-only and guarded. | Add temporary debug-only force-disable; A/B with p25 fps and fdperf UCHE/arbiter/DRAM counters; never ship as default behavior. |
| P2 | **MSAA resolve/copy path audit** | perf | `[hypothesis/code]` `vkCmdResolveImage`/r3d resolve paths read samples from sysmem; vkd3d resolves outside render passes in common patterns. `tu_clear_blit.cc` has MSAA resolve shaders and GMEM resolve flows. | Reduce bandwidth on MSAA-heavy titles if resolves happen outside renderpass. | Medium: needs cross-stack change (vkd3d) for best fix. | **Measured 2026-12-09 (`results/msaa-resolve-price.log`, new `tests/a740-msaa-resolve-bench.c` + `scripts/msaa-resolve-price.sh`): the hypothesis is false on this chip and the gating already works, so there is nothing removable here.** `r2d_can_resolve` (`tu_clear_blit.cc:4914-4924`) returns true on A740 for everything except a702 integer/depth, so an out-of-renderpass resolve is the **A2D blitter** (decoded: `RB_A2D_BLT_CNTL`/`TPL1_A2D_SRC_TEXTURE_INFO`), never the r3d shader resolve the row named. A `DONT_CARE` multisampled attachment already stores nothing and `tu_pass.cc:683-700` already deletes its resolve: 60 624 ns against 161 093 ns at 1280x720. Prices at the top pstate (4x RGBA8, same-cell spread <=729 ns): samples-store 11.3/31.9/87.0 us and resolve-in-RP 19.0/68.5/142.1 us at 640x512/720p/1080p, and **the same resolve outside the pass costs 1.52-1.63x more** (104 375 against 68 541 at 720p, 231 328 against 142 110 at 1080p, i.e. 89.2 us per resolve at 1080p = 0.53% of a 16.7 ms frame). Mechanism: in-RP the samples never leave the tile; out-of-RP they are stored first (4x bytes) and read back, 18 MiB at 720p in 103.7 us = 182 GB/s, so the blitter is doing 5x the pixel work, not anything stupid. Two side facts: `subpass->custom_resolve` is read in five places and assigned nowhere (dead in Mesa 27), and `sample_counts` is 1, 2 or 4 (`tu_device.cc:1025`) so these shapes are advertised. **Left in the row:** (a) routing `vkCmdResolveImage` through the resolve engine instead of the A2D blitter, worth the 1.5x above, but it needs a hidden render pass inside a command that must not perturb the client's pass or layout tracking; (b) a correctness question that outranks (a): `ops->setup()` gets `VK_SAMPLE_COUNT_1_BIT` for the r2d resolve, so nothing in the 2D state says four - **2026-12-09: (b) is answered - it averages (`results/msaa-resolve-sample-probe.log`, new `tests/a740-msaa-resolve-sample-probe.c` + `a740-msaa-edge-*.glsl` + `scripts/gen-msaa-edge-spv.sh`).** A rotated flat-white triangle on a 4x target cleared to black leaves pixels with one, two and three covered samples of four, which averaging and single-sample reading cannot both produce: both arms show them (64:202, 128:360, 192:199, intermediate=761 in the in-pass arm and in the out-of-pass arm), so `VK_SAMPLE_COUNT_1_BIT` on the setup call describes the destination and not the read. No bug. The probe also caught what the price bench could not: under the default our line's two arms differ on 562 of 262 144 pixels, always one LSB in RGB on the exact-half-coverage edge (127 against 128, never alpha), while stock27 differs on none - and forcing any render mode makes ours agree too. The autotune log gives the reason: the estimator decides per pass, so the in-pass arm ran GMEM and the out-of-pass arm SYSMEM, and 2/4 x 255 = 127.5 rounds to 127 in GMEM and 128 in SYSMEM. Vulkan fixes no resolve rounding and CTS tolerances are wider, so this is **immaterial**, written down because the routing idea in (a) would move out-of-pass resolves into a render-mode context and would otherwise be blamed for an LSB difference that belongs to the mode. |
| P2 | **VSC overflow flags: two `CP_COND_WRITE5` per pipe plus `CP_WAIT_MEM_WRITES`** | perf | `[measured]` priced 2026-12-10, `results/vsc-overflow-price.log` (`tu_cmd_buffer.cc:emit_vsc_overflow_test`): deleting the mechanism is -1.19% GPU at 1280x720 (3 pipes) rising to -1.63% at 3840x2160 (24 pipes, 432 dwords, 5.4% of an 8040-dword frame). `CP_WAIT_MEM_WRITES` costs 0 ns; each poll costs 338-368 ns. A poll of memory instead of a register is worse: +0.60% at 1920x1080, +0.77% at 3840x2160, 0 of 8 rounds. `CP_REG_TO_MEM` dump of the per-pipe stream sizes: 8 dwords of draw and 4 of prim against a pitch of 4160/16448 at every resolution, so the prim poll is not dead weight and no `a6xx.xml` overflow status register exists. | Nothing cheap removes them: the price is the pipe count. | Medium: the flags gate bin-size recovery, so a wrong predicate silently loses or replays bins. | Closed for the cheap forms (memory poll rejected, packet count fixed). One route left, not attempted: read the mirrored draw sizes (`VSC_SIZE_BASE`) on the CPU and delete the polls - `dev->vis_stream_bo` (`tu_queue.cc:193-206`) is unmapped and reused across submits, so a late read can lose a detection; it has to be made per-submit and coherent first. |
| P2 | **A draw into a multi-layer colour attachment reaches layer 0 only** - *closed 2026-12-11, not a driver bug* | correctness | `[measured]` `tests/a740-twolayer-draw-probe.c`, 128x128x2 RGBA8, five arms: a draw writes layer 0 on the static path and on the dynamic one, a layer-1 view writes layer 1 (control), and a load-op clear or `vkCmdClearAttachments` writes both - identical on `out/p76-line2`, `out/cand-0086` and `out/stock27`. The spec puts the layer in the shader: with no pre-rasterization stage writing `Layer`, "the first layer is used" (interfaces.adoc), and `layerCount` sizes the pass rather than promising a draw covers every layer. The 2026-12-10 sentinel on layer 1 was the probe's reference filling every layer. | Nothing to fix; the old `a740-dyn-tiling-memo-probe.c` expectation is corrected and its `DTMP_ARRAY=1` arm passes again. | None. | `results/twolayer-draw.log`. A client only reaches the shape through a geometry/tess/mesh shader writing `Layer`, which no Switch emulator asks for. |
| P2 | **Unconditional dirty triggers on the bind paths** | perf/cpu | `[code]` eight sites OR dirty bits without comparing to the previous value (`tu_cmd_buffer.cc:5067`/`5176`/`5191`/`5831`/`8751`/`4883`/`3943`/`8996`, `tu_cs.cc:150`), plus a descriptor memset done twice (`tu_descriptor_set.cc:1151` + `fdl/fd6_view.cc:621`) and a tail-zero loop (`:1207`); per-site reachability in the sweep doc. | Bounded by measurement: a reload boundary is 103 ns CI [+49, +137] and the whole record path is 0.66 ms of a 25-33 ms frame, so the class wins under 1%. | Low per site; R1 (one place decides dirtiness) is the only class-removing version and it touches every bind. | `scripts/draw-state-inventory.py` plus the record-cost census on a real frame first; only R3 (range-scoped VB) is local enough now. |
| P2 | **`vkGetQueryPoolResults(WAIT)` busy-spun a core per query** | perf/cpu | `[measured]` `wait_for_available` (`tu_query_pool.cc:616-631`) polled the availability bit with no delay to a 5 s timeout, per query (caller `:697`); RADV `radv_query.c:1991` and ANV `genX_query.c:582` spin the same way, v3dv sleeps 250 us from the first read. Candidate **0076** spins 1 ms, then sleeps 1->32 us: 87 ms of GPU behind one WAIT goes 87 904 -> 4 767 us of CPU (user+sys, 18x) for +93 us of wall, and waits under 1 ms are unchanged (4 MiB and 24 MiB copies flat, user/sys 0 both arms). 200 us of spin was not enough - a 0.95 ms wait lost 52 us of wall. | 87.9 ms of a core per waited query removed; price is a bounded ~60 us of latency on a wait longer than the spin. | Low and measured: the wait is after the submit, so no packet changes; VK_TIMEOUT still fires (4.99 s -> 43 ms of CPU). Kept a candidate: a core freed is not frame time. | Portable form done, and it must stay until the 1 ms window is shown to be reached by a client. Next is `MSM_IOVA_WAIT` if the kernel grows it, which would leave the sleep as the KGSL-only fallback. |
| P2 | **Command-buffer reset frees every CS BO but one** | perf/cpu+kernel | `[measured]` CLOSED 2026-12-11, as a count: the churn does not run. `tu_cs_reset` keeps `bos[bo_count-1]`, which is the largest BO, and `next_bo_size` only grows and is not reset (`tu_cs.cc:526-527`, `:549-589`), so the next recording fits the retained object and `tu_cs_add_bo` is not reached. Counted with `scripts/bo-census.sh` on p78 bytes over four vehicles (`results/pipe-create-no-bo-0089.log` sec. 1, raw `results/raw/bo-census-p78-vehicles.txt`): `cmd-cost` kind `draw` 5 CS-stream objects over 1 800 command-buffer lifecycles and none of them closed, rp-bench 3 (one per stream, one command buffer, 0 per cycle), `candidates-cmdbuf` 64 for 32 command buffers re-recorded 200 times and none closed, and only `renderpass_draws` at 200 draws per command buffer churns at all - 14 new / 9 closed over 1 800 lifecycles, 0.0078 per lifecycle, because the stream grows past the BO it retains. | Nothing measured: the 2 ioctls and mmap the row predicts are absent. | None: no retention variant is built. The in-flight/fence rule stays unneeded for this. | Done: the count asked for at the end of the previous cell. What did churn was a different per-object family - 0089 (`results/pipe-create-no-bo-0089.log`). |
| P2 | **The render-mode decision's only measured input can be a static one, for the passes where it is** - *scored offline 2026-12-12, priced on GPU the same day and closed in the proposed form; the scissor-sum variant survives, unmeasured on a client* | perf | `[measured]` The estimator has exactly one input that is not knowable at record time: `mean_samples`, the alpha-0.1 exponential average (`tu_autotune.cc:1122`) of the identity's `CP_EVENT_WRITE7` samples counter, which arrives after submit.  Everything else - `pixels`, `S_pp`, `G_pp` (`tu_pass.cc:923-946`), `drawcall_count` and the two per-sample sums (`tu_cmd_buffer.cc:8971-8994`), the tile count 0080 memoizes - is in hand at `vkCmdBeginRendering`.  Scored offline against cells whose faster mode is already measured (`scripts/rp-mode-static-prior.py`, 54 cells with both a terms dump and a separable forced-mode pair): with `mean_samples = 0`, which is what an identity's first instances see, the rule is right in 30 of 54 and the summed wrong-mode price is 5 739 327 ns; with the counter's converged value, 53 of 54 and 13 541 ns.  Replacing the counter value with `pixels * drawcall_count` only where the pass has a destination read and no draw writes depth or stencil reproduces the warm answer in all 24 such cells and never changes an unlicensed one: 53 of 54, breaks 0.  Ungated it breaks exactly the two cells it must break, `p2-1280x720-d8` and `p2-640x512-d8`, where the depth test kills the samples: the counter says 1.00 samples/pixel, the estimate says 8, and the pass is measured SYSMEM-faster by 17 813 and 20 156 ns.  The counter also shows the estimate is exact where licensed - shape 3 measures 4.00/8.00/16.00/32.00 samples per pixel at draws 4/8/16/32, p4 measures 8.00 at draws 8 - and 1.00 where depth/stencil write rejects (shape 2, p0, p2).  210 of 394 logged instances in those dumps were decided with `mean_samples = 0` (the first 3 of 5 cycles per cell).  Reconstruction of the dumps is exact before any of that is trusted: 394/394 printed sums and 394/394 printed decisions reproduced, with the rule form taken from each dump's own line (pre-0057 discount in 56, with the replay charge in 14).  `results/rp-mode-static-prior.log`. | Warmup only, and it is bounded: where the gate holds, the estimate equals the measured value, so a steady-state frame does not change.  What is removed is the wrong mode during an identity's first instances - a wrong binning shape costs +1 281 978 ns (+22.92%) in the shape-5 1600x900 vehicle (`results/secondary-cb-autotune-p78.log` sec. 2) - and, if the counter is then dropped for those passes, the two counter events per pass and the history entry, the same family 0074 and 0086 already harvest. | Medium: the gate is necessary but not sufficient.  The bench's draws are full-area by construction, so `samples = pixels * draws` is exact there; a client's blending passes (sprites, particles, decals) sample fewer pixels per draw and the p2 cells are the measured shape of that error.  So the precondition has to include what the driver can see without a counter - primitives per draw - and that is not exercised by any cell in this data. | Not built.  Shape: a per-pass bit "some draw writes depth or stencil" set where the per-draw stats are filled (next to 0086's `autotune_draw_reads_dst`), the estimate applied when a destination read exists, that bit is clear and primitives per draw stay small, `TU_DEBUG=no_static_samples` to fall back.  Gates in order: this score must stay 53/54 with the gate as coded; the decision log on shape 3/4 must show GMEM at instance 1 instead of 4; cs-ID 8/8, 8/8, 9/9 unchanged at shapes 0/2/5 (estimate == measured means the same decision and the same packets); then battery, CTS 953, and paired rp-bench rounds at the cells priced here.  Margins are known: the current rule's |sysmem - gmem| at a warm decision has median 1.41 units of the 2 MiB replay charge and a minimum of 0.03, so cells sit near the crossover and any input change there flips an answer. **2026-12-12: the missing axis is coverage, and the form scored here is closed by measuring it (`results/rp-coverage-static-prior.log`).** `RP_COVER_H` in `tests/a740-rp-bench.c` scissors every draw to a band, leaving the render area and tile grid alone, and `TU_DEBUG=samples_prior` (diag 0040) runs the model twice more per decision.  On shape 3 (blended, no depth attachment, so licensed in 13/13 decisions) the estimate is exact at full coverage and over-credits by the coverage factor otherwise: at `cover_h=56` the counter is below a tenth of `pixels * drawcall_count`, and the estimate changes 13 of 13 decisions, always toward GMEM, where the counter answers SYSMEM in 13 of 13.  Priced at the top pstate on one `.so`: shipped against `TU_AUTOTUNE_ALGO=prefer_gmem` at that cell is **+37 448 ns, +108.1% gpu** (34 635 spread 729 against 72 083 spread 521), with the full-coverage control at -0.1% inside its spread, so the whole gap is the mode.  The gate is therefore not sufficient - it is satisfied by exactly the shape that breaks - and the cold-only use fails too, since at `cover_h=56` the three cold decisions would go GMEM against the counter's SYSMEM.  What survives: the sum over the pass' draws of their scissor clipped to the render area, which the driver holds at record time, matched the counter exactly in 10/10 sampled decisions of all eight cells and never changed an answer the counter had already answered.  Its residual risk is the clip, not the scissor: the sum bounds coverage by the scissor and not by the geometry, so a client that blends small quads inside a full-area scissor over-credits as badly as the naive input, and whether real clients scissor their blended passes is a client measurement (diag 0040's `measured/scissor` histogram, `>=4` bucket, is that case).  Value bound, from `results/rp-mode-startup-transient.log`: 3 frames per identity, so about 390 us once at 1280x720, which is why this row stays P2 and why the candidate is only worth building against a client census that shows identities churning.  **Built the same day as candidate 0092 and measured (`results/rp-cold-samples-bound-0092.log`):** `patches/candidate/0092-turnip-samples-bound-while-the-counter-is-empty.patch`, applied only where `mean_samples == 0`, only to a pass with a destination read, never with a depth or stencil write, and never when the scissor sum is not above the render area.  Cold cell (3 cycles = the whole transient), 1600x900, pinned to 680 MHz: gpu 498 906 -> 388 020 = **-22.2%**, and the same effect on one library with `TU_DEBUG=no_static_samples` as the only difference: +114 688 = +29.6% for turning the bound off.  Controls hold: the 1/16-coverage control reads +0.4% over 9 rounds (its 5-round series said +13.5%, which does not reproduce: a same-library both-arms run on that cell moves by 6 615 ns, so its floor is ~7 000 ns), depth-writing shape 2 reads 0.0%, and the 24-cycle steady cell is +0.0% with the two medians equal.  Command stream: with the knob off the candidate is byte-identical to p79 on shapes 0/2/3/5 (10/10, 10/10, 10/10, 11/11), and with the substitution on only the three cold submits change size while the steady submits keep their length and differ in relocated addresses alone.  So the row's remaining question is only value, not safety on a synthetic shape: 111 us once per identity, times a client's identity churn, and the scissor-vs-geometry over-credit is bounded to three frames by the same gate - diag 0040's `samples_prior` measured/scissor histogram is the client measurement that decides whether to stack it.  Correctness gate: the first revision crashed `dEQP-VK.renderpasses.dynamic_rendering.partial_secondary_cmd_buff.local_read.mapping_not_affecting_blend_state` (a secondary command buffer recording draws into someone else's pass instance has no `cmd->state.framebuffer`), fixed by gating the sum on that pointer; both arms then ran `dEQP-VK.renderpasses*` at 81 952 cases each with `no shared-case status changes` (Pass 53 778, Fail 22, all fragment-density-map, identical on both).  Re-measured on the fixed library: -26.3% cold shape 3, -17.5% mixed, +0.0% steady, +26.9% for turning the bound off on one library. |
| P1 | **A render pass recorded in a secondary command buffer never learns its render mode** - *priced 2026-12-11 and taken up as candidate 0091, which recovers 18.0% on that shape; demand on the real client is unestablished* | perf | `[measured]` `tu_autotune::on_submit` hands the queue the `autotune_ctx.batch` of the command buffers the submit was given (`tu_queue.cc:502`, then `tu_autotune.cc:2023` and `:2038`).  A secondary is not in that list - `tu_CmdExecuteCommands` merges command streams and visibility-stream patchpoints and copies `vsc_size` (`tu_cmd_buffer.cc:6878`) but never the batch - so the entries a secondary wrote are never read, `vkResetCommandBuffer` drops the context that held them (`tu_cmd_buffer.cc:4629`), and `mean_samples` stays 0: the estimator answers as if nothing was sampled.  Read out of the logging build, the identity `2a2b179e3828` warms into GMEM when recorded directly and never warms in a secondary, and all four shape-5 identities answer SYSMEM in every record (`results/secondary-cb-autotune-p78.log` sec. 2).  Priced on one `.so` (p78, `d2d52c98319a…`, environment-only arms, clocks pinned 680 MHz, ABBA 6 rounds, `tests/a740-rp-bench.c` extended with `RP_SECONDARY` and a third `RP_SIMULT_USE` value): shape 5 recorded directly against in a secondary **+1 281 978 ns (+22.92%)**, 5 592 734 against 6 874 712, 11.98x the candidate's own 107 031 ns spread; shape 0 (bins nothing) +1 588 ns of 689 739, so the indirection itself is near-free; with `TU_AUTOTUNE_ALGO=prefer_gmem` the secondary frame is 5 870 338, i.e. the algorithm recovers the whole loss, and the same pair holding GMEM prices the vis-stream patchpoint machinery at +4 453 ns against a 6 510 ns floor.  The secondary arm's 6 874 712 sits on the forced-SYSMEM rung of `results/simult-use-mode-p78.log` sec. 2, which is the independent confirmation that the loss is the mode.  Pixels are unchanged: shape 0 `RP_CHECK=1` gives six identical hashes on both arms. | Ceiling 1 281 978 ns, 18.6% of the secondary arm's frame on that shape; the mode gap is area- and draw-dependent, so this is not a constant (`results/rp-mode-map.log` has cells where SYSMEM is 7-116% faster).  **Realised by 0091: -1 232 578 ns (-18.02%) on that shape and -1 369 531 ns (-19.60%) at 1920x1080, and the secondary arm lands on the directly-recorded arm's number.** | Medium-high: the batch has to travel with a submit that may execute one secondary in several primaries at once, which is the same race the simultaneous-use refusal at `tu_autotune.cc:2305` names; a fence mismatch either loses samples or double-counts them. | A candidate needs `RP_SECONDARY=1` shape-5 ABBA at pinned clocks with no `TU_AUTOTUNE_ALGO` set, the battery, and CTS 953.  Two forms are plausible and neither is priced: hand the executed secondaries' batches to `on_submit` (the merge at `tu_cmd_buffer.cc:6878` already has the list), or keep one batch per primary and let secondaries write into it.  Demand is unestablished: no client measured in this repository records passes in secondaries, and vkd3d is a guess, not a trace.  **Built and priced 2026-12-11 as `patches/candidate/0091-turnip-secondary-cb-autotune-batch.patch`** (`trees/cand-0091` @ `9954a711593`, library `9339aeaf4e12…`): the primary adopts the batches of the secondaries it executes (including the ones they adopted, so a nested chain travels) and `on_submit` gives them the submit's fence, clearing the list at the handover so an already-read batch cannot be handed over twice, skipping any batch already active, and refusing a secondary recorded with `SIMULTANEOUS_USE` for the same reason `get_optimal_mode` refuses such a CB.  Gates on that arm: shape-0 `RP_CHECK` hashes identical on four arms, `scripts/cs-identity-check.sh` 8/8 dumps byte-identical on shapes 0 and 2 with `RP_SECONDARY=1` (the patch adds no packets), battery 28/28, CTS 953 572 Pass / 0 Fail / 381 NotSupported with `no shared-case status changes` against `results/raw/cts-953-p78/p78-953.qpa`, and `git apply --check` clean on the 0089+0090 stack.  CPU side unpriced: the bench's `record_ns` moves +30 us of a 16-pass cycle, which is the mode change (GMEM emits a binning pass), not the adoption.  Left: a cmd-cost arm that records secondaries, and the client-trace question.  `results/secondary-cb-autotune-0091.log`. |
| P3 | **Suballocator holds one BO, and the vis-stream pool only grows** - *pipeline pool: measured, taken up as candidate 0090, composes with 0089; vis pool: idle rollover churn found 2026-12-21, shipped as 0093 in p83* | perf/cpu+kernel | `[measured, candidate built]` for the pipeline pool: `tu_bo_suballocator` kept one running BO plus one cached BO (`tu_suballoc.cc:116`), and `dev->pipeline_suballoc` (`tu_device.cc:3229`, `default_size` 128 KiB) is where every pipeline's command blob and every shader binary are carved - 3.8 KiB of demand per pipeline.  Counters of `patches/diag/0036` plus the phase timers of `patches/diag/0039` (`results/pipe-create-residual-p78.log` sec. 2-3) said 32 objects for 1 152 created-and-destroyed pipelines, most of them lost with `slot_full_lost` because the one cache slot was taken, and priced that bucket at 2.55 us of a create plus 0.69 us of a destroy.  Candidate `patches/candidate/0090-turnip-pipeline-suballoc-wider-recycle.patch` gives the pool a budget (8 objects / 1 MiB, `TU_PIPELINE_SUBALLOC_CACHE_BOS` / `_KIB`): the census now sees `new=7` instead of 32, and paired A/B (`results/pipe-suballoc-cache-0090.log` sec. 1) gives **-4 306 ns of a 55 977 ns create (-7.7%) and -318 ns of a 770 ns destroy (-41%) per pipeline** at 128 pipelines per cycle, outside the base arm's own 3 210 ns / 166 ns minmaxes and negative in 6/6 rounds; at 32 per cycle it is inside the floor, as the counters predicted (`ceiling_of_wider_cache=1`).  A same-library control with the cache back to one slot moves -1 141 ns inside a 3 542 ns floor, so the code costs nothing and the win is the retained objects.  Retention measured from the kernel's own per-client account, not RSS (`mem:` lines added to the probe; RSS cannot see GEM pages): +512 KiB at the 128-per-cycle shape, +896 KiB at 1500 per cycle, i.e. the budget.  `[measured, corrected 2026-12-21]` for the visibility-stream pool (`results/vis-pool-rollover-0093.log`): the earlier `results/vis-pool-census-p78.log` (`patches/diag/0036`) gave `vis_stream_suballoc new=0` on shapes 0 and 5, 64 cycles, both with and without `VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT` (`RP_SIMULT_USE`, added to the bench for this), and `ceiling_of_wider_cache=0` for every pool; that counter only summed `free_last_slot_full`, not rollover in `tu_suballoc_bo_alloc`, so it could not see an exhausted BO. A rebuilt census that separates `rollover_idle` (`refcnt==1`) from `rollover_live` on the 47-patch p82 line (`8c2da312728`) with `RP_SECONDARY=1 RP_SIMULT_USE=2`, shape 5, 64 cycles, shows the combination does reach and bin: `visibility stream new=1 648 KiB`; natural `vis_stream_suballoc new=11 close=10`, `rollover=10 rollover_idle=10 rollover_live=0`, and `prefer_gmem` `new=22 close=21`, `rollover=21 rollover_idle=21 rollover_live=0`, `cached_free=0` in both. Every rollover destroys an idle 4 KiB BO and allocates another; the old `live_ref=126` is a suballocation count, not live BOs, and the \"every object live\" reading of `ceiling_of_wider_cache=0` is withdrawn. Candidate 0093 reuses that BO at offset 0 when the cache is empty and the size equals the fresh allocation size: census `new=1 close=0` in both modes with the same rollover counts and retained BO set. It is now shipped as `patches/0093-turnip-suballoc-recycle-idle-rollover.patch` in the staged (not published) `27.0.0-devel-p83`: gates on the release bytes `results/test-p83-ship.log`; no end-to-end gain claimed. The 10/21 removed GEM pairs price at 28.9 us each (`results/bo-cache-census.log`), a ceiling of 0.29/0.61 ms per 64-cycle run (4.5/9.5 us/cycle); paired ABBA at 680 MHz on fresh stock vs candidate (4 rounds per mode) is inside a multi-ms CPU floor and reads within noise on GPU, so no end-to-end speedup is claimed. Gates: cs-ID shapes 0/2/5 default 8/8, 8/8, 9/9 and natural flagged shape 5 9/9 byte-identical; flagged `prefer_gmem` 6/9, the three diffs only stale tail bytes past the written commands of the reused dumpable BO (equal length, used command bytes identical, both arms self-deterministic); shape-0 `RP_CHECK` hashes identical in both modes; battery 27/30 identical to stock; `git apply --check` clean on `8c2da312728`. Flag-vs-no-flag with the mode held GMEM remains +4 453 ns against a 6 510 ns spread (`results/secondary-cb-autotune-p78.log` sec. 4).  Side lead from the same pair, now priced: shape 5 with the flag is +24.58% `gpu_ns` on pinned clocks with one library on both arms, and 72% of that is the render mode the flag forces - see the SIMULTANEOUS_USE section below and `results/simult-use-mode-p78.log`. | Pipeline pool: 7.7% of pipeline creation for a client that creates and destroys them in cycles of ~128; nothing for a client that keeps them, because an object only reaches the cache when its last CPU reference goes away.  Less for a client whose per-cycle demand exceeds the budget (1 500 per cycle: 1 833 ns, inside the floor; doubling the budget to 16 objects / 2 MiB buys -1 638 ns more, priced on one library).  Vis pool: 10/21 idle rollovers per 64-cycle run in natural/gmem, bounded at 0.29/0.61 ms per run (4.5/9.5 us/cycle) by the measured 28.9 us GEM alloc+free pair; the A/B floor in the rp-bench vehicle is larger, so that ceiling is not resolved end-to-end. | Low for the pipeline pool, measured: no lifetime rule changes (an object is still recycled exactly when its last CPU reference goes away), command streams are byte-identical, the probe battery and CTS 953 are unchanged, and a pinned-clock frame pair is -104 ns against a 1 927 ns floor.  The cost is retained pages, which is what the byte budget bounds.  For 0093, the cache-empty and equal-size guards keep the retained BO set identical to the old path, the command stream changes only in stale unwritten tail bytes, the battery is identical, and no lifetime rule changes. | Pipeline pool done: budget in `tu_bo_suballocator` (`tu_bo_suballocator_set_cache`) plus the call for `pipeline_suballoc` in `tu_CreateDevice`; it composes with 0089 - the stack is -52 041 ns of a 57 080 ns create and 9 GEM objects for a 1 152-pipeline process (`results/stack-0089-0090-composition.log`).  The stack now carries its own CTS 953 run: 572 Pass / 0 Fail / 381 NotSupported over the same 953 case ids as `results/raw/cts-953-p78/p78-953.qpa`, `no shared-case status changes` (sec. 4 of that log).  Shipped 2026-12-11 as `27.0.0-devel-p79`: both files moved from `patches/candidate/` into `patches/`, the line is 52 files (`release-27.0.0-p79` @ `7194f5261b1`, library `3bb79edf70d7…`, applied diff `f1493e4d6cf8…`), and its tree equals the gated candidate stack hunk for hunk.  Re-gated on the release bytes: battery 28/28 twice (build bytes and the zip-extracted library), cs-ID 8/8, 8/8, 9/9 byte-identical at shapes 0/2/5 against p78, CTS 953 572 Pass / 0 Fail / 381 NotSupported with no shared-case status change against p78, the sparse and layout suite's verdict lines identical to the p78 run, a second clean build byte-identical, and on these bytes `pipeline_create` -51 767.6 ns (6 of 6 rounds) with the GPU frame pair +1 120 ns inside a 3 542 ns floor (`results/test-p79-ship.log`).  Vis pool: re-counted 2026-12-21 as idle rollover churn (`results/vis-pool-rollover-0093.log`), corrected above; shipped as 0093 in the staged p83 (`results/test-p83-ship.log`, zero retained-memory change, no end-to-end gain claimed). |
| P2 | **Sparse unbind: a bind to `VK_NULL_HANDLE` memory crashed the client, two sites** | correctness | `[measured]` both sites of one family, found by the 2026-12-09 sweep and reproduced by one probe (`tests/a740-sparse-unbind-probe.c`). Buffer: `tu_BindBufferMemory2` sets `buffer->bo = NULL` and then reports `buffer->bo->iova` unconditionally - `0075`, in the stack from p72, `results/sparse-unbind-crash-0075.log`. Image: `tu_image_bind` reads a NULL memory as the no-memory path, so it looks for `VkBindImageMemorySwapchainInfoKHR`, which an unbind does not carry, and a release build calls `wsi_common_get_memory()` on a NULL swapchain - `0077`, in the stack from p73, `results/sparse-image-unbind-crash-0077.log`. Both binds are legal (VUID only asks for the sparse-binding create bit, and `sparseBinding` is advertised). Probe rc 139 -> 0 in both `ext` and `noext` arms; CTS `sparse_resources` + `memory.binding` 6444 Pass / 0 Fail / 13294 NotSupported on both sides with no shared-case change. | A client that unbinds a tiled resource stops dying. No GPU price and no memory price: an unbind records no packets. | Low: one guard on a path that previously faulted, and it needs the sparse create flag, so swapchain binds and deferred ANB images keep the old path. | Both shipped. Left in the family: `vkQueueBindSparse` residency binds are a separate path this did not test, and no Android build was run (no Bionic runtime here). |
| P3 | **Sweep bug list: FDM `size == 0` sub-stream division, dead dynamic-state entry points** | correctness | `[code]` `tu_pipeline.cc:3025` calls `tu_cs_begin_sub_stream(&cmd->sub_cs, size, cs)` before `if (size == 0) return;`, and `tu_cs_begin_sub_stream_aligned` evaluates `(size - offset) % size` (`tu_cs.cc:369`); `size` is 0 when `vp->scissor_count == 0` (`tu6_scissor_size`, :2890). Also `tu_cmd_dynamic_state` (`tu_cmd_buffer.cc:4811`) and `tu_cmd_end_dynamic_state` (:4831) have no callers anywhere in `src/freedreno`.  A third site, found by running a secondary command buffer on p78 bytes 2026-12-11 (`results/secondary-cb-autotune-p78.log` sec. 5): `tu_BeginCommandBuffer` reads `pInheritanceInfo->pipelineStatistics` (`tu_cmd_buffer.cc:4796`) and `->occlusionQueryEnable` (`:4799`) unconditionally for every secondary, with only `assert(pBeginInfo->pInheritanceInfo)` (`:4793`) above them, which NDEBUG removes.  Correction (2026-12-27): an earlier reading called `pInheritanceInfo = NULL` on a secondary legal; it is not. `VUID-vkBeginCommandBuffer-commandBuffer-00051` (present since Vulkan 1.0) requires a valid `pInheritanceInfo` for every secondary, so the segfault is on invalid usage. RADV/ANV/nvk dereference unconditionally as well; per the repo rules this is hardening against invalid usage, never a conformance fix.  The guard branch `rm/tu-sec-inherit-null` (mesa-fork `36a3e1f44ae`) was deleted 2026-12-27 in the fiction/overhead cleanup; the idea and its rejection are recorded in `patches/dropped/README.md`.  The probe is relabeled informational.  Probed: `tests/a740-sec-inherit-probe.c` (new) makes that call with a `SIGSEGV` handler that names the module and pc from `dladdr`; rc 139 on `out/p78` (`si_addr=0x30`, pc = `tu_BeginCommandBuffer+0xb4`) and rc 139 the same way on stock Mesa 27 (pc = `tu_BeginCommandBuffer+0xb4`), where the faulting instruction is the same `ldr w1, [x3, #48]` with `x3` the NULL pointer, so the fault is upstream, not ours.  Raw and the disassembly: `results/secondary-cb-autotune-p78.log` sec. 5. The third and fourth bugs of the same sweep, both sparse-unbind NULL derefs, are fixed and shipped: 0075 from p72 (`results/sparse-unbind-crash-0075.log`) and 0077 from p73 (`results/sparse-image-unbind-crash-0077.log`). | Nothing for vkd3d (the FDM path is unreachable for it); the dead code is hygiene. | Low. | Fix upstream by moving the `size == 0` test above the sub-stream call. No local build: the path needs a fragment density map, and the sweep measured that our client never creates one. Spec check 2026-12-28 (primary source: Khronos `vk.xml`, main branch, fetched to `/tmp/opencode/vk.xml`): the registry carries **no VUID at all** on `VkPipelineViewportStateCreateInfo` - nothing requires `scissorCount > 0`, both count members are `optional`, and the struct block has no `<usage>` clauses - so a zero scissor count is not a forbidden shape, but no VU defines its rendering outcome either. The sub-stream division fix is therefore hardening in the undefined region per AGENTS.md, never a conformance fix, and the path stays unreachable for our clients and for vkd3d. |
| P3 | **Fragment shader interlock / ROV feasibility** | capability/perf-enabling | `[measured/code]` vkd3d reports ROV support only with `fragmentShaderPixelInterlock && fragmentShaderSampleInterlock` (`vkd3d-proton/libs/vkd3d/device.c:9275`); missing interlock caps FL 12_1. Turnip A740 dump lacks EXT_fragment_shader_interlock. | Unlocks FL 12_1 / ROV workloads; avoids ROV PSO creation failure. | High: tiler ordering semantics and HW feasibility uncertain. | Feasibility spike first: HW/register docs, CTS expectations, small prototype; do not advertise before correctness. |
| P3 | **Fragment shader barycentric** | capability | `[code]` Cheaper than it looked, and dearer: the driver exposes neither `VK_EXT/KHR_fragment_shader_barycentric` *nor* `VK_EXT_mesh_shader` (223 extensions, `vulkaninfo` on the p61 `.so`), so vkd3d-proton's "no barys but mesh shaders → disable mesh shaders" UE5 trap (`libs/vkd3d/device_workarounds.c:1074-1082`) never fires here and nothing else is gated by its absence. The claim that ir3 "already emits barycentric system values" covers only the **vec2 interpolation** sysvals (`nir_intrinsic_load_barycentric_{pixel,sample,centroid}`, `ir3_compiler_nir.c:2915-2917`); the extension's per-primitive weights lower to the **vec3** `load_barycentric_coord_*`, which ir3 does not handle at all, and no register in the a7xx database mentions barycentrics. vkd3d-proton cannot emulate it for us either: `BarycentricsSupported = fragmentShaderBarycentric \|\| d3d12_device_allow_emulated_barycentrics()`, and that emulation needs AMD vendorID + `VK_AMD_shader_explicit_vertex_parameter` + `minSubgroupSize == 32` (`device_workarounds.c:1176-1182`). | Avoids shader failure for `SV_Barycentrics` users; **no GPU-time win for any workload measured here**. | High: a NIR lowering of `load_barycentric_coord_*` (RADV needs its own pass, `radv_nir_lower_fs_barycentric`, `radv_shader_graphics.c:1945`), per-vertex FS attribute plumbing, the feature struct, and the whole `dEQP-VK.fragment_shader_barycentric.*` group including MSAA sample-position semantics; HW support unproven. | Reopen only on evidence from the client: run the game with `VKD3D_DEBUG=warn` and look for `Attempting to use barycentrics in shader %016..., but this is not supported` (`device.c:10768`). Documented demand is one title (Crimson Desert, `device_workarounds.c:186-191`), handled upstream by an AMD-only RDNA1-compat path. |
| P3 | **MSM calibrated timestamps** | capability/correctness | `[code]` KGSL has calibrated timestamps; MSM does not. vkd3d uses calibrated timestamps for clock calibration/present timing. | Better timestamp/present-timing behavior for vkd3d/profilers. | Medium: needs MSM time-domain semantics. | Implement MSM backend only with clear GPU/CPU domain mapping; validate against timestamp calibration tests. |
| P3 | **RT pipeline / DXR** | capability | `[code]` A740 has ray_query/AS-related props; RT pipeline not exposed. vkd3d DXR tier requires KHR_ray_tracing_pipeline. | Major capability gap, but not a small optimization. | Very high. | Separate project; not part of general perf backlog. |

## Suggested Execution Order

1. **Instrumentation first**: packet/flush/state counters, staging-blit reason census, submit allocation/failure logs. No semantic changes.
2. **Robustness fix**: investigate and handle `flush_submit_list -12` under memory pressure.
3. **Low-risk perf wins**: clear command-stream compaction, staging-blit avoidance where obviously safe, dirty-state granularity after profiling.
4. **Large features**: interlock/barycentric/calibrated timestamps/RT only with dedicated feasibility and CTS plans.

## Measurement Rules

- Compare only inside one driver build; warm pipeline/vkd3d caches before A/B.
- A cell of ~35 us recorded over three GPU cycles is bimodal and its own floor is ~7 000 ns (about 19%): establish it with a same-library both-arms run before calling a control's movement a finding (`results/rp-cold-samples-bound-0092.log`, `results/raw/rp-bench/cover56-noise`).
- Use p25 over a fixed window and ignore contaminated runs (swap storm, GPU clock collapse, zombie process).
- For RE4 on this unit the fixed window is `WIN=90:160`, not the 40-50 s default: 40-50 s sits inside the game's page-in storm (40-76 k pages of direct reclaim per round) while 90-160 s reclaims nothing, holds MemAvailable above 1.2 GiB and is 5.5x tighter (0.11 fps same-side spread against 0.60) - `results/re4-lrz.log`. A round with no sampler is not a clean round: the report says `memory unproven`, which is not the same statement.
- A game launch used for measurement always carries a timer. A run nobody is watching holds the GPU (one workload at a time is a rule here, not a preference) and about 6 GiB of the 7.3 GiB board; `scripts/run-game.sh` refuses a no-timer length that did not come from a terminal unless the caller says `NO_TIMER_OK=1`.
- For driver CPU work, record both native and FEX/translation cases; native-only microbench can understate real overhead.
- Treat packet-count wins as provisional until end-to-end fps/power/latency is measured.
- For correctness-sensitive areas (barriers, flushes, UBWC, resolves), require relevant CTS/Vulkan tests or targeted repros before claiming win.
- For game rounds, record memory state the way clock state is recorded: free RAM at launch and reclaim inside the window.  RE4 wants 5.8-6.7 GiB of a 7.3 GiB unit, so a series run with the agent open (~3.0 GiB available) measures reclaim and is thrown away; `scripts/with-agent-off.sh --min-avail 4 --clean-tmp` supplies the precondition and `scripts/game-menu-ab-report.py` marks the rounds that failed it anyway.  Two rules that measurement added: the window must be gated on the scene (RE4 reaches the menu at 40-60 s, so a fixed 40-50 s window prints 26 or 83 fps from one build), and the first round after a cache wipe pays for the wipe (PSI mem 13.8%, 701 504 pages scanned directly) and is dropped.

## Immediate Next Patch Candidates (small, concrete)

Status 2026-11-30: flush/copy audit was completed in `turnip-patches/docs/a740-flush-copy-audit.md`. 0015-0026 are applied in `a740-opt` and pushed to `keks2293/mesa-src`: 0015 CCU invalidate cleanup, 0016 dst swapped-format mutability fix, 0017 dst UBWC-reinterpretation mutability fix, 0018 moves the copy-path reinterpretation rule into one function and uses the gen2 compat-type check; the gen3 blanket widening was reverted, 0019 swaps the GMEM clear loops so per-attachment state is emitted once per attachment rather than once per clear rect, 0020 hoists the slow-path GMEM store wait out of the layer loop, 0021 hoists GMEM clear resolve IDs and masks out of the rect/layer loops, 0022 batches non-rotated unaligned-VA image-to-buffer copies when the pitch is aligned, 0023 narrows the post-secondary dirty reset to a fixed mandatory mask, 0024 hoists the slow-path GMEM store sync across attachments, 0025 hoists generic-clear resolve IDs, format and write mask out of the rect/layer loops, 0026 hoists generic clear color/event setup out of the layer loop. All built/smoke-tested; probe/sparse unchanged; 0016/0017 latent on stock A740/gen2 default layouts; 0018 RE4 census found no staging signal, but an isolated gen2 copy benchmark now shows -66.84% GPU p5 and -38.66% CPU p5 on the same-compat UBWC path; a targeted 953-case CTS run on `a740-opt-no0009` now reports 553 Pass / 0 Fail / 400 NotSupported (`results/cts-a740-opt-no0009.log`). A deterministic Vulkan benchmark is complete (`results/bench-a740-candidates.log`, `docs/a740-cts-bench-validation.md`): stable wins on the unaligned image-to-buffer path and forced slow GMEM stores; no stable default-clear, secondary, or cmdbuf win. A driver-only WFI census (`results/wfi-census.log`) found no safe narrow WFI reduction and closed that line as a negative diagnostic result. No FPS claim. Generic counters are not added unless a future change needs a baseline. A driver-only GMEM allocation census (`results/gmem-alloc-census.log`) found no unused GMEM blocks in the deterministic workloads, so the `tu_render_pass_gmem_config()` TODO is closed for this workload set without a semantic change. A render-mode/tiling architecture audit (`docs/a740-architecture-audit.md`, `results/architecture-audit.log`) confirmed the default sysmem choice for `clear`/`secondary`, rejected forced FDM and binning changes here, and found one synthetic signal: forced GMEM is -6.02% GPU p5 on repeated tiny `cmdbuf` renderpasses. That is a narrow autotuner follow-up, not a global heuristic change. The final read-only audit candidate is now 0048: a gated 3D/MSAA slow GMEM store setup hoist with packet-count proof, green targeted CTS, and a bimodal synthetic benchmark (GPU p5 -41.22% in 8/8 rounds, no stable median/FPS claim); no driver-only setup-hoist candidate remains open.  **2026-12-03: 0048 is shipped on the line** - the bimodality did not reproduce once each round carried its clock state (8/8 rounds in 12 083..12 135 ns, -41.01% against its own base, -42.08% rebased onto 0061, neutral control on the non-MSAA frame), and four gates are clean on the rebased build; `results/bench-0048-reprice.log`, audit 12.29.

1. CTS correctness gate for 0015-0024 is green on the targeted 953-case subset (0 Fail); a 7200 s full-CTS run was partial but found no 0030 regression among the 542 failures it reached, and all of those failures also fail on base (`results/cts-0030-full-summary.log`); the gen3 widening was reverted, so no gen3 correctness run is pending for 0018. The `TU_DEBUG=perf` UBWC-staging census for 0018 found zero hits in RE4, but the isolated gen2 copy benchmark now measures -66.84% GPU p5 and -38.66% CPU p5 in 6/6 rounds (`results/bench-0018-gen2.log`). The deterministic benchmark is complete; no game A/B was run.
2. Keep the extended `tests/a740-clear-attachments-probe.c` coverage (D32_SFLOAT_S8_UINT, a three-layer multiview case, forced `TU_DEBUG=gmem,fdm`, and forced `TU_DEBUG=gmem,unaligned_store`), `tests/a740-unaligned-i2b-probe.c`, `tests/a740-secondary-dirty-probe.c` and `tests/a740-secondary-tessellation-suspend-probe.c` in the 0019-0026 regression set; the tessellation/suspend-resume secondary probe is 16/16 pixel-exact on base and candidate; gen3 coverage is out of scope.
3. Do not add a generic staging-blit reason census: the 0018 census found no signal in RE4 and the direction was rejected as not useful. Revisit only with a concrete staging-copy change to measure.
4. Detailed -12 submit diagnostics are in place (`results/submit-oom-diagnostic.log`); the original prefix points at the freedreno DRM `flush_submit_list`, not turnip. Controlled BO/pressure probes did not reproduce -12, so wait for a real `FD_DBG_SUBMIT` failure log before considering a semantic change.
5. Narrow packet accounting was added for 0020/0022/0024 with RD dumps and `cffdump`; reuse `results/rd/` and the same decode recipe for any later flush/cache-state patch. Do not turn it into a generic counter.
6. The architecture-audit `cmdbuf` signal is now an opt-in candidate (0030), not a global rule change: repeated tiny clear renderpasses prefer GMEM on A740 in synthetic ns. Do not change the default `Too few draws to tune` rule; keep the profiled-only gate and its CPU cost explicit.

## RE4 0018 census (A740, 2026-11-30)

- **Goal**: check whether 0018 removes real `vkCmdCopyImage` UBWC-staging in RE4.
- **Builds**: persistent artifacts, WSI x11/wayland, `TU_DEBUG=perf`, MangoHud log enabled.
  - `base0017`: pre-0018 (`1f8011d4ddf`) in `out/base0017/`, plus a local debug-only instrumentation patch adding the same `copy_image_to_image: staging between UBWC formats ...` perf_debug string (base0017 itself did not have that log).
  - `copy0018c-ab`: 0018 candidate (`dc7a744a43b`) in `out/copy0018c/`.
- **Runs** (no fixed scene/save, not an FPS A/B):
  - base0017-instr, 100s timeout: `exit=124`, `ubwc_staging=0`, raw `results/raw/game-patched-base0017-instr.log`, hud `/tmp/opencode/mangologs/re4_2026-11-30_00-21-18_summary.csv`.
  - copy0018c-ab, 100s timeout (user-requested): `exit=0`, `ubwc_staging=0`, raw `results/raw/game-patched-copy0018c-ab.log`, hud `/tmp/opencode/mangologs/re4_2026-11-30_00-15-35.csv`.
  - Earlier base0017 150s run was not comparable for this signal because pre-0018 lacked the perf_debug string.
- **Result**: no `staging between UBWC formats` signal in either instrumented 100s run. 0018 shows no measured RE4 profit here. Not evidence of FPS parity/regression because scene/window differed.

## A740 architecture audit (2026-11-30)

- **Goal**: decide whether render-mode/tiling decisions are optimal for A740/gen2 without a game run.
- **Evidence**: `docs/a740-architecture-audit.md`, `results/architecture-audit.log`, `patches/diag/0029-architecture-audit.patch`, `scripts/run-architecture-audit.sh`.
- **Decision census**: all deterministic workloads chose sysmem with reason `Too few draws to tune`; hardware line `tile_align=96x32`, `gmem_size=3145728`, `color_ccu_offset=3096576`, `depth_ccu_offset=2899968`.
- **Result**: forced GMEM is much worse on `clear` (+110.61% GPU p5) and `secondary` (+56.33% GPU p5); forced FDM is worse again. Binning toggles are noise-level. `cmdbuf` is the only positive signal: forced GMEM -6.02% GPU p5, 4/4 rounds, but CPU is inconclusive and the workload is a synthetic repeated tiny clear renderpass.
- **Conclusion**: keep the current global heuristic. Reopen only as a narrow small-renderpass autotuner experiment with CTS and deterministic A/B; no FPS claim.
- **Packet follow-up**: `results/architecture-packet-diff.log` shows the `cmdbuf` win comes from an extra barrier-induced CCU invalidate pair paid by sysmem on every repeated clear pass; `secondary` has no such barrier, so forced GMEM only adds resolve packets and is much slower.

## 0030 profiled small-RP tuning (A740, 2026-11-30)

- **Change**: `PROFILED` and `PROFILED_IMM` autotune algorithms imply `tune_small`; the default bandwidth path is untouched. Patch `patches/candidate/0030-turnip-profiled-small-rp.patch`.
- **Evidence**: `docs/a740-small-rp-autotune.md`, `results/bench-0030-small-rp.log`, `results/cts-0030-profiled.log`.
- **Benchmark**: under `TU_AUTOTUNE_ALGO=profiled`, repeated tiny clear passes improve -4.65% GPU p5 in 4/4 rounds, but CPU p5 rises +10.46%. `secondary` (+3.09% GPU p5) and `clear` (+0.69%) are not improved; default-env controls are unchanged. Mode histogram: candidate picks GMEM for 27/64 `cmdbuf` passes and leaves the single-pass controls at sysmem.
- **Validation**: targeted 953-case CTS with the profiled env: 553 Pass / 0 Fail / 400 NotSupported, identical to the baseline case list. A 7200 s full-CTS run timed out after 622781 Pass / 542 Fail / 871278 NotSupported; all 542 failures also fail on base. Later: `results/cts-0030-full-summary.log`, `results/cts-0030-fullfail-summary.log`.
- **Decision (2026-12-27, superseding the 2026-11-30 keep)**: deleted in the fiction/overhead cleanup - +10.46% CPU p5 on its own target shape, and the tuner direction is closed; record in `patches/dropped/README.md`. Do not enable small-RP tuning for the default bandwidth heuristic and do not describe the result as an FPS win.

## 0018 gen2 copy benchmark (A740, 2026-11-30)

- **Goal**: isolate 0018 from the rest of the candidate stack and measure its gen2 profit on the path it actually changes.
- **Builds**: clean podman builds with build/ccache under `/tmp` and `-j2`, both with 0009 reverted; only source delta is 0018.
  - pre-0018: `1f8011d4ddf52604199a256f37453d87b02a8e0c`, `out/base0017-no0009/`, sha256 `258396512b7a88c66fbdee767eab60b51f3f33032e36b78b254f4fa364c62611`.
  - 0018: `dc7a744a43b3bd571845013eff50e82e63744e97`, `out/0018-no0009/`, sha256 `0ed5fbde72ad18f530cb801de033e4ac950d98b52f06348fca55297642dc7b8a`.
- **Workload**: `tests/a740-0018-copy-bench.c` copies between non-mutable, tiled, UBWC `R8G8B8A8_UNORM` and `R8G8B8A8_UINT` images. Both map to the same gen2 `fd6_ubwc_compat_mode()`, so 0018 replaces two blits via a linear scratch BO plus CCU clean/invalidate/WFI with one direct reinterpretation blit per copy. Image memreq is 1056768 B against 1048576 B linear; byte-exact readback passes before timing.
- **Path proof**: the instrumented pre-0018 driver `out/base0017` (sha256 `a754c7eaa9585997b2753aa1b7ed038ea76dbdb6839dbe735a71456233111b41`) logs four `staging between UBWC formats` messages with `TU_DEBUG=perf`; the clean 0018 driver logs zero. Raw logs: `results/raw/bench/0018-perf/`.
- **Result**: 6/6 alternating rounds faster. GPU p5 38775 -> 116926 ns (-66.84%), GPU median -66.82%; CPU p5 108359 -> 176666 ns (-38.66%). Full summary: `results/bench-0018-gen2.log`, raw runs under `results/raw/bench/0018-copy/`.
- **Boundary**: this is a synthetic copy microbenchmark, not an FPS claim. The RE4 census found zero staging hits, so no game-level gain is implied; the gen3 widening was reverted and there is no gen3 hardware in scope.

## RE4 0009 NV12 tiling A/B (A740, 2026-11-30)

- **Goal**: check whether the suspected cutscene drop after 0009 comes from
  keeping NV12 + MUTABLE tiled (`TILE6_3`) rather than from path availability.
- **Builds**: three ICDs from the ship stack `1b007224a0a` (0001-0014) in
  `out/nv12-ab/`: `tiled` (0009 applied), `fallback` (0009 reverted, sparse
  create rejected) and `linear` (0009 reverted plus a diagnostic sparse-gate
  bypass). Diagnostic diffs are in `patches/diag/`; details in
  `docs/re4-nv12-ab-kit.md`.
- **Runs**: two 100 s rounds (second in reverse order), DirectX12,
  `HUDINTERVAL=100`, `ram,vram` in the MangoHud config. All loaded the intended
  ICD; hashes are in `results/raw/nv12ab-sha256.txt`.
- **Result**: the ordering flips between rounds. Round 1 favours `fallback`,
  round 2 favours `tiled`; `linear` is middle then last. The 40-50 s menu
  control also flips, and RAM/VRAM are identical. No stable FPS difference is
  attributable to the NV12 layout.
- **Conclusion**: the hypothesis is not supported; do not claim a 0009
  cutscene regression from these runs. See `docs/re4-nv12-ab-kit.md` for the
  numbers and the conditions under which a future A/B would be meaningful.
- **Decision**: 0009 was dropped from the working stack anyway as a
  conservative choice, not as a measured FPS improvement. The patch lives in
  the header of `patches/0009-*.patch`, which carries the drop note; p14 remains historically unchanged. Build and probe
  results for the 0009-less stack are in `results/test-ship-no0009.log`.
- **Status 2026-12-04, closes this line**: the drop note's own gate ran natively
  (`tests/a740-nv12-bench.c`) - byte-exact plane views over a tiled mutable NV12,
  and an ABBA price against the p61 line: mutable texel path -17.55% gpu_ns,
  layout-mismatch copy -53.75%, plain control neutral (`results/nv12-0009-ab.log`).
  0009 is restored into the ship stack and ships in `27.0.0-devel-p62`; the RE4
  question stays closed as designed - those windows carried no NV12 traffic.

## 0019 GMEM clear loop swap (A740, 2026-11-30)

- **Change**: `tu_clear_gmem_attachments()` now walks attachment -> rect. Per-attachment trace markers, `A6XX_RB_RESOLVE_GMEM_BUFFER_INFO` and the GMEM blit flush are emitted once per attachment; only resolve coordinates, layer mask and clear packets are emitted per rect/layer. The resolve group still sees formats in the same first-use order.
- **Artifact**: `out/clearcs-0019/freedreno_icd.hostout.json`, built from base `dc7a744a43b` in podman with `-j2`, build/ccache under `/tmp`.
- **Validation**: `tests/a740-clear-attachments-probe.c` passes with zero mismatches on two RGBA8 attachments/three rects, a two-layer multiview image/two rects, and D32_SFLOAT_S8_UINT depth+stencil/two rects, both for 0019 and the 0018c baseline. `TU_DEBUG=gmem` + `TU_DBG_RM_HIST=1` confirms the GMEM path; adding `fdm` also passes. Copy-mutable probe unchanged; sparse probe aborts at the same pre-existing `fdl_cpp_shift` assertion on both drivers.
- **CTS status**: targeted 953-case subset (copy/blit/sync/cmdbuf/clear) passed with 0 failures on `a740-opt-no0009` (`results/cts-a740-opt-no0009.log`). Benchmark result below.
- **Benchmark status**: Default-path clear benchmark is flat; the forced slow GMEM store path is -15.36% GPU and -11.87% CPU median-of-rounds (`results/bench-a740-candidates.log`). No FPS claim.

## 0020 GMEM store sync hoist (A740, 2026-11-30)

- **Change**: in the slow `tu_store_gmem_attachment()` path, the `FD_CACHE_INVALIDATE` / `FD_CCU_CLEAN_BLIT_CACHE` / WFI wait is emitted once before the layer loop instead of once per `store_cp_blit()` call. The per-store trailing `FD_CCU_CLEAN_COLOR` is unchanged.
- **Artifact**: `out/storesync-0020/freedreno_icd.hostout.json`, built from base `81d8f1baf8d` in podman with `-j2`, build/ccache under `/tmp`.
- **Validation**: `tests/a740-clear-attachments-probe.c` with `TU_DEBUG=gmem,unaligned_store` (forced slow store path) passes with zero mismatches on all three cases, both for 0020 and the 0019 baseline; the multiview case now uses three layers to exercise the hoist, and adding `fdm` also passes. Copy-mutable probe 0 FAIL/0 SKIP; sparse probe output identical to 0018c apart from the ICD path, including the same pre-existing `fdl_cpp_shift` abort.
- **Packet count**: RD dump of the forced-slow-path probe shows CACHE_INVALIDATE7 13 -> 8, CCU_RESOLVE_CLEAN 14 -> 9 and CP_WAIT_FOR_IDLE 31 -> 26 (`docs/a740-packet-count-evidence.md`).
- **CTS status**: targeted 953-case subset (depth/stencil, MSAA resolve, sync/cmdbuf) passed with 0 failures on `a740-opt-no0009` (`results/cts-a740-opt-no0009.log`). Benchmark result below.
- **Benchmark status**: Forced slow GMEM store benchmark is -15.36% GPU and -11.87% CPU median-of-rounds (`results/bench-a740-candidates.log`). No FPS claim.

## 0021 GMEM clear ID hoist (A740, 2026-11-30)

- **Change**: in `tu_clear_gmem_attachments()`, aspect mask, pipe/write mask and resolve-group buffer IDs are computed once per attachment before the rect/layer loops instead of once per rect/layer. First-use order in the resolve group is unchanged.
- **Artifact**: `out/clearids-0021/freedreno_icd.hostout.json`, built from base `42b1553b995` in podman with `-j2`, build/ccache under `/tmp`.
- **Validation**: `tests/a740-clear-attachments-probe.c` passes with zero mismatches under `TU_DEBUG=gmem`, `gmem,fdm` and `gmem,unaligned_store`, including the three-layer multiview and D32S8 depth+stencil cases. Copy-mutable probe 0 FAIL/0 SKIP; sparse probe output identical to 0018c apart from the ICD path, including the same pre-existing `fdl_cpp_shift` abort.
- **CTS status**: targeted 953-case subset (copy/blit/sync/cmdbuf/clear) passed with 0 failures on `a740-opt-no0009` (`results/cts-a740-opt-no0009.log`). Benchmark result below.
- **Benchmark status**: Default-path clear benchmark is flat; forced slow and FDM clear paths show small-to-clear stack wins (`results/bench-a740-candidates.log`). No FPS claim.

## 0022 unaligned image-to-buffer row batching (A740, 2026-11-30)

- **Change**: non-rotated `tu_copy_image_to_buffer()` copies with unaligned destination VA but a 64-byte-aligned pitch emit one multi-row blit instead of one blit per row. The per-row fallback remains for rotated copies and unaligned pitch; `MAX_VIEWPORT_SIZE` overflow handling is preserved.
- **Artifact**: `out/unaligned-i2b-0022/freedreno_icd.hostout.json`, built from base `5b66e268f2f` in podman with `-j2`, build/ccache under `/tmp`.
- **Validation**: new `tests/a740-unaligned-i2b-probe.c` compares aligned, unaligned-VA and unaligned VA+pitch copies with disjoint destinations: 0 mismatches on both the candidate and the 0021 baseline. Clear-attachments probe with `TU_DEBUG=gmem,unaligned_store` passes; copy-mutable probe 0 FAIL/0 SKIP; sparse probe output identical to 0018c apart from the ICD path, including the same pre-existing `fdl_cpp_shift` abort.
- **Packet count**: RD dump shows CP_BLIT 514 -> 259 over the whole probe, consistent with the 256-row unaligned-VA copy becoming one blit (`docs/a740-packet-count-evidence.md`).
- **CTS status**: targeted 953-case subset (copy/blit/sync) passed with 0 failures on `a740-opt-no0009` (`results/cts-a740-opt-no0009.log`). Benchmark result below.
- **Benchmark status**: Unaligned image-to-buffer benchmark: -80.19% GPU and -64.09% CPU median-of-rounds, stable in 4/4 rounds (`results/bench-a740-candidates.log`).

## 0023 secondary dirty narrowing (A740, 2026-11-30)

- **Change**: `tu_CmdExecuteCommands()` ORs a fixed mandatory dirty mask onto the primary's pending bits instead of replacing all bits with `~0u`. The mask forces `DRAW_STATE`, `COMPUTE_DESC_SETS`, `PROGRAM`, `TES`, `TCS`, `LRZ` and `FS`; all other bits are regeneration inputs for the primary's cached IBs and are re-emitted by `DRAW_STATE`.
- **Artifact**: `out/secondary-dirty-0023/freedreno_icd.hostout.json`, built from base `9e0858afd0b` in podman with `-j2`, build/ccache under `/tmp`.
- **Validation**: new `tests/a740-secondary-dirty-probe.c` covers a graphics secondary that changes pipeline, vertex buffer and push constants, and a compute secondary that changes descriptor sets. Primary draws/dispatches after `vkCmdExecuteCommands()` are correct with 0 mismatches on both the candidate and the 0022 baseline, plain and with `TU_DEBUG=gmem`. Clear-attachments probe with `TU_DEBUG=gmem,unaligned_store` passes; copy-mutable probe 0 FAIL/0 SKIP; sparse probe output identical to 0018c apart from the ICD path, including the same pre-existing `fdl_cpp_shift` abort.
- **CTS status**: targeted 953-case subset (command-buffer/sync/multiview) passed with 0 failures on `a740-opt-no0009` (`results/cts-a740-opt-no0009.log`). Tessellation and suspend/resume coverage is now closed by the targeted probe below; benchmark result below.
- **Benchmark status**: Graphics secondary benchmark: p5 is unchanged (-0.55% GPU, -2.30% CPU); high medians are intermittent outliers, so no stable win is claimed (`results/bench-a740-candidates.log`).

## 0023 tessellation and suspend/resume coverage (A740, 2026-11-30)

- **Gap closed**: `tests/a740-secondary-tessellation-suspend-probe.c` covers a patch-list TCS/TES primary pipeline followed by a non-tessellation secondary and an unrebound final primary draw, plus a valid three-section dynamic-rendering suspend/resume chain (`SUSPENDING`, `RESUMING|SUSPENDING` with the secondary, `RESUMING`) around the same state sequence.
- **Result**: 16/16 pixel-exact PASS runs on the 0022 baseline and the 0023 candidate, plain and with `TU_DEBUG=gmem`; the no-tessellation and no-secondary controls change exactly one expected pixel each. See `results/secondary-tess-suspend-0023.log`.
- **Interpretation**: no new state-loss or GMEM-path regression from the narrowed dirty mask. This is correctness coverage only; no FPS claim.

## 0024 GMEM store sync batch hoist (A740, 2026-11-30)

- **Change**: `tu6_emit_gmem_stores()` emits the slow-path `FD_CACHE_INVALIDATE` / `FD_CCU_CLEAN_BLIT_CACHE` / WFI triplet once for the whole store batch and passes `emit_sync=false` to each qualifying attachment. The hoist is limited to A7xx+, non-FDM, non-conditional, non-MSAA stores and batches without a GMEM->GMEM resolve load; any other case keeps the 0020 per-attachment sync. A shared fast-path predicate prevents the caller and store path from drifting.
- **Artifact**: `out/storebatch-0024/freedreno_icd.hostout.json`, built from base `9b2b1975879` in podman with `-j2`, build/ccache under `/tmp`.
- **Validation**: clear-attachments probe passes with 0 mismatches on the candidate and the 0023 baseline under forced `gmem,unaligned_store`, plus a `gmem,fdm` run. Copy-mutable probe 0 FAIL/0 SKIP; secondary-dirty probe PASS; sparse probe identical to 0018c apart from the ICD path, including the same pre-existing `fdl_cpp_shift` abort.
- **Packet count**: CACHE_INVALIDATE7 8 -> 7, CCU_RESOLVE_CLEAN 9 -> 8 and CP_WAIT_FOR_IDLE 26 -> 25 over the whole probe (`docs/a740-packet-count-evidence.md`). The two-RGBA8-attachment case shares one sync; multiview and conditional D32S8 stores are unchanged.
- **CTS status**: targeted 953-case subset (depth/stencil, MSAA, multi-attachment store paths) passed with 0 failures on `a740-opt-no0009` (`results/cts-a740-opt-no0009.log`). Benchmark result below.
- **Benchmark status**: Forced slow GMEM store benchmark is -15.36% GPU and -11.87% CPU median-of-rounds; this batch hoist shares that win with 0019-0021 (`results/bench-a740-candidates.log`). No FPS claim.

## 0025 generic clear ID hoist (A740, 2026-11-30)

- **Change**: `tu_clear_attachments_generic()` and `tu7_generic_clear_attachment()` resolve the pipe format, aspect write mask and resolve-buffer IDs once per attachment before the rect/layer loops, then pass a small state struct to the per-layer helper. First-use order in the resolve group is unchanged (D32 depth, then S8 stencil, or one color ID).
- **Artifact**: `out/generic-clear-0025/freedreno_icd.hostout.json`, built from base `c855f09aab3` in podman with `-j2`, build/ccache under `/tmp`.
- **Validation**: clear-attachments probe passes with 0 mismatches under forced `gmem,unaligned_store` and `gmem,fdm`; copy-mutable probe 0 FAIL/0 SKIP; secondary-dirty probe PASS; sparse probe identical to 0018c apart from the ICD path, including the same pre-existing `fdl_cpp_shift` abort.
- **Packet count**: unchanged from the 0024 candidate (CACHE_INVALIDATE7 7, CCU_RESOLVE_CLEAN 8, CP_WAIT_FOR_IDLE 25, CP_BLIT 22, `RB_RESOLVE_CLEAR_COLOR_DW0` 24, `RB_RESOLVE_OPERATION` 30, `RB_RESOLVE_SYSTEM_BUFFER_INFO` 34, `CCU_RESOLVE` 42). This is a CPU-side bookkeeping reduction only.
- **CTS status**: targeted 953-case subset (clear/command-buffer, including multiview and D32S8 cases) passed with 0 failures on `a740-opt-no0009` (`results/cts-a740-opt-no0009.log`). Benchmark result below.
- **Benchmark status**: Default-path clear benchmark is flat; generic clear setup is CPU bookkeeping with no stable measured win here (`results/bench-a740-candidates.log`).

## 0026 generic clear layer setup hoist (A740, 2026-11-30)

- **Change**: for single-plane generic clears, clear color plus `RB_RESOLVE_GMEM_BUFFER_INFO`, `RB_RESOLVE_CNTL_0` and `RB_RESOLVE_OPERATION` are emitted once per rect before the layer loop. D32S8 keeps its depth/stencil setup per layer, preserving the interleaved D/S resolve order. Per-layer system-buffer info, image refs, GMEM base and `CCU_RESOLVE` are unchanged.
- **Artifact**: `out/generic-packets-0026/freedreno_icd.hostout.json`, built from base `64c0737ea71` in podman with `-j2`, build/ccache under `/tmp`.
- **Validation**: clear-attachments probe passes with 0 mismatches under forced `gmem,unaligned_store` and `gmem,fdm`; copy-mutable probe 0 FAIL/0 SKIP; secondary-dirty probe PASS; sparse probe identical to 0018c apart from the ICD path, including the same pre-existing `fdl_cpp_shift` abort.
- **Packet count**: `RB_RESOLVE_CLEAR_COLOR_DW0` 24 -> 16, `RB_RESOLVE_OPERATION` 30 -> 22, `RB_RESOLVE_CNTL_0` 30 -> 22, `RB_RESOLVE_GMEM_BUFFER_INFO` writes 28 -> 20 over the whole probe. `CCU_RESOLVE` stays 42 and `RB_RESOLVE_SYSTEM_BUFFER_INFO` stays 34 (`docs/a740-packet-count-evidence.md`).
- **CTS status**: targeted 953-case subset (clear/command-buffer, including multiview and D32S8 cases) passed with 0 failures on `a740-opt-no0009` (`results/cts-a740-opt-no0009.log`). FDM is covered by the forced `TU_DEBUG=gmem,fdm` probe; benchmark result below.
- **Benchmark status**: Default-path clear benchmark is flat; FDM clear GPU p5 is -1.41% in 4/4 rounds, CPU inconclusive (`results/bench-a740-candidates.log`). No FPS claim.
- **Non-generic control**: diagnostic `TU_FORCE_PROPS=no_has_generic_clear` builds of 0025 and 0026 both pass the clear-attachments probe with 0 mismatches, confirming the non-generic GMEM clear path is unchanged (`results/nongeneric-clear-0026.log`, `patches/diag/0032-no-generic-clear-diag.patch`). No production behavior change.

## 0027 WFI census (A740, 2026-11-30)

- **Change**: none in driver semantics. The diagnostic patch adds `TU_DEBUG=wfi_census` to `tu_flush_for_stage()` (call site + raw stage masks) and to the emission points in `tu_cs_emit_wfi()` / `tu6_emit_flushes()` (site + packet kind); see `patches/diag/0027-wfi-census.patch` and `scripts/run-wfi-census.sh`.
- **Artifact**: `out/wfi-census/freedreno_icd.hostout.json`, built from `dc235840b19` in podman with `-j2`, build/ccache under `/tmp`; `.so` sha256 `cdbf59e0822bb7000be72dc49360a8794f1598e06a59ab54585d02674c492c95`.
- **Result**: the `cmdbuf` workload has 7072 `promote-src-all-invalidate` plus 14144 `reverse-bv-wfi` requests per run (`32 * 221` per class). Packet census shows 14144 `flush:main` WFI, 14144 prologue WFI, 7072 clear-front WFI and 442 benchmark timestamp WFI, plus 7072 subpass fences. Reverse-wait requests map 1:1 to emitted WFI; the promote events add no packet. Other workloads have one or two requests. The renderpass end barrier emits nothing. Full counts are in `results/wfi-census.log`; raw logs are under gitignored `results/raw/wfi-census/`.
- **Interpretation**: the start barrier comes from an `UNDEFINED` attachment layout with incoherent CCU clean/invalidate and is upstream's external-dependency WFI. The explicit `COLOR_ATTACHMENT_OUTPUT -> ALL_COMMANDS` barrier has `dstAccess=MEMORY_READ`, which maps to broad read domains and needs the `BR -> BV_CP` wait. The per-CB prologue WFI occurs before the start-barrier clean, so it cannot replace the later wait. Refactoring could make the policy table-testable, but merging bit requests cannot remove packets that already coalesce before emission.
- **Decision**: no safe narrow WFI reduction; WFI-reduction line closed as a negative diagnostic result. No FPS claim, and the debug-log medians are not clean performance evidence.

## 0031 submit -12 diagnostic (A740, 2026-11-30)

- **Correction**: the historical `flush_submit_list:135: submit failed: -12` message matches `src/freedreno/drm/msm/msm_ringbuffer_sp.c:135`. It is the freedreno DRM path, not the turnip Vulkan submit in `tu_knl_drm_msm.cc`.
- **Instrumentation**: `patches/diag/0031-submit-failure-diag.patch` adds failure-triggered logging plus opt-in all-submit logging: `FD_DBG_SUBMIT=1` for freedreno DRM, `TU_DEBUG=submit` for turnip. It also adds `TU_DBG_NO_VM_BIND=1` to force the legacy BO-list shape for controlled reproduction. No semantic change.
- **Artifacts**: turnip `.so` sha256 `4e8f9dbdc9be3e41681e7558dd96eec5c590e869bf79481bd286754c838f6c5e`; `fdperf` sha256 `c7c7a0d3841d29eac4389111aa8f218e4c3ad9c009cf234de84ef1a2a6d062fc`; patch sha256 `5cd804a02995236c16a34f207f067d63c7fc9fdc05ff1efe6645d6f90bb929e1`.
- **Controlled repro**: `tests/a740-submit-pressure.c` submits one tiny fill-buffer with 256-8192 live legacy-path BOs, 64 KiB-3 MiB ballast, up to 3300 MiB anonymous hog, and cgroup memory limits. Every submit returned `ret=0`; 1248 BOs with `MemAvailable=0` still passed. Full table in `results/submit-oom-diagnostic.log`; raw logs are under gitignored `results/raw/submit-pressure*/`.
- **Interpretation**: BO count and low `MemAvailable` alone are insufficient to reproduce -12 here. The historical 1248-BO shape is consistent with a large `kzalloc()` in `msm_gem_submit.c`, but no failing allocation was observed. Do not add retries, submit splitting, or changed BO ownership speculatively.
- **Next gate**: capture a real failing run with `FD_DBG_SUBMIT=1` (and `TU_DEBUG=submit` for comparison). The logs will show `nr_bos`, `nr_cmds`, cmd bytes, BO-array allocation mode, errno and `MemAvailable`. No game/Wine run was made for this diagnostic.

## 0033 D32S8 generic-clear common setup hoist (A740, 2026-11-30)

- **Change**: `RB_RESOLVE_GMEM_BUFFER_INFO` and `RB_RESOLVE_CNTL_0` are emitted once per D32S8 attachment before the depth/stencil plane loops. The packed clear color and `RB_RESOLVE_OPERATION` remain per plane, preserving the interleaved depth/stencil resolve order. Single-plane and non-generic clear paths are unchanged.
- **Artifact**: `out/d32s8-clear/freedreno_icd.hostout.json`; `.so` sha256 `a90eba09373659d5ef675d979db484043d47c6563414d268d7cce0ec91ee043f`; patch `patches/candidate/0033-turnip-d32s8-clear-common-hoist.patch` sha256 `330716218da92600a846631a9743dfa6b2f12d5c5f04d5a50a2687a8dbba122f`. Built from base `dc235840b19` in podman with `-j2`; build/ccache under `/tmp`.
- **Validation**: `tests/a740-clear-attachments-probe.c` reports PASS / 0 mismatches on base and candidate with `TU_DEBUG=gmem,unaligned_store`; targeted CTS is 553 Pass / 0 Fail / 400 NotSupported, identical to base (`results/cts-candidates-targeted.log`).
- **Packet count**: `RB_RESOLVE_GMEM_BUFFER_INFO` 20 -> 17 and `RB_RESOLVE_CNTL_0` 22 -> 19; clear color, operation, system-buffer info and `CCU_RESOLVE` are unchanged (`results/rd-0033-0034-counts.log`).
- **Benchmark status**: default clear GPU median is flat; forced `gmem,fdm` CPU p5 is -1.25% in 4/4 rounds, but this is too small to claim a stable win (`results/bench-d32s8-clear.log`). No FPS claim.

## 0034 staged-copy region batching (A740, 2026-11-30)

- **Change**: one `vkCmdCopyImage2` with at least two color regions that share the same staging-blit conversion now uses one scratch BO, one setup, one clean/invalidate/cache/WFI chain and one teardown. Restrictions: same src/dst images, no same-image copies, no MSAA, single-layer 2D regions, color aspect, no compressed formats, equal block sizes, 4K-aligned staging slots and at most 64 regions. Every other copy keeps the existing per-region path.
- **Artifact**: `out/staged-copy-batch/freedreno_icd.hostout.json`; `.so` sha256 `dec550837175722571665ceb4c5b9039455a971d70c1ef5c317b172ef48b10e8`; patch `patches/candidate/0034-turnip-staged-copy-batch.patch` sha256 `b482fae6e04ae4a2bea81183c11e8e21f2abb4c3be215a039266b457a4f7873d`. Built from base `dc235840b19` in podman with `-j2`.
- **Probe**: new `tests/a740-staged-copy-batch.c` uses 512x512 `R8G8B8A8_UNORM` -> `R32_UINT`, which forces gen2 staging without a component swap. `scripts/run-staged-copy-ab.sh` alternates base/candidate. The probe allocates setup, correctness, restore and timed CBs (`3 + WARMUP + ITERS`); an earlier test-only off-by-one allocation caused a segfault and was fixed before the recorded runs.
- **Path proof and correctness**: with `TU_DEBUG=perf`, `GRID=4 WARMUP=1 ITERS=4`, the base emits 96 staging warnings (16 regions x 6 copy commands) and the candidate emits 6 (one per copy command). Readback is byte-exact on both.
- **Packet count**: CP_BLIT stays 2820; CCU_CLEAN_COLOR 1435 -> 49, CCU_INVALIDATE_COLOR 1432 -> 46, CACHE_INVALIDATE7 1436 -> 50 and CP_WAIT_FOR_IDLE 1462 -> 76 (`results/rd-0033-0034-counts.log`).
- **CTS status**: targeted 953-case subset 553 Pass / 0 Fail / 400 NotSupported, identical to base (`results/cts-candidates-targeted.log`).
- **Benchmark status**: two 4-round A/B runs at GRID=4 and GRID=8 give GPU p5 wins in 4/4 rounds each (-25.11% and -45.90% median-of-rounds on the rerun) and CPU p5 wins in 4/4 each (-10.65% and -33.76%). GPU medians are bimodal on the candidate, so no stable median win is claimed (`results/bench-staged-copy-batch.log`, `results/bench-staged-copy-batch-rerun.log`). No FPS claim.

## 0035 sparse-residency format query (A740, 2026-11-30)

- **Change**: `tu_get_image_format_properties()` no longer gates `VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT` on `ubwc_all_formats_compatible`. That gate contradicted 0004's `sparseResidencyImage2D = has_sparse_prr`, because sparse images are already tiled-only and the linear fallback is refused at create time. Only `has_sparse_prr` remains as the gate.
- **Artifact**: `out/sparse-prop/freedreno_icd.hostout.json`; `.so` sha256 `4a927d13f71847d4be712ae414506b18a01fa11c4e71979a9c51ae1903e9ddcb`; patch `patches/0035-turnip-sparse-residency-format-query.patch` sha256 `625efe657a0ac2c2e46abb22c36aacf565f393787f121949aad1f54a876ddea1`.
- **Full-CTS triage**: all 542 failures from the partial 0030 full run fail on base too. 0035 turns 18 of them into Pass with no regressions; the other 46 format-property failures are `MUTABLE_FORMAT_BIT | SPARSE_RESIDENCY_BIT`, which Mesa 27 intentionally demotes to linear and 0004 refuses to create (`results/cts-0030-fullfail-summary.log`).
- **Targeted CTS**: 572 Pass / 0 Fail / 381 NotSupported versus base 553 Pass / 0 Fail / 400 NotSupported. The 19 newly passing cases are real sparse image-to-image copy tests; no test regresses (`results/cts-candidates-targeted.log`).
- **Decision**: this closes the missing non-mutable part of the 0004 port. The mutable sparse combinations remain deliberately unsupported rather than advertising a create the driver refuses. No performance claim.
- **Status (2026-12-01, evening)**: not a shippable state on its own. With this half applied and the layout untouched, `dEQP-VK.sparse_resources.*` reports 5370 Pass / **962 Fail** / 13070 NotSupported (`results/cts-sparse-resources-0051-rev1.log`), because the query then promises combinations the create path refuses. Removed from `patches/` on 2026-12-01 (`.patch` sha256 `625efe657a0ac2c2e46abb22c36aacf565f393787f121949aad1f54a876ddea1`, recoverable from git history); it is half (1) of `patches/0051-turnip-sparse-consistency-combined.patch`.

## 0036 copy-buffer region setup hoist (A740, 2026-11-30)

- **Change**: `tu_CmdCopyBuffer2()` already computes one common block size for every region. The A2D format setup and teardown now surround the region loop instead of being emitted per region. `handle_buffer_unaligned_store()` is still resolved once before the setup and `after_buffer_unaligned_buffer_store()` once after the loop, preserving the existing flush ordering. `vkCmdUpdateBuffer()` keeps the single-region wrapper.
- **Artifact**: `out/copy-buffer-setup/freedreno_icd.hostout.json`; `.so` sha256 `01392e357ab1cc16e52393596f338b3478289bbbb36934d530731b5f8ff160a2`; patch `patches/0036-turnip-copy-buffer-region-setup.patch` sha256 `17fd58d9c3222db3357c6595d0cf084af35b2957fdde1fb7a5042bac230fb366` (the file moved out of candidate/ when it shipped in p67 and its header gained the p67 price; the hash is of the export as measured here). Built from base `dc235840b19` in podman with `-j2`, build/ccache under `/tmp`.
- **Probe**: new `tests/a740-copy-buffer-regions-probe.c` submits one `vkCmdCopyBuffer2` with 16 disjoint 4096-byte regions. `OFFSET` 0, 4 and 1 exercise common block sizes 16, 4 and 1. Destination regions are byte-exact and the 64-byte gaps remain untouched on base and candidate.
- **Packet count**: the five A2D setup register writes drop from 16 to 1; CP_BLIT stays 16 and the CCU clean/invalidate/cache/WFI counts are unchanged (`results/rd-0036-counts.log`).
- **CTS status**: targeted 953-case subset 553 Pass / 0 Fail / 400 NotSupported, identical to base (`results/cts-0036-targeted.log`).
- **Benchmark status**: no end-to-end benchmark was added; this is a command-stream cleanup with no FPS claim.

## 0037 buffer<->image region setup hoist (A740, 2026-11-30)

- **Change**: `tu_copy_buffer_to_image()` and `tu_copy_image_to_buffer()` are split into prepare, setup, per-region and finish helpers. `tu_CmdCopyBufferToImage2()` and `tu_CmdCopyImageToBuffer2()` now emit one A2D setup/teardown for all regions when they share the same image aspect and have no transform. All other cases keep the original per-region helper path. For image-to-buffer, every `handle_buffer_unaligned_store()` call still runs before the shared setup and `after_buffer_unaligned_buffer_store()` still runs once after the loop.
- **Artifact**: `out/buffer-image-setup/freedreno_icd.hostout.json`; `.so` sha256 `9f322edba07a32b070aef70b246c2d79ccbeb53d33d477d99db207cc6a03e6b3`; patch `patches/0037-turnip-buffer-image-region-setup.patch` sha256 `f6e0e9b94a57f82ac52604a68860217a009bf5ea52cda96abfa2ef13f00d46da` (the file moved out of candidate/ when it shipped in p67 and its header gained the p67 price; the hash is of the export as measured here). Built from base `dc235840b19` in podman with `-j2`, build/ccache under `/tmp`.
- **Probe**: new `tests/a740-buffer-image-regions-probe.c` submits 16 image rows in one `vkCmdCopyBufferToImage2` and copies them back in one `vkCmdCopyImageToBuffer2`. `UNALIGNED=0` uses 256-pixel 64-byte-aligned rows; `UNALIGNED=1` uses 255-pixel rows plus a 4-byte buffer offset to exercise the unaligned-store path. Readback is byte-exact with untouched prefix/tail on base and candidate in both modes.
- **Debug note**: an intermediate build passed the probe but segfaulted on a compressed 3D image-to-buffer CTS case because the new store-size helper passed a null offset to `copy_compressed()`. The final build uses a local offset and passes the single case and the full targeted subset.
- **Packet count**: `RB_A2D_PIXEL_CNTL`, `RB_A2D_BLT_CNTL`, `GRAS_A2D_BLT_CNTL` and `SP_A2D_OUTPUT_INFO` drop 32 -> 2; `TPL1_A2D_BLT_CNTL` drops 48 -> 18 because 16 image-to-buffer destination-buffer writes remain. `CP_BLIT` stays 32, `CCU_CLEAN_COLOR` drops 17 -> 2 and `CP_WAIT_FOR_IDLE` drops 18 -> 3 (`results/rd-0037-counts.log`).
- **CTS status**: targeted 953-case subset 553 Pass / 0 Fail / 400 NotSupported, identical to base (`results/cts-0037-targeted.log`).
- **Benchmark status**: no end-to-end benchmark was added; this is a command-stream cleanup with no FPS claim.

## 0038 query reset write coalescing (A740, 2026-11-30)

- **Change**: timestamp and acceleration-structure query slots are one 64-bit available flag followed by one 64-bit result. `emit_reset_query_pool()` now zeroes both with one 6-dword `CP_MEM_WRITE` per query. Query types whose reset fields are not contiguous keep the original loop and callback. Host-side `vkResetQueryPool()` is unchanged.
- **Artifact**: `out/query-reset-write/freedreno_icd.hostout.json`; `.so` sha256 `7aab312ff4d6809475de9827d54470db0ae92b5fa9a13726132cdcfa77ac15b6`; patch `patches/candidate/0038-turnip-query-reset-write-coalesce.patch` sha256 `6c593d05db4b2405100568ce90d7401aca27576cbbd560517bbe2fc6c501a58e`. Built from base `dc235840b19` in podman with `-j2`, build/ccache under `/tmp`.
- **Probe**: new `tests/a740-query-reset-probe.c` writes 16 timestamps, resets them on the GPU, then checks with `VK_QUERY_RESULT_PARTIAL_BIT` that all results are zero and without it that every query is unavailable. Base and candidate both report `nonzero_before=16 bad_results=0 bad_available=0` and `RESULT: PASS`.
- **Packet count**: in the reset submit, `CP_MEM_WRITE` drops 32 -> 16; the base emits 32 five-dword packets, the candidate emits 16 seven-dword packets (`results/rd-0038-counts.log`). The timestamp-write submit is unchanged at 16 five-dword packets.
- **CTS status**: targeted 953-case subset 553 Pass / 0 Fail / 400 NotSupported, identical to base (`results/cts-0038-targeted.log`).
- **Benchmark status**: no end-to-end benchmark was added; this is a command-stream cleanup with no FPS claim.

## 0039 LRZ slow-clear setup hoist (A740, 2026-11-30)

- **Change**: `tu6_clear_lrz()` clears the two A7XX LRZ buffers with identical 2D setup and clear-value state; only the destination buffer and coordinates change. The shared `ops->setup()`, `ops->clear_value()` and `ops->teardown()` calls are moved outside the buffer loop. The cache flush before the loop and the flush-bit mask after it are unchanged.
- **Artifact**: `out/lrz-clear-setup/freedreno_icd.hostout.json`; `.so` sha256 `a00357e9ce68815073ab5697a7255d85c23b15c8b323be801334aafa6ca72690`; patch `patches/candidate/0039-turnip-lrz-clear-setup-hoist.patch` sha256 `2bd48caaf324455d2835a8e9c94cb71ec2ea641a552db6e59f2b1048e3806bef`. Built from base `dc235840b19` in podman with `-j2`, build/ccache under `/tmp`.
- **Probe**: new `tests/a740-lrz-clear-probe.c` clears a 256x256 D32_SFLOAT image out of render pass with `TU_DEBUG=nolrzfc`, copies it to a host-visible buffer and checks all depth words. Base and candidate both report `depth_bits=0x3e800000 bad_words=0 RESULT: PASS`.
- **Packet count**: in the clear submit the setup registers and `RB_A2D_CLEAR_COLOR_DW0` drop 3 -> 2 (one image clear setup plus two LRZ setups become one plus one). `RB_A2D_DEST_BUFFER_INFO` and `CP_BLIT` stay 4, and CCU/cache/WFI counters are unchanged (`results/rd-0039-counts.log`).
- **CTS status**: targeted 953-case subset 553 Pass / 0 Fail / 400 NotSupported, identical to base (`results/cts-0039-targeted.log`).
- **Benchmark status**: no end-to-end benchmark was added; this is a command-stream cleanup with no FPS claim.

## 0040 image-copy region setup hoist (A740, 2026-11-30)

- **Change**: `tu_CmdCopyImage2()` now batches regions that share source and destination aspect masks when the direct non-staging path is selected. `tu_copy_image_to_image()` is split into prepare, per-region and setup/teardown parts; the staging path, D32S8 aspect splitting and mixed aspects keep the original per-region behavior.
- **Artifact**: `out/image-copy-setup/freedreno_icd.hostout.json`; `.so` sha256 `61313cce88f0d850df4178c0305694a0a845f9704014bec058666e47a72ad552`; patch `patches/candidate/0040-turnip-image-copy-region-setup.patch` sha256 `c8819bc0d6aed1c6e6734af8db3b8025cd630b670cf36c0514b5a24476d991ce`. Built from base `dc235840b19` in podman with `-j2`, build/ccache under `/tmp`.
- **Probe**: new `tests/a740-image-copy-regions-probe.c` fills two R8 images, submits 16 row regions in one `vkCmdCopyImage2()` and reads the destination back. Copied rows match the source pattern and untouched rows stay 0xa5 on base and candidate.
- **Packet count**: in the image-copy submit the five A2D setup registers drop 16 -> 1; `CP_BLIT` stays 16 and CCU/cache/WFI counters are unchanged (`results/rd-0040-counts.log`).
- **CTS status**: targeted 953-case subset 553 Pass / 0 Fail / 400 NotSupported, identical to base (`results/cts-0040-targeted.log`).
- **Benchmark status**: no end-to-end benchmark was added; this is a command-stream cleanup with no FPS claim.
- **Status (2026-12-07)**: this patch does not apply onto the current line and is not a pending
  measurement item. Its direct-path region batching was merged into 0068, which is in
  `patches/RELEASE-STACK.txt` and carries its own price: `icopy_ns` -1745 ns, -22.8%, 7 of 7 rounds
  (`results/region-hoists-p67.log`). Measuring 0040 separately would measure 0068 twice.

## 0041 blit region setup hoist (A740, 2026-11-30)

- **Change**: `tu6_blit_image()` is split into prepare, setup, per-region and teardown helpers. `tu_CmdBlitImage2()` shares one setup and teardown for regions with the same aspect masks, formats, filter, transform and derived blit parameters. D32S8 aspect splitting and mixed setup state keep the original per-region path.
- **Artifact**: `out/blit-setup/freedreno_icd.hostout.json`; `.so` sha256 `84715f30ef8c3b3bff2779e2e93c521c61d99eff3657f5b088c424ff34fc9299`; patch `patches/0041-turnip-blit-region-setup.patch` sha256 `82d8890967339029b98694da20be52af122225e5d32d43876c1dacdf40166c86` (the file moved out of candidate/ when it shipped in p67 and its header gained the p67 price; the hash is of the export as measured here). Built from base `dc235840b19` in podman with `-j2`, build/ccache under `/tmp`.
- **Probe**: new `tests/a740-blit-regions-probe.c` fills two R8 images, submits 16 nearest-filtered row blits in one `vkCmdBlitImage2()` and reads the destination back. Copied rows match the source pattern and untouched rows stay 0xa5 on base and candidate.
- **Packet count**: in the blit submit the five A2D setup registers drop 16 -> 1; destination/source coordinates, `CP_BLIT` and CCU/cache/WFI counters are unchanged (`results/rd-0041-counts.log`).
- **CTS status**: targeted 953-case subset 553 Pass / 0 Fail / 400 NotSupported, identical to base (`results/cts-0041-targeted.log`).
- **Benchmark status**: no end-to-end benchmark was added; this is a command-stream cleanup with no FPS claim.

## 0042 slow GMEM store layer setup hoist (A740, 2026-11-30)

- **Change**: `store_cp_blit()` is split into a per-plane setup and a per-layer emit. The invariant A2D setup, source texture info/size/pitch state is emitted once before the layer loop in `tu_store_gmem_attachment()`; the destination view, source base, `CP_BLIT` and CCU clean stay per layer.
- **Artifact**: `out/gmem-store-setup/freedreno_icd.hostout.json`; `.so` sha256 `5500e36ecfc7c9e9a1b158716dc09877b234f778613f05f263dc1e26815b0975`; patch `patches/candidate/0042-turnip-gmem-store-layer-setup.patch` sha256 `11102a6cc12bf05e09f94f3f155f9ea5b0bc1b0064ed0065e34d32e0f2686204`. Built from base `dc235840b19` in podman with `-j2`, build/ccache under `/tmp`.
- **Probe**: new `tests/a740-gmem-store-layers-probe.c` fills four layers of an R8 array image, clears a 13x11 unaligned render area to distinct colors under `TU_DEBUG=gmem`, and verifies cleared and untouched pixels on every layer. Base and candidate report `layers=4 render_area=13x11 bad_bytes=0 RESULT: PASS`, with and without the debug flag.
- **Packet count**: in the render-pass submit six invariant setup registers drop 4 -> 1; the four source bases remain per layer, and destination writes, `CP_BLIT`, CCU/cache/WFI counts are unchanged (`results/rd-0042-counts.log`).
- **CTS status**: targeted 953-case subset 553 Pass / 0 Fail / 400 NotSupported, identical to base (`results/cts-0042-targeted.log`).
- **Benchmark status**: no end-to-end benchmark was added; this is a command-stream cleanup with no FPS claim.

## 0043 slow GMEM store CCU clean hoist (A740, 2026-11-30)

- **Change**: for multi-layer single-plane slow stores without FDM patchpoints or conditional execution, the `CCU_CLEAN_COLOR` event is emitted once after the layer loop instead of after every `CP_BLIT`. All other cases keep the per-blit clean.
- **Artifact**: `out/gmem-ccu-hoist/freedreno_icd.hostout.json`; `.so` sha256 `9fc9255c6dae0e611c4389d52d80f6f20e08fe4b40ebed2ba074a380b86c9a2f`; patch `patches/0043-turnip-gmem-store-ccu-clean-hoist.patch` sha256 `892e696703d3c1d943e595a422330f7f3433dd37c96b380ed99e01ac4b0a9aed`. Built from base `dc235840b19` in podman with `-j2`, build/ccache under `/tmp`.
- **Probe**: the same `tests/a740-gmem-store-layers-probe.c` as 0042 runs under `TU_DEBUG=gmem`; base and candidate report `layers=4 render_area=13x11 bad_bytes=0 RESULT: PASS`.
- **Packet count**: in the render-pass submit `CCU_CLEAN_COLOR` drops 6 -> 3 (four store cleans become one); setup registers, destination writes, `CP_BLIT`, cache and WFI counts are unchanged (`results/rd-0043-counts.log`).
- **CTS status**: targeted 953-case subset 553 Pass / 0 Fail / 400 NotSupported, identical to base (`results/cts-0043-targeted.log`).
- **Benchmark status**: no end-to-end benchmark was added; this is a command-stream cleanup with no FPS claim.
- **Closed 2026-12-04 as 0062, shipped in `27.0.0-devel-p63`**: benchmarked on the p62
  base (`adb5358d556` + the 33-file stack) with `tests/a740-cp-store-bench.c`, the
  single-sample twin of `a740-msaa-store-bench` that reaches `store_cp_blit`, ABBA
  against the p62 library, clock-wrapped, all runs at the top pstate. The first
  attempt was blind: without `TU_DEBUG=gmem` the autotuner keeps that pass in
  SYSMEM, where there is no GMEM store, so no submit carried a `CP_BLIT` at all.
  On the GMEM path the store submit carries 16 `CP_BLIT` on both arms and 18
  CCU clean events against 3, and gpu_ns medians come out **-0.96% at 8 layers /
  517x293** (5.5x the run-to-run floor), **-1.04% at 16 layers / 517x293** (7.7x),
  **-7.63% at 16 layers / 13x11** (3.0x) - about 80-115 ns per deferred clean -
  with 4 layers / 13x11 neutral and the four no-`TU_DEBUG` controls inside the
  floor. Re-numbered 0043 -> 0062 because its hunk context sits in 0048's layer
  loop, so the sorted apply order has to place it after 0048; 0049 is not reused
  (deleted sparse-layout-gate candidate). Candidate `.so`
  `4bbd4fb62879617efd27a97584ce45686d34dad43797c3eaa6ddb9b1f981660f`, patch
  `patches/0062-turnip-gmem-store-ccu-clean-hoist.patch` sha256
  `2c2810a20b948c70d0a69ae2018100bd0eff6c15ba50efb7bedb0118af333dca`. Numbers:
  `results/bench-0062-cp-store.log`, packets: `results/rd-0062-counts.log`.


## 0044 non-generic GMEM clear setup hoist - rejected (A740, 2026-11-30)

- **Change considered**: split the invariant resolve format, control and clear-color setup out of the layer loops in `tu_emit_clear_gmem_attachment()` and `tu_clear_gmem_attachments()`.
- **Result**: not promoted. A740 has `has_generic_clear`, so these helpers are only reached for R8G8 images through `QCTDD12766770_r8g8_fc_alignment`; R8 render-pass load clears and `vkCmdClearAttachments()` use the already-hoisted generic clear path. A deterministic two- and four-layer R8G8 probe failed identically on base and candidate (only layer 0 was cleared), so there is no safe reachable A740 workload that can demonstrate the hoist.
- **Action**: candidate source and probe discarded; no patch, CTS run, or performance claim.

## 0045 generic image clear range setup hoist (A740, 2026-11-30)

- **Change**: `clear_image_event_blit()` is split so `tu_CmdClearColorImage()` can emit the invariant `RB_CLEAR_TARGET` and `RB_RESOLVE_CNTL_0` setup once before the range loop. The per-range resolve operation, clear color, coordinates and blit events are unchanged. `vkCmdClearDepthStencilImage()` and the non-generic clear path keep the original setup.
- **Artifact**: `out/image-clear-ranges/freedreno_icd.hostout.json`; `.so` sha256 `5da35ba2a878e7c62152f8d4e60f8d4f48861a118f6738edafed8815bffd2dc4`; patch `patches/candidate/0045-turnip-image-clear-range-setup.patch` sha256 `b3de64efca70393cff67ced1418d3c96a7f0fa98c38c1903d53b368a98606de6`. Built from base `dc235840b19` in podman with `-j2`, build/ccache under `/tmp`.
- **Probe**: new `tests/a740-image-clear-ranges-probe.c` fills eight R8 array layers with 0xa5, clears them with one `vkCmdClearColorImage()` and eight identical ranges, and verifies every readback byte. Base and candidate report `layers=8 clear=64 bad_bytes=0 RESULT: PASS`.
- **Packet count**: in the clear submit `RB_CLEAR_TARGET` drops 9 -> 2 (one write comes from the cache flush) and `RB_RESOLVE_CNTL_0` drops 8 -> 1; resolve operations, clear colors, coordinates, CCU events and the resolve-group end are unchanged (`results/rd-0045-counts.log`).
- **CTS status**: targeted 953-case subset 553 Pass / 0 Fail / 400 NotSupported, identical to base (`results/cts-0045-targeted.log`).
- **Benchmark status**: no end-to-end benchmark was added; this is a command-stream cleanup with no FPS claim.

## 0046 generic depth/stencil image clear range setup hoist (A740, 2026-11-30)

- **Change**: the same `clear_image_event_setup()` helper is used to emit the invariant `RB_CLEAR_TARGET` and `RB_RESOLVE_CNTL_0` setup once before the `vkCmdClearDepthStencilImage()` range loop. The per-range resolve operation, clear color, coordinates, blit events and D32S8 plane split are unchanged. `vkCmdClearColorImage()` keeps its original per-range setup in this standalone patch.
- **Artifact**: `out/depth-clear-ranges/freedreno_icd.hostout.json`; `.so` sha256 `6990772be567726dee20130b3531221321c8d782912cd7b3b0dbe259b35af799`; patch `patches/candidate/0046-turnip-depth-clear-range-setup.patch` sha256 `e674028216449274173000d220c9d110a1a669069574dd734e86a00616a8e9a7`. Built from base `dc235840b19` in podman with `-j2`, build/ccache under `/tmp`.
- **Probe**: new `tests/a740-depth-clear-mips-probe.c` fills eight D32_SFLOAT mip levels with 0xa5, clears them with one `vkCmdClearDepthStencilImage()` and eight identical ranges, and verifies every readback word. Base and candidate report `mips=8 depth_clear=0.25 bad_bytes=0 RESULT: PASS`. A multi-layer depth probe failed identically on both drivers before the range-independent mip variant was used.
- **Packet count**: in the clear submit `RB_CLEAR_TARGET` drops 9 -> 2 (one write comes from the cache flush) and `RB_RESOLVE_CNTL_0` drops 8 -> 1; resolve operations, clear colors, coordinates, CCU events and the resolve-group end are unchanged (`results/rd-0046-counts.log`).
- **CTS status**: targeted 953-case subset 553 Pass / 0 Fail / 400 NotSupported, identical to base (`results/cts-0046-targeted.log`).
- **Relations**: 0045 and 0046 are standalone patches against base and both refactor `clear_image_event_blit()`; apply only one. A combined patch would require revalidation.
- **Benchmark status**: no end-to-end benchmark was added; this is a command-stream cleanup with no FPS claim.

## 0047 combined generic clear range setup hoist (A740, 2026-11-30)

- **Change**: combines 0045 and 0046 in one standalone patch. `clear_image_event_setup()` is emitted once before the range loop in both `vkCmdClearColorImage()` and `vkCmdClearDepthStencilImage()`, covering the invariant `RB_CLEAR_TARGET` and `RB_RESOLVE_CNTL_0`. Per-range resolve operations, clear colors, coordinates, blit events and the D32S8 plane split are unchanged.
- **Artifact**: `out/clear-ranges-combined/freedreno_icd.hostout.json`; `.so` sha256 `150a034f0ce7a5967687bbdc2676a72b608b37bb5273bde324677bc6c431a986`; patch `patches/candidate/0047-turnip-clear-range-setup-combined.patch` sha256 `38ef41938bf667a3742f2eb6e7ca8377b34c3c194ddd7c0991b5533ed2d753dd`. Built from base `dc235840b19` in podman with `-j2`, build/ccache under `/tmp`.
- **Probe**: reuses `tests/a740-image-clear-ranges-probe.c` and `tests/a740-depth-clear-mips-probe.c`; base and candidate report `RESULT: PASS` for both probes with `bad_bytes=0`.
- **Packet count**: both clear submits show `RB_CLEAR_TARGET` 9 -> 2 and `RB_RESOLVE_CNTL_0` 8 -> 1, with resolve operations, clear colors, coordinates, CCU events and the resolve-group end unchanged (`results/rd-0047-counts.log`).
- **CTS status**: targeted 953-case subset 553 Pass / 0 Fail / 400 NotSupported, identical to base (`results/cts-0047-targeted.log`).
- **Relations**: supersedes 0045/0046 as a single applyable patch; 0045/0046 remain as validated standalone alternatives.
- **Benchmark status**: no end-to-end benchmark was added; this is a command-stream cleanup with no FPS claim.
- **Price (2026-12-07, `results/clear-range-0047-price.log`)**: measured on the p68 line with
  `scripts/run-region-record-ab.sh`, 7 ABBA rounds, paired medians, at 16 and at 64 subresource
  ranges. The mechanism holds - one 8-range `vkCmdClearColorImage` submit goes 420 -> 392 dwords,
  `RB_CLEAR_TARGET` 26 -> 12, `RB_RESOLVE_CNTL_0` 24 -> 10, event and copy packets unchanged - and no
  time moves: `cclear_ns` -156 ns against that arm's own 652 ns floor at 16 ranges, -391 ns against
  1407 ns at 64; `dclear_ns` +117 ns and +273 ns, also inside. Not shipped. The four families the
  patch does not touch read +0.0% to +2.1%, which is the control that says the instrument is not
  biased. One range of a generic clear records in about 280 ns and this removes 3.5 dwords of it, so
  the saving is below what a paired CPU measurement resolves here. What would change the answer is in
  the log.

## 0048 MSAA slow GMEM store setup hoist (A740, 2026-11-30) - re-priced clock-clean 2026-12-03, **shipped on the line**

- **Change**: `store_3d_blit()` is split into setup, per-layer and teardown helpers. For a simple multi-layer single-plane MSAA store, the cache invalidate/WFI, scratch save/restore, `r3d_setup()`/`r3d_teardown()` and CCU clean are emitted once around the layer loop. Coordinates, destination view, GMEM source offset and `CP_DRAW_INDX_OFFSET` stay per layer. FDM patchpoints, conditional execution and separate stencil planes keep the original per-layer sequence.
- **Artifact**: `out/msaa-store-setup/freedreno_icd.hostout.json`; `.so` sha256 `7b6402ef7932e88d004dd7e6bd9ec4f2a8b022397c9f892407875fe795ce10da`; patch `patches/0048-turnip-msaa-store-setup-hoist.patch` sha256 `2a0baa24855fedac3209224ff5e46c14cf8c86227cea5fa443d35f2a1e5e3f13`. Built from base `dc235840b19` in podman with `-j2`, build/ccache under `/tmp`; the final `.so` and ICD were copied to persistent `out/` immediately after linking. `git apply --check` passes on the clean base.
- **Probe**: new `tests/a740-msaa-store-layers-probe.c` clears a four-layer 4x MSAA R8 image with a 13x11 unaligned render area, distinct per-layer attachment clears, full resolve and full readback. Base and candidate report `layers=4 samples=4 render_area=13x11 bad_bytes=0 hash=7eccacea860c9703 RESULT: PASS`, with `TU_DEBUG=gmem,unaligned_store` and without debug flags.
- **Packet count**: whole-stream `CACHE_INVALIDATE7` 7 -> 4, `CP_WAIT_FOR_IDLE` 13 -> 10, `CP_REG_TO_SCRATCH` 8 -> 2, `CP_SCRATCH_TO_REG` 12 -> 3, `RB_CNTL`/`GRAS_SC_BIN_CNTL` 5 -> 2, `RB_BUFFER_CNTL` 6 -> 3, representative `r3d_setup()` writes 4 -> 1, `CCU_CLEAN_COLOR` 8 -> 5. Destination MRT buffer info, LRZ MRT buffer info, source texture writes and four `CP_DRAW_INDX_OFFSET` packets stay per layer (`results/rd-0048-counts.log`).
- **CTS status (2026-11-30)**: targeted 953-case subset 553 Pass / 0 Fail / 400 NotSupported, identical to base at the time (`results/cts-0048-targeted.log`).
- **Benchmark status (2026-11-30, superseded)**: new `tests/a740-msaa-store-bench.c` measures a four-layer 4x MSAA unaligned store with GPU timestamps and CPU submit/wait ns. Over 8 alternating rounds, GPU p5 is 12031 -> 20468 ns (-41.22%, 8/8 rounds) and CPU p5 is 64688 -> 71952 ns (-10.10%, 7/8 rounds); GPU median-of-rounds is 12213 -> 20572 ns (-40.63%, 5/8 rounds). The candidate read as bimodal - three rounds at 26-36 us instead of 12 us - so no stable median was claimed then (`results/bench-0048-msaa-store.log`).
- **Benchmark status (2026-12-03, clock rule applied)**: `scripts/msaa-store-bench.sh` re-runs the same pair through `scripts/gpu-clock-wrap.py` and drops runs whose dominant clock is below the top pstate.  Against its own base (`.so e09b0015c710` vs `7b6402ef7932`): base 20 572 (20 572..20 624), candidate 12 135 (12 083..12 135), **delta -8 437 ns (-41.01%)** on a 52 ns floor, candidate ahead in 4 of 4 paired clock-clean rounds, **8 of 8 candidate rounds in 12 083..12 135 ns** - the bimodality did not reproduce.  Rebased onto `defb06d2565` (0059+0060+0061): 20 052 -> 11 614, **-8 438 ns (-42.08%)**, same 52 ns floor, 5 of 5 paired rounds.  Control on the many-tile non-MSAA frame: **+260 ns against a 6 718 ns floor**, i.e. invisible where the path does not run.  No FPS claim (`results/bench-0048-reprice.log`, `results/raw/msaa-store-bench-clk*/`, `results/raw/rp-bench/0048-frame-gmem`).
- **Artifact (2026-12-03 rebase)**: worktree `/var/home/armada/opencode/mesa27-msaa-store`, branch `msaa-store-0048`, commit `034c128fd4c` = `defb06d2565` + the unchanged patch; `out/msaa-store-0048`, `.so` sha256 `c930248738167d2aaf39dce2ddba1cce1eec19afcd9352b0569afab71fd2ee2f`; patch sha256 unchanged at `2a0baa24855fedac3209224ff5e46c14cf8c86227cea5fa443d35f2a1e5e3f13`.
- **Gate (2026-12-03, new build)**: MSAA layers probe byte-identical on both arms (`bad_bytes=0`, hash `7eccacea860c9703`); curated CTS `selected-a740.txt` **572 Pass / 0 Fail / 381 NotSupported with 0 case-by-case differences** against the current curated baseline (`results/raw/cts-0048-on-0061-20261203T063456Z/`; the 19 sparse `image_to_image` cases that read NotSupported in the 2026-11-30 run pass because 0050+0051 are in the line); MSAA-focused CTS (492 cases: `pipeline.multisample.*`, `pipeline.framebuffer_attachment.*`, `api.copy_and_blit.core.resolve_image.*`, `image.*samples*`) **76 Pass / 0 Fail on both arms, 0 differences**, the 416 skips being `shaderStorageImageMultisample` (252) and unsupported sample counts (160); `scripts/tile-resolve-gate.sh` **12 of 12 arms clean, 39 096 320 000 pixel checks, baseline arm first** (`results/raw/tile-resolve-0048/`).
- **Status (2026-12-03)**: promoted onto the shipping line; `out/msaa-store-0048` replaces `out/tile-end-drop-wfi` as the current ICD.  Reason it had been held back: measurement, not mechanism (see the two benchmark bullets).  Unchanged limits: the -42% is the slow unaligned multi-layer MSAA store path in isolation, not a frame and not FPS; MSAA-heavy real clients are unmeasured on this host outside CTS and the two probes; no upstream review.

## A740 code audit 2026-12-01

- `docs/a740-code-audit-2026-12-01.md`: verified sparse-residency correctness block (S-1 feature/query disagreement, S-2 the 0004 gate tests the requested tile mode instead of the computed layout, S-3 mip-tail question, S-4 MSM sparse ordering), KGSL wait/submit CPU and syscall candidates (K-1..K-6), image and view CPU-side candidates (I-1..I-4), and gen2 property gating (P-1 `subpass_fence_cleans_resolve` never probed, P-2 `TU_FORCE_PROPS` coverage, P-3 `has_abs_bin_mask` re-probe, P-4 `QCTDD08901551_stsc_ss`).
- No performance claim in that document; every item carries its first measurement gate. Order implied for sparse: S-2 fix, then 0035 (S-1), then the 46 mutable+sparse cases with their 17/29 split.

## 0049 sparse-residency create gate tests the computed layout (A740, 2026-12-01)

- **Change**: moves the 0004 `VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT` refusal in `tu_image_init()` from before the per-plane layout loop to after it and tests `image->layout[i].tile_mode` instead of the requested tile mode. `fdl6_layout_image()` still demotes an image to `TILE6_LINEAR` below the linear fallback threshold (gen2: `16 * blockwidth` texels), so the old gate let small sparse images reach `tu_sparse_vma_init()` over a linear layout, which is exactly what its comment says it prevents. Depth/stencil planes are kept tiled by `fdl6_layout_image()`, so they are unaffected. Audit item S-2 in `docs/a740-code-audit-2026-12-01.md`.
- **Artifact**: `out/sparse-tile-fix/freedreno_icd.hostout.json`; `.so` sha256 `4e831fbdf02a25a82202a34375a6842c51cd60138ded56e01dfd980ae0beb8c4`; patch `patches/0049-turnip-sparse-layout-gate.patch` sha256 `1b57e5679badf79e5fddf7b9810c9b126ec7f600b725117f3533079ddf3c8167`. Built from base `dc235840b19` (`out/gmem-alloc-base`, `.so` sha256 `e09b0015c710c835fb540156e390edb599a9f7eae4e0ad3d8a3891b210630164`) in podman with `-j2`, build/ccache under `/tmp`; `.so` and host ICD copied to persistent `out/` immediately after linking. `git apply --check` passes on the clean base.
- **Probe**: new `tests/a740-sparse-layout-gate-probe.c`, 11 format/extent cases around the threshold plus a functional 128x128 sparse bind/fill/readback. Base: 6 EXPECT-MISMATCH (8x8, 15x15, 8x64 RGBA8, 8x8 BGRA8, 8x8 R8, 32x32 BC1 all created over a layout `TU_DEBUG=layout` prints as `linear`), exit 1. Candidate: 0 mismatches, exit 0, every tiled case unchanged, readback EXACT (0/16384 texels wrong) on both (`results/probe-0049-sparse-layout-gate.log`).
- **CTS status**: targeted 953-case subset 553 Pass / 0 Fail / 400 NotSupported, identical to base (`results/cts-0049-targeted.log`).
- **Packet count**: none. This patch changes create-time behaviour only; it emits no commands.
- **Relations**: applies standalone on base. Apply before 0035, which removes the `ubwc_all_formats_compatible` half of the sparse format query and would otherwise widen the reachable set of this hole. 0035 is not included here.
- **Status (2026-12-01, evening)**: correct but insufficient, and on its own it only keeps sparse residency unavailable. Removed from `patches/` on 2026-12-01 (`.patch` sha256 `1b57e5679badf79e5fddf7b9810c9b126ec7f600b725117f3533079ddf3c8167`, recoverable from git history); it is half (3) of `patches/0051-turnip-sparse-consistency-combined.patch`, where the refusal is a backstop rather than the mechanism.

## 0035 re-validated on top of 0049 (A740, 2026-12-01)

- **Change**: no new code. `patches/0035-turnip-sparse-residency-format-query.patch` (sparse-residency format query drops `ubwc_all_formats_compatible`) applied on top of 0049 instead of on the clean base, which is the order the audit requires.
- **Artifact**: `out/sparse-0035-on-0049/freedreno_icd.hostout.json`; `.so` sha256 `cc9e9202ae04dcbbb679f695b25ce7bbab3f9d6ee03366f8988e658bcdc73845`. Built from base `dc235840b19` + 0049 + 0035 in podman with `-j2`, build/ccache under `/tmp`; `.so` and host ICD copied to persistent `out/` immediately after linking.
- **CTS status**: targeted 953-case subset 572 Pass / 0 Fail / 381 NotSupported. Against 0049 alone: +19 Pass, -19 NotSupported, 0 regressions; every gained case is `dEQP-VK.api.copy_and_blit.sparse.image_to_image.*` (`results/cts-0035-on-0049-targeted.log`).
- **Probe status**: `tests/a740-sparse-layout-gate-probe.c` reports PROBE-PASS, and the functional 128x128 sparse bind/fill/readback stays EXACT (`results/probe-0035-on-0049-sparse-layout-gate.log`).
- **Open follow-up**: with both patches, a sparse image below the linear fallback threshold is reported as supported by the format query and refused by `vkCreateImage` (audit item S-5). Not a demonstrated spec violation; closing it is folded into the format-decision refactor so query and create share one predicate.
- **Status (2026-12-01, evening)**: the open follow-up recorded here became S-5 and turned out to be a 962-case conformance failure, not a shape question; closed by 0051 revision 2 (`results/cts-sparse-resources-rev2.log`). Note also that the probe expectations of this row ('the six below-threshold cases must be refused') were replaced the same day, see `results/probe-sparse-layout-gate-states.log`.

## 0050 format-decision naming and invariant (A740, 2026-12-01)

- **Change**: adds `tu6_tiled_layout_is_format_independent()` and uses it at the two sites that read `ubwc_all_formats_compatible` to decide whether one tiled layout can describe a whole mutable format list (`tu_formats.cc`, `tu_image.cc`); the property itself keeps answering only its real question, whether the part's UBWC metadata is format-independent (`fd6_ubwc_formats_compatible()`). The place where `fdl_image_params.is_mutable` is filled asserts `!is_mutable || tile_mode == TILE6_3`. Also removes three duplicated declarations in `tu_formats.h` left by the squashed ship-stack commit `1b007224a0a` and returns `tu6_mutable_format_list_forces_linear()`'s comment to its function.
- **Artifact**: `out/format-decision-refactor/freedreno_icd.hostout.json`; `.so` sha256 `4010b167bf6276c92cc1e6e85ed57d29343c33e7c85c4484e5183426dfcf6c59`; patch `patches/0050-turnip-format-decision-naming.patch` sha256 `34e0f63f8fe8db33cddda2d1801eeb1bf7f943a5b44871a6f18cb6c27e36aadf`. Applies on base `dc235840b19` + 0049 + 0035; `git apply --check` verified against that state, built in podman with `-j2`, build/ccache under `/tmp`, `.so` and host ICD copied to persistent `out/` immediately after linking.
- **Probe status**: `a740-copy-mutable-probe`, `a740-image-copy-regions-probe`, `a740-blit-regions-probe`, `a740-lrz-clear-probe`, `a740-query-reset-probe`, `a740-sparse-layout-gate-probe` run against the same tree with and without this patch are byte-identical, all exit 0 (`results/probe-0050-format-decision.log`).
- **CTS status**: targeted 953-case subset 572 Pass / 0 Fail / 381 NotSupported, identical to 0049 + 0035 (`results/cts-0050-targeted.log`).
- **Packet count**: none, this patch changes no gen2 branch: the property is false on gen2, both call sites keep their existing branch and `is_mutable` stays false.
- **Audit status**: closes the section 5 refactor of `docs/a740-code-audit-2026-12-01.md` except the part the API cannot express (the format query gets no extent and no sample count, so the linear-fallback decision cannot be shared with it). That remainder, S-5, was first left as "documented, not a violation" and later measured to be a 962-case conformance failure; 0051 revision 2 closes it by removing the extent-dependent case from the decision functions instead of reconciling them.

## 0051 sparse-residency consistency, three halves as one patch (A740, 2026-12-01, revision 2)

- **Change**: three coupled fixes, one per file, because every subset of them is measurably worse than all three.
  1. `tu_get_image_format_properties()` drops the `ubwc_all_formats_compatible` term from the `VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT` gate (the 0035 half).
  2. `fdl6_layout_image()` no longer demotes a sparse image to `TILE6_LINEAR` when `width0` is below the linear fallback threshold, and a sparse image gets `layout->tile_all`, so one tile mode holds for every level and the narrow levels land in the sparse mip tail that the same function already computes (`params->sparse` is set only by turnip, `tu_image.cc`; gallium never sets it, so gallium is unaffected). Vulkan states the same rule for the application: `VUID-VkImageCreateInfo-tiling-04121`.
  3. `tu_image_init()` refuses residency against the computed per-plane `tile_mode` instead of the requested tile mode (the 0049 half); with half 2 in place it is a backstop rather than the mechanism, and it is still the mechanism for a linear request the query refuses anyway (`HOST_TRANSFER_BIT`).
- **Artifact**: patch `patches/0051-turnip-sparse-consistency-combined.patch` sha256 `65e14e75cde6e324ef619b09949ed86940d59212bd15c8a2fc9704081abe0026`. `git apply --check` passes on the clean base `dc235840b19`; after applying this patch plus 0050, `tu_image.cc`, `tu_formats.cc`, `tu_formats.h` and `fd6_layout.c` are byte-identical to the measured tree `out/sparse-tiled-guard` (`.so` sha256 `7712daee2bdb90509528bd5ba8598076254e344ed9b5ed865a88089860b94112`). Built in podman with `-j2`, build/ccache under `/tmp`; `.so` and host ICD copied to persistent `out/` immediately after linking.
- **Why revision 1 is not a shippable state**: revision 1 was halves 1 + 3 only (sha256 `67a50dd3751cd18e021e56184fdbff5435e660d9b5fd573e88be12c5b03e363c`, pushed as commit `69c8f37`). `dEQP-VK.sparse_resources.*` (19402 cases, first run of that suite on this stack) puts it at 5370 Pass / **962 Fail** / 13070 NotSupported: the query answers `SUCCESS` and `vkCreateImage` then refuses every image below the fallback threshold. All 962 share one string (`vk.createImage(...): VK_ERROR_FEATURE_NOT_PRESENT at vkRefUtilImpl.inl:410`) and one width, 11 (11x11, 11x37, 11x137); by family 720 `shader_intrinsics`, 120 `image_sparse_memory_aliasing`, 62 `image_sparse_residency`, 60 `mipmap_sparse_residency` (`results/cts-sparse-resources-0051-rev1.log`).
- **CTS status**: `dEQP-VK.sparse_resources.*` 6332 Pass / 0 Fail / 13070 NotSupported, against 2144 / 0 / 17258 on the base and 5370 / 962 / 13070 for revision 1. 5370 + 962 = 6332 and NotSupported does not move between the two patched rows, so half 2 removes exactly those failures and nothing else (`results/cts-sparse-resources-base.log`, `results/cts-sparse-resources-rev2.log`). Targeted 953-case subset unchanged at 572 / 0 / 381 (`results/cts-sparse-rev2-targeted.log`).
- **Probe status**: `tests/a740-sparse-layout-gate-probe.c` expectations rewritten to pin the three states apart: base exit 1 with 10 query mismatches, revision 1 exit 1 with 6 create mismatches, this patch exit 0 with none. `TU_DEBUG=layout` prints `linear` for the six below-threshold sparse images on the base and `tiled` here (8x8 RGBA8 level size 2048 -> 4096 bytes, `aligned_height` 8 -> 16). The functional 128x128 sparse bind/fill/readback is EXACT (0/16384 texels wrong) in all three states (`results/probe-sparse-layout-gate-states.log`).
- **The layout half measured on its own**: an intermediate build setting only `layout->tile_mode`, without `tile_all`, reached the same 6332 / 0 / 13070 but printed level 0 as tiled while the per-level `fdl_tile_mode()` still answered linear, so the tile mode depended on the accessor. That build (`.so` `587dc8955fe7...`) and a comment-only rebuild of it (`.so` `087485f05558...`, objdump diff 42 lines, all `__LINE__` immediates) are in `results/raw/` and summarised in `results/cts-sparse-resources-rev2.log`.
- **Relations**: replaces revision 1 and is now the only sparse patch in `patches/`: the standalone `0035-...` and `0049-...` files were deleted on 2026-12-01 (see the status bullets of their sections for the sha256 values and the reason - 0035 alone reopens the S-2 hole, 0049 alone leaves the feature unavailable, and the pair without half 2 reproduces the 962-failure state). This is also the only file that has to be forward-ported; the mesa-side work is one commit, not three. 0050 applies on top (its context is the post-0049 `tu_image.cc` and the post-0035 `tu_formats.cc`). Closes S-5 and closes S-3 for the sparse path in `docs/a740-code-audit-2026-12-01.md`.
- **Coverage lesson**: the curated 953-case list holds sparse cases only under `dEQP-VK.api.copy_and_blit.sparse.*`. Any future sparse change must also run `CASES='dEQP-VK.sparse_resources.*' scripts/run-cts.sh` (~9 min, 19402 cases): a patch can leave the curated list bit-identical and still break the suite.

## 0052 LRZ buffer flip once per tile loop (A740, 2026-12-01/02) - packets verified, GPU null, functional gate open

- **Change**: `TU_PREDICATE_FIRST_TILE` becomes a driver-side flag. `tu_lrz_before_tiles()` arms `tu_lrz_state::tile_flip_pending` instead of setting a CP predicate bit, and `tu_lrz_before_tile()` consumes it on the first tile that emits LRZ state and emits `FD_LRZ_FLIP` there, under the `CB_ENABLED` cond_exec that has to stay because that predicate is decided at run time. The flag is consumed even when `reuse_previous_state` suppresses the flip, matching the old unconditional predicate clear, and it is re-armed by every `before_tiles()` call, which is what keeps a suspended-and-resumed renderpass flipping once per tile loop as before. Bit 5 of `enum tu_predicate_bit` is retired without renumbering.
- **Why**: with LRZ active, every tile after the first carried 12 dwords that cannot execute - a nested `CP_COND_REG_EXEC(PRED_TEST, FIRST_TILE)` around a skipped 2-dword `CP_EVENT_WRITE7` plus a `CP_REG_TEST` rewriting an already-clear bit - and every renderpass carried 4 more to set the bit. Bit 5 had no other user in the tree (set, consumed and cleared only in `tu_lrz.cc`).
- **Artifact**: patch `patches/candidate/0052-turnip-lrz-flip-once-per-tile-loop.patch` sha256 `f70efd023a3b5419ea624cd7cabd20efbc3bd25665392d6f92d345f82d1bba9e`. `git apply --check` passes on the clean base `dc235840b19` on its own and alongside 0050 and 0051 (the three touch disjoint files); applying all three to the base reproduces the built tree byte-identically in all seven files. Built in podman with `-j1` (host memory), build and ccache under `/tmp`, `.so` and host ICD copied to `out/lrz-tile-flip` immediately after linking: `.so` sha256 `fe95dd163ea117e75f3ed847a9e0405d7aab451fb6eb55df765daf09317dc012`. 37 targets rebuilt, no new warnings (the one warning in the log is the pre-existing `tu_knl_drm_msm.cc:996 unused variable 'other_timepoint'` from 0001).
- **Expected command-stream delta**: per gmem renderpass with an LRZ image and N emitted tiles, `CP_COND_REG_EXEC` −(2N−1), `CP_REG_TEST` −(N+1), `CP_EVENT_WRITE7` −(N−1), total −(12N−1) dwords; with `reuse_previous_state` only the predicate clears, −(N+1) `CP_REG_TEST` and −(4N+4) dwords; nothing changes on A6XX. `event LRZ_FLIP_BUFFER` count must not move.
- **Gate, packet half (2026-12-02): run and confirmed.** `scripts/rp-cs-census.sh` + `scripts/rp-cs-census-report.py` (`results/rp-lrz-flip-packet-census.log`) decode one steady-state frame per arm with `cffdump` built from the same tree. The arms are `out/mode-replay-k2m` (base + 0051 + 0050 + 0053 with the flag off, which no forced mode consults) and `out/lrz-tile-flip`, so the difference between them is 0052 alone. One pass at `vsc_tile_count` = 5: `CP_COND_REG_EXEC` -9, `CP_REG_TEST` -6, `CP_EVENT_WRITE7` -4, total -59 dwords, i.e. `-(2N-1)`, `-(N+1)`, `-(N-1)`, `-(12N-1)` exactly. The chain frame: -26 / -19 / -12 and -178 dwords, which decomposes pass by pass into the two passes that flip (2 + 12 tiles) and the `LOAD_OP_LOAD` pass that only loses its predicate clears (2 tiles, -3 `CP_REG_TEST`, -12 dwords). Re-decoding a cell reproduces the decoded text byte for byte. The gate's own expectation that `event LRZ_FLIP_BUFFER` not change count was wrong - the base emits it per tile, 16 -> 4 in the chain frame - and is corrected in the audit.
- **Gate, GPU half: null, as 12.4 of the audit already found.** ABBA on this pair (`results/raw/rp-bench/gmem-lrz-flip-0052-s{0,2}`, clock-clean medians): 225 729 -> 225 937 ns on the single pass (+0.1%, 0.2x the floor) and 776 979 -> 776 354 ns on the chain (-0.1%, 0.06x). `cpu_ns` is unreadable at this size on this host (baseline arm of the chain: 907, 1131, 1611 us over three rounds). No performance claim, and none is needed: the change is 19 packets and 59 dwords per frame of command stream that cannot execute.
- **Gate, functional half: closed as unreachable, 2026-12-06** (`results/lrz-tile-probe-diagnosis.log`). `tests/a740-lrz-tile-probe.c` failed all four cases on the unpatched baseline. Two causes, one in the probe and one not: its expected colour word for the blue draw was built in R8G8B8A8 order (0xffc08040) for a B8G8R8A8_UNORM attachment, so all four cases failed on colour before anything else could be seen - fixed, and the three single-pass cases are now exact on colour, including `reject-behind`, which shows depth testing itself works. The depth half cannot pass at all: after a render pass, a D32_SFLOAT attachment copies out as zero words on the release line and on stock 27.0.0-devel alike (0 of 65 536 non-zero, and none still holding the 0xa5 pre-fill, so the copy ran and read an empty surface), unchanged by `TU_DEBUG=sysmem`, `nolz`, `nolrz`, `noubwc`, with the RD dump showing the copy using the attachment's own base, pitch and TILE6_3 tile mode. The same copy recipe passes when the depth was written by `vkCmdClearDepthStencilImage` (`a740-lrz-clear-probe`, `a740-depth-clear-mips-probe`), so the probe cannot be repaired into a gate from its own side, and it says so in its header now. Nothing is blocked: 0052 stays not shipped on its GPU number, the resolve/depth-store hazard it was written against is what `scripts/tile-resolve-gate.sh` checks (colour of a five-pass chain, 78 192 640 000 pixel checks, baseline first), and a depth surface read through a second route is a Mesa correctness question, not a lever.
- **Relations**: independent of 0050 and 0051 (disjoint files). Audit item L-1 in `docs/a740-code-audit-2026-12-01.md` section 8; the candidate now rests on the functional gate only: the packets are verified and the GPU does not care, so the question is whether the driver-side flag reproduces the CP predicate bit's lifetime (suspend/resume, `reuse_previous_state`, secondaries), not whether it is worth anything.

## 0054 Lock reachability for sub-millisecond renderpasses (A740, 2026-12-02) - built, measured, **rejected**

- **What was tried**: `profiled` never commits. 1 renderpass in 100 stays on the mode the tuner has already measured to be slower, for as long as the process runs, because `profiled_algo::update()` refuses to lock unless `max(avg_sysmem, avg_gmem) >= MIN_LOCK_THRESHOLD` (1 ms) - unreachable at a 158 us renderpass, where the 1/100 exploration rate never produces the ~7 consecutive losing renderpasses the level demands (measured: 1 442 gmem samples in 258 bursts, largest burst 5, over 139 185 sysmem samples). 0054 replaced the level with an absolute difference (`worth_it = long_enough || (fast_lock && max_avg - min_avg >= MIN_LOCK_DIFF)`, 50 us) behind `TU_AUTOTUNE_FLAGS=fast_lock`, default off, relative margin/sample counts/window unchanged. Branch `fast-lock-0054`, tip `7b2dd09c173`.
- **The gate, and why the answer is no** (`results/rp-profiled-lock.log`, audit 12.18):
  - *Ceiling*: measured against the same workload with exploration switched off (`TU_AUTOTUNE_ALGO=prefer_sysmem`/`prefer_gmem`), a perfect lock is worth **0.54% / 0.36% / 0.03% of median** and **1.08% / 0.97% / 0.81% of mean** gpu_ns on shapes 0 / 2 / 3. A run with exploration off still shows a "losing" band of 0.06-0.36% and a tax of 96-341 ns from devfreq and scheduler events - that is the floor, so anything under ~350 ns of tax is not a result.
  - *The lock was already unreachable for a second reason*: instrumented on a 200 000-cycle run at 680 MHz, the recorded winner changed 22 times, the longest inversion-free stretch was 14 s and the 30 s window never elapsed (max 14.3 s). The inversions are transient-driven - the winning mode is sampled 99 of 100 renderpasses, so its average is ~100x fresher than the loser's and any clock or scheduler event inverts `avg_sysmem < avg_gmem` for a few updates (both averages jumping 157/223 -> 390/478 us together).
  - *Fixing that (flip hysteresis at the lock's own 30% margin) made the lock reachable and showed what it can do*: shape 0 round 1 stepped from ~1% losing cycles to **100% on the slower mode** and stayed there for the remaining 45 000 cycles of the run - tail median 777 760 ns against 658 645 and 661 979 in the same arm, **+18.2%**, at a clean clock, with a tail exploration residue of 17 cycles in 60 000. `update()` walks the probability by that same stale-versus-fresh comparison, and locking sets `sysmem_prob = 0 or 100` plus `locked = true`, after which `update()` returns forever: a wrong transient becomes a decision the driver can never contradict.
- **Verdict**: not shippable, and the flag does not ship inert either - it converts a 1% tax into a permanent full-mode-gap loss on the same input the tuner already misreads. Shape 2 alone behaved (+0.60% losing cycles, tax 782 -> 451 ns, lock stepping to zero at cycle 160 000-180 000), which is the whole upside on offer.
- **What upstream owes this** (not ours to ship, worth reporting): the hazard is upstream's, held back only by a clock-dependent constant - `MIN_LOCK_THRESHOLD` is 1 ms and this GPU spans 220-680 MHz, so a ~330 us renderpass crosses 1 ms during the devfreq ramp at process start, exactly when the two averages are least comparable. A safe design must (a) refresh the losing mode before the recorded winner may change, comparing fresh against fresh, and (b) keep a residual sampling rate so a wrong lock stays observable to the driver.
- **Measurement lessons kept**: `dominant_mhz == top_mhz` is not a sufficient clock filter (the +18% run reported it) - `scripts/gpu-clock-wrap.py` now also writes `below_top_pct`, `min_mhz`, `p05_mhz`, and `scripts/rp-profiled-lock-report.py` gates on `--max-below`; a lock is visible only as a step in a per-block table, never as a difference of run averages; `MAX_CYCLES` in `tests/a740-rp-bench.c` went 4 096 -> 262 144 because a run shorter than 30 s of wall clock cannot contain a lock.
## 0055 Narrow the per-tile `CP_WAIT_FOR_IDLE` in front of `RM6_BIN_RENDER_END` (A740, 2026-12-02/03) - attributed and priced, "cheaper wait" closed on measurement, gate built and passing, hazard not producible on this unit

- **Site**: `tu_cmd_buffer.cc:3911`, in `tu6_render_tile()`: `tu_cs_emit_wfi(cs);` immediately before `tu_set_render_mode<CHIP>(cs, {RM6_BIN_RENDER_END})`, one per tile per pass. Attribution: `patches/diag/0028-wfi-site-census.patch` (`out/wfi-census-0028`, `.so` sha256 `2b5f0f877d7e...`), which takes the label from the macro's expansion point - 0027 tagged 13 of the driver's 35 `tu_cs_emit_wfi()` sites by hand, which is exactly why these 16 read `site=unknown`. GMEM chain frame at 1600x900: 27 WFI, 16 of them here. The same census in SYSMEM: 12 WFI, none here (5 resolve, 4 flush, 2 init, 1 timestamp), so the tiled path's extra waits are this line plus the binning pass.
- **Prize** (`results/rp-tile-end-wfi.log`; probe `patches/diag/0029-tile-end-wfi-cost-probe.patch`, `out/tile-end-nowait`, `.so` sha256 `9bb5cc99f4f4...`, both arms the same `.so` differing only in `TU_DEBUG=nowait_tile_end`): chain in GMEM **777 968 -> 712 916 ns, -8.36%** on a 4 505 ns same-arm floor; 640x512 **-8.34%**; 2560x1440 **-17.99%**; per tile-end wait 3.5 / 4.1 / 8.0 us. Control, which is what makes it a measurement: the same chain forced to SYSMEM, where the line never runs, moves +312 ns on a 1 146 ns floor, and the one-tile shapes move ~1 us. Largest driver-side GPU effect found on this host.
- **Not a candidate yet, and why**: dropping a full-pipeline wait before the marker that closes a tile is not known to be legal. It may be there for the CP state machine (`RM6_BIN_RENDER_END` is what makes a skipped IB2 legal - `CP_SKIP_IB2_ENABLE_GLOBAL` is re-enabled a few lines above - so the marker may need to be seen by an idle pipe), or for memory (a pass's resolves finish here and in a chain a later pass samples the attachment). The vehicle reads no pixels, so neither was tested; the cost probe exists precisely because 8-18% is worth finding a legal form of.
- **Wait strength priced, and the "cheaper wait" narrowing is closed** (`patches/diag/0030-tile-end-wfi-arms.patch`, branch `tile-end-wmr-probe` off `d2329b73679`, tip `efcbbd102dd`, `out/tile-end-wmr`, `.so` sha256 `ec6a0d186cf0...`; three arms in one `.so`; audit 12.20, `results/rp-tile-end-wait-arms.log`): shipped `CP_WAIT_FOR_IDLE` 774 270 ns → `CP_WAIT_MEM_WRITES` 706 302 ns (**-8.78%**) → no wait 704 999 ns (**-9.01%**), SYSMEM control inert at +730 ns on a 1 771 ns floor. The two candidate arms are 1 303 ns apart, below both same-arm floors (1 406 / 1 563 ns), so a weaker wait is indistinguishable from not waiting here while both are ~68 µs from what ships. The reason is in the packet's own doc (`adreno_pm4.xml:463`, "wait for memory writes to complete" - system memory, not GMEM): it does not order the tile's draws, which is *why* it is cheap. So the 4 248 ns per tile is the render pipeline draining and no CP packet does it cheaper - narrowing by waiting less *hard* is out, only waiting less *often* remains.
- **Gate built, validated on the unpatched driver, and passed by both weak arms**: `tests/a740-tile-resolve-probe.c` + `scripts/tile-resolve-gate.sh` - a chain where pass N+1 samples what pass N stored, hash contract checked per pixel on the CPU, 6 cases (640x512/1600x900/2560x1440, 5 and 8 passes, one submit per chain and per pass, GMEM and SYSMEM), 2 000 iterations each, **78 192 640 000 pixel checks, 0 mismatches, baseline required to pass first**. Two probe bugs had to be fixed before it could say anything (both are method notes, not findings): the device's host-visible cached type lacks `HOST_COHERENT`, so readback needs `vkInvalidateMappedMemoryRanges`; and GLSL ES gives `int` no default fragment precision, where this device runs it at 16 bits (measured: want `53847a61`, got `7a617a61`; adding `precision highp int;` fixed it). It is also the functional gate 0052 needs.
- **What the gate cannot say, and the retraction**: the documented reason for the wait is preemption (`CP_SET_MARKER_0.USES_GMEM`, "used by preemption to determine if GMEM needs to be saved or not", added with the marker in `b6432a6c66e`), and this host does not produce it - three GPU-saturating competitors moved the measured process's own per-batch `gpu_ns` by **-0.4%**, i.e. nothing ran inside its batches. The `PRESSURE=1` verdict given earlier for this line is **retracted**: overlap was never demonstrated, and the window contained GPU faults. The gate now never terminates a client with work in flight, sizes the competitor to finish by itself, and reports the competitor's `gpu_ns` inflation, refusing the "pressure" label below 5% (`OVERLAP_MIN`).
- **The hazard asked through preemption itself: preemption is on, and neither a clear batch nor a GMEM tile-end batch is intruded** (2026-12-03, audit 12.25, `results/rp-preempt.log`).  `tests/a740-preempt-probe.c` (built by `scripts/build-test.sh`, run by `scripts/rp-preempt-probe.sh`) creates two `VkDevice`s - two msm fds, two submit queues - and submits a short batch a third of the way into a long batch, with timestamps on both from the one GPU counter.  Two priority arms per shape: long at default/MEDIUM (priority 2) against short at HIGH (priority 1) is a **same-ring control** - turnip reports `MIN(MSM_PARAM_PRIORITIES, 3)`, so "priorityCount=3" hid the raw **12 = 4 rings**, and both of those priorities map to ring 0, where drm_sched never interrupts a running job; long at **LOW (priority 3, ring 1)** against short at HIGH (ring 0) is the cross-ring case msm's `a6xx_preempt_trigger`/`get_next_ring` exists for.  That a LOW queue is accepted is itself the in-band proof that `nr_rings > 1`.
  - **Clear shape** (24 linear 16 MiB clears, no marker): B-after-A in **10 of 10** control+cross-ring rounds, short fence equal to the long batch's remainder (about 7-8 ms of a 10 ms batch) rather than its own ~0.39 ms, `vkQueueSubmit` in tens of microseconds, no interval stretched.
  - **GMEM shape** (24 render passes of 2048x2048, clear + full-screen draw + store, `TU_DEBUG=gmem`): each pass runs the tile loop, so the batch contains `CP_SET_MARKER(USES_GMEM)` and `RM6_BIN_RENDER_END` once per tile - the exact point 0055 edits.  B-after-A in **10 of 10** rounds again; the 200-round cross-ring stress run is **0 intrusions**; the driver's own render-mode histogram (`TU_DBG_RM_HIST=1`) confirms **3336 passes, all `gmem`, all `binned`, reason `TU_DEBUG(GMEM)`**, so the shape is measured rather than assumed.
  - **Conclusion for 0055**: the tile end is not a preemption point a cross-ring submit can take on this unit, so the hazard the wait protects against cannot be produced here.  This is still a statement about this kernel/firmware, not a proof for every a740 or a replacement for the upstream contract, but it removes the local blocker: a **local-only 0061** that drops the wait behind an explicit `TU_DEBUG` escape hatch is defended by this measurement; an upstream MR still needs the contract.  It supersedes the earlier hedge ("cannot distinguish a kernel that does not preempt from a GPU that preempts only at batch boundaries").
- **Also open on this line**: whether the wait is needed at all for a pass whose attachments are `DONT_CARE` on store, which the same correctness probe can answer per pass.

## 0059 The bandwidth estimator may decide a render pass of fewer than five draws (A740, 2026-12-03) - candidate, measured, on by default via 0060

- **Site**: `tu_autotune.cc`, `get_optimal_mode()`, the `ignore_small_rp` early return.  `SMALL_RP_DECIDE`
  lifts it for `algorithm::BANDWIDTH` only; `profiled` and `profiled_imm` keep it, `tune_small` still lifts
  it for everything.  `patches/0059-turnip-small-rp-bandwidth-decide.patch`, mesa `fc4871613e0`,
  `out/small-rp-decide` (`.so` sha256 `89fc9573042573c0...`).
- **Why**: the comment's reason is a balanced hash for a tuner that carries a decision from one command
  buffer to the next.  The estimator keeps no such history - it answers from the pass in front of it - so
  for it the return guarantees the default answer rather than a safe one.
- **Priced before being written** (`tune_small` is the behaviour, one `.so`, the flag the only difference,
  `results/rp-mode-small-rp.log` sec. 1, `gpu_ns` medians, no FPS): blended small pass with a loaded
  colour attachment **-22.0%** at 1280x720 (172 708 -> 134 687, floor 11 406; the map's forced-GMEM time
  there is 134 374), -12.1% at 2560x1440, -15.4% at 640x512 and -5.5% at 1920x1080 inside their own
  floors, 16-identity frame **-40 208 ns (-0.7%)**, the d=8 controls unmoved.  Offline, over the twelve
  d=4 cells of the crossover map whose spread decides the sign, the shipping model is right in twelve of
  twelve (`scripts/rp-mode-rmw-rule.py`).  Identity by identity (`scripts/rp-many-hash-decisions.py` on
  the diagnostic build): two blended d=4 identities join and answer GMEM, two depth-tested join and stay
  SYSMEM, no already-decided identity changes, one crossing per moving cell.
- **The flag on its own build** (sec. 3, same cells and round counts as sec. 1): 8 of 11 cells move, the
  same four blended cells at -20.2 / -12.1 / -15.3 / -9.5%, the frame -42 604 ns - the equivalence check
  that `SMALL_RP_DECIDE` reaches the branch in the comment and nothing else.  Names gated over thirteen
  spellings on two builds (`results/rp-autotune-flags.log`).
- **Cost, identified**: the estimator reads a per-pass GPU counter, so deciding a pass emits a pair of
  `CP_EVENT_WRITE7` - census `scripts/rp-cs-smallrp-census.sh`, `results/rp-cs-census-smallrp.log`: 24 per
  render pass becomes 26, every render packet identical.  On `cmdbuf` (32 tiny clear passes/CB, all
  answered SYSMEM in both states) that is +0.8% between builds and -0.5% recovered by `no_small_rp_decide`,
  ~170 ns per pass; `secondary` and `clear` inside their spread (sec. 6).  CPU cost of the new path was not
  separable from the spread at seven rounds (sec. 2, `--metric cpu_ns`).
- **Boundary**: probe shapes and the candidates bench only; no games, no FPS, no MSAA.  `profiled`
  behaviour unchanged, so `docs/a740-small-rp-autotune.md`'s measurements stand (its advice against opening
  the default estimator is corrected there).

## 0060 Small-pass decisions on by default (A740, 2026-12-03) - shipped

- **Site**: `get_default_mod_flags()` gains `SMALL_RP_DECIDE`, so the default mask is
  `GMEM_TILE_REPLAY | GMEM_RMW_COALESCE | SMALL_RP_DECIDE` (0x70).  `patches/0060-turnip-small-rp-decide-default.patch`,
  mesa `dcb901a5bac`, `out/small-rp-decide-default` (`.so` sha256 `349753b35245529d...`, identical after a
  comment-only rebuild, which is why the recorded shas still name the measured binaries).
- **Gate: two builds, no environment difference at all** (`results/rp-mode-small-rp.log` sec. 5): the four
  blended d=4 cells **-9.4% to -17.3%**; the 16-identity frame 5 713 541 -> 5 668 854, **-44 687 ns (-0.8%)**
  on a 12 396 ns floor; the passes that keep SYSMEM +53 to +261 ns; three controls the cutoff cannot reach
  (d=8 versions of the same passes, the five-pass chain) +0, +52, +208 ns, inside their spread.
- **Three routes agree** on the frame: `tune_small` -40 208, the flag -42 604, the default -44 687 ns, all
  floors below all differences.  That is what licenses reading 0059 as the branch and not as a new behaviour.
- **Way back**: `TU_AUTOTUNE_FLAGS=no_small_rp_decide` prints exactly the 0058 default
  (`GMEM_TILE_REPLAY GMEM_RMW_COALESCE`), asserted over the thirteen spellings in
  `results/rp-autotune-flags.log`, and on the 0058 build the new names are unknown, so configuration written
  for the new driver is inert on the old one.
- **Residual risk**: the counter pair costs ~0.8% of a command buffer made only of tiny passes (measured on
  `cmdbuf`); a real workload of many tiny passes and no blended small pass would pay it.  The measured set is
  the probe's d=4 cells plus the four d=4 identities of the frame; MSAA and game render passes are unmeasured.

## 0061 The per-tile wait before `RM6_BIN_RENDER_END` is off by default (A740, 2026-12-03) - local candidate, measured, gated

- **Site**: the `tu_cs_emit_wfi(cs)` in `tu6_render_tile()` immediately before
  `tu_set_render_mode<CHIP>(cs, {RM6_BIN_RENDER_END})`, one per tile per GMEM pass (the line 0055
  attributed and priced).  It is now `if (TU_DEBUG(WAIT_TILE_END)) tu_cs_emit_wfi(cs);`, so the default
  drops it and `TU_DEBUG=wait_tile_end` restores the old driver exactly.
  `patches/0061-turnip-tile-end-wfi-default-off.patch`, mesa branch `tile-end-nowait` off `dcb901a5bac`
  (the 0059+0060 line), `out/tile-end-drop-wfi` (`.so` sha256 `bf3a99f52bd6...`).
- **Price, same `.so` on both arms and the flag the only difference** (`results/rp-tile-end-0061.log`
  sec. 1, `gpu_ns` medians, ABBA, no FPS): five-pass GMEM chain **783 177 -> 708 749 ns (-9.50%)** at
  1600x900 on a 12 344 ns floor, **207 343 -> 190 312 (-8.21%)** at 640x512 on a 417 ns floor,
  **1 724 531 -> 1 419 322 (-17.70%)** at 2560x1440 on a 12 344 ns floor.  The SYSMEM control, where the
  line never runs, moves -312 ns (-0.05%) on a 1 407 ns floor.  Per tile-end: ~3.4 / 4.7 / 7.8 us at
  5 / 16 / 39 waits per frame - a fixed bubble plus whatever pending resolve work the drain has left,
  so the prize grows with the framebuffer.  This reproduces the diagnostic arm in
  `results/rp-tile-end-wfi.log` (-8.36 / -8.34 / -17.99%) against a different build, which is why the
  effect is the wait and not the build.
- **Why removal is defensible on this unit**: the marker is documented as preemption-relevant, but a
  cross-ring higher-priority submit does not enter a chain of binned GMEM passes that carries
  `CP_SET_MARKER(USES_GMEM)` and `RM6_BIN_RENDER_END` once per tile - B-after-A 10 of 10, **0 intrusions
  in 200 rounds**, histogram 3336 passes all gmem/all binned (`results/rp-preempt.log`, audit 12.25).
  A preemption is taken at the per-submit `CP_CONTEXT_SWITCH_YIELD`, i.e. at the batch boundary.
- **Gate** (`scripts/tile-resolve-gate.sh`, `results/rp-tile-end-0061.log` sec. 2): both arms pass all
  six cases (gmem, split command buffer, 2560x1440, 640x512, eight passes, sysmem), **12 of 12 arms,
  0 mismatches over 39 096 320 000 pixel checks**.  The baseline arm is clean first, so the probe is
  valid; the candidate is clean in both forced modes, so the removal is inert in SYSMEM too.
- **Way back**: `TU_DEBUG=wait_tile_end` reinstates the wait in this path; nothing else reads the flag,
  and the old driver does not know the name.
- **The rest of the category, priced the same day** (audit 12.27, `results/rp-wfi-rest.log`): the frame still
  carries 11 waits after 0061 - 4 `tu6_emit_flushes`, 2 sysmem resolve/unresolve, 2 binning pass, 1 timestamp,
  2 `tu_init_hw`.  `patches/diag/0031-remaining-wfi-cost-probe.patch` (`TU_DEBUG=no_wait_rest`) drops the four
  repeatable sites, packet-verified **11 -> 3** with 141 draws / 64 markers unchanged, and the frame moves
  -3 229 ns (-0.45%) in one run and -338 ns (-0.05%) in a longer one, i.e. ~0.4 us per wait against the
  4.7 us per tile-end wait 0061 took.  **The wait category is closed**: what survives is cheap, and the parts
  that cost anything have a stated reason (CP reads the VSC visibility stream; flush waits order cache
  invalidates).  Remaining time in the tiled path is work per frame - resolves and stores - not waiting.
- **Boundary**: this is a local candidate, not an upstream proposal - the contract for
  `USES_GMEM`/`RM6_BIN_RENDER_END` is still open, and the measurement is one A740 with one
  kernel/firmware.  MSAA, compute and games are unmeasured; the probe shapes are the five-pass chain and
  the many-tile store->load chain.
- **What upstream says about that contract, read 2026-12-05** (`drivers/gpu/drm/msm/adreno` at
  torvalds/linux `28a23309c8e4`, 2026-12-05): `a7xx_preempt_start()` sets `a6xx_gpu->uses_gmem = 1` once, when preemption is
  enabled (`a6xx_preempt.c:378`), and every preemption then applies
  `A6XX_CP_CONTEXT_SWITCH_CNTL_USES_GMEM` to the switch (`a6xx_preempt.c:217-218`), next to
  `SKIP_SAVE_RESTORE` (`:214-215`) and `LEVEL(preempt_level = 1)` (`:377`).  The kernel never
  consults the per-IB `CP_SET_MARKER(USES_GMEM)` payload to decide that: GMEM is declared in use
  for the whole GPU at every switch.  So GMEM consistency across a preemption is arranged at the
  switch by the CP, not by a packet sequence inside the frame - which is what the tile-end wait
  was never able to do either.  Combined with the marker's documented job (BIN_PREAMBLE restore
  on a skipsaverestore switch, `adreno_pm4.xml`), the residual risk of this candidate narrows to
  *register state on the skipsaverestore path*, whose owner is the BIN_PREAMBLE and not the wait.
  That strengthens 0061 but does not close it: this is mainline msm, and Android runs KGSL, a
  different driver with its own preemption.  The decisive test is on the device and costs no
  rebuild, because the flag is reachable through the Android property fallback in
  `os_get_android_option()`: `adb shell setprop debug.mesa.tu.debug wait_tile_end` restores the
  wait in the shipped `.so`, and setting it back to empty drops it again.
- **MSAA caveat, narrowed 2026-12-03**: the 0061 line is the *baseline arm* of the 4-layer MSAA store
  probe (byte-identical `bad_bytes=0`, hash `7eccacea860c9703`) and of the MSAA-focused CTS set
  (492 cases, 76 Pass / 0 Fail, 0 differences against the +0048 arm: `results/raw/cts-msaa-base-0048/`),
  so dropping the tile-end wait is not seen corrupting a multisampled store or resolve on this unit.
  Compute and games stay unmeasured.


## Audit pass 2 recorded, no new patch (2026-12-02)

Section 10 of `docs/a740-code-audit-2026-12-01.md` now covers the six files that
section 9 item 2 listed: `tu_pipeline.cc`, `tu_shader.cc`, `tu_pass.cc`,
`tu_descriptor_set.cc`, `tu_tile_config.cc`, `tu_autotune.cc`. Ten findings
(`PS-1`…`PS-10`), all re-read in the tree at `measured-2026-12-01`, four statements
from the draft corrected in the process (the corrections are listed in the section,
because the wrong versions are the kind of thing that comes back).

No patch was written for any of them and none is proposed yet: every finding is a
recomputation or an emitted-bytes site whose cost is unmeasured, and the section
names for each the census that can kill it without a build. The three cheapest to
close are counters over the same deterministic workload - identical consecutive
`VkRenderingInfo` (PS-1), `CP_SET_DRAW_STATE` dwords per renderpass boundary
(PS-2/PS-7), `autotune_suballoc` allocations and BO wraps (PS-3).

Two things worth remembering from the pass: the autotuner already implements the
"decide GMEM vs sysmem by content" idea as profiling rather than heuristics, and it
can be steered without a build through `TU_AUTOTUNE_ALGO=prefer_gmem|prefer_sysmem`
and `TU_AUTOTUNE_FLAGS=big_gmem|tune_small|preempt_optimize`; and `PS-6`/`PS-3`/`PS-9`
all sit behind that same early return, so one environment variable isolates their
combined cost for a census (a census knob, not a clean A/B, because the render mode
changes with it).

## Audit pass 3 recorded: ir3 variants, varyings, FP16 (2026-12-02)

Section 11 of `docs/a740-code-audit-2026-12-01.md` closes the compiler side of the
four ported-from-RADV/ANV ideas discussed on 2026-12-01. Nothing here becomes a
patch either; the pass mostly removed candidates, and one claim of mine:

- **The "VPC dead output stripping" candidate is closed, and my own earlier statement
  about it was wrong.** Unused VS outputs are eliminated in this tree - by
  `nir_opt_varyings_bulk()` at `tu_shader.cc:3886-3887`, called from
  `tu_link_shaders()` at `:4000`, on the whole shader set before variants are made.
  The two observations I had quoted as evidence of a gap (no `nir_var_shader_out` in
  the `nir_remove_dead_variables` call at `:1712`, no `vs_input_mask` in
  `ir3_shader_key`) are both true and both irrelevant: cross-stage removal is a
  shared NIR pass now, `nir_opt_varyings.c:98` "Outputs not used in the next shader
  are removed" -> `remove_all_stores()` -> `nir_instr_remove()`
  (`nir.c:3984-3987`). Recorded as IR-1 with the whole chain, and as correction 1 of
  the section, because reading only `ir3_compiler_nir.c` leads to the opposite
  conclusion - the backend's own `pack_inlocs()` is `gen < 6` only (`:6179-6180`).
- **What is left of the idea is narrower and is not a driver bug (IR-2)**: the
  elimination needs a consumer in the same compile, so with `num_shaders == 1` it is
  skipped (`nir_opt_varyings.c:6251-6266`) - which is exactly the depth-only /
  null-pixel-shader case, because turnip substitutes `empty_fs` only later, in
  `tu_program_create`'s `done:` path (`tu_pipeline.cc:2082-2091`). Also pipeline
  libraries with only the pre-raster bit, and single-stage creates. Cost boundary is
  VS ALU + VS registers + `END` sources; VPC and DRAM are unaffected because
  `ir3_link_shaders()` is consumer-driven (`ir3_shader.h:1386-1441`,
  `tu_pipeline.cc:899-930`). A fix would be an upstream change to shared NIR
  linking, so it is recorded, not attempted.
- **IR-2 is now priced and dropped as a performance item**, which is what "recorded"
  needed to become before anyone stopped asking: the codegen gap is real (vis VS body
  36 -> 54 instructions, `outputs_written: 0,32-35`, while every pipeline created with
  a fragment stage compiles the identical smaller program), and its price is **under
  what this host can see**: the direct A/B gave +313 ns on a 1 042 ns floor, and a
  calibration arm with 256 verified extra FMAs per vertex pins 2.29 ps per FMA per
  vertex, which predicts **32 ns of a 436 us depth-only pass at 786 432 vertices** -
  so the two agree on "not worth a patch". No parameter traffic either: 63 MB per cycle
  would be 144 GB/s and nothing appears. `results/ir2-varying-dce-cost.log`,
  `scripts/ir2-vs-cost.py`, new `RP_SHAPE=4` + `RP_MESH_HEAVY` vehicle. What remains
  of IR-2 is compile time and registers, which this vehicle does not measure.
- **"Force mediump in shadow VS for 2x ALU" is refused on code grounds (IR-9)**: the
  double rate exists only in doubled-threadsize waves (`ir3.c:165-167`) and
  `ir3_should_double_threadsize()` returns false for every geometry stage on a6xx+
  (`:217-246`, "the bit doesn't exist"), so an f16 VS buys register footprint and
  density, not throughput; and the only legal source of 16-bit precision is the
  app's own `RelaxedPrecision`/`OpTypeFloat 16` (`vtn_variables.c:1381-1382`). The
  tree's only knob is the negative one, `IR3_SHADER_DEBUG=nofp16`.
- **Fact worth keeping for future perfcounters**: this tree has no `ir3_16.c`,
  `ir3_cpucaps.c`, `ir3_compile.c` or `optionally_16bit` at all, and for A740
  `compiler->gen == 7` - "gen2" is the `a7xx_gen2` property set, so every `gen >= 6`
  branch is live and every `gen < 6` branch (including `pack_inlocs`) is dead.
- **Instrument already in place**: `VkPipelineCreationFeedback` times SPIR-V->NIR,
  `tu_lower_nir` and `tu_shader_create` separately (`tu_shader.cc:3946`, `:3993`,
  `:4079`); `tu_link_shaders()` at `:4000` is the only untimed step, so a pipeline-
  compile CPU measurement needs one timer, not a harness. `IR3_SHADER_DEBUG=nocache`
  forces the miss path; `TU_DEBUG=nobin` removes the runtime binning pass but not the
  BVERT compile, which is what separates GPU cost from compile cost.

## Many-tile vehicle built, first measurements, no new patch (2026-12-02)

Sections 1-11 of the audit could name work but not amount, because every bench in
`tests/` ran at 512x512: on A740 that is 1x4 or 1x1 tiles with `binning_useful == 0`,
so per-tile and per-renderpass cost is invisible in them by construction.
`tests/a740-rp-bench.c` replaces that: 1600x900, five renderpasses per cycle
(depth-only with no fragment stage in the create, the same pass with an empty fragment
stage, a 4-MRT G-buffer with depth, a lighting pass with four dynamic-offset binds, a
tonemap pass), recorded through `VK_KHR_dynamic_rendering`, with sampled reads between
the passes. Runner `scripts/run-rp-bench-ab.sh` (ABBA, median of run medians, and a
same-driver spread gate that refuses to call anything inside it a difference),
curation `scripts/curate-rp-bench-log.py`, committed numbers
`results/rp-bench-vehicle.log`, discussion section 12 of the audit.

What is now measured, in the order of how much it changes the plan:

- **0052 is a measured null, not an unmeasured candidate.** 4 ABBA rounds, 24 cycles:
  gpu_ns 743.3 us against 743.7 us (+0.0%, baseline repetition spread 1.2 us), no
  metric outside its same-driver spread - and the same probe with `TU_DEBUG=nolrz`
  costs +12.0%, `nobin` +9.2%, so LRZ and binning are live in the workload being
  measured. Removing the predicate and the flip for tiles 2..N does not move GPU time
  above 0.2%. 0052 keeps value only as command size, and that is still unverified as
  bytes (cffdump went with `/tmp`).
- **PS-11: the GMEM/SYSMEM decision is worth more than all record-time work together.**
  `TU_AUTOTUNE_ALGO=prefer_sysmem` gives 688-689 us in 4 of 4 runs against 743-745 us
  for the default: **-7.5%** of GPU time at under 0.2% repetition spread. Every pass
  here resolves to memory anyway, because the next pass samples what the previous wrote.
  This is decision quality, not instruction count - the whole of section 10 is tens of
  nanoseconds against 55 us here. Blocked before a rule: the opposite shape (a pass
  chain with no sampled reads, where GMEM should win) has never been measured, so a
  rule now would be a guess fitted to one end of the curve.
- **PS-12: CLOSED the same day - the second mode is the GPU clock, not the driver.** The
  bimodality is real, and the mechanism is the host's devfreq governor: the GPU is
  `/sys/class/devfreq/3d00000.gpu`, `simple_ondemand`, 50 us polling, states
  220-680 MHz. Measured with `scripts/clock-attribution.py` (samples `cur_freq` every
  5 ms and diffs `trans_stat` around each run): 15 of 16 runs at 680 MHz agree to
  2.1%, the one run whose dominant state was 475 MHz is 1.41x their median against a
  frequency ratio of 1.43. The earlier reasoning ("slow runs sit next to fast ones, so
  it is not a clock state") was wrong: ~21 ms of GPU work per process neither starts
  nor ends at a steady state and inherits its clock. Details and the mapping of every
  observed level to a frequency state: `docs/a740-code-audit-2026-12-01.md` 12.6.
- **The pass boundary is 56-58% of record CPU** (see the rule below for the
  denominator): `begin_ns` 16.3 us + `end_ns` 24.3 us per cycle of `record_ns`
  69.7 us, the share stable in three 200-cycle repetitions while the absolute values
  wander by a factor 1.7. ~8.1 us of driver record work per boundary, and the tail is
  the interesting part: one `vkCmdBeginRendering` reached 195 us against a 3.3 us
  per-call median. PS-1, PS-6 and PS-7 are that one budget three ways, not three
  savings. On a GPU-bound shape (~745 us of GPU per cycle) it is free.
- **PS-3 partly negative**: RSS growth 0 kB per cycle over 200 cycles, so unbounded
  growth is ruled out. That is not a falsification - the per-tile readback is allocated
  from a cache and freed, so flat RSS was never the expected symptom; its cost sits
  inside `end_ns`.

**Measurement rule learned the hard way, applies to every future CPU-side number**: a
share of CPU work must be taken against a record-only denominator. `begin_ns + end_ns`
divided by total cycle CPU gave 3.6%, because that total contains
`vkQueueSubmit + vkQueueWaitIdle`; divided by `record_ns` (`vkBeginCommandBuffer ..
vkEndCommandBuffer`) the same data gives 58%. The probe now reports `record_ns` and
`sync_ns` separately for exactly this reason.

**Measurement rule learned the hard way, 2026-12-02, applies to every future GPU-side
number**: a gpu_ns figure is meaningless without the GPU clock state it was taken at.
The host holds the A740 between 220 MHz and 680 MHz with an ondemand governor and a
50 us polling interval, and a short process inherits its clock; a run at 475 MHz is
1.41x the same commands at 680 MHz. `scripts/gpu-clock-wrap.py` records
`gpu_clock dominant_mhz= top_mhz= seen_mhz= ms=` for a command, `run-rp-bench-ab.sh`
wraps every probe run with it, and `curate-rp-bench-log.py` quotes clock-clean subsets
and names the basis. Consequences: (a) a one-off slow run in an arm is a clock event,
not a regression, and must be labelled rather than averaged; (b) percent-level GPU-time
claims need either the top state in every run or a repeated-measures design; (c) the
same-driver-spread rule from 2026-12-01 is what kept the existing conclusions standing
and stays in force.

**2026-12-02, the same three numbers re-measured on probe_rev 2** (depth state
corrected; `docs/a740-code-audit-2026-12-01.md` 12.10; 6 ABBA rounds, same `.so` on
both arms, all runs at the top clock state): the GMEM/SYSMEM decision is worth
**+32.2%** (default 862,708 ns against `prefer_sysmem` 652,630 ns, floor 6,042 ns);
forced GMEM is **11.1% faster than the tuner's mix** (775,677 ns), so the mix is worse
than either pure mode and the fix is not a rebalancing of one pass's terms; LRZ is
worth **+10.3%**. The estimator's own log (`out/autotune-log`, 12.9) shows the whole
decision belongs to one term - `mean_samples * drawcall_bandwidth_per_sample_sum /
drawcall_count`, charged to SYSMEM in full and to GMEM at one tenth - with the
per-pixel terms equal on the passes that flip.

**2026-12-02, closed as a performance lever: the granularity of `tu_lrz_invalidate()`.**
The probe now has LRZ-hostile passes (depth write with `ALWAYS`, `tu_lrz.cc:1419`;
compare-op direction change, `:1462`), both confirmed to fire once per cycle from
`TU_DEBUG=perf`. The cost of dropping the grid for the renderpass and the next one is
-3.3 us against arm spreads summing to 27.8 us (case 2) and 482.8 us (case 1), i.e.
not measurable, where LRZ as such is worth 89 us. So `temporary_disable_lrz` and the
GPU-direction-tracking TODO at `:1399` stay as they are: no perf case.

**Next vehicle change, unblocks the per-pass number**: to attribute a render mode
decision to one renderpass instead of to a whole environment switch, give the passes
distinguishable draw counts and use `TU_AUTOTUNE_FLAGS=big_gmem`, which selects
renderpasses by `drawcall_count >= 10` (`tu_autotune.cc:1882`) and leaves the others
alone. With, say, 12/8/12/4/1 draws the same binary and the same command stream differ
only in the mode of the passes with 12 draws, and the delta is that subset's cost. The
current data already shows why this matters: `0bc9d5cb64bf7368` is held in SYSMEM by a
`sysmem_bandwidth_per_pixel` of 0 and is worth 86 us when put in GMEM.

## 0056 Tile-replay charge on by default; modifier set edited rather than replaced (A740, 2026-12-03) - shipped, gated in both directions

`patches/0056-turnip-tile-replay-charge-default.patch`, applies on top of 0053 (which
needs 0050+0051). Build `out/tile-replay-default`, .so sha256 `9e3f4e44f6ba25f1...`,
host ICD `out/tile-replay-default/freedreno_icd.hostout.json`. Worktree
`/tmp/opencode/mesa27-modefix`, branch `tile-replay-default`, commit `2f62ccb3e33` off
`d2329b73679` (the 0053 tip as measured, so the only difference from `out/mode-replay-k2m`
is this patch).

What changed in the driver, and why it is more than a bit flip:

* `get_default_mod_flags()` returns `GMEM_TILE_REPLAY`, so the charge is on unless the
  environment says otherwise.
* `TU_AUTOTUNE_FLAGS` used to *replace* the modifier set. With a default-on modifier that
  is wrong twice over: naming one flag would silently lose the default, and a table of
  names to clear cannot be handed to `parse_debug_string()`, because that function matches
  `all` against every entry of whatever table it gets and would turn `all` into `none`.
  `parse_mod_flags()` therefore walks the list itself: `name` sets, `no_name` clears,
  `all` takes everything supported, `none` nothing, and an unrecognized name is reported by
  name (the old code reported the resulting empty mask, which is how `fast_lock` looked
  like a successful no-op).

Gates, all on the device, `TU_DEBUG=startup` for the parsing and ABBA for the rest
(`results/rp-many-hash.log` sec. 7, raw logs `/tmp/opencode/rp-bench/flip-p*`, floors from
the same-arm spread, every run at the top pstate):

* parsing, eight cases: unset and `tile_replay` both `GMEM_TILE_REPLAY`; `no_tile_replay`
  `0x0`; `tune_small` both flags (the additivity the old parser could not express); `all`
  the three supported on this GPU; `none` `0x0`; unknown name warns and keeps the default;
  `tune_small,no_tile_replay` TUNE_SMALL alone.
* the flip equals the flag: new default vs `out/mode-replay-k2m` with
  `TU_AUTOTUNE_FLAGS=tile_replay`, -468 ns (-0.01%) on a 15 782 ns floor.
* off equals the old driver: new with `no_tile_replay` vs old default, +860 ns (+0.01%) on
  a 7 839 ns floor.
* as a default the measurement reproduces: shape 5 6 060 650 -> 5 739 895 ns (-5.29%) on a
  22 578 ns floor; five-pass chain 865 026 -> 654 869 ns (-24.29%) on a 4 740 ns floor.
* no regression where the estimator was already right: blended 1920x1080/16, +157 ns
  (+0.01%) on a 1 302 ns floor.
* aggregate census (`TU_DBG_RM_HIST=1`, not anchored at the line start - it goes through
  `mesa_logi`): shape 5 with the flip 2 336 passes / 1 335 sysmem / 1 001 gmem / 143
  binned, of which 584 are "Too few draws to tune"; with `no_tile_replay` 2 240 / 596 /
  1 644 / 822, 560 never tuned. The flip's own footprint is 751 SYSMEM bandwidth decisions
  against 36, five identities of sixteen, and binned passes fall 822 -> 143 because only
  the six passes left in GMEM bin.

dmesg 15 GPU faults before and after; one workload at a time; no FPS anywhere in this
section - gpu_ns and cpu_ns medians of a synthetic vehicle.

## Open: the samples counter arrives two frames late, and until it does every pass is decided as if draws were free (2026-12-03, priced)

`mean_samples` is the only per-draw term the bandwidth model has, it comes from a
GPU-written counter read back after the batch (`tu_autotune.cc:1401`), and
`get_optimal_mode` guards on `mean_samples > 0.0`. So for as many frames as the counter
takes to arrive, `total_draw_call_bandwidth` is 0 and the comparison is attachment traffic
alone - with no SYSMEM term for a loaded attachment (12.13) that means SYSMEM for every
pass, whichever way the pass would otherwise fall. Aligning the decision stream with the
per-frame `gpu_ns` of one 1920x1080/8 pass (both written to one stream, so the frame
numbering is shared): SYSMEM in frames 0-2 at 232 916 / 222 916 / 316 406 ns, GMEM from
frame 3, steady 302 500 ns - and on that cell SYSMEM is the measured optimum (222 812
against GMEM's 302 187), so the blind frames are in the right mode and cost nothing there.
They are expensive only where GMEM is right. Measured on shape 5 against the arm with
no exploration (`prefer_gmem`): frames 0 and 1 at 6.86/6.92 ms against a steady 6.06 ms, a
one-off of about +1.67 ms, +27% on each of the first two frames; a single 1920x1080 pass
shows the same three frames, so it is an estimator property, not a many-hash artifact.

Two ways out, neither priced: seed `total_draw_call_bandwidth` at creation from what the
driver already knows before the first frame (`pass->sysmem_bandwidth_per_pixel`, the draw
count, the framebuffer extent), or treat `mean_samples == 0` as unknown rather than zero and
leave the pass in its current mode for those frames. The vehicle and the scripts are the
same as above: the ABBA of `X=1` vs a candidate arm plus the per-frame medians of
`r*-*.log`, with `scripts/rp-many-hash-decisions.py` showing whether the first frames still
converge to the same modes, and the per-cell optimums of `results/rp-mode-map.log` giving
the target those frames should be scored against. Risk: a wrong seed is a wrong decision on
exactly the frames where a wrong decision is cheap to keep, because the tuner's average moves
slowly - and the shape of any fix is constrained by the measurement above: a seed that put
depth-tested passes into GMEM before the counter arrives would buy the blended passes at the
depth ones' expense, so the gate is both halves of shape 5, not the frame mean.

## 0057 GMEM is credited only the destination reads it keeps off memory (A740, 2026-12-03) - candidate, measured, on by default via 0058

`patches/0057-turnip-gmem-rmw-coalesce-cost.patch`, applies on top of 0056 (so on 0053,
0050, 0051). Builds `out/rmw-coalesce`, .so sha256 `c7cbbfbcb7b955a8...`, host ICD
`out/rmw-coalesce/freedreno_icd.hostout.json`, and `out/rmw-coalesce-diag`, the same tree
with `TU_AUTOTUNE_DEBUG_LOG_BANDWIDTH 1` (restoring the define and rebuilding returned the
first sha byte-for-byte, so the shipped binary carries no logging). Worktree
`/tmp/opencode/mesa27-modefix`, branch `tile-replay-default`, commit `3956b058a9a` on top
of `2f62ccb3e33`.

The rule, in `bandwidth_algo::get_optimal_mode` (`tu_autotune.cc`):

```
coalesced      = 2 * (mean_samples - pixels) * rmw_bandwidth_per_sample   (capped at D)
gmem_bandwidth = gmem_pp * pixels * 11/10 + D - coalesced
```

replacing "charge GMEM one tenth of `D`", behind `mod_flag::GMEM_RMW_COALESCE` /
`TU_AUTOTUNE_FLAGS=rmw_coalesce`. Plumbing, all of it existing quantities reported
separately rather than new estimates:

* `tu_bandwidth::color_rmw_bandwidth_per_sample` (`tu_pipeline.h`), set in
  `tu_calc_bandwidth` (`tu_pipeline.cc`) where the code already adds `write_bpp` a second
  time because the ROP reads the destination.
* `tu_render_pass_state::drawcall_rmw_bandwidth_per_sample_sum` (`tu_cmd_buffer.h`), summed
  in `tu6_draw_common` beside the existing drawcall sum and merged in
  `tu_render_pass_state_merge`.
* the bandwidth debug line prints `coalesced_rmw_bandwidth=`, which is what
  `scripts/rp-mode-rmw-rule.py` and `scripts/rp-many-hash-decisions.py` read.

Why this and not another coefficient: `results/rp-mode-feature.log` forces both modes over
six pipelines that differ in one state each (probe rev 4, `RP_PIPE=0..5`) and finds GMEM
ahead only where samples both survive and read the destination - blending alone loses by
19-65% (pipe 2, the depth test rejects the readers), eight surviving samples per pixel alone
lose by 10-21% (pipe 5, nothing is read), both together win by 23-28% (pipe 4). So the
discount was keyed on the wrong feature rather than short of a term, and `D` is already in
the model. Full reading in audit 12.23.

Gates and measurements, one `.so` in both arms, `no_rmw_coalesce` against `rmw_coalesce`,
the driver deciding, gpu_ns per cycle, every table clock-gated
(`scripts/rp-mode-flag-ab-report.py`, raw `results/raw/rp-bench/rmw-{ab,controls}`,
tables in `results/rp-mode-rmw-rule.log`):

* forward colour+depth pass 640x512/8 draws 57 499 -> 34 947 ns, **-39.2%** on a 52 ns
  floor, landing on its forced-SYSMEM time; the same pass blended **-39.3%**; the
  depth-write-off shape **-17.2%** at 1280x720 and **-18.2%** at 1920x1080; a blended
  1920x1080/2-draw cell that 0056 still mispicks **-10.6%**.
* eight controls unmoved - five cells where GMEM measures faster (the credit has to leave
  them there, and does), one where the estimator was already right, two inside their own
  spread. Largest movement 364 ns.
* the 16-identity frame of 0056: **-29 323 ns (-0.51%)** on a 5 105 ns floor, exactly one
  identity flips (`640x512/d=16/depth`, the 1-tile cell no per-tile charge reaches), none
  of the six blended identities leaves GMEM, one transition per moved cell.
* offline over the 57 cells whose own run-to-run spread decides the sign
  (`scripts/rp-mode-rmw-rule.py`): the shipped `/10` discount wrong in **31**, regret
  1 748 us = 7.34% of the fastest achievable time; `/10` plus the tile-replay charge in 15
  and 2.33%; this rule in **0**. Graded on the 43 cells that held the top clock: 24, 8, 0.
  The largest tile-replay charge that keeps every cell on the measured side is 0 under the
  discount and **2.62 MiB** under this credit, so 0053's 2 MiB now sits inside a window.

What is not covered: games, FPS, pass kinds outside the probe's shapes, other generations.
`mean_samples` is a frame stale and 0 in the first frames, and it counts samples that passed
rather than the distinct pixels they hit, so the credit is a lower bound - the rule can miss
a GMEM win, it cannot invent one.

## 0058 The RMW credit on by default (A740, 2026-12-03) - shipped, gated on two builds

`patches/0058-turnip-gmem-rmw-coalesce-default.patch`, applies on top of 0057. Build
`out/rmw-coalesce-default`, .so sha256 `030a066ef6e286bc...`, host ICD
`out/rmw-coalesce-default/freedreno_icd.hostout.json`. Worktree as above, commit
`9b9dea405b2`.

`get_default_mod_flags()` returns `GMEM_TILE_REPLAY | GMEM_RMW_COALESCE`;
`TU_AUTOTUNE_FLAGS=no_rmw_coalesce` restores the previous default, and because 0056 made
the variable an edit of the set, naming any other modifier keeps both defaults.

The gate is deliberately not the flag: baseline `out/tile-replay-default` (0056) against
candidate `out/rmw-coalesce-default` (0057+0058), two builds, identical environment, i.e.
what a user of the stack gets (`results/raw/rp-bench/rmw-default`, sec. 5 of
`results/rp-mode-rmw-rule.log`):

| cell | old default | new default | delta | floor |
|---|---|---|---|---|
| forward colour+depth 640x512/8 | 57 499 | 34 791 | **-39.5%** | 468 |
| depth test on, write off, 1280x720/8 | 508 541 | 432 447 | **-15.0%** | 16 302 |
| 16-identity frame | 5 737 031 | 5 708 333 | **-0.50%** | 9 115 |
| blended 640x512/8 (pipe 4) | 108 749 | 108 802 | +0.0% | 156 |
| depth 2560x1440/32 | 747 031 | 747 968 | +0.1% | 2 292 |
| blended 1280x720/8 | 249 114 | 249 114 | 0.0% | 208 |
| blended 1920x1080/8 | 578 593 | 578 697 | +0.0% | 313 |

The frame reproduces the flag's own -29 323 ns to 2%; the two predicted cells land on their
forced-SYSMEM times; nothing moves in the four cells where the estimator was already right.
One cell (`p2-640x512`, blended depth pass) measured -39.2% there on a 21.6 us floor - one
noisy round in one arm - so it is not claimed from this table; the same cell is -39.3% on a
104 ns floor in the same-build A/B above.

Two more gates, both cheap and both about the switch rather than the speed:

* the return is measured: new build with `TU_AUTOTUNE_FLAGS=no_rmw_coalesce` against
  `out/tile-replay-default` gives -52 ns (floor 52), 0, +2 552 (floor 18 177) and +885 ns
  (+0.0% on the frame), 0 of 4 cells beyond their own spread - the flag is a route back, not
  a third state (`results/raw/rp-bench/rmwoff-*`, sec. 5 of `results/rp-mode-rmw-rule.log`).
* the names: ten spellings of the variable on both builds (`scripts/rp-autotune-flags-gate.sh`,
  captured in `results/rp-autotune-flags.log`, generator `scripts/rp-autotune-flags-log.sh`).
  Unset and `tile_replay` keep both defaults; `no_rmw_coalesce` takes only the credit;
  `tune_small` adds to the pair (the additivity 0056 added still holds with two defaults);
  `tune_small,no_rmw_coalesce` composes; `none` is the empty set; `all` is the four names
  this GPU supports; an unknown name warns and keeps the default; and on the pre-0057 build
  `rmw_coalesce`/`no_rmw_coalesce` are unknown names, so new-driver configuration is inert on
  the old driver rather than accidentally enabling something else.

Residual risk, stated rather than measured away: the evidence is the probe's pass shapes,
the estimator is shared by every render pass the device sees, and the credit depends on a
counter that is one frame behind. The direction of its error is bounded - it can only
withhold a credit, never grant an unearned one - and the way back is one environment
variable.

## Per-frame work census: nothing left to delete in the non-MSAA tiled path, and what that leaves open (2026-12-03)

The lever audit 12.27 named after the waits ("do less work per frame: resolves, stores") is now
censed and it is empty for this path (`results/rp-gmem-resolve-census.log`, audit 12.28): a
steady-state GMEM submit issues **133 resolve-engine operations inside the tiled frame (plus 3
in the sysmem direct-render tail of the same submit) and none of them is a resolve** - 62
per-tile `STORE_AND_CLEAR`, 67 `CLEAR` with `RB_CLEAR_TARGET = CLEAR_MODE_GMEM`, 2 loads, 2
whole-surface stores, 0 `BLIT_EVENT_RESOLVE`.  They cannot be removed by the driver: the store
setup is keyed off `att->store`, which `tu_pass.cc:954` takes from the client's store op, so a
`DONT_CARE` attachment already emits no per-tile store, and the clears are already the LRZ/GMEM
fast form.  Three categories are therefore closed on measurement rather than on argument:
full-pipeline waits (12.27), resolve traffic (here), and the tuner's counter-pair overhead
(below).

**Skipping the tuner's counter pair has no sound static bound - closed so it is not reopened.**
The decision is `sysmem = sysmem_pp*px + T` versus `gmem = gmem_pp*px*11/10 + T - coalesced
(+ tile charge)`, where `total_draw_call_bandwidth` (the value the two `CP_EVENT_WRITE7` are
there to measure) enters **both** sides and `coalesced = 2*(mean_samples - pixels) *
rmw_bandwidth_per_sample` can be as large as the whole shared term `T`.  So no class of passes
provably answers SYSMEM without the counters: the sign is decided by the measurement the
counters make.  The residual cost stays as priced - ~170 ns per decided pass, +0.8% on a command
buffer of 32 tiny clear passes that answer SYSMEM either way, -0.5% recovered by
`no_small_rp_decide` - and only a new mechanism (a counter pair cheaper than the draw traffic it
prices, or a decision cached across command buffers) changes it, not a static pre-test.

**The other direction is closed too, by 0056 - 2026-12-05, `results/rp-mode-counter-skip.log`.**
Because `T` cancels and `coalesced >= 0`, a pass with `sp*px > 11/10 * gp*px + tile_charge`
answers GMEM whatever the counter says, so that half looked skippable.  It is not: over all 712
steady-state decisions recorded under `results/raw/rp-bench` the class is **empty at both
markups**, because the tile charge is per draw per extra tile (2 MiB) while `sp*px` is per pixel
- mean R 64 M against mean S 6.3 M, a factor of ten, so no multi-tile pass can meet the bound
while 0056 is in the model, and 482 of the 712 decisions are charged GMEM ones.  For the 216
single-tile decisions the closest any pass comes is one cache line short
(`s2-320x256-d8`: S = 655 360, `S - 11/10*G = -65 536`), and that shortfall is exactly the
arbitrary 10% penalty; at markup 1/1 the same pass lands on `S == G`, where the estimator's tie
still goes to SYSMEM.  So the pair cannot be skipped statically in either direction, the tile
charge that made the decisions right is what makes the static proof impossible, and the only
live route is the one 12.28 could not exclude: emit a cheaper measurement (one event per command
buffer instead of one pair per render pass) rather than decide not to emit it - which costs the
per-pass resolution 0057's credit reads, and is unpriced.

What is still open, in the order the evidence ranks it:

1. **Per-draw state traffic.**  The tiled frame re-binds `CP_SET_DRAW_STATE` **157 times** (120
   `GROUP_ID 10`, 20 `GROUP_ID 0`, 17 `GROUP_ID 15`), i.e. the per-draw cost that the stores sit
   between.  Candidate 0023 already narrowed one such case (post-secondary dirty reset), so the
   mechanism is known to pay.
   **Closed both ways - no patch (2026-12-04, `results/rp-drawstate-hoist.log`,
   `TU_DEBUG=price_draw_state` / `hoist_draw_state` / `hoist_draw_state_first` on one library,
   attribution by `scripts/rp-drawstate-census-report.py` on the same frame).**
   *Per draw*: 139 `const` loads (group 10, 4.85 of the frame's 34.7 KiB) spread over **27
   distinct state objects with 0 same-address repeats without an intervening clobber** - the
   content changes per draw (push constants), so no dirty-tracking change can drop it, and this
   frame contains no 0023-style case.  *Per tile*: of the frame's 2 366 draw-state dwords, 1 456
   are 16 reloads of 91 dwords, one per tile, and moving them is both illegal and worthless -
   hoisting the reload out of the tile loop (or keeping it only in the first tile's render
   region) changes the content of the attachments the pass chain writes under `prefer_gmem`, so
   a loaded group does not survive `RM6_BIN_RENDER_END` -> `CP_THREAD_CONTROL` ->
   `RM6_BIN_RENDER_START` and upstream's per-tile reload is required, while adding one reload per
   tile (+1 456 dwords, +24.5 KiB of state fetch) measures -0.0% gpu against a same-arm spread of
   677 ns on a 711 us frame.  The remaining 86% of the fetched bytes is 19-entry-per-pipeline
   state (fs 5.93 KiB, vs_binning 5.27, vs 3.04, vpc 2.23, dyn:viewport 2.00, dyn:rast 2.00,
   program_config 1.86), i.e. the reload's contents.  Reopening needs a mechanism that keeps a
   group loaded across the bin boundary - not a moved packet, and not a smaller one.
2. **The command-buffer flush path for many-CB clients** - *priced, no patch* (2026-12-04,
   `results/rp-many-cb-prologue.log`, audit 12.33, `tests/a740-many-cb-bench.c`).  On 64 buffers
   per submit the whole `tu_init_hw()` prologue is 5 254 ns of GPU per empty buffer (7 028
   baseline), and per piece: AMBLE setups 1 999 (2 036 with a pass), four invalidates 772,
   register restore 563, WFI1 517, WFI2 357, `SP_UPDATE_CNTL` inside the floor; the rest is the
   patchpoints and the stream boundary.  Hoisting the two device-constant `BIN_PREAMBLE` ambles
   recovers the whole AMBLE block (-1 920 / -1 965 ns per buffer, the same as the unsafe
   all-four arm), but the registers are per GPU *context*, a context is per queue
   (`msm_submitqueue_new()`, `emulate_second_queue` can give two), and a command buffer is
   context-agnostic at record time - so the legal unit is the per-queue first submit
   (`autotune->on_submit()`), not `tu_init_hw()`.  And no gate can see the registers: dropping
   the bin preamble entirely leaves the attachment hashes identical in SYSMEM *and* forced
   GMEM, so the preemption stress is blind to it too.  Reopening needs either the KMD statement
   that the CP register bank (AMBLE included) is in the preemption save image, or a workload
   whose pixels depend on the bin preamble.  The same run left a bigger, un-attributed number:
   one submit per buffer costs +4 621 ns of GPU per buffer (634 583 -> 930 312, +46.6%), and
   whether that is driver-emitted re-invalidation or the kernel context switch needs the submit
   trace (`FD_DBG_SUBMIT=1 TU_DEBUG=submit`), which is still blocked.
   **Attributed 2026-12-05 without the trace** (`scripts/mcb-submit-attribution.sh`,
   `results/rp-many-cb-submit.log`): the 2x2 of `MCB_EMPTY` x `MCB_SUBMITS` on one library
   gives 3 917 ns per submit for buffers recorded **empty** and 4 307 ns for buffers each
   holding a clear-and-store render pass, a 390 ns difference against per-submit floors of
   917 and 1 167 ns, and 3 506 ns at N=16 against 501 ns.  The cost does not depend on the
   buffer's content, so it is not work the driver emits into the buffer: it is the submit
   boundary itself (IB fetch and pipeline drain/refill, in the CP and the kernel's submit path),
   and no change to the per-buffer stream can recover it.  What is left of this item is the
   per-submit `CP_CONTEXT_SWITCH_YIELD` plus timestamp and fence events, which no knob can
   suppress today; that is the only live piece, and it has to explain 3.9 us.
   **The missing KMD statement, read off upstream 2026-12-05** (`drivers/gpu/drm/msm/adreno` at
   torvalds/linux `28a23309c8e4`): the kernel registers its own amble with `CP_SET_AMBLE` inside
   `a6xx_emit_set_pseudo_reg()` (`a6xx_gpu.c:444-481`, KMD_AMBLE_TYPE), and that function is
   called from the submit path (`a6xx_gpu.c:509`, guarded by `gpu->nr_rings > 1`) - i.e. the
   kernel's own unit for an amble registration is **once per submit on the ring**, not once per
   work item, and it is considered necessary only where contexts can actually be switched.
   Preemption on these generations runs with `skip_save_restore = 1` (`a6xx_preempt.c:379`,
   applied at `a6xx_preempt.c:215` as `A6XX_CP_CONTEXT_SWITCH_CNTL_SKIP_SAVE_RESTORE`), which is
   why the amble IB has to exist at all.  So the upstream-shaped form of this hoist is **once
   per submit at the head of the chain**, matching the kernel's convention, not the record-time
   per-device flag that section 9 correctly rejected; turnip today emits all four registrations
   per command buffer inside `tu_init_hw()` (`tu_cmd_buffer.cc:2677-2718`, the two device BOs
   `bin_preamble_entry`/`bin_preamble_bv_entry` plus the switch-back/switch-away pair), and the
   priced prize is 1.92-1.97 us times (command buffers per submit - 1) - ~120 us on the
   64-buffers-in-one-submit arm (633 281 ns), which is the vkd3d-proton shape.  (That arithmetic
    is falsified four paragraphs below.)  What upstream
   does *not* settle: whether a userspace PREAMBLE registration survives a skipsaverestore
   preemption without re-issue (the kernel re-issues its own every submit, which is consistent
   with either answer), and KGSL, which is a different driver.  Those two are what a shipping
   decision still rests on, on top of the gates, which are blind to the registers.
   **Where the hoist would go, read off the submit path 2026-12-06**: a turnip submit is a flat
   list - `tu_queue_submit()` appends each command buffer's `cs->entries` in order with
   `submit_add_entries()` (`tu_queue.cc:480-491`) into one `tu_submit_create()` object - so a
   device-constant blob emitted once before that loop is exactly "once per submit at the head of
   the chain" and needs no per-command-buffer bookkeeping.  What cannot ride along: the
   `switch_back`/`switch_away` pair, gated per command buffer by
   `emit_preempt_latency_tracking_setup(cmd, cs)` (`tu_cmd_buffer.cc:2675`), and the BV
   registration's bracket of `tu7_thread_control` plus the `TU_PREDICATE_VTX_STATS` mask and the
   `tu7_set_thread_br_patchpoint` after it, which record a per-command-buffer patchpoint in
   `cmd->cb_control_points`.  So the shippable subset is the two `BIN_PREAMBLE_AMBLE_TYPE`
   registrations, and the open risk is the one named above: a preemption landing between two
   command buffers of one chain would have to leave the registration in place, and
   `results/rp-preempt.log` shows only that a cross-ring submit does not get in, not what a
   switch would do to the registers.
   **Implemented and priced 2026-12-06: the prize does not exist** (`results/rp-many-cb-amble-hoist.log`,
   candidate `patches/candidate/0065-turnip-bin-ambles-per-submit.patch`, arms
   `patches/diag/0035-amble-hoist-probe-arms.patch`).  The hoist went in as described - one
   device-constant blob added at the head of `tu_queue_submit()`'s flat entry list - and the
   packets really disappear (256 -> 130 `CP_SET_AMBLE`, 320 -> 259 `CP_THREAD_CONTROL`, 626 fewer
   dwords on a 64-buffer submit).  The time does not: +8 906 ns (+1.98%, floor 3 958) on empty
   buffers, -7 343 ns (-1.16%, floor 1 979) when they carry a pass, nothing at 8 buffers per
   submit, nothing at one buffer per submit, and +0.1% on five real renderpasses per submit.
   The 1.92-1.97 us per buffer of `0034`'s `noprol_bin_once` was never the price of issuing a
   registration: probe arms on one library show that only `probe_no_both` - deleting the
   `CP_SET_THREAD_BOTH` so the prologue stops addressing the BV thread's banks - moves the clock
   (-120 521 ns), that the head entry and the predicate mask each cost a little (+7 396, +6 771),
   and that programming the same banks one thread at a time recovers 3 490 of the 120 521.  So the
   cost is BR waiting for BV at the head of a chained buffer, visible only while the chained
   buffers are short (1 935 ns per buffer at 4 per submit, 1 884 at 8, 1 899 at 64, 37 ns at one
   per submit), and a client whose buffers each hold a frame's work never waits.  Closed as a
   driver-side lever: the rest of the per-submit boundary is the kernel and CP IB boundary
   (`results/rp-many-cb-submit.log`), and no prologue editing reaches it.  What it adds to the
   method: an arm that removes a synchronisation point prices the *wait*, while a hoist that keeps
   it prices nothing, so any future "skip this per-buffer packet" number has to be re-measured as
   a hoist before anything is sized from it.
3. **The two-frame-late samples counter** (open section above): every pass is decided as if draws
   were free until the counter arrives; the fix direction is a bound on the draw term, not a
   longer history.  **Closed 2026-12-05 in both directions** (`results/rp-mode-counter-skip.log`,
   with the markup scoring in `results/rp-mode-markup.log`): no static bound exists towards SYSMEM,
   and the one towards GMEM (`sp*px > 11/10*gp*px + tile_charge`) is met by 0 of 712 recorded
   decisions, because the per-tile charge outweighs the per-pixel attachment term by a factor of
   ten.  The blind frames cost what 12.28 measured and nothing more.
4. **Broken gates before new candidates** - one of the three closed, 2026-12-06:
   0052's functional gate was `a740-lrz-tile-probe`, which failed on the
   unpatched baseline and so validated nothing.  Diagnosed
   (`results/lrz-tile-probe-diagnosis.log`): part of the failure was the probe's
   own colour expectation in the wrong byte order (fixed, three of four cases
   now exact on colour), and the rest is that this driver copies a render-pass
   D32_SFLOAT attachment out as zeros on stock Mesa too, which no change inside
   the probe can fix.  The gate is therefore not repairable and not needed:
   `scripts/tile-resolve-gate.sh` covers the same hazard and passes baseline
   first.  Still open here: the 0044 probe baseline failure; 0043 still has no
   GPU number.
5. **A depth surface read by a second route** (closed, 2026-12-06): the Z content a
   gen7 render pass leaves in memory reads back correctly through both an A2D copy and
   a shader `texelFetch` - `tests/a740-depth-sample-probe.c`, `bad=0` on p65, on stock
   27.0.0-devel and on the candidate.  The earlier "returns zeros on stock Mesa" was a
   probe bug: the expectation used the GL mapping `(z + 1) / 2` where Vulkan maps NDC z
   onto depth directly, and the "in front" draw at `z = -0.5` was clipped away before it
   wrote anything.  A depth-correct gate therefore exists now (`a740-lrz-tile-probe.c`
   passes on all four cases), and building it invalidated candidate 0066's skipped slow
   LRZ clear.  `results/depth-readback.log`.

6. **LRZ after a partial-area depth clear** (new, 2026-12-06, priced and implemented):
   `tu_lrz_init_state()` throws away LRZ for the next renderpass whenever the
   pass clears depth over a render area smaller than the depth image, because
   the LRZ clear covers the whole image and the fast-clear flags would describe
   depth the pass did not clear.  What the flags cannot describe when the pass
   forfeits fast clear they do not need to: the whole fast-clear buffer is
   dirtied and the direction is `CUR_DIR_UNSET`, so every tile outside the area
   is untestable, while the direction the pass writes inside the area survives.
   Priced on the many-tile vehicle (1600x900, 8 draws, 24 cycles, ABBA, 680 MHz
   only): a one-pixel-shorter area costs +40.6% gpu_ns (654 374 -> 919 479),
   the candidate recovers 26.5% (out/p65 919 479 -> out/p66-fix 675 989, n=9 per
   arm, spreads 6 302 and 2 657), and a full area is inert (+0.1%, inside both
   spreads).  The candidate is one hunk: forfeit the fast clear, keep the slow
   LRZ memory clear.  An earlier version also skipped that clear (-29.8%,
   644 947) and was invalidated by the depth gate built for item 5: on a fresh
   image the first partial-area pass lost every fragment of its own draw, because
   LRZ memory is read by the pass that writes it, not only by the next pass's
   load.  Shipped as
   `patches/0066-turnip-lrz-keep-after-partial-area-clear.patch` in
   27.0.0-devel-p66; `results/rp-lrz-area.log`, `results/depth-readback.log`.
   `results/rp-lrz-area.log`.  The price list behind it, measured on the same
   candidate build (`results/rp-chain-mechanisms.log`): removing LRZ from every
   pass of the chain costs +91.9% (653 854 -> 1 254 895 ns), the fast clear 2.8%,
   and the mode decision has no headroom (forced SYSMEM equals the default to
   0.04%); partial loss +40.6% and total loss +91.9% are the two ends of one
   multiplier.  The same log re-prices concurrent binning on this build and gets
   audit 12.31 again (forced-GMEM chain -10.9%, still 1.3% above the SYSMEM the
   estimator chooses; the knob stays off), and it records why 0066 and CB cannot
   interact in a shipping build: CB is off, so forfeiting fast clear costs 0066
   no CB.  Open next: no client was measured with this
   shape yet (per-view render areas, split-screen, viewport-clipped shared
   depth), so the release note claims the shape and not a frame average.  Two
   variants of the rejected skip were considered:
   (a) a per-image "LRZ memory initialised" bit - taken over as item 7 below, it
       is the shape the invariant actually wants: the first clear of an image
       writes the whole image and every later one writes nothing;
   (b) restricting the slow clear to the LRZ rows intersecting the render area
       (at 1600x900 the LRZ image is 224 x 128 and a row is 448 bytes, so a row
       rect keeps the whole-cache-line assumption `tu6_clear_lrz` relies on), and
       it is rejected without measuring: the render area does not bound the tiles
       that will be stored.  A later pass stores into tiles this pass never
       covered, and on a fresh image nobody initialises those rows, so the row
       rect moves the failure in time instead of removing it.  It would also
       recover nothing at RP_AREA=1, where the 3.3 points are.
   `results/depth-readback.log`.

7. **A per-image "LRZ memory is initialised" bit** (measured 2026-12-06, shipped in
    27.0.0-devel-p69 as `patches/0071-turnip-lrz-memory-initialised-memo.patch`; from item 6):
   give `struct tu_image` one bit meaning "the LRZ buffers of this image hold
   depth consistent with the depth buffer", write the whole LRZ image on the
   first clear that needs it and skip `tu6_clear_lrz()` on every later one.  It is
   the shape the invariant wants, because LRZ memory has to be sane for every tile
   a pass may store into, and no render area bounds that set.

   What it is worth: the 3.3 points item 6 gave back.  The unsafe same-build split
   measured 676 145 -> 644 270 ns at RP_AREA=1, paired -31 380 ns and negative in
   8 of 8 rounds (`results/raw/rp-lrz-area/noslow`, all runs at 680 MHz), so the
   31 us is the four `FMT6_16_UNORM` blits and not noise.  Its CPU side is not part
   of the price: `record_ns` in that same pairing moved +2 266 ns with 4 of 8
   rounds negative, i.e. nothing.  And it is not limited to the
   partial-area shape - every pass that cannot fast clear pays a whole-LRZ-image
   clear today, which includes `TU_DEBUG=nolrzfc` (priced at +2.8% of the shipping
   frame in `results/rp-chain-mechanisms.log`) and depth clear values the fast-clear
   format cannot represent.

   What it costs, from the audit of 2026-12-06 (`8ed0349`'s follow-up read of the
   tree): all LRZ validity in Turnip today is per-cmdbuf (`tu_lrz_state::valid` at
   `tu_lrz.h:35`, `rp.lrz_disable_for_next_rp` at `tu_cmd_buffer.h:328`), and
   `struct tu_image` carries geometry only - `lrz_layout`, no validity field, and
   the LRZ region is never initialised at create or bind.  There is no per-layer
   "LRZ is clean" field to reuse either: `grep` over `src/` finds no `dirty` member
   on any image struct and no `tu6_reset_lrz_fc_counters` or `tu6_mark_lrz_dirty`
   in this tree, only the GPU-side flag RAM the events write.  A bit on the image
   would have to be cleared at roughly 18 sites in 3 files
   (`tu_clear_blit.cc` 2974, 3177, 3813, 4290, 4718, 5503; `tu_cmd_buffer.cc`
   3560, 3994, 4363, 6526, 6685, 6880, 7639, 10646; `tu_lrz.cc` 89, 282, 353,
   475, 526, 531, 1103).

   The audit also found the reason a bit is not simply "cheaper than the clear":
   a compute shader writing a depth image has no hook anywhere in the driver -
   `vkCmdDispatch` with the image in `GENERAL` reaches depth memory past every one
   of those sites, and today that is harmless precisely because nothing trusts
   per-image LRZ state.  A bit would have to be gated on something static, the
   plausible one being the image's `usage` flags at create (attachment-only depth
   images cannot be written by a shader or a host copy), with the copy, clear and
   resolve sites clearing it.  External import is already safe: `tu_image.cc:847`
   gives an image with plane layouts no LRZ region at all.

   Gates for it, beyond the usual ones: the first-use case of
   `tests/a740-depth-sample-probe.c`, a new case that clears depth over a sub-rect
   and then draws and stores outside that sub-rect on the same fresh image (the
   case the row-restricted variant of item 6 would have passed wrongly), a
   copy-into-a-depth-image case, a compute-write-to-depth case for the usage gate,
   `scripts/tile-resolve-gate.sh`, and RP_CHECK hashes.

   Status 2026-12-06, same day, measured: built as candidate 0071 on the folded
   `release-27.0.0-p67` and priced.  Two changes to the design above came out of
   writing it.  The trust is a usage whitelist rather than an audit of 18 sites:
   `tu_image_lrz_memo_trusted()` accepts only
   `DEPTH_STENCIL_ATTACHMENT | TRANSFER_SRC | SAMPLED | INPUT_ATTACHMENT`, so
   compute, copy and blit writes to a depth image - and any usage bit a future
   extension adds - keep the unconditional write, and no site has to remember to
   clear anything.  And the bit is set at submit, not at record: a command buffer
   that is recorded and thrown away would otherwise leave an image believing its
   LRZ memory was written, and `vkResetCommandBuffer` without
   `VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT` makes that legal.  A recorded
   write queues the image and `queue_submit()` promotes it; inside one command
   buffer the earlier write dominates the later skip by construction, so the
   record-once-submit-many loop still gets the win.  `tu_image_bind()` clears the
   bit, because the memo is about the bytes and a sparse rebind swaps them.

   It measures -19 635 ns of gpu_ns (-2.8%, 5 of 5 paired rounds, same-arm spreads
   2 240 and 3 854) and -28 386 ns of cpu_ns (-3.3%, 5 of 5) at RP_AREA=1, and the
   command stream shows the removal: FMT6_16_UNORM 32 -> 0 and CP_BLIT 9 -> 5 in
   the steady-state submit, with FD_LRZ_CLEAR and the dirty fast-clear blits
   unchanged.  19 635 rather than 31 380 because the memo keeps the clear event and
   the dirty-buffer writes; the 31 380 was against a build with no LRZ write of any
   kind.  `record_ns` did not move.  Every gate is clean: the 15-probe battery
   byte-identical including the 13 lrz-tile cases and the depth-sample probe, the
   same library under `TU_DEBUG=no_lrz_memo` passing both, the tile-resolve gate
   clean on both arms, and RP_CHECK attachment hashes equal at RP_AREA=1/225/899.
   Details and raw logs: `results/lrz-memo-0071.log`.

   The risk is unchanged in kind: a hidden dependency on the per-tile LRZ values of
   a pass that forfeits the fast clear is not something pixels can rule out, and
   the whitelist plus the knob are what make that bounded rather than what prove it
   absent.

8. **The fast-clear dirty write (`tu6_dirty_lrz_fc`) is priced and unreachable**
   (closed, 2026-12-06).  Suggested as "merge the four `FMT6_32_UINT` blits, or
   write the flag buffer with `CP_MEM_WRITE`, or drop the waits between them".  All
   three fail on the decoded submit of the shipping build, and the write itself is
   then priced behind a knob:

   - fc1 and fc2 are 0x1000 apart and the 2 KiB between them is the metadata the
     hardware owns (`bv_cur_buffer`, `br_cur_buffer`, flipped by `LRZ_FLIP_BUFFER`,
     `freedreno_lrz.h:76-113`), so no single blit or write may cross it.
   - An A7XX FC half-buffer is 2048 bytes, so `CP_MEM_WRITE` would carry 512 payload
     dwords per buffer: 1 040-dword submit becomes ~3 100 to move the same 8 KiB.
   - There is no per-blit wait to remove: `CP_WAIT_FOR_IDLE` sits once before each
     image's group and once after, 4 for the 8 blits, and the leading one is the
     `FD_CACHE_CLEAN` the LRZ-through-UCHE ordering requires.

   Removing the write entirely (same build, `RP_AREA=1` both arms, 9 ABBA rounds,
   18/18 runs at 680 MHz, `results/raw/rp-bench/fcdirtyAB-rev5`): `gpu_ns`
   676 458 -> 675 104, paired median -833 ns, nothing; `record_ns` 54 843 ->
   42 135, paired median -6 511 ns with 8 of 9 rounds negative, most of it inside
   `vkCmdBeginRendering`/`vkCmdEndRendering` where the blits are emitted.  So it is
   a real 6.5 us of CPU and 0 of GPU.

   It cannot be taken.  The escape the code's own TODO offers needs the pass to not
   store depth, and the two passes that hit this path in the vehicle both store
   (`tests/a740-rp-bench.c:1174`, `:1214`).  Dropping it unconditionally is
   unsound: `tu_lrz_init_secondary` (`tu_lrz.cc:353`) sets `fast_clear = true`
   unconditionally with `image_view = NULL`, so a secondary command buffer executed
   inside a render pass neither clears the flag RAM nor knows the primary disabled
   the fast clear - it would read FC=0 as "the clear is already in LRZ memory".
   Whether any such secondary will be recorded against the image is not knowable at
   the primary's record time.  The LRZ packet line ends here: item 7's 31 us is the
   last money in it.

9. **The region/range setup hoists: four shipped in 27.0.0-devel-p67, the rest have no
   price** (closed, 2026-12-06).  The family was re-exported from one tree, as this
   item's own composition result demanded, and then priced per command.

   Ship line: the 36 files of p66 plus `0036` (copy_buffer), `0041` (blit), `0037`
   (buffer to image and back) and `0068`, a hand merge of `0034` (staged copy) and
   `0040` (direct copy) into one file with one shared predicate, because the two were
   written against different snapshots of `tu_clear_blit.cc` and no apply order takes
   both.  40 files, both the stack order and the sorted order reproduce tree
   `22eccfa8ea8` = branch `release-27.0.0-p67` @ `d06878772ab`, `.so` sha256
   `d14a1892f4d328ad95b8bfea940e47f61239255ebd526b26d4edfeafeb31b9e7` from two
   builds (out/p67-g, out/p67-g2).

   Price, 7 ABBA rounds against the p66 library on the release bytes, every run at
   the dominant 680 MHz (`results/region-hoists-p67.log`,
   `results/raw/region-record/p66-vs-p67g`): `record_ns` 164 270 -> 144 844
   (-18.9%), `gpu_ns` 7 006 -> 6 147 (-12.3%), 7 of 7 rounds for both.  Per command:
   `vkCmdCopyBuffer2` -45.1%, `vkCmdCopyBufferToImage2` -30.8%,
   `vkCmdCopyImageToBuffer2` -26.0%, `vkCmdCopyImage2` -22.8%, `vkCmdBlitImage2`
   -19.0%, every one 7 of 7 and outside its own floor.  On the staging path, where
   the batch also collapses a clean/invalidate/wait chain into one,
   `a740-staged-copy-batch` gpu_ns falls -33.86% at grid 4 and -45.13% at grid 8.

   The question this item left open - whether per-command CPU work in a
   `vkCmdCopyBuffer2`-class call matters to anything - answers itself in two parts.
   Recording time is a real saving on its own, and here it is not only CPU: the
   staging batch removes 3 315 `CP_WAIT_FOR_IDLE` and 9 945 `CP_EVENT_WRITE` per
   submit, so `gpu_ns` moves too.  A hoist that only deletes register writes does not
   buy GPU time, and `0069` is the control for that claim: the store-layer hoist cuts
   the store blit IB from 452 to 258 dwords at 16 layers and moves nothing, so it
   stays a candidate with a stream fact and no number.

   Left in candidate/: `0039`, `0047` (which is `0045` plus `0046`) and `0033`, all
   clear-family, all priced inside the floor of the same pairing (`cclear` -90 ns
   against a floor of 821, `dclear` +273 ns against 1250).  `0038` and `0030` do not
   apply onto the p67 tree and need a re-export.  `0034`, `0040` and `0042` are
   superseded by `0068` and `0069` and must not be applied with them.

   One finding worth keeping on its own: `tu_copy_image_format_info_init()` reads its
   `VkImageCopy2` argument only for the perf log, so a homogeneity test between
   regions does not have to call it again.  The first export of `0068` did call it per
   region and its own check cost more than the batch saved; the aspect-mask compare
   turned -1497 ns into -2096 ns per `vkCmdCopyImage2`.

10. **The generic clear loses the bottom of an image in passes that load** (found,
    fixed on the line 2026-12-06; disclosure of published releases open).  One of
    the probe cases written for item 7 (`stale-lrz-tiles`) failed on the release
    line and passed on stock, and it turned out to have nothing to do with LRZ.

    Shape: `props.has_generic_clear` (set for `a7xx_gen2` by 0008, which the A740
    props compose) turns a load-op colour clear into a `CCU_RESOLVE`
    `BLIT_EVENT_CLEAR`, and on this device that clear loses the bottom 48 rows of
    a 1024x1024 image exactly when the same render pass LOADS an attachment and
    draws little or nothing over the band - a culled subpass is enough, a
    full-screen draw hides it.  `tests/a740-lrz-tile-probe.c` cases
    `one-load-nodraw` (two passes, second has zero draws), `clear-load-load` and
    `stale-lrz-tiles` pin it; the dumped resolve window is the full image on both
    arms, so the event asks right and the hardware lands 960 rows.  A stock tree
    with only 0008's two device-table lines (`out/stock-gc`) fails identically -
    hardware behaviour of the class, not a stack interaction; every revert tested
    (0025/0026, 0066, tile drain, deferred store clean), the GMEM mode
    (`TU_DEBUG=gmem` hides it) and the emission order (exp-18,
    `diag-gc-order`) say the same.  `TU_FORCE_PROPS` is not a valid lever for
    this flag (forcing it on stock passes, editing the table fails) - do not
    bisect with it; edit the table.

    Fix: `pass->generic_clear`, decided per render pass - a pass may use the
    generic clear only when no attachment of it loads - at the four in-pass sites
    plus `tu_render_pass_cond_config`; out-of-pass clears keep the device flag,
    which is where most of 0008's win lives (removing the flag wholesale costs
    gpu_ns +100.8%, cclear +20.0%, dclear +30.1%, 7/7; the gate over the ungated
    line costs nothing measurable, `results/lrz-stale-clear-probe.log` Results 4
    and 5).  Review asked for it inside 0008, so the p67 line was rewritten:
    0008 @ a35f5a791c8, line `release-27.0.0-p67` @ 602c61b2211, tree
    50310c75922, shipped bytes `out/p67-h` sha256
    `ae55b8ca7c22f6170e6b5fd8ef663cc1a003c167e8bee77ee2a63ddb788f`; the four
    region-hoist prices re-confirm on them (record_ns -20.2%, gpu_ns -12.4%,
    5/5).  The pre-fold staging (tree `22eccfa8ea8`, sha `d14a1892…`) is
    withdrawn, and item 9's tree and sha refer to it.

    Closed the same day on the publication side: at the maintainer's request every
    published release was deleted - `Latest` `p65` and the `android-both` pre-release
    included, both of which rendered the previous pass's colour in the band of a
    clearing, depth-loading, under-drawing pass - and one release was published from
    the folded line, `27.0.0-devel-android-p67` (Android/Bionic + KGSL, gated 0008,
    `docs/release.md`).  The Android artefact of round 4 was rebuilt as
    `out/android-both-p67-fold`; the published library still has never been executed
    on a device, and the first device run is the maintainer's own.  Upstream: this is
    a finding about `has_generic_clear` on `a7xx_gen2` on real hardware - worth a
    report upstream; upstream never sets the flag on that class, now with a measured
    reason beyond the QCTDD r8g8 guard.

## FPS levers seen while gating the safety review (A740/Ambe, 2026-12-07)

Collected while writing probes for the confirmed findings of
`docs/a740-safety-review-2026-12-07.md`.  Each item says whether the mechanism is read from the
code or measured, so the next reader knows what still has to be priced.

1. **The generic clear is never decided for a dynamic render pass - the vkd3d-proton path.**
   **Stale as written (checked 2026-12-10 on the p75 line):** `tu_pass.cc:1919` is *inside*
   `tu_setup_dynamic_render_pass()`, which runs from `:1463` to the closing `}` at `:1923`, and the
   five configuration calls sit at `:1918-1922` - `check_ib2_skip`, `cond_config`, `gmem_config`,
   `bandwidth_config`, `calc_views`.  So a dynamic pass built by `vkCmdBeginRendering` does get
   `generic_clear` decided.  The `grep -c generic_clear` that seemed to prove otherwise only missed
   the call, because the assignment happens inside `tu_render_pass_cond_config()`.  What is still
   open is item 2, whose function really does call only `tu_render_pass_calc_views()`
   (`:2000`).  Everything below is kept as written for the record.
   *Read from the code, verified.*  `info->props.has_generic_clear` has exactly two consumers in
   the tree (`grep` over `src/freedreno/vulkan`): `tu_render_pass_cond_config()` (tu_pass.cc:596),
   which stores it into `pass->generic_clear`, and `use_generic_clear_for_image_clear()`
   (tu_clear_blit.cc:5280), which is the out-of-pass image-clear route.
   `tu_render_pass_cond_config()` is called from the two `VkRenderPass` creation paths only
   (tu_pass.cc:1407, :1919).  A dynamic pass is built by `tu_setup_dynamic_render_pass()`
   (tu_pass.cc:1467) and, for a secondary, `tu_setup_dynamic_inheritance()` (tu_pass.cc:1929);
   neither assigns `generic_clear`, and `grep -c generic_clear` over the whole of
   `tu_setup_dynamic_render_pass` returns 0.  So on the ship line every read of
   `cmd->state.pass->generic_clear` inside `vkCmdBeginRendering` returns false - the GMEM clear
   emission (tu_cmd_buffer.cc:7044), the resolve-skipping test (:7073), `tu7_emit_subpass_clear`
   (:7277) and in-pass `vkCmdClearAttachments` (tu_clear_blit.cc:6193).
   Consequence: **a workload that renders through dynamic rendering never uses the generic clear
   for a pass clear**, whatever the device table says, and pays the `cp_blit` clear instead.
   *What to price:* a diag build that applies the same rule at `vkCmdBeginRendering` - the rule's
   input is in `VkRenderingInfo`, the load ops of the attachments, and the rule is "only when no
   attachment loads", the same condition the pass gate uses - measured with `tests/a740-rp-bench.c`
   ABBA (it is the dynamic-rendering vehicle) and gated by `tests/a740-lrz-tile-probe.c`, because
   the band-loss hazard that made the gate necessary applies to dynamic passes exactly as much.
   *Do not quote 0008's flag-off number (gpu_ns +100.8%) as the size of this*: rp-bench records
   dynamic rendering, so that ABBA can only have measured the image-clear path.
2. **Secondaries recorded with `VkCommandBufferInheritanceRenderingInfo` lose it the same way.**
   Same missing assignment, same fix, and the fix for 1 covers it if the decision is taken at
   execute time rather than at begin.  Priced separately only if the title mix uses secondaries.
   The probe that keeps the fix honest is `tests/a740-clear-attach-route-probe.c`.
3. **0008's gate is pass-wide and load-blind** (tu_pass.cc:597-601): one loading attachment of any
   kind, in any role, removes the generic clear from every attachment of the pass, including the
   ones that clear.  The hardware defect behind it is specific (a colour clear losing a bottom band
   in a pass that also resolves a load).  Narrowing arms worth measuring, each one gated by
   `tests/a740-lrz-tile-probe.c` before it is believed: (a) only a *colour* attachment that loads
   should veto; (b) only a load that also stores; (c) only a depth load in a pass that clears
   colour at whole-image extent.  Each arm that survives the gate converts `cp_blit` clears into
   CCU generic clears on real frames, which is the same axis as 1 but for `VkRenderPass` titles.
4. **The store-side generic clear already ignores the gate, and that is free performance.**
   `tu_emit_blit()` turns a `BLIT_EVENT_STORE` into `BLIT_EVENT_STORE_AND_CLEAR` from the
   device-wide flag (tu_clear_blit.cc:6552, :5276-5286), so a pass that loads and stores a cleared
   attachment already gets the generic clear at store time.  Measured today: all eight arms of
   `tests/a740-clear-attach-route-probe.c` (inline and secondary, gate open and closed, full rect
   and bottom band) produced the expected pixels on the release line, so the store path is not
   where the band loss lives.  Two notes follow: the gate should stop claiming to cover the store
   site, and any narrowing of 0008 should keep this site as it is.
5. **Already-shipped and pending frame-time wins, for reference:** 0061 (per-tile
   `CP_WAIT_FOR_IDLE` removed, -8.4% of a GMEM chain frame, -18.0% at 2560x1440, on the line) and
   0071 (LRZ memo, -19 635 ns of `gpu_ns` per frame, -2.8%, awaiting the product decision).
6. **Latency, not fps: split long pass chains into several submits.**  At the kernel's ringbuffer
   preemption granularity a competing batch waits for the whole submit - measured 4.6-4.8 ms for a
   24-pass GMEM chain, 1.8-2.0 ms at 8 passes (`results/rp-tile-end-0061-trace.log`).  For a
   compositor on the phone that is a frame of delay; cutting the chain at pass boundaries moves the
   switch points without touching the tile-end wait.  Costs a submit's overhead and the state reuse
   between passes, so it is a separate measurement, not part of 0061.

7. **`tu_EndCommandBuffer()` cleans the CCU unconditionally, and upstream says so.** *Read from the
   code.* `tu_cmd_buffer.cc:5637-5640` ORs `TU_CMD_FLAG_CCU_CLEAN_COLOR | TU_CMD_FLAG_CCU_CLEAN_DEPTH`
   into `state.cache.flush_bits` on every command buffer that is not inside a pass, whatever the
   command buffer did - a signal-only command buffer, or one whose last user barrier already cleaned
   both aspects, pays it again. The comment above it (`:5616-5628`) is upstream's own TODO: "We
   currently flush CCU at the end of the command buffer, like what the blob does... we don't know yet if
   this command buffer will be the last in the submit so we have to defensively flush everything else...
   TODO: We could definitely do better than this, since these flushes aren't required by Vulkan, but
   we'd need kernel support to do that." Kernel support is not needed for the narrower change: track
   "colour written since the last clean" and "depth written since the last clean" per `tu_cache_state`
   and skip the bit when nothing wrote. `state.ccu_state` is the wrong tool - it tracks GMEM versus
   SYSMEM (`tu_cmd_buffer.h:276-279`), not dirtiness.
   *Measure before hoping:* a CCU clean with nothing dirty may cost almost nothing, in which case this
   is packet noise only. Cheapest decisive instrument: a diag build that drops the two bits and runs
   `tests/a740-rp-bench.c` ABBA plus `tests/a740-b2i-ccu-clean-probe.c`; the probe's
   `two-submit-nobarrier` arm is exactly the shape that breaks if the submit boundary does not really
   cover it (it passes today on stock, where nothing marks the clean, so the boundary is known to work
   - the risk is the multi-command-buffer submit, where the driver cannot know which cb is last).

    **Implemented and shipped 2026-12-08 as `0072`, p70 line.** Not per-aspect dirtiness but a
    single conservative `state.ccu_dirty` memo (set by pipeline bind, render pass begin,
    `r3d_setup`; inherited at `ExecuteCommands`), which was enough: the measured prize is -303 ns
    per quiet command buffer (N=128 -3.74%, non-overlapping arms) and exactly nothing on command
    buffers that render (null arm -104 ns, inside the floor) - so the finer per-aspect tracking
    this item asked for has no measured buyer, and the coarser gate carries no more risk than the
    enumeration of the CCU writers it is built from. The suggested decisive instrument (drop the
    bits, run the b2i probe's `two-submit-nobarrier` arm) is inside the shipped gates
    (battery, tile-resolve gate, hashes, ship suite). `results/eocb-clean-0072.log`.

    **Dropped from the release stack 2026-12-23.** The end-of-command-buffer clean census over the 115 Vulkan-Samples (`results/vksamples/eocb-census.log`, `patches/dropped/README.md`) saw 808 clean command buffers of 3 193 saving 1 069 event writes, an upper bound of 0.245 ms over 29.65 s of 40-frame benchmarks (0.0008%), so the gate is not carried by `27.0.0-devel-android-p84` and later stacks.

## Readback after a render pass instance needs a dependency (A740, 2026-12-07)

Status: `[measured]`, probe defect, **no driver change follows**. Evidence:
`results/d32s8-attach-clear-probe.log`, `tests/a740-d32s8-attach-clear-probe.c`.

`a740-clear-attachments-probe` case `d32s8/two-rects` reported FAIL at p68 ship time: part of a
`vkCmdClearAttachments` depth clear missing, stencil exact, count moving between runs of one
library. I first wrote that up as an upstream race in the D32S8 generic clear. That was wrong. The
probe recorded `vkCmdCopyImageToBuffer` immediately after `vkCmdEndRenderPass` with nothing between
them, and the implicit dependency at the end of a render pass instance orders only the pass's own
`finalLayout` transition - it does not make the attachment writes visible to a later `TRANSFER`
read. The probe was racing the pass and reporting the race.

The measurement that settles it: seven shapes carrying a `vkCmdPipelineBarrier` between the pass
and the copy are exact over 6 repeats on the ship line and on the unpatched baseline (84
recordings, zero mismatches), while every shape without one loses depth on both. `TU_DEBUG=syncdraw`
clears the whole under-synchronized family, which says the missing thing is memory visibility, and
`3d_load`, `noconcurrentresolves`, `wait_tile_end`, `sysmem`, `nolrz` and adding a draw to the pass
change nothing, which rules out the GMEM load, concurrent resolves, the tile-end wait, GMEM itself,
LRZ and the draw-free-pass path. A stencil-only clear never fails, and `D32_SFLOAT` without a
stencil plane fails like `D32_SFLOAT_S8_UINT`, so the aspect split is not the trigger either.

Two things for the rulebook:

1. A probe that reads an attachment after a render pass instance must put a dependency between the
   pass and the read. `a740-gmem-store-layers-probe` had one from the start; the two probes that
   lacked it are fixed. New probes: copy the helper `barrier_pass_to_copy()`.
2. A verdict needs a shape that is legal before it needs a baseline. "Reproduces on the unpatched
   baseline" rules out our regression and nothing else; it cannot make an illegal shape legal.

Audit left open (`[code]`, cheap): three more probes/benchmarks read back after a pass with no
dependency visible at the read site - `tests/a740-secondary-tessellation-suspend-probe.c`
(`vkCmdEndRendering` at 539/546/555, copy at 565), `tests/a740-tile-resolve-probe.c`
(`vkCmdEndRenderPass` at 370, copies at 412 in later command buffers), `tests/a740-rp-bench.c`
(`vkCmdEndRendering` at 451, copy at 701 with a barrier helper at 609 that may or may not be called
on that path). They pass today, so this is about whether their PASS means what their name says, not
about a driver bug. `a740-clear-attach-route-probe` was checked and is fine: its `transition()`
call after `vkCmdEndRendering` is an `ALL_COMMANDS` barrier with `MEMORY_WRITE -> MEMORY_READ`.

## Memory audit: the lazy type works and is a measured win; two driver-side memory candidates open (A740, 2026-12-08)

Memory is a first-class metric for this project, not a side note: a saved MiB counts the same as
a saved microsecond. The first question is what a running process actually holds. Measured with
the probe's own dma-buf accounting (`drm-total-memory` on its `/dev/dri` fdinfo) while a 1600x900
rp-bench cycle runs: ~51 MiB total, of which the vehicle's own attachments are the bulk; the
driver's fixed infrastructure (CS pool, bin parameters, timestamps) is ~0.9 MiB. The one large
lever on a tile GPU is `VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT`: a per-frame attachment that is
never stored does not need pages at all.

The new `tests/a740-lazy-transient-probe.c` measures that lever end to end on `out/p69` and
`out/stock27`: the lazy type is offered exactly to `TRANSIENT_ATTACHMENT` images, allocating
costs 0 KiB where the plain allocation of the same image costs its size, and 30
clear-and-DONT_CARE-store passes leave the accounting untouched. Verdict: **the lazy path is a
real, delivered memory win of the full attachment size per transient image** - 4 112 KiB per
1024x1024 RGBA8 attachment measured here, tens of MiB per frame for a 1080p client whose
per-frame attachments opt in - the driver already delivers it upstream, and the probe now guards
it in the battery (24 probes as of 2026-12-08, when `tests/a740-nv12-plane1-copy-probe.c`
joined), so a future patch that breaks the lazy mask
 fails loudly rather
than costing the user RAM silently. No new patch is needed for the lazy path itself; the win is
measured, written down, and gated. Full record: `results/lazy-transient-probe.log`, which also
documents the three harness defects VVL + the paired baseline caught first (format-interpreted
clear values, a positional subresource initialiser missing `layerCount`, and a ~936 KiB
first-submit cost misattributed to the image).

Memory candidates that were open and unpriced - **both closed 2026-12-08 by measurement**, with a
third signature that looked like a leak and is not: `results/mem-candidates-audit.log`,
`tests/a740-mem-retention-probe.c` (now in the battery, 24 probes),
`tests/a740-image-memreq-census.c`.

* ~~the BO cache never shrinks while a process runs~~ **false on this driver.** The msm Vulkan
  backend never touches `fd_bo_cache` (`grep -rn fd_bo_cache src/freedreno/vulkan/` is empty - the
  kernel-side GEM objects are created and IOVA-managed in `tu_knl_drm_msm.cc`), and even on the
  Gallium path the reading was wrong twice: `fd_bo_cache_cleanup()` is the last statement of
  `fd_bo_cache_free` as well as being on the alloc path, and `fd_bo_cache_free` issues
  `madvise(bo, false)` = `MSM_MADV_DONTNEED` before caching, so a cached BO is purgeable, not a
  page holder. Measured with the kernel's own counters (`drm-total-memory`,
  `drm-resident-memory`, `MemAvailable`): a 524 440 KiB peak of dedicated `DEVICE_LOCAL`
  allocations is back to the 152 KiB base **inside `vkFreeMemory`**, `worst_retained = 0 KiB`,
  identical on `stock27`, `p69`, `p70`. No trim-on-idle patch: nothing to trim, and an idle path
  into allocation with no measured buyer is not shippable. The pin ships instead.
* ~~every trusted depth image carries an LRZ image allocated eagerly~~ **true, priced, and not
  separable.** The eager append is real (`tu_image.cc:848-878`), and the census measures the whole
  prize: the LRZ tail is **1.6-2.3% of a depth image** (172 032 B on 1920x1080 D24S8, 253 952 B at
  1440p, 335 872 B at 2 layers, 561 152 B at 4xMSAA), **4.08%** on D16_UNORM, with a **12 KiB
  floor** that makes a 16x16 depth image 150% tail. It cannot be deferred, though:
  `fdl6_lrz_layout_init` is handed `image->total_size` and its result is added to it, so the tail
  has no existence apart from the image's own BO - laziness means a second BO plus IOVA plus
  per-pass address plumbing per depth image, in the least safe area of this line. 2% of one image
  type does not buy that risk; `TU_DEBUG=nolrz` is the switch that already exists.
* **new: the 16 KiB per command buffer, which is not a leak.** A rendering burst left +16 KiB per
  burst growing linearly (152, 168, ... 280 KiB over 8 bursts) on `p70` *and* `stock27`. The unit
  is the command buffer, not the submit (1024 cbs = +16 384 KiB at 1024, 128 and 16 submit
  calls); the owner is the `VkCommandPool` (destroying it releases 17 576 -> 1 176 KiB, and reset
  not releasing it is spec-mandated since handles stay valid); what is kept is the command
  stream's last BO, which `tu_cs_reset` keeps deliberately - at the grown size, so 8 command
  buffers with a 200 000-clear stream pin **4 MiB each**. Freeing an oversized kept buffer at reset
  was considered and priced against itself: the fat shape then re-allocates its 32 MiB every
  burst, i.e. a GEM create + mmap per command-buffer reuse, which is exactly what keeping it
  avoids. Reopen only with a client that measurably pays 4 MiB per fat live command buffer.
* **stack-level fact for the safety ledger:** every number in this section is identical on
  `out/stock27`, `out/p69` and `out/p70` - the 42-patch line changes no memory behaviour.

## Readback-dependency audit of the remaining instruments (A740, 2026-12-08)

Follow-up to `results/d32s8-attach-clear-probe.log`: the three instruments whose readbacks were
flagged as "no dependency visible at the read site" were audited.

* `tests/a740-rp-bench.c` - legal: the readback transition carries `COLOR_ATTACHMENT_OUTPUT /
  COLOR_ATTACHMENT_WRITE -> TRANSFER / TRANSFER_READ` (its `xition` helper, ~line 600 and the
  copy path ~line 696). Its PASS means what its name says.
* `tests/a740-tile-resolve-probe.c` - legal: same access pair before `vkCmdCopyImageToBuffer`
  (~line 405); the `SPLIT_CB` arm's cross-submit read stays sound because the barrier makes the
  writes available before the first submit ends and same-queue execution order is guaranteed.
  Its PASS means what its name says.
* `tests/a740-secondary-tessellation-suspend-probe.c` - was the third case of the d32s8 class:
  the final readback transitioned `COLOR_ATTACHMENT_OPTIMAL -> TRANSFER_SRC` with
  `srcAccessMask = 0` from `TOP_OF_PIPE`, so the attachment write was never made available - a
  data race per spec that passed only because this driver flushes at pass end (and VVL is silent:
  no VUID for missing availability). Fixed with a dedicated `transition_to_read` carrying the real
  dependency; PASS on p70, p69 and `out/stock27` before and after the fix, so the probe verdicts
  recorded against it stand and now rest on a legal shape.

## 0080 The dynamic framebuffer's tile search is kept across render passes (A740, 2026-12-10) - shipped

`vkCmdBeginRendering` synthesises a render pass and a framebuffer and runs
`tu_framebuffer_init_tiling_config()` (`tu_device.cc:4503` -> `tu_util.cc:523`): per gmem layout a
walk of every candidate tile width up to the framebuffer width, then the pipe layout, pipes and
binning for the grid it picked.  A static render pass pays that once per `VkFramebuffer`; the dynamic
framebuffer is a command-buffer member, so the walk repeats inside one command buffer on inputs that
have not moved.  Price measured before touching anything by calling the search twice in a diagnostic
build (`trees/diag-dyn-tile2`): +554.7 ns per begin, 8 of 8 rounds.

`patches/0080-turnip-keep-dynamic-framebuffer-tile-search.patch` keys the result to the command
buffer on every input the walk and the lazy tile-divisor levels read besides the device - extent,
layers, both FDM tile constraints, all three `gmem_pixels[]` entries, `min_cpp`, `num_views`,
`tile_align_w`, `has_fdm` - and skips the walk while those are unchanged.  `fb->initd_divisor` and
the levels already filled stay with the framebuffer, because those levels derive from the base table
and the same key.

Price, `results/dynamic-begin-tile-search-0080.log`: -579 ns and -582 ns per begin in
`tests/a740-cmd-cost-bench.c` kind `renderpass_dynamic` (1402 -> 823 ns), -603 ns against the p74
line in the release gate, negative in every paired round of every run; `begin_ns` -44.8% and
`record_ns` -37.2% in `tests/a740-rp-bench.c` shape 2 at 1920x1080 with the GPU pinned 680 MHz, while
`gpu_ns` stays inside its own same-side spread.  Command stream byte-identical: four RD dumps per
shape hash the same at 1080p and at 4K, packet census unchanged.  Correctness argument is the table
comparison, not the pixels: a diagnostic build (`trees/diag-0080eq`) repeats the search into a copy
on every hit and `memcmp`s the whole `tiling[]` table plus the divisor watermark - 222 equal,
0 different over ten render-pass workloads.  The new `tests/a740-dyn-tiling-memo-probe.c` (twelve
dynamic passes, six images, every byte read back) passes on both arms and is in the battery.

Limits: one entry per command buffer, so alternating extents pay the search every time; multiview,
FDM constraints and suspend/resume are in the key but not exercised by the probe.  What this leaves
in the same area was measured rather than guessed, and it closes that area:
`results/dynamic-begin-map-p75.log` maps one begin on the p75 line (record ~540 ns, framebuffer
~20 ns, attachment wiring ~60 ns, `tu_choose_gmem_layout` ~85 ns, `tu_renderpass_begin` ~15 ns) and
then prices a second identical record build at +45.6 ns inside a 91.2 ns same-side spread.  A warm
rebuild is 45 ns, so the record's ~540 ns is memory traffic and a memo would pay the same reads to
decide whether it may skip: not built.  Still unmeasured there: `tu_cmd_buffer.cc:4570-4590` rebuilds
the MSRTSS temporaries of every dynamic MSAA pass.

## A draw into a multi-layer colour attachment reaches layer 0 only (A740, 2026-12-10) - closed, not a driver bug

Reproduce: `DTMP_ARRAY=1 ./build/a740-dyn-tiling-memo-probe` against `out/p74`.  Image E is a
1920x1080x2 `R8G8B8A8_UNORM` attachment; the pass draws its render area and reads back, and all of
layer 1 keeps the sentinel pattern: 6 220 800 of 8 294 400 bytes differ, x[0,1919] y[0,1079] of
layer 1, alpha byte matching.  Layer 0 is exact.

That was the driver being right and the probe's reference being wrong.  The spec puts the choice of
layer in the shader: "If the last active pre-rasterization shader stage shader entry point's
interface does not include a variable decorated with `Layer`, then the first layer is used"
(interfaces.adoc, `Layer` built-in).  A draw through a vertex+fragment pipeline therefore writes
layer 0 of a two-layer pass by definition; a load-op clear and `vkCmdClearAttachments` cover every
layer of the attachment.  `layerCount` sizes the render pass instance, it is not a promise that a
draw writes every layer - and `viewMask = 0` is not `num_views = 0` in the sense I first read it:
CTS exercises layered rendering through `viewMask` (`vktDynamicRenderingUnusedAttachmentsTests.cpp`),
not through `layerCount`.

Measured by `tests/a740-twolayer-draw-probe.c`, 128x128x2 RGBA8, one full-area arm per image, and
identical on `out/p76-line2`, `out/cand-0086` and `out/stock27` (exit 0, `RESULT: OK
mismatched_spec_arms=0`; transcript `results/twolayer-draw.log`):

    S-draw    static layers=2, one draw                layer 0 SET, layer 1 blank
    D-draw    layerCount=2, viewMask=0, one draw       layer 0 SET, layer 1 blank
    D-l1      view selects layer 1, layerCount=1       layer 1 SET (control)
    S-clear   static layers=2, vkCmdClearAttachments    both layers SET
    D-clear   layerCount=2, loadOp = CLEAR, no draw     both layers SET

Same table on `stock27`, so the behaviour owes nothing to this line, which agrees with the CTS
gate: no verdict changed in 462 181 cases between the shipped bytes and `0086`.  A layered pass is
only interesting to a client that runs a geometry, tessellation-evaluation or mesh shader writing
`Layer`, and no Switch emulator asks for that shape.

`tests/a740-dyn-tiling-memo-probe.c` now expects layer 0 only, so its `DTMP_ARRAY=1` arm is a gate
again instead of a false report (`RESULT: PASS bad_bytes=0` on `p76-line2`, with and without
`DTMP_ARRAY=1`).

## Two CPU candidates closed by their own price, and what the autotune census leaves open (A740, 2026-12-10)

Both were built and measured on the p75 line; neither ships.  Evidence:
`results/draw-state-enable-mask-0081.log`, `results/autotune-rp-entry-p75.log`,
rounds R12 and R13 of `docs/a740-code-sweep-2026-12-09.md`.

- **0081, a table for the draw-state group mask: no win.**  `tu_cs_emit_draw_state()`
  (`tu_cmd_buffer.cc:1269`) decides the CP_SET_DRAW_STATE group mask from the id on every emit.
  Running that decision twice costs +173.1 ns per `vkCmdBindPipeline` (8/8) and +9.1 ns per draw
  (8/8), about 8 ns per emit over ~21 emits per bind.  Replacing the switch with a process-global
  rodata table keeps RD dumps byte-identical (shapes 0 and 2, 1080p and 4K, both forced render
  modes) and moves no command: `draw_bind_pipeline` 528.6 -> 532.6 (+4.0, 6/8 rounds slower).
  GCC already lowers the switch to a jump table with the masks as immediates, so the single
  existing copy is a predicted branch and there is nothing to take back.  **A doubled block prices
  its size, never whether the first copy was already free.**
- **0082, skip the autotune per-tile array when nothing reads it: nothing to take back.**  The
  array is dead reservation with `PREEMPT_OPTIMIZE` off - all three uses are guarded by
  `metric_flag::TS_TILE` (`tu_autotune.cc:820-823`, `:880-891`, `:1662`) - but it is
  `tile_count * 16` bytes and the measured `tile_count` in rp-bench shapes 0-5 is 0 or 3
  (`trees/diag-p75-suballoc`, prints every reservation): 0 B in four of eight workloads, 864 B and
  4608 B in the two that pick GMEM.  The 65 KiB a 32x16 tile grid suggests is wrong; `tile_count`
  is not the number of hardware tiles.  CPU flat over 17 kinds, 8 rounds.
- **0083, one chunk of reservations per command buffer: shipped in `27.0.0-devel-p76`.**  The
  per-pass `tu_suballoc_bo_alloc`/`_free` pair under two mutexes is replaced by a slot from a chunk
  the batch owns (512 B growing to 32 KiB); the batch releases the chunks in `process_entries()`,
  where the per-pass reservations used to be released.  Paired `renderpass_draws`: 2615.9 ->
  2024.7 ns, median of deltas -622.4 (-23.8%), 0/8 rounds positive; a pre-fix pair of the same
  patch reads -628.9 (-21.6%), 0/8.  No memory spend: the suballocator makes the same two 128 KiB
  BOs and the atexit GEM census is byte-identical (20 objects, `autotune_suballoc` 1 x 128 KiB) -
  the +10 MiB RSS reading that first blocked the patch is build-to-build noise, 3-4 MiB between two
  builds of the same source `[measured]`.  Command stream identical but for the autotune metric
  IOVAs.  `results/autotune-chunk-0083.log`.  What generalises: RSS is not an allocator instrument
  at MiB scale - count BO events or census object kinds; and an in-driver per-pass cost map
  (`results/autotune-pass-map-p75.log`) prices a piece that ABBA cannot see.

Open, in the order the numbers suggest:

1. **~450 ns of entry machinery per tuned render pass** (`tu_autotune.cc:2071`): one
   `std::make_unique<rp_entry>` in a `std::vector<std::unique_ptr<rp_entry>>` (~25-35 ns), one
   `find_or_create_rp_history()` (shared lock, `unordered_map` probe, two atomics, 50-90 ns), the
   `rp_key` rebuild (130-160 ns) and the estimator call itself (~20 ns).  The per-pass reservation
   (200-240 ns) is gone with 0083.  The split comes from the in-driver map of
   `results/autotune-pass-map-p75.log`, not from ABBA: duplicating the whole thing is +673 ns on
   `renderpass_draws` (8/8 rounds) while no single part clears its noise.  Two shapes worth knowing:
   the per-instance salt in `generate_rp_key` (`batch->all_renderpasses`, `:2092-2100`) gives every
   repeat of the same pass inside one command buffer its own key and so a fresh `rp_history` node,
   in a table capped at 1024 and reaped every 10 s; and any candidate that changes how much is
   reserved per pass also changes 128 KiB BO churn, which is GEM objects, not CPU.
   **Priced 2026-12-11 (`results/rp-key-memo-0088.log`, candidate 0088), and the region split.**  The
   region is two things, not one: packing the attachments and hashing them (21-48 ns by an in-driver
   window) and the `all_renderpasses` instance map (142-167 ns where every call inserts a node - both
   rp-bench shapes - and 17-46 ns where calls mostly probe - `renderpass_draws`).  The first half was
   taken as 0088, a memo of the hash per command buffer: it hits 179 of 180 calls on
   `renderpass_draws` and 0 of 176 on shape 5, and reads -50..-76 ns there with no run clearing that
   kind's own spread, so it stays a candidate.  The map half is left alone on numbers: a cheaper
   container pays where the cost shows (insert-heavy, unpriceable) and buys nothing where it can be
   priced.  Also measured, and useful beyond this row: the pair harness's own drift floor is 10.45 ns
   on this machine, on kinds the flag cannot reach.
2. **A per-pipeline precomputed CP_SET_DRAW_STATE packet** (`tu_cmd_buffer.cc:1269` again): the
   block that dominates a bind in the p75 map is the emits themselves, 440-850 ns of the ~530 ns a
   bind-and-draw pair records.  A precomputed packet per graphics pipeline would replace ~21 emit
   sequences at bind with copies.  Unpriced.  The spend is memory - a few hundred bytes per graphics
   pipeline times the pipeline count of a title - so price both sides before writing it.
   **Taken and priced 2026-12-11 as 0087** (`patches/candidate/0087-turnip-pipeline-draw-state-block.patch`,
   `results/pipeline-draw-state-block-0087.log`): -62.5 and -66.4 ns per command on the one bench kind
   that reaches it, 16/16 rounds, packets byte-identical.  Both figures in this item were wrong as
   stated: the emits do not dominate a bind, because the bind emits that packet only when
   `TU_CMD_DIRTY_DRAW_STATE` is clear - which `tu6_draw_common()` clears at the end of every draw, so
   a bind between a pass' begin and its first draw emits nothing (counted: 0 emissions out of 20, 4
   and 64 binds on `a740-rp-bench` at shapes 0, 2 and 5, 171 emissions out of 198 binds on
   `a740-rp-bench`, 171 of 198 on the bind-and-draw kind) - and the "440-850 ns" was never logged.
3. **Item 2 of the 2026-12-07 FPS-lever list, still live**: `tu_setup_dynamic_inheritance()`
   (`tu_pass.cc:1926-2001`) calls only `tu_render_pass_calc_views()` at `:2000`, where
   `tu_setup_dynamic_render_pass()` calls five configuration helpers at `:1918-1922`.  A secondary
   recorded with `VkCommandBufferInheritanceRenderingInfo` therefore has no `generic_clear`, no gmem
   config, no bandwidth config and no ib2-skip decision.  Item 1 of that list is stale (see the note
   there).

## 0085, the render-pass history in fewer cache lines: a null (A740, 2026-12-10)

Built (`cand-0085` @ `216db53c1c9`, `turnip: reach the render-pass history in fewer cache
lines`), correct, byte-identical, worth nothing.  The 0083 record left ~450 ns of entry
machinery per tuned render pass, of which the history step - `find_or_create_rp_history()`,
its `shared_mutex`, the `unordered_map` probe and the handle - was the part that looked
like data: the node's hot fields sat on a second cache line and the lock and the map
header were two allocations.  0085 packs them and moves the decision's fields into the
node's first line.  Nothing moved: the lookup did not get faster, and the drift the run
did show is positive in kinds the patch cannot reach at all (`set_viewport`, `barrier_*`,
`dispatch`), which is what makes it a null rather than a maybe.  Record:
`results/autotune-history-layout-0085.log`.

What it refutes is the reading, not just the patch.  Two observations say the ~500 ns is
not the number of lines the walk crosses: removing at least one line changes nothing, and
in the in-driver ladder `probe` (lock plus the map walk) and `find` (that plus a handle,
its reference pair and a clock read) sit within 60 ns of `lock` alone, so the extra data
touched inside the region is free.  What has not been priced is the code itself - a cold
instruction stretch the recording path runs once per render pass and evicts between
passes.  That predicts that only not entering the region helps, which is the shape of the
lever that has worked here before (0073's SAMPLES gate, the zero-draw fast path).

## 0084, the entry an unsampled render pass cannot read: built, never measured

`cand-0084` @ `09005a9f933`, `turnip: do not make an autotune render-pass entry it cannot
read`, skips attaching the entry when no metric flag is on for the pass, keeping the key,
the history lookup and the note that some instance reads the destination.  It is correct
and it removes the reservation, but it was never measured and it stays out of `patches/`:
the mode answer still came out of the history, so there is no pair of arms in which a
saving can be told apart from a different mode.  A second version was started and not
committed (`cand-0084b` sits at the 0083 base).  0086 is the form that can be gated - it
answers such a pass from the model itself and restores the history path through
`TU_DEBUG=no_unsampled_fast`, so one `.so` carries both arms.

## 0086, the unsampled render pass: the region is skipped, and the skip is priced

`cand-0086`, `turnip: answer an unsampled render pass without its history`, built on
release-27.0.0-p76 and exported as
`patches/candidate/0086-turnip-unsampled-rp-no-history.patch`.  It is the lever the 0085
record predicts: prove the history region cannot change the answer and do not enter it.
For a pass whose recorded draws add nothing to `drawcall_rmw_bandwidth_per_sample_sum`, the
read-modify-write credit is zero whatever the samples counter says, and `mean_samples` - the
one number the history supplies - multiplies the draw term that cancels, so the mode follows
from the render pass, its framebuffer, its render areas and its tile count.  The patch answers
such a pass with `bandwidth_algo::model()` at `mean_samples` 0 and skips the lookup, the node
and the entry.  A new per-image `autotune_draw_reads_dst`, set from the same per-draw quantity
the samples gate reads, is what keeps it off identities that blend in some of their instances;
`TU_DEBUG=no_unsampled_fast` puts the history path back, so one `.so` carries both arms.

Gates, both of them answered before the price was read.  Decisions: identical mode for mode
for all six probe shapes at 640x360 and 1920x1080, with the guard taking the fast path for
20/20 of shape 0 and 0/4 of the blended shape 3.  Command stream: identical packet-for-packet
against the shipped p76 bytes once the pass' metric packets are removed and IOVAs folded, 26
submits per shape, and the blended shape keeps its entry and its metric counts.  The one
packet-class the candidate drops on an unsampled submit is the 5-dword `write_fence_cs()`
block, which on the base rides its own 5-dword IB1: a submit with no entry has one command
stream instead of two.

Price: `-513.0 ns` on `renderpass_draws` (a command buffer of 20 passes with 9 draws each) in
the pair that isolates the change - same library, the knob on one arm - with 8/8 rounds down
against a base spread of 216.2 ns, and `-606.8 ns` against the shipped bytes.  Every other
command kind stays inside its own base spread.  `gpu_ns` is flat at three shapes in both
pairs.  On the probe the saving keeps the expected sign (`end_ns` down in 11 of 11 rounds at
shape 5, `record_ns` in 10 of 11) and stays inside the probe's spread, which is what the
arithmetic predicts: 5 passes per cycle x 513 ns against a 32 552 ns spread.  The two-build
probe pair points the other way on `record_ns` and is not attributable to this change; that
is why the record reads the one-library pair.

Record: `results/autotune-unsampled-0086.log`, correctness gate
`results/cts-rp-0086.log`.  Shipped as `27.0.0-devel-p77`
(`docs/release.md`, "Provenance of `27.0.0-devel-p77`") after the correctness gate:
462 181 CTS cases against the shipped p76 bytes, compared case by case, no status change
and the same failure sets on both arms (22 `fragment_density_map`/`static_subsampled_4_4`,
93 `image.mutable.*_texture_format_list`), probes 27/27 at the time, 28/28 with the
two-layer probe added.  The release re-gated the built bytes on the 953-case smoke list
(572 Pass / 381 NotSupported on both arms, no shared-case status change), the 94-case
layout suite (94 EXACT / 0 MISMATCH) and the probe battery (28/28), and a second clean
build of the line produced a byte-identical library.

Finding the gate needed exposed a hole in the gate itself.  The 953-case smoke file the
line ships its candidates against has no render-pass case: `scripts/select-cts-cases.py`
asked for `dEQP-VK.renderpass.`, while this CTS registers the root as `renderpasses`
(`vktTestPackage.cpp:1461`) with children `renderpass1`, `renderpass2`,
`dynamic_rendering` and `input_attachment_indices` - 81 952 cases, more than any set the
line has run for a render-pass candidate.  The rule is fixed to select all three children,
and the cause is written where the empty result was written
(`docs/a740-cts-bench-validation.md`).  Two scripts came out of the line and stay:
`scripts/rp-cs-unsampled-identity.py` (compare decoded streams with the pass' metric
packets removed, `REUSE_TXT=1` to re-use a decode) and `BASE_ENV` /
`CAND_ENV` in `scripts/run-cmd-cost-ab.sh`.

## Candidate 0087: a pipeline packs the draw-state block its bind emits (A740, 2026-12-11)

Built, priced, kept as a candidate pending the release gates:
`patches/candidate/0087-turnip-pipeline-draw-state-block.patch`, evidence
`results/pipeline-draw-state-block-0087.log`.  Tree `trees/cand-0087` @ `ae726d2831`
(built as git-ae726d2831, library `80d24c155727...`), instrumented twin
`trees/diag-0087-count` (library `5f43e65ac0da...`).  Shipped into the release line
`release-27.0.0-p78` (library `d2d52c98319a...`, gate `results/test-p78-ship.log`); its
builder also created one GEM object per graphics pipeline, which is candidate 0089 below.

- **What it does.** At pipeline creation, run the bind's whole draw-state packet -
  header, ten program-owned groups, one entry per dynamic group of `set_state_mask` -
  through `tu_cs_emit_draw_state()` once and keep the dwords in the pipeline.  A bind
  whose computed mask equals the pipeline's mask copies them; a bind that drops a bit
  (depth or stencil test on with no such attachment, or bound outside a pass) rebuilds it
  through the same helper.  `TU_DEBUG=no_pipeline_draw_state` (bit 45) forces the rebuild,
  so one `.so` is both arms.
- **Price.** Same library both arms, only the flag differs, pinned to cpu 3, ABBA, 8
  rounds: `draw_bind_pipeline` 548.2 -> 485.6 and 550.8 -> 490.9, medians of the
  per-round deltas -66.4 and -62.5 ns, 16 of 16 rounds negative, base arm's own
  min-to-max 26.1 and 31.2 ns.  Identical-arm control: -1.25 ns, signs mixed.
- **Hit count, which is what made the number trustworthy.** Three counters in a diag
  build count graphics binds, binds that took the packed block, and binds that rebuilt
  it.  The emit is behind `!(cmd->state.dirty & TU_CMD_DIRTY_DRAW_STATE)`
  (`tu_cmd_buffer.cc:5967`) and `tu6_draw_common()` clears that bit at the end of each
  draw, so a bind after a draw emits and a bind before the pass' first draw does not:
  171 of 198 binds on `draw_bind_pipeline`, 180 binds 0 emissions on `renderpass_draws`,
  0 emissions out of 20, 4 and 64 binds on `a740-rp-bench` shapes 0, 2 and 5.  Every other
  row of the all-kinds table, including `renderpass_draws` at -75.5 ns, is unreachable by
  this patch and stays inside its base arm's spread.
- **Packets.** `scripts/cs-identity-check.sh` against `out/p77`: shapes 0, 2, 5 at
  1920x1080, 8/8, 8/8, 9/9 dumps byte-identical, and again with `RP_DRAWS=16`.  A GPU A/B
  was attempted and refused by the clock rule (no candidate run reached 680 MHz in either
  attempt, `results/raw/bench/0087-s0/`, `0087-s0b/`); it is moot for identical streams.
- **Gates so far.** Probe battery 27 of 28 (`results/raw/probe-battery-cand-0087.log`);
  the one exit=1 is `a740-sparse-unbind-probe` asking for one physical device and getting
  `VK_INCOMPLETE` back when the host shows another one - the probe's bug, fixed later the
  same day (`results/sparse-unbind-probe-vk-incomplete.log`).  `git apply --check` against
  `trees/release-27.0.0-p77` clean.  CTS 1.4.7 on the curated 953-case list: 572 Pass,
  381 NotSupported, 0 Failed (`results/raw/cts-953-cand-0087/`), the same split as the p77
  gate with no case changed.
- **Published 2026-12-11 as `27.0.0-devel-p78`**, line `release-27.0.0-p78` @ `fc650e50e8`, library
  `d2d52c98319a...`, 50-patch stack, zip `3a3d0b54b29a...`, bundle `a915ca56a120...`.  Gates re-run on
  the library extracted from the zip (`results/test-p78-ship.log`): battery 28 of 28, CTS 953 at
  572/0/381 twice with no shared-case change against p77; on the same bytes in the build tree
  `cs-identity-check.sh` p77 vs p78 8/8, 8/8, 9/9 and `rp6-vkd3d-sparse-test` 94 EXACT / 0 MISMATCH;
  second clean build `out/p78-rebuild` hashing identical.  The two 27-of-28 rows and the one against
  the shipped p77 bytes were the probe, not the driver and not a host transient: it asked for exactly
  one physical device, so a second visible ICD makes the enumeration return `VK_INCOMPLETE`, which
  `CHECK` reads as fatal (`results/sparse-unbind-probe-vk-incomplete.log`, probe fixed).  Cross-build
  A/B on the release pair (`draw_bind_pipeline`, p77 against p78, no knob): medians -58.6 and -59.85
  ns, 16/16 rounds negative, base spread 26.0/28.6 ns; the unreachable kind `renderpass_draws` sits at
  +5.15 ns inside its own 127.5 ns spread (`results/raw/cmd-cost/p78-cross-*`).

What generalises:

1. **Count the hits before pricing the hit.** A per-call saving on a path that runs on a
   minority of calls is not a per-call saving, and a bench that shows a delta does not say
   which of its calls ran the code.  Three counters in the driver settled in one build
   what two A/B rounds could not.
2. **Read the bench's own loop before converting its knobs into call counts.**
   `a740-cmd-cost-bench` records `CCB_REPEATS` lifetimes of `CCB_PER_CB` commands;
   `CCB_ITERS` only scales the label and the derived `lifecycles` print.  Reading
   iters as lifecycles gave an emission rate of 1% instead of 86% and nearly closed a
   patch that works.
3. **A dirty bit decides who emits.** `TU_CMD_DIRTY_DRAW_STATE` is set by pass begin,
   `tu_disable_draw_states()` and a secondary merge, and cleared at the end of
   `tu6_draw_common()` - so in a bind, draw, bind, draw sequence the binds pay, and in a
   pass that binds once before its draws, the first draw pays and the binds pay nothing.

## Candidate 0088: the RP identity hash memoised per command buffer (A740, 2026-12-11)

Built, priced, kept as a candidate: `patches/candidate/0088-turnip-rp-identity-hash-memo.patch`,
evidence `results/rp-key-memo-0088.log`.  Tree `trees/cand-0088` @ `ed54e7084f4` (built as
git-ed54e7084f, library `d3c420ac88d1...`) on the p78 line, instrumented twin
`trees/diag-0088-count` (libraries `77ec6615e790...`, `460b8e2015bb...`, `931af1a6bb72...`).

- **What it does.** `generate_rp_key()` splits: the unsalted identity hash (pack the framebuffer
  extents and, per attachment, the image id, view offset and the pass' load/store flags, then XXH3)
  is remembered per command buffer together with the values it came from, and a call that matches
  them takes the stored number; the instance-map lookup and the per-instance salt are untouched.
  Values are compared rather than pointers because dynamic rendering reuses one pass and framebuffer
  object across begins.  `TU_DEBUG=no_rp_key_memo`, bit 46.
- **Hit counts, which decided the verdict before any price.** `renderpass_draws` 179 hits of 180
  calls, `draw_bind_pipeline` 8 of 9, `a740-rp-bench` shape 0 0 of 55 and shape 5 0 of 176 - the
  bench's identities are distinct by construction, so it cannot show this patch at all.
- **Price.** Same `.so`, flag on the base arm, cpu 3, ABBA, four runs on `renderpass_draws`: medians
  -50.75, -71.6, -75.6, -62.55 ns, 45 of 48 rounds negative, identical-arms control +3.9 ns.  No
  run's median clears that kind's own min-to-max (67.7-184.9 ns), so by 12.6 it is not a result; the
  in-driver window for exactly the work removed (47.6 ns of pack x 179/180 hits) is the same order.
- **What the region turned out to be.** pack+hash 21-48 ns, instance map 142-167 ns when every call
  inserts a node and 17-46 ns when calls probe.  One key per tuned pass, not per draw:
  `use_sysmem_rendering()` returns early once `rp.disable_gmem` is set.
- **Gates.** Streams byte-identical to p78 (shapes 0, 2, 5: 8/8, 8/8, 9/9); battery 27 of 28 with the
  known `a740-sparse-unbind-probe` flake; CTS 953 at 572 Pass / 0 Failed / 381 NotSupported with no
  shared-case change against p78; `git apply --check` on the p78 line clean; 160 B of memo per command
  buffer.

What generalises:

1. **Count the hits, then the price.** The counters were the whole verdict: a lever keyed on identity
   repetition is invisible on a bench whose identities are distinct, and visible only on a bench built
   to repeat one identity.
2. **Clock windows rank, pairs decide.** `os_time_get_nano()` costs 66-87 ns per pair here, the same
   size as the regions being split, and nesting multiplies it - so use windows to find the big half
   and a paired run to rule on shipping.
3. **Unreachable kinds are the noise floor.** `set_viewport` and `push_constants`, which never build a
   key, moved by 10.45 ns on a pair whose only difference was a tuner flag.  Any claim under ~20 ns in
   this file's CPU rows has to beat that.

## GPU-side decision space on p78, priced in both directions at a pinned clock (2026-12-11)

Followed the standing note that every shipped win so far is CPU-side, and looked for a lever that changes
what the GPU executes.  Evidence: `results/rp-mode-pinned-optimum-p78.log` (mode and flag space),
`results/cs-packet-census-p78.log` (per-frame packet accounting, new `scripts/cs-packet-census.py`).
No candidate number, no patch file, nothing staged.

- **The render-mode space is closed on this machine, in both directions.** Steering the tuner away from
  what it picks costs time, measured on one library with the steer on the base arm, pinned to 680 MHz,
  4 rounds: `prefer_sysmem` is +32.06% on the blended shape and +25.31% on the many-identity frame;
  `prefer_gmem` is +7.18% on the frame, `big_gmem` +4.07%; on the forward pass at 16 draws `big_gmem` is
  +11.42% and `prefer_gmem` +9.11%; and on the deferred chain `prefer_sysmem` is -0.09% inside a 5 052 ns
  floor, because the driver already answers SYSMEM for all five passes there.  The driver's own decision
  log (compile-time logging, `out/diag-autotune-log`) shows the blended identities flipping SYSMEM->GMEM
  from the second cycle, and the frames show it: 12 `RM6_BIN_RENDER_START` against 0 with the mode forced.
- **Mod-flag defaults hold.** Removing `rmw_coalesce` costs +2.53% and `small_rp_decide` +2.09% on the
  many-identity frame; `tile_replay` is inert (see the next bullet).
- **The 0053/0056 tile-replay evidence base is stale.** `no_tile_replay` on p78 reads +0.08% on the
  chain, -0.01% on the 16-identity frame, -0.00% at 90 cycles, all inside floors of 937-2 760 ns, and the
  decisions are identical with the flag off (the sorted decision multiset of a run is byte-identical).
  The charge that moved the shadow-pass cell in 2026-12-03 moves nothing now.  Nothing is removed for
  that reason - it costs nothing either - but no future coefficient work may be sized from those numbers.
- **Per-frame packet accounting finds no removable emission.** shape 0 carries 42.25 cache events, 10.5
  waits, 18.25 counter-read packets per submit for 21.75 draws; shape 5 carries 128.9 / 12.6 / 69.8 for
  213.3 draws.  Every large "two cache events with no draw between" pair is one operation in two packets
  (`CCU_CLEAN_COLOR`+`CCU_CLEAN_DEPTH` from `tu_cmd_buffer.cc:438-447`, per-buffer
  `CCU_RESOLVE` from `tu_clear_blit.cc:2403`/`:5744`), and the pairs that would be removable - the same
  event twice - do not occur.  Draw-state re-emission stays unmeasurable: `dirty% 0` on every group.

What generalises:

1. **An un-pinned `a740-rp-bench` A/B can manufacture a 3x win.** The same arm and the same shape read
   441 us, 953 us, 1 216 us and 1 342 us depending on how the harness was started (2.76x between two arms
   that this record shows are 0.09% apart).  `scripts/gpu-clock-pin.sh` plus the `below_top_pct` line
   brings the floor to 0.05-0.1% of a frame, which is what let a 2.09% flag cost be settled in one
   4-round run.  Audit 12.10's "prefer_sysmem is 32% faster on the deferred chain" does not survive it.
2. **Price a shipped default again once the line moves.** Three patches later (0060, 0073, 0074) the
   decision the tile-replay charge used to steer is taken before the charge is read.
3. **A census needs a suspect list, not just counts.** The adjacency list is what made this row a
   negative result rather than a pile of numbers: it names the doubled-looking pairs, and each one is then
   either legitimate in the source or, for the doubled-same-event case, simply absent.

## Candidate 0089: the pipeline draw-state block is built in a buffer, not in a command stream (A740, 2026-12-11)

Built, priced, gated, kept as a candidate: `patches/candidate/0089-turnip-pipeline-draw-state-block-no-bo.patch`,
evidence `results/pipe-create-no-bo-0089.log`.  Tree `trees/cand-0089` @ `9f18eab229` (built as
`git-9f18eab229`, library `8f4bb22f3cd8...`), base `fc650e50e8` (release-27.0.0-p78), instrumented
twins `trees/diag-0089-bo` (the base with the counters) and `trees/diag-0089-count` (the candidate
with the same counters).

- **What it does.** 0087 builds the block at pipeline creation by running it through a
  `TU_CS_MODE_GROW` command stream.  Grow mode allocates a GEM object and maps it into the GPU page
  table; the builder then memcpy's the dwords into host memory and finishes the object, and a bind
  copies the dwords into the real stream - so the object is created, bound and destroyed for nothing.
  Emit into a stack buffer through an external stream instead (`tu_cs_init_external` + `tu_cs_begin` +
  `tu_cs_reserve_space`), sized by the same bound the grow stream was given.  A `set_state_mask` wider
  than the buffer returns 0, which leaves the bind's entry-by-entry path rather than overrunning it.
- **The census named it before it was priced.** `scripts/bo-census.sh` reports a GEM kind called
  `pipeline_draw_state_block`: 4 KiB each, `new=96 close=96` for 96 pipelines, and absent on the
  candidate (`gem_new` 101 -> 5, the 5 left are `pipeline_suballoc` x3, `global`, `device sub cs`).
  The same build's step timers price the `<=16K` class at 29.6 us per object, 24.2 us of it
  `tu_bo_init()`, i.e. one `GEM_NEW` plus one `VM_BIND` map per graphics pipeline.
- **Price.**  New vehicle `tests/a740-pipe-create-probe.c` - the first probe in this line that prices
  anything at pipeline creation - prints cmd-cost-shaped lines, so `scripts/run-cmd-cost-ab.sh` drives
  it with `BENCH=`.  `pipeline_create` 54 862 -> 4 877 ns, median of the per-round deltas -50 088 ns
  (-91.1%), 6 of 6 rounds negative, base arm's own min-to-max 4 201 ns; on the shipped bytes of the
  candidate -51 146 ns.  A fresh `VkPipelineCache` per cycle: -52 261 ns.  Identical-arms control
  +1 476 ns with min-to-max 2 268, so the effect is 20-25x the drift floor of this vehicle.  It is per
  pipeline, not warm-up: 8 / 32 / 128 pipelines per cycle cost 54 368 / 55 667 / 55 988 ns on p78
  against 7 129 / 4 240 / 7 291 on the candidate.  1 000 pipelines: ~55 ms of CPU -> ~6 ms.
  `pipeline_destroy` -28..-40 ns, inside its own floor.
- **Nothing the frame loop sees.** `scripts/cs-identity-check.sh` p78 vs cand-0089, shapes 0, 2, 5:
  8/8, 8/8, 9/9 dumps byte-identical.  All 17 kinds of the record-cost census move within their own
  floors (largest `renderpass_draws` +13.05 against a 114.6 ns floor).  `rss_kib=+308` on both arms at
  64 pipelines x 5 cycles, reproduced in both orders.  Probe battery 27 of 28 on both arms, identical
  verdicts (the known `a740-sparse-unbind-probe` flake).  CTS 953: 572 Pass / 0 Fail / 381
  NotSupported, `no shared-case status changes` against `results/raw/cts-953-p78/p78-953.qpa`.
- **What it does not touch.** `pipeline_suballoc` (one 128 KiB object per ~3 pipelines, the shader
  binaries) and the suballocator pool (the P3 row above) are untouched and stay unpriced.

What generalises:

1. **A grow-mode command stream is an allocator, not a string builder.**  Anything that only needs
   somewhere to emit dwords into - a block that is copied out, a packet built for a query - should use
   `tu_cs_init_external` over a caller-owned buffer.  Any per-API-object path that builds a stream is
   worth one `scripts/bo-census.sh` run for this reason: the kind name comes from the `tu_cs_init`
   label, so the census names the path that allocated.
2. **A step timer prices a mechanism, an ABBA pair prices the change.**  The timers said 29.6 us per
   object; the paired A/B removed ~50 us per pipeline and the gap is not attributed in the record.  The
   instrumented arm also reads far slower than the clean one (135 us against 57 us per pipeline), which
   is why the counter build is used to name the object and never to price it.

## Candidate 0090: the pipeline pool recycles more than one BO (A740, 2026-12-11)

Built, priced, gated, kept as a candidate: `patches/candidate/0090-turnip-pipeline-suballoc-wider-recycle.patch`,
evidence `results/pipe-suballoc-cache-0090.log`.  Tree `trees/cand-0090` @ `3e33565a3c8` (built as
`git-3e33565a3`), base `fc650e50e8` (release-27.0.0-p78); counting twin `trees/cand-0090-census` @
`f221b657eea` (the candidate plus the `tu_knl_drm_msm.cc` half of `patches/diag/0036`, the
suballocator-counter half left out because 0090 rewrites that file).

- **What it does.** `tu_bo_suballocator` keeps one running BO and one recycled BO, so the second object
  whose suballocations all go away is finished, and the next rollover pays for a new GEM object.  Give the
  pool a budget instead - how many recycled objects it may hold and how many bytes those may add up to -
  and take the smallest recycled object that fits a request.  Only `dev->pipeline_suballoc` opts in
  (8 objects / 1 MiB, `TU_PIPELINE_SUBALLOC_CACHE_BOS` / `TU_PIPELINE_SUBALLOC_CACHE_KIB`); every other
  pool still gets one slot and no byte cap, which is upstream's behaviour.
- **Price.** Paired A/B against `out/p78` on `tests/a740-pipe-create-probe.c`, 128 pipelines x 9 cycles,
  6 rounds: `vkCreateGraphicsPipelines` 55 977 -> 52 141 ns per pipeline (median of per-round deltas
  -4 306 ns, negative in 6/6, base minmax 3 210 ns) and `vkDestroyPipeline` 770 -> 427 ns (-318 ns,
  6/6, base minmax 166 ns).  Same library with `TU_PIPELINE_SUBALLOC_CACHE_BOS=1`: -1 141 ns inside a
  3 542 ns floor, so the mechanism costs nothing and the retained objects are the whole win.  At 32
  pipelines per cycle it is inside the floor, which is what `ceiling_of_wider_cache=1` predicted for that
  shape.
- **What the count says.** Census on the candidate bytes, 128 x 9: `pipeline_suballoc` `new=32` (4 096 KiB)
  -> `new=7` (896 KiB), total `gem_new` 1186 -> 1161.  25 objects at 73.5 us is 1.59 us per pipeline of
  counted object cost against a measured 4.31 us, so the rest is the first write to freshly mapped pages -
  a recycled object's 32 pages are already faulted in, a new one's are not, and the step census stops at
  the map ioctl.  Named, not measured.
- **Memory, from the kernel not from RSS.** The probe grew `mem:` lines reading `drm-total-memory` /
  `drm-resident-memory` from the render node's fdinfo (the reading `results/mem-candidates-audit.log`
  established).  Retention is the budget: +512 KiB at 128 per cycle, +896 KiB at 1500 per cycle, `base`
  152 KiB on every arm.  RSS - the probe's existing `rss_kib` column - moves +52..+212 KiB with no arm
  structure and cannot separate a caching driver from a non-caching one, so the P3 row's earlier plan to
  judge this with `rss_kib` was the wrong instrument.
- **Gates.** Command-stream identity unchanged (rp-bench shapes 0, 2, 5: 8/8, 8/8, 9/9 identical); probe
  battery identical on both arms (27 of 28, the known sparse-unbind flake); CTS 953 572 Pass / 0 Fail /
  381 NotSupported with `no shared-case status changes` against the p78 log; all 17 recording kinds of
  `a740-cmd-cost-bench` inside their own base minmax; and a pinned-clock GPU pair (rp-bench 64 cycles,
  6 rounds, all 12 runs at 680 MHz, `below_top_pct=0.0`) at -104 ns against a 1 927 ns floor.  Two
  unpinned attempts at that pair are kept as unusable: 4 of 6 and 7 of 8 runs were dropped as cold, and
  the unpinned summary "priced" +38% off one surviving baseline run.
- **Left in the row.** The visibility-stream pool (`tu_queue.cc:128`) is no longer uncounted: on
  2026-12-21 it was re-counted as idle rollover churn and shipped as 0093 in the staged p83
  (`results/vis-pool-rollover-0093.log`, `results/test-p83-ship.log`).  And the budget itself: 8 objects recover the whole churn at
  ~128 pipelines per cycle and 8 of ~44 at 1500, where 16 objects / 2 MiB buys -1 638 ns more for 1.9 MiB
  of retained pages.

## Composition: 0089 and 0090 on one build (A740, 2026-12-11)

Priced: `results/stack-0089-0090-composition.log`.  Stacked arm `trees/cand-0089-0090` @ `9b725ef592b`
(0090 applied onto `9f18eab229`, built as `git-9b725ef592`, library `284b18b91f0d...`), counting twin
`trees/cand-0089-0090-census` @ `062a75cae6`.

- They compose.  Against `out/p78` at 128 pipelines x 9 cycles, 6 rounds: `vkCreateGraphicsPipelines`
  57 080 -> 4 609 ns per pipeline (median of per-round deltas -52 041, 6/6 negative, base minmax 3 564),
  `vkDestroyPipeline` 782 -> 464 (-337, 6/6, floor 218).  At 1 500 per cycle: -47 098 (4/4).
- Read additively: 0090's create win is -4 306 against p78 and -3 217 against cand-0089 (minmax 404),
  because 0089 already deletes one GEM object per create, so fewer objects reach the pool 0090 recycles.
  Sum of the halves -54 363 against a measured -52 041: a 2.3 us overlap on a 57 us total.
- Mechanism counted: 1 152 created-and-destroyed pipelines need 9 GEM objects in the whole process on the
  stack (all pool objects) - `pipeline_draw_state_block` 1 152 -> 0, `pipeline_suballoc` 32 -> 7.
- Gates on the stack: rp-bench command streams byte-identical to p78 (shapes 0, 2, 5: 8/8, 8/8, 9/9), probe
  battery identical to the p78 arm (27 of 28, the known sparse-unbind flake), a pinned-clock frame pair at
  -312 ns against a 1 094 ns floor with 12/12 runs at the top pstate, and all 17 recording kinds of
  `a740-cmd-cost-bench` inside their own floors except `renderpass_dynamic` at +9.15 against a 5.2 ns floor -
  re-taken alone that kind is -41.6 against a 67.8 ns floor (8/10 negative) and the same library against
  itself moves -14.25 inside 52.1, so its noise is tens of ns and the +9.15 was drift.  CTS 953 was run per
  half, not on the stack; run it before shipping the pair as one thing.

## SIMULTANEOUS_USE forces the render mode, and on a binning shape that costs 24% (A740, 2026-12-11)

Found while counting the vis pool (`results/vis-pool-census-p78.log` sec. 3), now priced and attributed:
`results/simult-use-mode-p78.log`.  One library on both arms (`out/p78`, the shipped p78 bytes), only the
environment differs, clocks pinned at 680 MHz, ABBA, 6 paired rounds, `RP_SIMULT_USE` in
`tests/a740-rp-bench.c`.

| pair | no flag | with flag | median delta | base minmax | sign |
|---|---|---|---|---|---|
| shape 0, 1600x900, 64 cycles | 690 546 | 690 103 | -703 (-0.10%) | 1 198 | inside |
| shape 5, 1600x900, 64 cycles | 5 592 473 | 6 967 421 | **+1 374 869 (+24.58%)** | 2 084 | 6/6 |
| shape 5, 1920x1080, 32 cycles | 5 601 405 | 6 963 853 | **+1 361 744 (+24.31%)** | 7 448 | 6/6 |

The attribution is three more pairs.  `TU_AUTOTUNE_ALGO=prefer_sysmem` on both sides with the flag moved:
-9 245 ns inside a 312 917 ns spread, so the flag's own machinery - the submit-time vis-stream patchpoints
of `tu_queue.cc:236`, and the `visibility stream` object leaving the census because SYSMEM bins nothing -
costs nothing measurable.  `prefer_gmem` on both sides with the flag moved: +1 092 786 (+18.62%) - the
early return at `tu_autotune.cc:2305` sits above the algorithm dispatch, so the flag arm is a SYSMEM arm
even for a caller that asked for GMEM.  Mode alone, no flag anywhere, GMEM against SYSMEM: +990 103
(+16.90%), 6/6.  So 72% of the flag's cost is the GMEM-to-SYSMEM switch, and the rest is the difference
between the tuner's per-identity answer (5 592 473) and one mode forced for all sixteen identities
(5 859 010).

The refusal and what it protects (`tu_autotune.cc:2305`, `default_mode` at `:2244`): the comment names a
submit-time race - a simultaneous-use command buffer can be queued a second time before the CPU has
processed the results of the first submission, so its entries and its result memory cannot be handled the
way a single-use buffer's are.  That argument belongs to the tuner that learns: `find_or_create_rp_history`,
`cb_ctx.attach_rp_entry` (`:2499`), the pair of `CP_EVENT_WRITE7` for the samples counter, the submit-time
fence.  `bandwidth_algo::model()` (`:1287`) touches none of it, and two neighbours already answer through
it without a history - the no-draws path (`:2368`) and 0086's unsampled path (`:2455`), both calling
`model()` with `mean_samples` at 0.

The obvious candidate - answer a simultaneous-use buffer through that same `model()` with `mean_samples` at
0, as the two neighbours do - is checked and closed without being built: `results/blind-mode-vs-simult-use-p78.log`.
With `mean_samples = 0` the draw traffic `D` and the read-modify-write credit
`C = MIN2(2 * (mean_samples - pixels) * rmw_per_sample, D)` are both zero, so the comparison left standing is
`sysmem_pp * pixels` against `11/10 * gmem_pp * pixels + tile_replay` - no draw term at all, and the tile
charge only pushes towards SYSMEM.  Read out of the shipped decisions (the p78 stack plus the logging-only
commit `24b60d473e4`): 127 blind records across rp-bench shapes 0-5, all 127 SYSMEM (18 measured records in
the same runs, all GMEM), and every
`(sysmem_pp, gmem_pp)` the shapes produce satisfies `sysmem_pp <= 1.1 * gmem_pp` (8/8, 0/8, 4/4, 20/20).
Shape 5's eight blended identities print both kinds of record in one process - 3 x SYSMEM while their
history has no sample count, 2 x GMEM once it has - so the blind answer is the refusal's answer, and it is
on the wrong side for exactly the passes that carry the 24%.  The candidate is worth 0 ns: the deciding work
it would skip is already priced free (-9 245 inside 312 917, `results/simult-use-mode-p78.log` sec. 2).

What the 24% would actually take is keeping the counter, and that is the thing the refusal exists to avoid:
`rp_entry::allocate` takes the result block from `batch->reserve()` and `emit_metric_samples_start/end`
(`tu_autotune.cc:741`, `:767`) bake `start_iova`/`end_iova` as literal qwords at record time, so a buffer
submitted twice measures into one block twice.  The in-tree precedent for that problem shape is the
visibility stream: `tu_queue.cc:90-98` states it, `get_vis_stream_patchpoint_cs` (`:101`) keeps a pool of
per-instance patch CS's with a 4-byte fence each, `tu_queue.cc:256` writes the final IOVA on the GPU with
`CP_MEM_WRITE`, and `tu_cmd_buffer.cc:310-330` routes the writes through an IB2 because the CP may have
prefetched the IB.  A counter that survives resubmission needs that shape plus per-in-flight-instance result
memory, i.e. a feature, and nothing here prices it.  Parked for a second reason: no client of this driver
measured in this repository is known to set the bit - every number above comes from a bench that sets it on
purpose (`RP_SIMULT_USE`), and the refusal's comment claims games, Zink and DXVK do not.  The next free
candidate number is 0091 and it is not spent on this. (Stale count: 0091 and 0092 have since shipped;
the next free number is 0094.)

## Scan for the next no-compromise lever after the hoist family (A740, 2026-12-21)

Asked to find further GPU/CPU speedups or command-stream reductions under a stricter rule than this
file usually applies: a finding must slow nothing down anywhere - no CPU-for-stream trades, no
wall-for-CPU trades - and must stay inside the Specification. The tree was rescanned on
`8c2da312728` (the hoist tip: the 44-patch line plus 0039/0047/0069, shipped in
`27.0.0-devel-android-p82`), together with a full read of this file and of every candidate.
Nothing below was measured when the scan was written; every item started as `[code]`. Two of the
three leads were then priced or closed by vehicle on 2026-12-21 (see below); the third remains a
read. No lead here has been gated for shipping.

### The candidate set under the no-compromise rule

- 0030, 0076, 0078 and 0079 fail it with their own recorded numbers: 0030 is +10.46% CPU for
  -4.65% GPU and needs `TU_AUTOTUNE_ALGO=profiled`; 0076 is +93 us of wall for an 18x CPU cut on a
  long wait; 0078 is +108.1 ns of CPU per draw-and-bind for -6.10/-6.53% of dwords, in this file's
  own words "a stream nobody is bottlenecked on ... by spending CPU"; 0079 is +40.3 ns of CPU for
  -0.87/-0.93% and its own record says "it does not pay either".
- 0088 is not a compromise - CPU-only, -50..-76 ns, 45 of 48 rounds negative - but its medians do
  not clear the kind's own spread, which by the 12.6 rule is "not a result". It stays a candidate
  on the evidence it has.
- 0033 does not apply to this base, and its family is closed: the clear-attachment stream-size row
  (P1, closed 2026-12-06) priced the per-rectangle re-emission at 26x below the smallest packet
  measurement already priced, and the current tree already emits `RB_RESOLVE_GMEM_BUFFER_INFO` once
  per attachment call (`tu_clear_blit.cc:5812`). What remains per D32S8 layer is the `CNTL_0 = 0`
  inside `clear_gmem_attachment()` (`:5729`, called per plane at `:5830`/`:5835`), two dwords a
  layer - the same tiny class, reopened only by a client that produces many layers or rects.

So the stream-reduction-without-compromise family is exhausted on this line; its last members are
0039/0047/0069. What is left open below is leads, not candidates.

### Three verified leads - two priced on 2026-12-21, one still parked

1. **MSRTSS attachments are re-initialised at every dynamic begin** (`tu_device.cc:4584` ->
   `:4246`). Every `vkCmdBeginRendering` of a pass with
   `VK_EXT_multisampled_render_to_single_sampled` attachments runs `tu_init_msrtss_attachments()`
   again: per fake attachment a `memset`, `vk_image_init`, `tu_image_init` (layout) and
   `tu_image_view_init`. The memory itself is already device-cached - `tu_get_msrtss_temporary()`
   (`:4201`) reuses `dev->msrtss_depth_temporary`/`msrtss_color_temporary` while the size fits - so
   there is no GEM churn after the first pass and the per-begin cost is the struct/layout/view init
   only. A 0080-style memo keyed on (format, extent, samples, layers, num_views) per command buffer
   would skip it. **Priced 2026-12-21** by the new record-only vehicle `tests/a740-msrtss-bench.c`
   (self-ABBA arms in one process, pinned core, `CLOCK_MONOTONIC_RAW`, smoke-submitted so a broken
   shape fails loudly; ICD `out/cand-hoists4`, logs `results/raw/msrtss-*-cand-hoists4.log`). The
   MSRTSS arm costs a median **+4.6 us per pass** over the plain arm at 1920x1080 CLEAR/STORE,
   9/9 rounds same-sign, far above the round-to-round spread. A load/store matrix and an area sweep
   decompose it: ~**3.4-3.5 us sits on the begin side** (the `tu_init_msrtss_attachments` re-init a
   memo could skip - the delta grows with area, 64x64 -> 1.2 us to 1920x1080 -> 5.1 us, the
   signature of tile-layout work, not per-pixel), and ~1.3 us is the end-of-pass resolve/unresolve
   blit emission, which is inherent to the extension's semantics and a memo cannot reach. So the
   memo's reachable ceiling is ~3.4 us of CPU per MSRTSS pass, CPU-only with no GPU/wall trade.
   Still **no buyer**: no client of this driver that sets the extension is known in this repository,
   and the memo is not built or gated. It is now a priced candidate, not an unpriced lead.

2. **A secondary recorded with inheritance rendering gets one of the five pass-config helpers**
   (live since the 2026-12-07 FPS-lever item 2). `tu_setup_dynamic_render_pass()` calls
   `check_ib2_skip`, `cond_config`, `gmem_config`, `bandwidth_config`, `calc_views`
   (`tu_pass.cc:1943-1947`); `tu_setup_dynamic_inheritance()` (`:1951-2027`) ends at `calc_views`
   (`:2026`). **Closed by measurement 2026-12-21 - the four helpers are dead code on this path.**
   The vehicle is the new `tests/a740-sec-inherit-bench.c`: a secondary begun with
   `RENDER_PASS_CONTINUE` and a `VkCommandBufferInheritanceRenderingInfo` in
   `pInheritanceInfo->pNext` (the arm that takes the dynamic-inheritance branch), versus a
   diag build (`out/diag-inherit`, `git-8c2da31272` plus the four helper calls mirrored into
   `tu_setup_dynamic_inheritance`, `tu_pass.cc.o` confirmed recompiled, `.so` sha differs) that adds
   them. `scripts/rd-dword-diff.sh` on the same ICD for the two builds reports the inheritance arm
   **byte-identical across all four submits (229672 bytes each)** - adding the helpers changes no
   emitted word. The reason matches the code read: a secondary emits no pass-start of its own, so
   `allow_ib2_skipping` is never consumed there; the autotuner keys off the primary's pass, so the
   bandwidth terms are unused; `cond_config` returns immediately on A740; and the inheritance path
   sets no `att->load/store/cpp`, so `gmem_config` has nothing to compute. The omission is harmless;
   no patch is warranted. (Side finding recorded in the bench header: a `RENDER_PASS_CONTINUE`
   secondary without the inheritance rendering info crashes this driver at `tu_cmd_buffer.cc:4943`,
   which dereferences the NULL `renderPass` - the driver's contract is that a continue secondary
   declares its rendering.)

3. **The visibility-stream pool's idle rollovers are churn, not live objects** (`tu_queue.cc:128`;
   left in the 0090 row). **Re-counted 2026-12-21 and shipped as 0093 in the staged p83 (not published).** A rebuilt
   `out/diag-bo` census (GEM new/close by name plus `tu_suballoc` counters with rollover split into
   `rollover_idle`/`rollover_live`, library `3d501584...`) on the 47-patch p82 line (`8c2da312728`)
   with `RP_SECONDARY=1 RP_SIMULT_USE=2`, rp-bench shape 5, 64 cycles, shows both modes bin and bind
   the vis stream (`visibility stream new=1 648 KiB`): natural `vis_stream_suballoc new=11 close=10`
   with `rollover=10 rollover_idle=10 rollover_live=0`, and `TU_AUTOTUNE_ALGO=prefer_gmem`
   `new=22 close=21` with `rollover=21 rollover_idle=21 rollover_live=0`; `cached_free=0` in both.
   The old `ceiling_of_wider_cache=0` summed only `free_last_slot_full` and missed rollover, so the
   p78 "every object live" / "no churn" reading is withdrawn. Each rollover finds `refcnt==1` (the
   suballocator's last reference, all suballocations gone), finishes the exhausted 4 KiB BO and
   creates an identical new one. `patches/0093-turnip-suballoc-recycle-idle-rollover.patch`
   restarts linear allocation at offset 0 of that same BO when the cache is empty and `bo->size`
   equals the fresh allocation size; every other path is unchanged, and the retained BO set is
   identical to the old one because the old path would have closed this BO and allocated the same
   size while leaving the cache untouched. Census on the candidate (`out/cand-vis3` /
   `out/diag-bo3`, library `92b8d7e1...`): `new=1 close=0` in both modes. The removed 10/21 GEM
   alloc+free pairs price at 28.9 us a pair (`results/bo-cache-census.log`), a ceiling of 0.29/0.61
   ms per 64-cycle run (4.5/9.5 us/cycle); paired ABBA at 680 MHz on fresh stock vs candidate is
   inside a multi-ms CPU floor and within noise on GPU, so no end-to-end speedup is claimed (the
   earlier apparent `-192 us/cycle` natural shift did not reproduce on fresh stock). Gates: cs-ID
   8/8, 8/8, 9/9 default and 9/9 natural flagged byte-identical; flagged `prefer_gmem` 6/9 with only
   stale unwritten tail bytes in the reused dumpable BO (equal length, used command bytes identical,
   both arms deterministic); shape-0 `RP_CHECK` hashes identical; battery 27/30 identical to stock;
   `git apply --check` clean on `8c2da312728`. Evidence and raw logs:
   `results/vis-pool-rollover-0093.log`, `results/raw/vis-rollover-0093/`.

What was measured on 2026-12-21: lead 1 got its vehicle and price (record-only, no GPU hours);
lead 2 got its vehicle and the byte-identity verdict (RD dump, no driver gate); lead 3 got its
census reconstructed, its p78 contradiction corrected, its churn priced and a clean candidate 0093
built, gated and staged in p83. Per this file's rules a lead becomes a candidate only after a vehicle
prices it - lead 1 now has, lead 2 is closed rather than a candidate, lead 3 has census plus price
and gates - and nothing here is published: the p83 assets are staged locally only.

What was measured on 2026-12-28: the in-game evidence for 0066/0071, and a negative
one.  `scripts/lrz-signature-scan.sh` decodes RD dumps and counts the shapes the two
patches touch: `FMT6_16_UNORM` blits (the whole-image LRZ slow clear of the forfeit
path), `FD_LRZ_CLEAR`, `FMT6_32_UINT` (dirty fast-clear markers), and the impossible
`GRAS_LRZ_VIEW_INFO` (BASE_LAYER/LAYER_COUNT 2047) the pre-0066 path wrote.  RE4 full
(298 files), Mario full (1992) and a Teardown prefix (4000 of 27057, 8x500-file chunks,
run sequentially after a six-way parallel run came within OOM distance on this 7.3 GiB
unit) all return zero on every trigger signature while ordinary LRZ traffic is present
(`GRAS_LRZ_VIEW_INFO` 2318-8000 per 500-file chunk; RE4 818 flush / 776 invalidate;
Mario 4840 / 3342; Teardown 35733 view writes).  The trigger shape - a depth clear over
a partial render area that forfeits fast clear - does not occur in any captured window,
so neither patch has work to do in these games and none is claimed for them.

The in-game A/B was run anyway, on RE4, because a zero from a signature scan is only as
good as the scan: tree `trees/ab-nolrz-p84` = base `7b0e7e5b942` + the 45-patch release
stack minus 0066/0071, built as `out/ab-nolrz-p84` (identity `git-015f8a3337`, sha256
`0b3bdbbc7f2d...`); the tree differs from p84 in exactly the two patches' footprint
(8 files, -143/+4).  0073/0074/0086 carry 0071's lines as pure hunk context and were
adapted by `scripts/adapt-drop-context.py` (context lines dropped, counters recomputed,
content untouched).  `results/raw/re4-lrz-ab` is ABBA x2 of p84 vs ab-nolrz on the RE4
menu: all eight rounds flag DIRTY (swap 5.8-6.5 GiB, psi 5-10%, reclaim) so
`game-menu-ab-report.py` refuses a comparable pair, but the medians inside the second
regime put side A at 121.67/121.78 ms and side B at 121.33/122.86 - a <=1.2% difference
against a 1.2% same-arm spread.  Inert, as the dumps predicted; the series is a smoke
test, not a price, and the RE4 machine's memory state is the reason.

The Teardown leg of that plan died on a self-inflicted wound and is documented instead:
the game rewrites `pfx/drive_c/users/steamuser/AppData/Local/Teardown/options.xml` on
every exit, and when its D3D12 adapter probe fails (memory pressure: "Failed to found
any suitable GPU adapter" in the game's own log.txt) it saves `gfxapi=0`; every later
launch then runs the OpenGL path on the system Mesa, where `VK_DRIVER_FILES` does not
apply, renders nothing and burns the run in a C0000005 storm while the proton log still
shows a healthy vkd3d init.  Eight series rounds measured a crashed GL session.  The
values were restored to 1 (Teardown then rendered 3817 RD files in 90 s on p84) and the
trap is written up in `scripts/run-game.sh`; a Teardown series would need the file
rewritten between rounds, which the harness does not support, so the RE4 series stands
as the in-game evidence.

MR consequence: 0066 and 0071 enter the queue priced on their synthetic vehicles only
(0066 returns 26.5% of the +40.6% gpu_ns penalty of a one-pixel depth-clear area; 0071
-2.8% gpu_ns / -3.3% cpu_ns at RP_AREA=1, 5 of 5 paired rounds) plus the dumps' proof
that LRZ traffic is live in real games, and with no in-game effect claim.

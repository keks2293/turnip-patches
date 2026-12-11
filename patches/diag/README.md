# Diagnostic patches

Nothing in this directory ships. Every file here exists for one of two jobs: prove a
hypothesis before a numbered patch is written, or price a mechanism inside a driver
that must not change its default behaviour. The conclusion each one produced lives in
`docs/analysis.md` or `docs/a740-code-audit-2026-12-01.md`, and that is where the cell
below points - the patch file is the reproduction, not the record.

Apply them on top of the release set (`patches/*.patch`, Mesa `27.0.0-devel` @
`adb5358d556`) unless the file's own header names another base commit. The order rule is
the same as for the release set: sorted file name. Never add one to a release tree, and
never add one to `patches/RELEASE-STACK.txt`.

Three namespaces:

| Prefix | What it is |
|---|---|
| `exp-N-` | hypothesis probe, run before the numbered patch it led to. `exp-12` was retired 18.11, its files are gone (history `39e103d`), the verdict is `analysis.md` §21.9 |
| `00NN-` | instrumented build: a `TU_DEBUG` knob, an arm guard, or a print. The number is its own series - it does not collide with the release numbers, and a diagnostic number can be reused (two files named `0028-`, two named `0029-`, two named `0031-`) because no ordering depends on it |
| `nv12-ab-` | the two reverts that build the three-ICD NV12 kit - `docs/re4-nv12-ab-kit.md` |

## `exp-N` - hypothesis probes

| File | What it isolates | Verdict, and where |
|---|---|---|
| `exp-1-ubwc-all-formats-compatible-a7xx-gen2.patch` | whether gen2 may reinterpret UBWC on a format change at all (the `MUTABLEEN` bit) | no: reading through the `R32_UINT` view falls apart, `H` memreq `0x100000 -> 0x102000` - `analysis.md` §9 |
| `exp-2-force-is-mutable.patch` | is `MUTABLEEN` itself what breaks, or something switched on with it | `MUTABLEEN` itself: same format pair, `T-tr` `0/262144 -> 261120/262144` - §21.4 |
| `exp-3-no-sparse-create-refusal.patch` | whether the 0004 create refusal is what makes the 12_0 game print "GPU does not meet the minimum requirements" | run on the game - §9 |
| `exp-4-force-wzyx-when-mutable.patch` | roll the `fd6_format_table.c:396` hack out to the mutable branch: keep `WZYX` when `is_mutable` | the `MUTABLEEN` corruption lies entirely in the swap: `T-tr` `261120/262144 -> 0/262144`, `S-tr` `16384/16384 -> 0/16384` - §21.2 |
| `exp-5-ubwc-on-without-mutableen.patch` | UBWC on for an incompatible list with `MUTABLEEN` cleared - is the bit harmful, or is the capability missing | the capability is missing: `H d1'` gives the same garbage byte for byte as with the bit - §21.2 |
| `exp-6-cross-order-list-tiled-ubwc.patch` | keep tiled+UBWC for a cross-order list `{BGRA8, RGBA8}` (probe S3) | mechanically yes, semantically no (the view's channel order is ignored) plus a sparse query/create desync -> rollback - §16 |
| `exp-7-nv12-keep-tiling.patch` | NV12 + MUTABLE: keep the tiles, drop only UBWC | yes, became `patches/0009-turnip-nv12-mutable-keep-tiling.patch` - §18 |
| `exp-8-sfloat-int-ubwc-compat.patch` | `_SFLOAT` members inside the integer UBWC compat classes | yes by the gate, 5 TYPELESS classes gain UBWC; became 0012 - §20.5 |
| `exp-9-single-channel-swap-vacuous.patch` | a single-channel format has no channel order, so it must not push a list to linear | yes, exactly 2 classes of 72 gain tiling; the `R32_UINT` view swaps bytes 0 and 2 (`261120/262144` disagree with linear); became 0010 - §21.3 |
| `exp-10-is-mutable-without-ubwc.patch` | `is_mutable` alone, without UBWC and without sparse | rejection confirmed: the `R32_UINT` view is unchanged byte for byte while the BGRA8 side breaks `261119/262144` - §21.4 |
| `exp-11-ubwc-compat-r16-and-10bit.patch` | rows for `R16_*` and `R10G10B10A2_*` in `fd6_ubwc_compat_mode()`, which the stock table has none of | yes, a table gap and not over-caution (the CEIL probe shows a ceiling the gate lifts); became 0011 - §21.6 |
| `exp-13-i2b-ccu-clean-env-bundle.patch` | one env knob per hypothesis around the r2d readback (`TU_I2B_*`, `TU_B2I_*`) | the defect is producer-side: `b2i` leaves its writes in the CCU, and the clean and the WFI are each necessary - §21.11 |
| `exp-13b-b2i-ccu-clean-candidate.patch` | the same fix in the native `flush_bits` + `tu_emit_cache_flush` idiom | 91/91 EXACT; this is the shape 0013 ships - §21.11 |
| `exp-14-image-inventory.patch` | `TU_IMG_INV=1`, one line per created image: format, extent, flags, tile, UBWC, mutable, size, list | 4062 of 7977 MiB sampled (50.9%) are `MUT listn=0` in linear - the input to 0014; `scripts/fmt-list-gate-check.py --no-list` turns the log into the per-class table - §21.12 |
| `exp-15-b2i-sync-env-bundle.patch` | 16 forms of the post-`b2i` cache operation (`TU_B2I_SYNC=0..15`) | mode 7 wins: `flush_bits |= CCU_CLEAN_COLOR \| WAIT_FOR_IDLE`, nothing executed at the copy, 94/94 EXACT over 3 repeats -> 0013 - §21.11 |

## `00NN` - instrumented builds

| File | What it measures | Where the answer is |
|---|---|---|
| `0027-wfi-census.patch` | `TU_DEBUG=wfi_census`: every WFI/slice-fence request with its call site, and every emitted `CP_WAIT_FOR_IDLE` / `WAIT_FOR_BR` / `SUBPASS_FENCE`. Tags 13 of 35 sites by hand, which is why the tile-end waits read `site=unknown` here | superseded by `0028-wfi-site-census.patch` for attribution; used by `scripts/rp-flush-census.sh` as the difference between a 1-cycle and a 6-cycle run - `results/rp-lrz-flip-packet-census.log` §3, audit 12.15 |
| `0028-wfi-site-census.patch` | the same census with the site tagged from the macro's expansion point, plus the render-mode marker | attributes the 16 per-tile waits to `tu_cmd_buffer.cc:3911` in `tu6_render_tile()` - `results/rp-tile-end-wfi.log`, audit 12.19 |
| `0028-gmem-alloc-census.patch` | `TU_DEBUG=gmem_alloc_census`: per-allocation `cpp`/`align`/`nblocks` and the resulting `gmem_pixels` | `docs/a740-architecture-audit.md` |
| `0029-architecture-audit.patch` | `TU_DEBUG=arch_audit`: the render-mode verdict and its reason string, GMEM/FDM/VSC geometry, the bandwidth estimate, per-attachment cpp/sample/load/store. Needs `0028-gmem-alloc-census.patch` first | `docs/a740-architecture-audit.md`, `scripts/run-architecture-audit.sh` |
| `0029-tile-end-wfi-cost-probe.patch` | `TU_DEBUG=nowait_tile_end`: guards the single tile-end `tu_cs_emit_wfi()` so one `.so` measures that one line | chain **-8.36%** at 1600x900, **-17.99%** at 2560x1440, SYSMEM control +312 ns - `results/rp-tile-end-wfi.log`, audit 12.19. Became candidate 0061 |
| `0030-tile-end-wfi-arms.patch` | three arms in one build for the same line: shipped WFI, `CP_WAIT_MEM_WRITES`, no wait | `-8.78%` and `-9.01%`, the two candidate arms 1303 ns apart on a 1.4-1.6 us floor - a weaker wait is indistinguishable from none because it does not order GMEM (`adreno_pm4.xml:463`); only waiting less often is left - `results/rp-tile-end-wait-arms.log`, audit 12.20 |
| `0031-remaining-wfi-cost-probe.patch` | the 11 waits that survive 0061, behind one flag: 4 flush waits, 2 sysmem resolve waits, 2 binning-pass waits, 2 `tu_init_hw()`, 1 timestamp | the rest of the category priced at **-0.45% / -0.05%** (packets 11 -> 3 WFI), which closes it - `results/rp-wfi-rest.log`, audit 12.27 |
| `0031-submit-failure-diag.patch` | `TU_DEBUG=submit`, `TU_DBG_NO_VM_BIND`, `FD_DBG_SUBMIT` over the Vulkan and DRM submit paths, no semantic change | the nine mixed-version faults - audit 12.21, `scripts/gpu-concurrency-matrix.sh` |
| `0032-no-generic-clear-diag.patch` | `no_<prop>` in `TU_FORCE_PROPS`, so the generic-clear path can be switched off at run time | the 0026 non-generic GMEM clear A/B only; the knob itself later became part of the autotune-modifier spelling - `results/rp-autotune-flags.log` |
| `0033-cb-print.patch` | one line per render pass under `TU_DEBUG=perf` saying which check took concurrent binning away, with the tile count and the binning verdict | shows the only reason these passes get CB is "globally disabled" - `results/rp-concurrent-binning.log`, audit 12.31 |
| `0034-prologue-arms.patch` | arms that remove one piece of the `tu_init_hw()` prologue at a time (`noprol_inv`, `noprol_wfi1`, `noprol_wfi2`, `noprol_sp`, the AMBLE setups) | **5254 ns of GPU per empty command buffer**, of which the four AMBLE setups 1999 - but the 1.9-2.0 us attributed to them is a wait for the binning thread, not the price of programming a register, see `0035-amble-hoist-probe-arms.patch` - `results/rp-many-cb-prologue.log`, audit 12.33 |
| `0035-amble-hoist-probe-arms.patch` | on top of candidate `0065`: `probe_no_head`, `probe_no_both`, `probe_no_mask`, and two arms that program the BV bank one thread at a time (`probe_mask_threads`, `probe_block_threads`) | the hoist removes 126 `CP_SET_AMBLE` and 61 `CP_THREAD_CONTROL` per 64-buffer submit and buys +1.98% (empty) / -1.16% (with a pass). Only `probe_no_both` moves the clock (-120 us), i.e. the cost is BR waiting for BV at the head of a chained buffer; programming the same bank per thread recovers 2.9% of it, and on five real renderpasses per submit the whole category is +0.1% - `results/rp-many-cb-amble-hoist.log` |
| `0036-bo-recycler-counts-and-bind-bench.patch` | counts how the one-slot suballoc recycler loses an object (`hit`, `too_small`, `rollover`, `slot_full_lost`, and the sum printed as `ceiling_of_wider_cache`), plus `bind_batch_bench()`, which binds 64 objects the driver never uses on the device's own VM_BIND queue in groups of N ops per ioctl, in two iova layouts, with or without `MSM_VM_BIND_FENCE_FD_OUT` (`BO_CENSUS_BATCH=1|scatter|nofence`) | the recycler's ceiling is **0 objects** on all three census workloads, so a bucketed free list would recover nothing; the array form of one map is worth **7 us of 25 us** at 16 KiB and the fence **3.8 us**, and the per-op cost is 13.7 us + 0.98 us per page - `results/bo-cache-census.log` sec. 5 and 6 |
| `0037-draw-state-dup-arms.patch` | `TU_DEBUG=draw_state_dup` emits the render pass boundary's full 30-group draw-state reload a second time at the first draw; `TU_DEBUG=draw_state_dup_pair` adds the `DISABLE_ALL_GROUPS` that a real boundary starts with | pair costs **103 ns per boundary** (CI [+49, +137]) on the 16-identity frame, nothing resolvable on the others: PS-2 closed. The pair arm also breaks `dEQP-VK.multiview.input_attachments.no_queries.1_2_4_8`, which is how the record found that the reload is 30 of 32 groups on purpose. `results/draw-state-reload-price.log` |
| `0038-gpl-link-io-census.patch` | `TU_DEBUG=link_io_census` prints one line per graphics pipeline create: the GPL state bits, the create flags (LIBRARY 0x800, LINK_TIME_OPTIMIZATION 0x400, RETAIN 0x800000), the library count, whether NIR was compiled or library binaries were reused, and the vertex output slots against the fragment's fetched varyings. `TU_LINKIO_LOG=<path>` writes to a file, because deqp-vk forks each case and drops the driver's stderr | RE4 under vkd3d-proton: 831 creates, **807 complete pipelines, 24 library creates (all with RETAIN, none with LTO), 0 creates linking libraries**, and `vs_out - fs_bary` is exactly **1** on every pair - `gl_Position`, i.e. the cross-stage pass leaves nothing. Idea A closed for this client; `results/gpl-link-census.log`, audit IR-2 |
| `0040-rp-chain-and-samples-census.patch` | two knobs, no decision changed. `TU_DEBUG=rp_boundary_census` pairs each render pass with the one the same command buffer recorded before it and counts what sits at that boundary: whether the new pass loads what the previous one stored of the same image, layer, level and aspect, whether anything (dispatch, clear, copy, blit, resolve) wrote it in between, and how many passes one command buffer holds. `TU_DEBUG=samples_prior` runs the render-mode model three times per decision - measured `mean_samples`, `pixels * drawcall_count`, and the sum over the pass' draws of their scissor clipped to the render area - and counts the disagreement, which mode each answer takes, the licensed share, and the histogram of measured/estimate | Boundary half: instrument ready, client round not run (the games drive is unmounted, and the census needs a client); the decision rule per field is in `results/rp-chain-census-0040.log`. Samples half: run on the bench, and it closed a candidate - at 1/16 coverage the naive estimate flips 13/13 decisions toward GMEM where the counter says SYSMEM, and that flip measures +108.1% gpu, while the scissor-sum estimate matches the counter in 10/10 sampled decisions of every cell: `results/rp-coverage-static-prior.log`. Tree `trees/diag-0040-rpcensus` @ `fcc63f8b19e`, built as `out/diag-0040-rpcensus` |

## `nv12-ab-` - the three-ICD kit

| File | What it builds | Note |
|---|---|---|
| `nv12-ab-0009-revert.patch` | the pre-0009 fallback: NV12 + MUTABLE loses UBWC and the tiles | one of the three ICDs in `out/nv12-ab/{tiled,fallback,linear}/` |
| `nv12-ab-0009-revert-linear-gate.patch` | the same linear NV12 plus a bypass of the 0004 sparse gate, so the create path itself can be isolated | built from the pre-drop `1b007224a0a`; the two 100 s RE4 rounds that used these ICDs showed no reproducible FPS difference, which is why 0009 was dropped on 30.11 - and why its restore gate was written to need no game (`tests/a740-nv12-bench.c`, `results/nv12-0009-ab.log`) |

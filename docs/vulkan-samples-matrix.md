# Vulkan-Samples matrix over the five MR branches

All 115 working samples of Khronos Vulkan-Samples (main `6a38c1d909a2`)
were run headless against `d050e9730a0` and the five MR branches
(47703, 47704, 47705, 47707, 47708). The goal is an independent check on a
real Vulkan client next to the synthetic probes and gpu-ratemeter: no crash,
no leak-marker change, no pixel change.

Raw logs/screenshots (463 MB) stay outside git in
`/var/home/armada/opencode/results/vksamples/`; the TSV summaries and the
sample list are in `results/vksamples/`.

## How the samples were run

- Checkout `/var/home/armada/opencode/vulkan-samples` (tarball, assets and
  submodules fetched separately), built with
  `container/vksamples.Containerfile`; binary and `liboctomap.so` /
  `libdynamicEDT3d.so` live in `/var/home/armada/opencode/out/vksamples/`.
- Run from the Vulkan-Samples checkout directory (the framework opens
  `assets/fonts/Roboto-Regular.ttf` relative to cwd) with
  `LD_LIBRARY_PATH=/var/home/armada/opencode/out/vksamples`.
- Command per sample:
  `vulkan_samples sample <name> --benchmark --stop-after-frame 40 --hideui
  --headless-surface --screenshot 25 --screenshot-output <arm>/<name>`
  under `VK_DRIVER_FILES=<arm>/freedreno_icd.hostout.json`.
- `--benchmark` fixes the simulation step at 60 fps and renders every frame.
  The 25th-frame screenshot is 1280x720 and deterministic for normal samples.
- Every sample gets a fresh `TMPDIR` (`scripts/run-vksamples-arm.sh`):
  `pipeline_cache` and `hpp_pipeline_cache` write `pipeline_cache.data` /
  `cache.data` to the temp directory, and a stale cache from another arm
  makes a later arm fail with `std::bad_alloc`. With a clean `TMPDIR` all six
  arms pass 40 frames with the same screenshot `5be40bea7e7d...`.
- Four standalone samples (`hello_triangle`, `hello_triangle_1_3`,
  `hpp_hello_triangle`, `hpp_hello_triangle_1_3`) do not support
  `VK_EXT_headless_surface`; they were run in a Wayland window after applying
  `scripts/vksamples-wayland-standalone.patch` to the test build only (adds
  `VK_KHR_wayland_surface` next to the XCB instance extension; no driver
  change). All six arms: rc=0, 40 frames, ~21.7 fps (vsync bound).
- Arms were run strictly one at a time on the single GPU.

## Results

| check | base | 47703 | 47704 | 47705 | 47707 | 47708 |
|---|---|---|---|---|---|---|
| samples run | 115 | 115 | 115 | 115 | 115 | 115 |
| rc=0 in headless run | 111 | 111 | 111 | 111 | 111 | 111 |
| rc=139 (standalone, headless) | 4 | 4 | 4 | 4 | 4 | 4 |
| screenshots bit-identical to base | - | 80/80 | 80/80 | 80/80 | 80/80 | 80/80 |
| `Total device memory leaked: 0 bytes` matches base | - | yes | yes | yes | yes | yes |
| standalone Wayland rc=0, 40 frames | 4/4 | 4/4 | 4/4 | 4/4 | 4/4 | 4/4 |

Per-sample details:

- **80 samples with deterministic screenshots**: SHA-256 of the PNG is
  identical to base on every MR arm (bit-for-bit). This excludes
  `ray_queries`, counted in the 81 samples that produced a screenshot.
- **`ray_queries`**: rc=0 and 40 frames on all arms, no error/warning lines;
  the sample animates light with `high_resolution_clock`, so the image differs
  between two base runs too (RMSE ~0.30 base-vs-base vs ~0.21-0.23
  base-vs-MR), making a screenshot comparison meaningless.
- **`swapchain_recreation`**: rc=0, 40 frames, leak 0, same destruction
  counters (1 swapchain, old=0, pools 5/5); the screenshot hook produces no
  file for this sample on any arm.
- **`pipeline_cache` / `hpp_pipeline_cache`**: see the TMPDIR note above;
  `results/vksamples/retest-pipeline-cache.tsv` has the clean retest (all six
  arms rc=0, 40 frames, identical screenshot).
- **29 samples do not start already on base Turnip** (same rc and error text
  on every arm): ray-tracing samples, mesh shaders / `gshader_to_mshader`,
  ARM tensor/graph samples, `descriptor_heap`, `device_fault`,
  `dynamic_blending`, `dynamic_line_rasterization`,
  `fragment_shader_barycentric`, `shader_object`, `shader_debugprintf`,
  `shader_relaxed_extended_instruction`, `sparse_image`, `pipeline_binary`,
  `calibrated_timestamps`, `swapchain_present_timing`, OpenCL/OpenGL
  interop, `16bit_storage_input_output`, `postprocessing_with_vgf`.
- **`Total device memory leaked`** line appears in all headless framework
  runs except those that fail before device creation; all arms match base's
  leak-marker count per sample. Standalone samples do not print the leak line
  on exit.

No regression was found on any of the five MR branches. Not measured here:
dEQP/CTS, full `vk.pix`/`vk.prim` matrices, `vkd.*`, games, and the
standalone samples' pixels or leak line.

## Reproduce

```sh
# names list and arm runner
scripts/run-vksamples-mrs.sh          # base + 47703 47704 47705 47707 47708
python3 scripts/compare-vksamples.py 47703 47704 47705 47707 47708
scripts/run-vksamples-standalone.sh   # Wayland session, patched test build
```

The arm runner writes `results/vksamples/summary-<arm>.tsv`, logs and
screenshots under `results/vksamples/{logs,shots}/<arm>/`. Re-run the two
pipeline-cache samples separately if a stale `/tmp/pipeline_cache.data` or
`cache.data` was left by manual runs.

# gpu-ratemeter measurements

`gpu-ratemeter` (https://gitlab.freedesktop.org/mesa/gpu-ratemeter) is the
independent cross-driver measurement vehicle required by `AGENTS.md`: a
performance claim or MR price must not rest on this repo's synthetic benchmarks
(`tests/a740-*.c`, `scripts/run-bench.sh`, the rp-bench vehicle) alone. It
prices isolated microbenchmarks - pixel/prim throughput, image and buffer
bandwidth, submission latency, compute launch, dynamic state - and its numbers
are comparable across drivers and API layers. It does not replace the
shape-specific probes or the conformance gates.

## Build

The device has no compiler; build in podman like every other artifact
(`docs/build.md`). The source is upstream and cloned to tmpfs; the binary is a
measurement artifact and lives on the card.

```sh
git clone --depth 1 git@ssh.gitlab.freedesktop.org:mesa/gpu-ratemeter.git /tmp/opencode/gpu-ratemeter
podman build -t localhost/mesa-build-fedora44-ratemeter -f - container <<'EOF'
FROM localhost/mesa-build-fedora44-wsi-glslang
RUN dnf -y install \
        cmake pcre2-devel libpng-devel mesa-libEGL-devel \
        libshaderc-devel VulkanMemoryAllocator-devel \
        vulkan-loader-devel \
    && dnf clean all
EOF
mkdir -p /tmp/opencode/ratemeter-build out/ratemeter
podman run --rm \
    -v /tmp/opencode/gpu-ratemeter:/src:Z \
    -v /tmp/opencode/ratemeter-build:/out:Z \
    -v "$PWD/out/ratemeter":/hostout:Z \
    localhost/mesa-build-fedora44-ratemeter \
    bash -c 'meson setup /out/build /src && ninja -C /out/build -j2 && cp /out/build/gpu-ratemeter /hostout/'
```

Notes from the first build (2026-12-22, upstream `main`):

- The dependency names in Fedora 44 are not the upstream ones: `shaderc` is
  `libshaderc-devel`, and `vulkan.pc` comes from `vulkan-loader-devel`, not
  `vulkan-headers` (meson fails with `Dependency "vulkan" not found` without
  it).
- The binary links only `libvulkan.so.1` and `libEGL.so.1` beyond libc, both
  present on the device, so it runs natively on the host - no container needed
  at run time.
- Record the upstream commit beside the results: the clone is shallow,
  `git -C /tmp/opencode/gpu-ratemeter rev-parse HEAD`. The 2026-12-22 build is
  upstream `main` at `af00e6353bdd74468da468883c40c2e952f96780`.

## Run

`scripts/run-ratemeter-ab.sh` alternates the arms of an A/B with the GPU clock
pinned (`scripts/gpu-clock-pin.sh on`, paired `off` on exit) and a warmup round
discarded per test:

```sh
ARMS="base:out/mr-base 47704:out/mr47704" \
TESTS="pix prim imgbw bufbw latency cs_launch" ROUNDS=2 \
OUTDIR=results/raw/ratemeter/47704 \
  scripts/run-ratemeter-ab.sh
```

Each arm is a `scripts/build-candidate.sh` output directory
(`freedreno_icd.hostout.json` + `.so`). The driver is handed to the loader the
same way as every other bench (`VK_DRIVER_FILES`/`VK_ICD_FILENAMES`, the system
driver untouched). `-freq=680` is passed so `pix`/`prim` report per clock at
the pinned top frequency.

`scripts/ratemeter-ab-report.py <outdir>` turns the raw logs into a
per-test delta table; cells at or above `--threshold` percent are flagged.

## Subtest mapping

| concern | subtests |
|---|---|
| pixel/fragment throughput, format casts | `vk.pix` |
| primitive throughput, vertex fetch | `vk.prim` |
| image clear/copy/blit/resolve bandwidth, UBWC | `vk.imgbw` |
| buffer copy bandwidth | `vk.bufbw` |
| submission latency | `vk.latency` |
| compute launch, descriptor/pipeline bind cost | `vk.cs_launch` |
| dynamic state (vkd3d/proton shape) | `vkd.*`, `vkld.*` |

## Results

(added per measurement run; each row names the arms, the SHA pair, the pin
state and the raw log directory)
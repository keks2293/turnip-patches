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
driver untouched). `-freq=680` is passed so `pix`/`prim`/`imgbw` report per
clock at the pinned top frequency.

Per-test flags go through `EXTRA_ARGS` as `name=arg1+arg2` pairs; the names
must match the `TESTS` tokens. Two are required in practice on this board:

- `latency` needs `-spacing=64 -maxsize=64M` or it dies on option parsing.
- `imgbw` defaults to `exec_size=256M` and was OOM-killed on this 7.3 GiB
  card (2.6 GB VM at ~58% of the run). `-llc-size=16M -exec-size=64M` bounds
  it to ~190 s per run with no OOM; both arms must carry the same bound.

A test name may carry a subtest regex, as gpu-ratemeter itself takes it
(`api.test[.regex]`, anchored at the subtest name): `TESTS="imgbw.(copy|blit)"`
runs one family instead of all 8008 imgbw rows. Wrap alternations in
parentheses (`(clear|resolve)`, not `clear|resolve`) so the implicit `^`
anchor covers both branches.

`scripts/ratemeter-ab-report.py <outdir>` turns the raw logs into a per-test
delta table, one row per subtest family (median delta, spread, flagged count);
`--detail` prints every row. Cells at or above `--threshold` percent are
flagged; `n/a` cells are kept as holes rather than dropped, so columns stay
aligned.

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

### 2026-12-22: open-MR matrix (47703-47708)

Arms: `out/mr-base` (`d050e9730a0`) against each MR head; all five branches
rebased onto that one base. Clock pinned 220 -> 680 MHz for the whole matrix
(`gpu-clock-pin.sh`), `-freq=680`, 2 measured rounds per test with per-round
arm rotation, one discarded warmup round. gpu-ratemeter upstream `main` @
`af00e6353bdd`. Raw logs: `results/raw/ratemeter/<mr>/`.

Subset choice per MR (full `pix` is ~16 min/run and was not run on any arm;
`vkd.*`/clients/dEQP were not run either):

| MR | concern | ratemeter tests |
|---|---|---|
| 47703 CCU clean at CB end | per-batch overhead | `latency` `cs_launch` `bufbw` + `imgbw.clear` |
| 47704 GMEM store/clear hoists | clears, resolves | fast suite + `imgbw.(clear\|resolve)` |
| 47705 copy/blit hoists | copy, blit | fast suite + `imgbw.(copy\|blit)` |
| 47707 pipeline draw-state | host-side only | fast suite (no-GPU-regression check) |
| 47708 UBWC compat table | rgba16f/rgba32f map to compat classes now | fast suite + full bounded `imgbw` |

Results (median delta of the candidate arm vs base, per family; flagged =
rows past the +-5% band):

| MR | result | flagged rows | wall |
|---|---|---|---|
| 47703 | 0.0% medians on all four tests (2126 imgbw.clear rows included); the CCU-clean saving is per-command-buffer and these long subtests do not price it | 6 of 3559, 3 better / 3 worse | 23 min |
| 47704 | flat fast suite; **resolve family -1.0% median** over 2508 rows, clear families flat -2..0% | 98 of 4634 in imgbw, 57 better / 1 past +5% (best -13.2%) | 26 min |
| 47705 | flat everywhere: copy/blit families +0.0..+0.2% over 3374 rows; the batching saves host-side setup ratemeter does not time | 0 | 27 min |
| 47707 | flat, every row within +-2.0%; expected - command streams are byte-identical | 0 | 17 min |
| 47708 | full imgbw inside noise: family medians -0.3..0.0% over 8008 rows; the compat-table addition is coverage, not speed, on this part | 6 of 8008, 4 better / 2 worse | 36 min |

Caveats recorded with the numbers:

- Measured heads were the pre-message-edit tips (`99867b60b82`,
  `391095b8f07`, `7890e9b1504`, `c7ca7caf764`, `bdae1bd6c25`); the pushed
  tips (`6e0209d11f0`, `9f54c8d32cd`, `92078b14dda`, `b21cdaedc68`,
  `c82673aae24`) differ only in commit message (price and ratemeter
  paragraphs, no private-repo log paths), trees are identical.
- 47703's runner exited rc=2 because the script file was edited while it
  ran (bash reads scripts incrementally); it happened after the last round,
  all logs are complete.
- Not measured on any arm: full `vk.pix` (941 s/run) and `vk.prim` (173 s)
  matrices, `vkd.*` dynamic state, game clients, dEQP.
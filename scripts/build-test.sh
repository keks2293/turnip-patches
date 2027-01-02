#!/bin/bash
# Build the probes in the container (there is no compiler on the device).
set -euxo pipefail

dnf -y install gcc vulkan-headers vulkan-loader-devel

cd /work
gcc -O2 -Wall -o /out/rp6-vkd3d-sparse-test rp6-vkd3d-sparse-test.c -lvulkan
gcc -O2 -Wall -o /out/a740-copy-mutable-probe a740-copy-mutable-probe.c -lvulkan
# The 0064 gate: an image's own format is a view even when the app left it out
# of pViewFormats, so {base} U list must decide the layout.  Its shader comes
# from a740-format-list-base-spv.h (scripts/gen-format-list-base-spv.sh).
gcc -O2 -Wall -Wextra -Wno-unused-parameter -o /out/a740-format-list-base-probe a740-format-list-base-probe.c -lvulkan
# 0014 residual-risk probe: mutable no-list images read through a peer view of the
# same format-compatibility class (8-bit, 64-bit, BC1/BC7, 32-bit control).  Shaders
# from a740-nolist-cross-view-spv.h (scripts/gen-nolist-cross-view-spv.sh).
gcc -O2 -Wall -Wextra -Wno-unused-parameter -o /out/a740-nolist-cross-view-probe a740-nolist-cross-view-probe.c -lvulkan -lm
gcc -O2 -Wall -o /out/a740-staged-copy-batch a740-staged-copy-batch.c -lvulkan
gcc -O2 -Wall -o /out/a740-copy-buffer-regions-probe a740-copy-buffer-regions-probe.c -lvulkan
gcc -O2 -Wall -o /out/a740-buffer-image-regions-probe a740-buffer-image-regions-probe.c -lvulkan
gcc -O2 -Wall -o /out/a740-query-reset-probe a740-query-reset-probe.c -lvulkan
# What a query WAIT costs the CPU while the GPU is behind (0076): 1->64 us sleep between
# availability reads, wall vs getrusage(RUSAGE_THREAD) user time around the call.
gcc -O2 -Wall -Wextra -Wno-unused-parameter -o /out/a740-query-wait-spin-probe a740-query-wait-spin-probe.c -lvulkan
# The two legal binds to VK_NULL_HANDLE memory that killed the client: buffer unbind (0075) and
# image unbind (0077).  Exit 0 means both were accepted; the crash is rc=139 and the marks say
# which bind died.  Argument `ext` enables VK_EXT_device_address_binding_report, `noext` does not.
gcc -O2 -Wall -Wextra -o /out/a740-sparse-unbind-probe a740-sparse-unbind-probe.c -lvulkan
# What an image costs the CPU before a byte of it is used: create, GetImageMemoryRequirements2,
# GetDeviceImageMemoryRequirements and GetImageSubresourceLayout, per shape, on this thread's CPU
# clock.  This is the probe that closed the 0077 "image create is slow" idea: 135-550 ns a call.
gcc -O2 -Wall -Wextra -o /out/a740-image-alloc-cpu-probe a740-image-alloc-cpu-probe.c -lvulkan
gcc -O2 -Wall -o /out/a740-lrz-clear-probe a740-lrz-clear-probe.c -lvulkan
gcc -O2 -Wall -o /out/a740-image-copy-regions-probe a740-image-copy-regions-probe.c -lvulkan
gcc -O2 -Wall -o /out/a740-blit-regions-probe a740-blit-regions-probe.c -lvulkan
gcc -O2 -Wall -o /out/a740-gmem-store-layers-probe a740-gmem-store-layers-probe.c -lvulkan
# Does a dynamic render pass reuse the tile layout it solved for the same inputs (0080).
gcc -O2 -Wall -Wextra -Wno-unused-parameter -o /out/a740-dyn-tiling-memo-probe a740-dyn-tiling-memo-probe.c -lvulkan
# A draw into a layered attachment: dynamic (VkRenderingInfo::layerCount) against static
# (VkFramebuffer::layers), and draw against clear.  Closes the comparison the two-layer
# observation in docs/a740-driver-optimization-backlog.md asks for.
gcc -O2 -Wall -Wextra -Wno-unused-parameter -o /out/a740-twolayer-draw-probe a740-twolayer-draw-probe.c -lvulkan
gcc -O2 -Wall -o /out/a740-msaa-store-layers-probe a740-msaa-store-layers-probe.c -lvulkan
gcc -O2 -Wall -o /out/a740-msaa-store-bench a740-msaa-store-bench.c -lvulkan
# The MSRTSS price (backlog lead 1): record-only A/B of a dynamic pass against a
# VK_EXT_multisampled_render_to_single_sampled attachment.  Shaders from
# a740-msrtss-bench-{vert,frag}-spv.h (scripts/gen-msrtss-spv.sh).
gcc -O2 -Wall -Wextra -Wno-unused-parameter -o /out/a740-msrtss-bench a740-msrtss-bench.c -lvulkan
# The dynamic-inheritance RD-identity vehicle (backlog lead 2): secondary +
# VkCommandBufferInheritanceRenderingInfo vs without, compared by
# scripts/rd-dword-diff.sh.  Same spv headers as the MSRTSS bench.
gcc -O2 -Wall -Wextra -Wno-unused-parameter -o /out/a740-sec-inherit-bench a740-sec-inherit-bench.c -lvulkan
# What a multisample resolve costs, in a render pass and outside it (backlog P2).
# No shaders: every mode is clears plus the store/resolve traffic, so the delta
# between modes is traffic and not shader time.
gcc -O2 -Wall -Wextra -Wno-unused-parameter -o /out/a740-msaa-resolve-bench a740-msaa-resolve-bench.c -lvulkan
# Does an out-of-renderpass resolve average the samples, or read one per pixel (backlog P2).
gcc -O2 -Wall -Wextra -Wno-unused-parameter -o /out/a740-msaa-resolve-sample-probe a740-msaa-resolve-sample-probe.c -lvulkan
# What one graphics pipeline costs the CPU to create and to destroy, and how much of that is
# the GEM object the 0087 block builder allocates for bytes it copies out to host memory.
gcc -O2 -Wall -Wextra -Wno-unused-parameter -o /out/a740-pipe-create-probe a740-pipe-create-probe.c -lvulkan
# The per-command record-cost census (scripts/run-cmd-cost-ab.sh's vehicle).  CCB_SEC=1 records the
# kind into secondary command buffers and times only the vkCmdExecuteCommands row, which is where
# candidate 0091's hand-over runs.
gcc -O2 -Wall -Wextra -Wno-unused-parameter -o /out/a740-cmd-cost-bench a740-cmd-cost-bench.c -lvulkan
gcc -O2 -Wall -o /out/a740-cp-store-bench a740-cp-store-bench.c -lvulkan
gcc -O2 -Wall -o /out/a740-image-clear-ranges-probe a740-image-clear-ranges-probe.c -lvulkan
gcc -O2 -Wall -o /out/a740-depth-clear-mips-probe a740-depth-clear-mips-probe.c -lvulkan
gcc -O2 -Wall -o /out/a740-sparse-layout-gate-probe a740-sparse-layout-gate-probe.c -lvulkan
gcc -O2 -Wall -o /out/a740-lrz-tile-probe a740-lrz-tile-probe.c -lvulkan
# The UBWC compat-list clear-value gate (restored 0011/0012, 2026-12-19): a clear through
# both transfer and render-pass paths must land the exact format value on a format-list
# image that keeps UBWC metadata.
gcc -O2 -Wall -o /out/a740-ubwc-list-clearval-probe a740-ubwc-list-clearval-probe.c -lvulkan
gcc -O2 -Wall -o /out/a740-rp-bench a740-rp-bench.c -lvulkan
# A secondary command buffer begun with pInheritanceInfo = NULL: the spec allows
# it, and tu_BeginCommandBuffer reads the struct for every secondary behind an
# assert that NDEBUG removes (results/secondary-cb-autotune-p78.log sec. 5).  The
# handler names the module and symbol of the faulting pc, so the crash is
# attributed rather than assumed.
gcc -O2 -Wall -Wextra -Wno-unused-parameter -o /out/a740-sec-inherit-probe a740-sec-inherit-probe.c -lvulkan -ldl
# The per-command-buffer boundary bench (backlog "Per-frame work census" open item 2): N small
# command buffers per cycle, one render pass each, so the slope in N is the CB boundary cost and
# not the payload.  No shaders.
gcc -O2 -Wall -Wextra -Wno-unused-parameter -o /out/a740-many-cb-bench a740-many-cb-bench.c -lvulkan
# The store->load chain gate for the per-tile resolve wait (backlog 0055). Its shaders come
# from the -spv.h files next to it (scripts/gen-tile-resolve-spv.sh regenerates them), and
# two things about it are load-bearing: the readback needs an invalidate on this device, and
# the shaders need `precision highp int;` - see results/rp-tile-end-wait-arms.log section 2.
gcc -O2 -Wall -Wextra -Wno-unused-parameter -o /out/a740-tile-resolve-probe a740-tile-resolve-probe.c -lvulkan
# Whether anything can run inside an executing batch (backlog 0055's legality question, audit
# 12.19/12.20).  Needs no shaders: the long batch is generic clears, so what it measures is the
# scheduler, not a render pass.
gcc -O2 -Wall -Wextra -Wno-unused-parameter -o /out/a740-preempt-probe a740-preempt-probe.c -lvulkan
# The NV12 pricing bench for the 0009 revisit gate (patches/0009-*.patch header).  Its shaders
# come from the a740-nv12-*-spv.h files (scripts/gen-nv12-spv.sh regenerates them).
gcc -O2 -Wall -Wextra -Wno-unused-parameter -o /out/a740-nv12-bench a740-nv12-bench.c -lvulkan
# The record-path price of the multi-region / multi-range commands (backlog 9): seven
# families, each one vkCmd* call with N regions, timed without submit.  No shaders and
# no readback - the five *-regions-probe and a740-image-clear-ranges-probe check bytes.
gcc -O2 -Wall -Wextra -Wno-unused-parameter -o /out/a740-region-record-bench a740-region-record-bench.c -lvulkan
# Two probes for the safety review's confirmed-but-unprobed findings (2026-12-07).  Neither needs
# shaders: every operation is a pass clear, an attachment clear or a copy, so what lands in memory
# is exactly what the path under test wrote.
#   a740-clear-attach-route-probe - does vkCmdClearAttachments take the route the render pass
#     decided (0008's per-pass generic_clear), including in a secondary whose generic_clear is
#     read as false, and with a partial rectangle the gate was never validated with.
#   a740-b2i-ccu-clean-probe - does 0013's deferred CCU clean for vkCmdCopyBufferToImage reach a
#     later reader, in the legal shapes: same command buffer with a barrier, a secondary without
#     RENDER_PASS_CONTINUE, two command buffers in one submit, two submits, a group of four copies.
#     Read together with out/stock27, which has no 0013: that pair is the fix's correctness claim.
gcc -O2 -Wall -Wextra -Wno-unused-parameter -o /out/a740-clear-attach-route-probe a740-clear-attach-route-probe.c -lvulkan
gcc -O2 -Wall -Wextra -Wno-unused-parameter -o /out/a740-b2i-ccu-clean-probe a740-b2i-ccu-clean-probe.c -lvulkan
# Reads depth/stencil back after vkCmdEndRenderPass both with and without the dependency the
# reader needs. D32_LEGAL_ONLY=1 runs only the shapes that are a statement about the driver;
# the battery does that, and results/d32s8-attach-clear-probe.log is why.
gcc -O2 -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers \
    -o /out/a740-d32s8-attach-clear-probe a740-d32s8-attach-clear-probe.c -lvulkan
# The rm/nir-offset-wrap gate: 64 compute stores at uvec2[] indices 2^29+1024+k,
# where index*stride passes 2^32 and the wrapped targets (8192+8k) are inside
# the buffer. Shader from a740-offset-wrap-comp-spv.h (scripts/gen-offset-wrap-spv.sh).
gcc -O2 -Wall -Wextra -Wno-unused-parameter -o /out/a740-offset-wrap-probe a740-offset-wrap-probe.c -lvulkan
ls -l /out/rp6-vkd3d-sparse-test /out/a740-copy-mutable-probe \
      /out/a740-clear-attach-route-probe /out/a740-b2i-ccu-clean-probe \
      /out/a740-d32s8-attach-clear-probe \
      /out/a740-format-list-base-probe \
      /out/a740-staged-copy-batch /out/a740-copy-buffer-regions-probe \
      /out/a740-buffer-image-regions-probe /out/a740-query-reset-probe \
      /out/a740-lrz-clear-probe /out/a740-image-copy-regions-probe \
      /out/a740-blit-regions-probe /out/a740-gmem-store-layers-probe \
      /out/a740-msaa-store-layers-probe /out/a740-msaa-store-bench \
      /out/a740-cp-store-bench \
      /out/a740-image-clear-ranges-probe \
      /out/a740-depth-clear-mips-probe /out/a740-sparse-layout-gate-probe \
      /out/a740-lrz-tile-probe /out/a740-rp-bench /out/a740-tile-resolve-probe \
      /out/a740-ubwc-list-clearval-probe \
      /out/a740-offset-wrap-probe \
      /out/a740-many-cb-bench /out/a740-preempt-probe /out/a740-nv12-bench \
      /out/a740-region-record-bench /out/a740-msrtss-bench /out/a740-sec-inherit-bench

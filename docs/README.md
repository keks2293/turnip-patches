# Documentation

Two kinds of file live here. A **live** document describes something that is still true of
the driver or tells you how to do something; it is updated when the facts change. An
**archived** document is a dated record: it says what was measured or planned on a given
day, it is not updated, and the reason it is archived is named in
[`archive/README.md`](archive/README.md).

Where to start: with what a claim rests on, go to
[`measurements.md`](measurements.md) (one line per measurement, with the number and the log);
with what a patch does and what it depends on, go to
[`../patches/INDEX.md`](../patches/INDEX.md); with how a driver gets published, go to
[`release.md`](release.md).

## Live

| document | what it is |
|---|---|
| `measurements.md` | the index of every measurement: the rule that makes a number mean something, then one row per finding with its headline number and a pointer to the section and the log |
| `build.md` | building and running on the device: why caches go in `/tmp`, which container image links, how a driver is handed to the loader, the ninja/PHONY build-that-did-not-happen, probes, games |
| `android-device-ab.md` | how to change a `TU_DEBUG` flag inside a running Android app (`debug.mesa.tu.debug`), what has been verified about that path - key, imports, SELinux, the silent-typo trap, the `startup` mask that proves arrival - and what an on-device A/B still cannot prove |
| `android-kgsl-patch-survey.md` | the DroidDeck and Banners-Turnip Android/KGSL patch sets checked against the pin: what is already upstream, what is Linux-only or A8xx-only, and the one open Android candidate (`u_gralloc` UBWC detection) |
| `android-banners-line.md` | the Android line after p80: Mesa `cad5ef5` plus Banners-Turnip's Standard and AIO recipes, re-derived; what an A740 gets, what was excluded and why, and the gates that have not run |
| `mesa-fork-branches.md` | how to spread these patches over the `rusmitkov/mesa` fork: one topic branch per reviewable series, one build branch per Android leg, Mesa's MR/rebase/AI-disclosure rules, and the MIT-vs-GPL-3.0 gate that decides which branches may be sent upstream |
| `release.md` | how a release is made here - the tree that must be built, the hashes to record, the gates before publishing - and the provenance of every release since p14 |
| `analysis.md` | the founding analysis, in numbered sections: why DX12 games did not reach feature level 12_0, the `sparseResidencyImage2D` gate, why `MUTABLEEN` does not work on gen2, the format-list rule. The format/UBWC/sparse patch headers cite it by section |
| `a740-code-audit-2026-12-01.md` | the audit of current Turnip: candidate sites by subsystem (sections 1-11, each labelled verified / hypothesis / dismissed) and the many-tile measurements (section 12.x). Cited elsewhere as "audit N.NN" |
| `a740-driver-optimization-backlog.md` | the open levers, ordered, each with the gate it needs and the evidence label `[measured]` / `[code]` / `[hypothesis]`; a measurement moves an item out of here |
| `a740-mesh-shaders.md` | why task/mesh shaders are off the table for this chip: Turnip does not expose `VK_EXT_mesh_shader`, Qualcomm's own 1.3 driver does not either, and the MESH block in silicon has no open programmable interface; the `rm/tu-mesh-shaders` branch was dropped |
| `bugs-found.md` | driver defects found on the way, each with the reproduction that shows it |
| `a740-architecture-audit.md` | whether Turnip's hardware-sensitive decisions are justified for this specific GPU: render mode, GMEM/FDM geometry, the bandwidth model. Instrumented by `TU_DEBUG=arch_audit` |
| `a740-small-rp-autotune.md` | whether the small-command-buffer signal can be captured by the autotuner controls that already exist; the input to 0059/0060 |
| `a740-cts-bench-validation.md` | the targeted CTS and deterministic benchmark gate used for the 0015-0026 stack: artifacts, case lists, how to re-run |
| `a740-packet-count-evidence.md` | packet-level confirmation for 0020/0022/0024 from RD dumps, and the limit of the method: packet accounting is not a performance number |
| `a740-flush-copy-audit.md` | the flush/copy/blit audit: which attractive-looking flush eliminations are load-bearing for real hardware reasons, and the one that is not |
| `a7xx-gen-props.md` | `fd_dev_info.props` by a7xx sub-generation - which property means what, and which ones an A740 can reach at all |
| `fdperf-a7xx.md` | per-block GPU counters on a7xx (needs root): composition, clock domains, the counter budget fdperf silently ignores, and the RE4 steady-state run |
| `re4-nv12-ab-kit.md` | the three-ICD NV12 kit (tiled / fallback / linear), how to rebuild it and what its rounds showed |
| `armada-os-root.md` | root access on this test host, for the root-only steps (preemption parameter, performance counters) |

## Archived

[`archive/`](archive/) holds the dated records: the original short analysis that grew into
`analysis.md`, the 19.11 findings log, the Mesa 27.0-devel rebase of the 0001-0012 stack,
the 18.11 checklist of candidates to check, and the 29.11 plan that the backlog replaced.
They are kept because a number in a patch header or a log points back at them, and a record
that is edited after the fact is not a record.

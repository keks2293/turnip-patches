#!/usr/bin/env python3
"""Curate the a740-rp-bench runs into results/rp-bench-vehicle.log.

The raw per-cycle logs live in results/raw/ and are not committed (see
.gitignore); this writes the summary that is.  Regenerate after adding runs:

    python3 scripts/curate-rp-bench-log.py > results/rp-bench-vehicle.log

Only medians over the cycles of a run, run counts and repetition spreads are
reported; no single cycle is quoted and nothing here is a statement about FPS
(docs/a740-packet-count-evidence.md).
"""

import collections
import os
import re
import statistics
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RAW = os.path.join(REPO, "results", "raw", "rp-bench")
VEH = os.path.join(RAW, "vehicle-check")
AB = os.path.join(RAW, "0052-vs-base")

# Two stable GPU-time modes were observed for this workload; the split below is
# the gap in the measured distribution, not a threshold invented to make the
# numbers look tidy (fast cluster 688-838 us, slow cluster 1055-1067 us).
SLOW_NS = 900000

LONG = ["long200-r1.log", "long200-r2.log", "long200-r3.log"]
METRICS = ["record_ns", "sync_ns", "begin_ns", "end_ns", "bind_ns", "barrier_ns"]
PASSES = 5


def config_of(directory, name):
    stem = name[:-4]
    if directory == AB:
        who = stem.rsplit("-", 1)[1]
        return f"default ({who} in A/B)"
    for prefix, cfg in (
        ("gmem", "TU_AUTOTUNE_ALGO=prefer_gmem"),
        ("prefer_gmem", "TU_AUTOTUNE_ALGO=prefer_gmem"),
        ("sysmem", "TU_AUTOTUNE_ALGO=prefer_sysmem"),
        ("prefer_sysmem", "TU_AUTOTUNE_ALGO=prefer_sysmem"),
        ("profiled_imm", "TU_AUTOTUNE_ALGO=profiled_imm"),
        ("profiled", "TU_AUTOTUNE_ALGO=profiled"),
        ("nolrz", "TU_DEBUG=nolrz"),
        ("nobin", "TU_DEBUG=nobin"),
        ("long200", "default (200 cycles)"),
        ("long", "default (200 cycles)"),
        ("default", "default"),
    ):
        if stem.startswith(prefix):
            return cfg
    return f"unknown ({stem})"


def collect():
    """config -> list of (file, gpu_ns median), scanning every run we have."""
    runs = collections.defaultdict(list)
    for directory in (VEH, AB):
        if not os.path.isdir(directory):
            continue
        for name in sorted(os.listdir(directory)):
            if not name.endswith(".log"):
                continue
            text = open(os.path.join(directory, name), errors="replace").read()
            hit = re.search(r"^gpu_ns\s+median=(\d+)", text, re.M)
            if not hit:
                print(f"!! no gpu_ns median in {os.path.join(directory, name)}",
                      file=sys.stderr)
                continue
            runs[config_of(directory, name)].append((name, int(hit.group(1))))
    return runs


def median_of(path, metric):
    hit = re.search(rf"^{metric}\s+median=(\d+)",
                    open(path, errors="replace").read(), re.M)
    return int(hit.group(1)) if hit else None


def series(names, metric, directory):
    out = []
    for name in names:
        path = os.path.join(directory, name)
        if not os.path.exists(path):
            print(f"!! missing run {path}", file=sys.stderr)
            continue
        val = median_of(path, metric)
        if val is not None:
            out.append(val)
    return out


def single_call_max(names, metric):
    vals = []
    for name in names:
        path = os.path.join(VEH, name)
        if os.path.exists(path):
            vals += [int(x) for x in
                     re.findall(rf"max_{metric}_ns=(\d+)",
                                open(path, errors="replace").read())]
    return max(vals) if vals else None


def cycle_values(path):
    """The gpu_ns of every recorded cycle of a run, in order."""
    text = open(path, errors="replace").read()
    vals = []
    for line in re.findall(r"^cycle=.*$", text, re.M):
        hit = re.search(r"gpu_ns=(\d+)", line)
        if hit:
            vals.append(int(hit.group(1)))
    return vals


def tail_mean(path, n=12):
    """Mean of the last n cycles: what a run settles at, once any autotuner
    learning phase is over.  Whole-run medians hide a lock that happens in the
    first cycles, which is exactly what the profiled algorithms do."""
    vals = cycle_values(path)
    if not vals:
        return None
    tail = vals[-n:]
    return sum(tail) / len(tail)


def head_mean(path, n=4):
    vals = cycle_values(path)
    if not vals:
        return None
    head = vals[:n]
    return sum(head) / len(head)


def cluster(val):
    """The three settled levels seen on this workload: sysmem ~690 us, the
    default GMEM ~745 us, a GMEM run that lost ~790 us, and the slow mode
    above 1000 us (see section [1] for the distribution)."""
    if val is None:
        return "?"
    if val < 710000:
        return "sysmem"
    if val < 770000:
        return "GMEM/default"
    if val < 950000:
        return "GMEM, slow"
    return "slow mode"


ARM_METRICS = ("gpu_ns", "record_ns", "begin_ns", "end_ns")


def load_arm_runs():
    """Every log written by scripts/run-rp-bench-ab.sh since that script records
    the arm's environment.  The environment is the configuration, so a pair is
    one driver measured against itself; the probe revision is read from the log
    so two command-stream revisions can never be pooled."""
    runs = []
    for root, _, files in os.walk(RAW):
        # map/ and map-decisions/ are the crossover grid of scripts/rp-mode-map.sh.
        # Those runs are forced modes on a grid rather than a configuration history,
        # and they have their own report (scripts/rp-mode-map-report.py), so pooling
        # them here would only make both outputs harder to read.
        if os.path.relpath(root, RAW).split(os.sep)[0] in ("map", "map-decisions"):
            continue
        for name in sorted(files):
            if not name.endswith(".log"):
                continue
            path = os.path.join(root, name)
            text = open(path, errors="replace").read()
            hit = re.search(r"^arm_env=(.*)$", text, re.M)
            if not hit:
                continue
            cfg = hit.group(1).strip()
            if cfg in ("", "<none>"):
                cfg = "default"
            gpu = re.search(r"^gpu_ns\s+median=(\d+)", text, re.M)
            if not gpu:
                print(f"!! no gpu_ns median in {path}", file=sys.stderr)
                continue
            med = {}
            for m in ARM_METRICS:
                h = re.search(rf"^{m}\s+median=(\d+)", text, re.M)
                if h:
                    med[m] = int(h.group(1))
            rev = re.search(r"probe_rev=(\d+)", text)
            dom = re.search(r"^gpu_clock dominant_mhz=(\d+|\?)", text, re.M)
            top = re.search(r"top_mhz=(\d+)", text)
            dom_v = int(dom.group(1)) if dom and dom.group(1) != "?" else None
            top_v = int(top.group(1)) if top else None
            runs.append({
                "pair": os.path.relpath(root, RAW),
                "name": name,
                "cfg": cfg,
                "med": med,
                "rev": int(rev.group(1)) if rev else 1,
                # An arm is clean when the GPU spent most of the run at the
                # highest state the hardware offers.  Runs that did not are not
                # thrown away, they are counted separately, because "the clock was
                # down" is a fact about the measurement, not a reason to hide data.
                "clean": (dom_v is not None and top_v is not None
                          and dom_v == top_v),
                "dom": dom_v,
            })
    return runs


def stats_of(rs):
    """Arm statistics from a list of run dicts."""
    gpu = [r["med"]["gpu_ns"] for r in rs]
    clean = [r["med"]["gpu_ns"] for r in rs if r["clean"]]
    known = [r for r in rs if r["dom"] is not None]
    recs = [r["med"]["record_ns"] for r in rs if "record_ns" in r["med"]]
    return {
        "n": len(rs),
        "gpu": statistics.median(gpu),
        "spread": max(gpu) - min(gpu),
        "clean_n": len(clean),
        "clean_gpu": statistics.median(clean) if clean else None,
        "clean_spread": (max(clean) - min(clean)) if clean else None,
        "clock_known": len(known),
        "record": statistics.median(recs) if recs else None,
    }


def arms_by_config(runs):
    """pair/config -> arm statistics.  A pair is one ABBA series in which both
    arms use the same .so, so the only difference between arms is the
    environment."""
    by_pair = collections.defaultdict(lambda: collections.defaultdict(list))
    for r in runs:
        by_pair[r["pair"]][r["cfg"]].append(r)
    return {pair: {cfg: stats_of(rs) for cfg, rs in cfgs.items()}
            for pair, cfgs in by_pair.items()}


def arms_for_suffix(runs, suffix):
    """The same statistics pooled over every series whose name ends with suffix,
    because the interesting arms are spread over several runs of the same
    experiment (rev2/, rev2b/, rev2c/)."""
    sel = [r for r in runs if r["pair"].endswith(suffix)]
    by_cfg = collections.defaultdict(list)
    for r in sel:
        by_cfg[base_cfg(r["cfg"])].append(r)
    return {cfg: stats_of(rs) for cfg, rs in by_cfg.items()}


def arm_val(a):
    """The value to quote for an arm: the clock-clean subset when there is one,
    otherwise everything, with the basis named so the output cannot be misread."""
    if a["clean_n"]:
        return a["clean_gpu"], a["clean_spread"], a["clean_n"], "clock-clean"
    return a["gpu"], a["spread"], a["n"], "all runs"


def base_cfg(cfg):
    """The RP_LRZ_CASE value alone: the nolrz arms of the same case differ only in
    an extra environment variable."""
    return cfg.split(" ")[0]


def diag_decisions():
    """The bandwidth estimator prints every term of its decision when
    TU_AUTOTUNE_DEBUG_LOG_BANDWIDTH is compiled in (the out/autotune-log build).
    Return one entry per decision, in log order."""
    entries = []
    d = os.path.join(RAW, "diag")
    if not os.path.isdir(d):
        return entries
    for name in sorted(os.listdir(d)):
        if not name.endswith(".log"):
            continue
        text = open(os.path.join(d, name), errors="replace").read()
        for m in re.finditer(
                r"autotune-bw ([0-9a-f]{16}): (\d+) selecting (\w+)\n\s+(\S.*)",
                text):
            h, draws, mode, det = m.groups()
            terms = dict(kv.split("=", 1) for kv in det.split(", "))
            entries.append({
                "log": name,
                "hash": h,
                "draws": int(draws),
                "mode": mode,
                "mean_samples": int(terms["mean_samples"]),
                "sysmem_bw": int(terms["sysmem_bandwidth"]),
                "gmem_bw": int(terms["gmem_bandwidth"]),
                "sysmem_pp": int(terms["sysmem_bandwidth_per_pixel"]),
                "gmem_pp": int(terms["gmem_bandwidth_per_pixel"]),
                "draw_bw": float(terms["draw_bandwidth_per_sample"]),
            })
    return entries


def diag_forced():
    """The same diagnostic build, run with TU_AUTOTUNE_ALGO=prefer_gmem and
    prefer_sysmem: which renderpass hashes the early return takes over, and which
    it never sees (those are the ones below the five-draw threshold)."""
    out = []
    d = os.path.join(RAW, "diag")
    if not os.path.isdir(d):
        return out
    for name in sorted(os.listdir(d)):
        if not name.endswith(".log"):
            continue
        text = open(os.path.join(d, name), errors="replace").read()
        hits = sorted({(h, draws, mode) for h, draws, mode in re.findall(
            r"autotune ([0-9a-f]{16}): (\d+) draw calls, using (\w+) \(early\)",
            text)})
        if hits:
            out.append((name, hits))
    return out


def main():
    out = []
    add = out.append
    runs = collect()

    add("a740-rp-bench - the many-tile / many-renderpass vehicle: first measurements")
    add("=" * 78)
    add("2026-12-02.  Curated from results/raw/rp-bench/ by scripts/curate-rp-bench-log.py.")
    add("probe: tests/a740-rp-bench.c   A/B runner: scripts/run-rp-bench-ab.sh")
    add("driver: out/lrz-tile-flip  (base + 0051 + 0050 + 0052, .so sha256 fe95dd163ea1...)")
    add("A/B baseline: out/sparse-tiled-guard (base + 0051 + 0050, .so sha256 7712daee2bdb...)")
    add("")
    add("Shape (probe defaults): 1600x900, 8 draws per pass, 5 renderpasses per cycle -")
    add("depth-only without a fragment stage in the create, the same pass with an empty")
    add("fragment stage, a 4-MRT G-buffer with depth, a lighting pass with four")
    add("dynamic-offset binds, a tonemap pass - with sampled reads between the passes.")
    add("24 cycles per run unless stated otherwise.")
    add("")
    add("Metric definitions, because the denominators matter:")
    add("  record_ns  wall time vkBeginCommandBuffer .. vkEndCommandBuffer, record only")
    add("  sync_ns    vkQueueSubmit + vkQueueWaitIdle; an artefact of this probe draining")
    add("             the queue every cycle, not CPU time as a game would see it")
    add("  begin_ns   sum of vkCmdBeginRendering in one cycle (5 calls)")
    add("  end_ns     sum of vkCmdEndRendering in one cycle (5 calls)")
    add("  bind_ns    sum of vkCmdBindDescriptorSets (5 calls, 4 with a dynamic offset)")
    add("  barrier_ns sum of the layout transitions of the cycle's layout contract (14)")
    add("")

    add("[1] every run of probe_rev 1, by configuration and by GPU-time mode")
    add("")
    add("      probe_rev 1 is the original command stream.  Revision 2 tests depth in the")
    add("      shadow passes and no longer writes a read-only depth attachment, which moved")
    add("      GPU time; those runs are in [7] and are not pooled with this table.")
    add("")
    add(f"{'configuration':<34}{'runs':>5}{'median':>10}{'fast':>6}{'slow':>6}   gpu_ns medians")
    order = sorted(runs, key=lambda c: (statistics.median([v for _, v in runs[c]]), c))
    for cfg in order:
        vals = [v for _, v in runs[cfg]]
        slow = sum(1 for v in vals if v > SLOW_NS)
        listed = ", ".join(str(v) for _, v in sorted(runs[cfg], key=lambda x: x[1]))
        add(f"{cfg:<34}{len(vals):>5}{int(statistics.median(vals)):>10}"
            f"{len(vals) - slow:>6}{slow:>6}   {listed}")
    add("")
    add("      The distribution is bimodal and the gap between the clusters is a factor")
    add("      of 1.26, so the split above is not an arbitrary threshold: the fast")
    add("      cluster spans 688-838 us, the slow one 1055-1067 us, nothing in between.")
    add("      This section originally read that pattern as a driver property ('not a")
    add("      clock state, decided per process'). It is the GPU clock: the host holds")
    add("      the A740 between 220 MHz and 680 MHz under an ondemand governor, and a run")
    add("      of this probe is ~21 ms of GPU work inside a much longer process, so it")
    add("      inherits its clock instead of choosing one.  Measured in")
    add("      scripts/clock-attribution.py: 15 of 16 runs whose GPU spent most of the run")
    add("      at 680 MHz agree with each other to 2.1%, and the one run whose dominant")
    add("      state was 475 MHz is 1.41x their median, against a frequency ratio of")
    add("      680/475 = 1.43.  Every slow level above maps onto a state of that table")
    add("      (docs/a740-code-audit-2026-12-01.md 12.6).  Runs after this point carry a")
    add("      gpu_clock line and the tables say which subset was clock-clean.")
    add("")

    fast_default = [v for _, v in runs.get("default", []) if v <= SLOW_NS] + \
                   [v for _, v in runs.get("default (200 cycles)", []) if v <= SLOW_NS]
    ref = statistics.median(fast_default) if fast_default else 0
    sysmed = statistics.median([v for _, v in runs.get("TU_AUTOTUNE_ALGO=prefer_sysmem", [])])
    nolrz = statistics.median([v for _, v in runs.get("TU_DEBUG=nolrz", [])])

    add("[2] what the clusters say")
    add("")
    add(f"      - forced SYSMEM is {sysmed:.0f} ns against {ref:.0f} ns for the default fast")
    add(f"        mode: {(sysmed - ref) / ref * 100:.1f}% of GPU time, 4 of 4 runs in the tight cluster")
    add("        688-689k.  Every pass of this cycle resolves to memory anyway, because")
    add("        the next pass samples what the previous one wrote, so the GMEM resolve")
    add("        is paid without buying locality.  This is the one measured effect on the")
    add("        driver side and it is a decision-quality effect, not an instruction-count")
    add("        effect.")
    add(f"      - LRZ is active: with nolrz the cycle costs {nolrz:.0f} ns, i.e.")
    add(f"        {(nolrz - ref) / ref * 100:+.1f}%.  Bin is active too (nobin, one run, +9.2%).  A per-tile")
    add("        change measured on this workload is therefore measured inside a live")
    add("        LRZ path, not next to an unused one.")
    add("")

    add("[3] record-time cost, three repetitions of 200 cycles")
    add("")
    per = {m: series(LONG, m, VEH) for m in METRICS}
    rec_med = statistics.median(per["record_ns"]) if per["record_ns"] else 0
    add(f"{'metric':<12}" + "".join(f"{r[:-4]:>15}" for r in LONG) +
        f"{'median':>12}{'of record':>11}")
    for m in METRICS:
        vals = per[m]
        if not vals:
            continue
        med = statistics.median(vals)
        share = (f"{med / rec_med * 100:>9.1f}%"
                 if rec_med and m not in ("record_ns", "sync_ns") else "")
        add(f"{m:<12}" + "".join(f"{v:>15}" for v in vals) + f"{med:>12}{share:>11}")
    add("")
    if per.get("begin_ns") and per.get("end_ns") and rec_med:
        b = statistics.median(per["begin_ns"])
        e = statistics.median(per["end_ns"])
        shares = [
            (per["begin_ns"][i] + per["end_ns"][i]) / per["record_ns"][i] * 100
            for i in range(min(len(per["record_ns"]), len(per["begin_ns"]), len(per["end_ns"])))
            if per["record_ns"][i]
        ]
        add(f"      begin+end = {b + e} ns of {rec_med} ns record_ns = {(b + e) / rec_med * 100:.0f}% of record CPU;")
        add("      per repetition " + ", ".join(f"{s:.0f}%" for s in shares) +
            ".  The absolute numbers wander by")
        add("      a factor 1.7 between runs while the share does not move, so the share is")
        add(f"      the number to quote: {(b + e) / PASSES:.0f} ns of driver record work per renderpass")
        add("      boundary.  The GPU needs ~745 us for the same cycle, so on a GPU-bound")
    add("      shape this is free; it binds only where a game is CPU-limited on passes.")
    add("")
    add("      Tail, largest single call over the 200-cycle runs:")
    for m in ("begin", "end", "bind"):
        mx = single_call_max(LONG, m)
        if mx is None:
            continue
        med = statistics.median(per[f"{m}_ns"])
        add(f"        max {m + '_ns':<10}{mx:>9} ns   (median per call {med / PASSES:.0f} ns)")
    add("      No cycle exceeded 1 ms in begin or end.  RSS growth over 200 cycles was")
    add("      0 kB.  Flat RSS does not falsify PS-3: the per-tile readback it allocates")
    add("      is cached and freed, so growth was never the expected symptom.  What the")
    add("      0 kB does rule out is unbounded growth; PS-3's cost stays inside end_ns.")
    add("")

    add("[4] what is NOT measured here")
    add("")
    add("      PS-2 and PS-9 are about emitted bytes and need cffdump, which lived in the")
    add("      /tmp build tree and did not survive the reboot.  scripts/run-lrz-tile-census.sh")
    add("      takes PROBE and CFFDUMP from the environment, so it works again as soon as")
    add("      the tool is rebuilt; until then the packet census for this workload is open.")
    add("      PS-4, PS-8 and PS-10 are paths this workload does not execute (fast")
    add("      clear/blit, point sprites, MSRTSS input attachments).")
    add("")

    add("[5] 0052 (LRZ buffer flip once per tile loop) against its baseline")
    add("")
    if os.path.isdir(AB):
        rows = {}
        for who in ("baseline", "candidate"):
            files = sorted(f for f in os.listdir(AB) if f.endswith(f"-{who}.log"))
            rows[who] = {}
            for m in ("gpu_ns", "record_ns", "begin_ns", "end_ns", "bind_ns"):
                vals = series(files, m, AB)
                if vals:
                    rows[who][m] = (statistics.median(vals), max(vals) - min(vals))
        add("      scripts/run-rp-bench-ab.sh, ROUNDS=4 (ABBA), RP_CYCLES=24, medians of")
        add("      the per-run medians; '*' marks a delta larger than the widest")
        add("      same-driver spread, which is the only thing this may call a difference:")
        add("")
        add(f"{'metric':<12}{'baseline':>12}{'spread':>9}{'candidate':>12}{'spread':>9}{'delta':>10}{'%':>8}")
        for m in ("gpu_ns", "record_ns", "begin_ns", "end_ns", "bind_ns"):
            if m not in rows["baseline"] or m not in rows["candidate"]:
                continue
            (mb, sb), (mc, sc) = rows["baseline"][m], rows["candidate"][m]
            d = mc - mb
            mark = "*" if sb and sc and abs(d) > max(sb, sc) else " "
            add(f"{m:<12}{mb:>12.0f}{sb:>9.0f}{mc:>12.0f}{sc:>9.0f}{d:>+10.0f}{d / mb * 100:>+7.1f}% {mark}")
        add("")
        add("      Nothing is marked.  Note the candidate gpu_ns spread of ~313 us: one")
        add("      candidate run landed in the slow mode of [1]; that inflates the spread")
        add("      but cannot hide a difference, because the comparison is on medians and")
        add("      the baseline spread alone is 1.2 us.  Taken together with [2] (LRZ is")
        add("      active and worth 12%), this is a measurement rather than a missing one:")
        add("      emitting the flip once per tile loop instead of once per tile changes")
        add("      GPU time by less than 0.2%.  0052 stays a command-size improvement with")
        add("      no performance claim.")
    else:
        add(f"      (no A/B runs in {AB})")
    add("")
    add("")
    add("[6] who decides GMEM vs SYSMEM, and what each algorithm settles at")
    add("")
    add("      The default is not a measurement.  TU_AUTOTUNE_ALGO defaults to BANDWIDTH")
    add("      (algorithm::DEFAULT = BANDWIDTH, tu_autotune.cc:103), which is an analytic")
    add("      estimator (rp_history::bandwidth_algo::get_optimal_mode, :1025-1080).  Its")
    add("      only measured input is mean_samples_passed.  The two per-pixel terms come")
    add("      from the pass description (tu_render_pass_bandwidth_config(), tu_pass.cc:")
    add("      906-933): GMEM is charged the load and store bytes of each attachment and")
    add("      nothing else - no term for what GMEM is for, depth reuse - while the draw")
    add("      calls are charged to SYSMEM in full and to GMEM at one tenth, by constants")
    add("      the source itself calls randomly chosen (:1072-1074).")
    add("")
    add("      The tree does contain a measured objective, PROFILED and PROFILED_IMM")
    add("      (:1087-1210); it is not the default.  head = mean of the first 4 cycles")
    add("      (the learning phase), tail = mean of the last 12 (where it settled):")
    add("")
    tuning = []
    for cfg, label in (("TU_AUTOTUNE_ALGO=profiled_imm", "profiled_imm"),
                       ("TU_AUTOTUNE_ALGO=profiled", "profiled")):
        for name, _ in sorted(runs.get(cfg, [])):
            path = os.path.join(VEH, name)
            if not os.path.exists(path):
                continue
            cyc = cycle_values(path)
            if not cyc:
                continue
            tuning.append((label, name, len(cyc), head_mean(path), tail_mean(path)))
    add(f"      {'run':<24}{'cycles':>7}{'head':>10}{'tail':>10}   settled at")
    for label, name, ncyc, hd, tl in tuning:
        add(f"      {name[:-4]:<24}{ncyc:>7}{hd:>10.0f}{tl:>10.0f}   {cluster(tl)}")
    add("")
    sys_runs = runs.get("TU_AUTOTUNE_ALGO=prefer_sysmem", [])
    def_t = []
    for cfg in ("default", "default (200 cycles)", "default (baseline in A/B)",
                "default (candidate in A/B)"):
        def_t += [v for _, v in runs.get(cfg, [])]
    if sys_runs and def_t:
        sref = statistics.median([v for _, v in sys_runs])
        dref = statistics.median(def_t)
        imm = [tl for label, _, _, _, tl in tuning if label == "profiled_imm"]
        wrong = [t for t in imm if t and t >= 710000]
        add(f"      What that says, against the two reference levels of this workload")
        add(f"      ({sref:.0f} ns SYSMEM, {dref:.0f} ns the default GMEM):")
        add(f"      - BANDWIDTH, the default, settles at the GMEM level in all")
        add(f"        {len(def_t)} runs and never reaches the SYSMEM level.")
        add(f"      - PROFILED_IMM settles at the SYSMEM level in {len(imm) - len(wrong)} of {len(imm)} runs:")
        add("        its own timing finds the faster mode that the analytic model does not.")
        if wrong:
            add(f"        It settles on GMEM instead in {len(wrong)} of {len(imm)}, and the choice is permanent:")
            add(f"        the worst is {max(wrong):.0f} ns, +{(max(wrong) - sref) / sref * 100:.0f}% over the SYSMEM level, for the rest of")
            add("        the run.  profiled_algo::locked is set in the immediate branch after one")
            add("        sample of each mode (:1127) and is never reset anywhere in the file")
            add("        (it is read at :1109, written true at :1127 and :1190).")
        add("      - PROFILED pays for exploring.  Its head is above its tail in")
        prof = [(hd, tl) for label, _, _, hd, tl in tuning if label == "profiled"]
        learn = [(hd - tl) / tl * 100 for hd, tl in prof if hd and tl and hd > tl]
        if learn:
            add(f"        {len(learn)} of {len(prof)} runs, by up to {max(learn):.0f}% - that is the price of the")
            add("        sampling phase, paid in GPU time, not in CPU work.")
        slow_tails = [(name, tl) for label, name, _, _, tl in tuning
                      if label == "profiled" and tl and tl > SLOW_NS]
        for name, tl in slow_tails:
            add(f"        And {name[:-4]} never got there: its tail is still {tl:.0f} ns, the slow mode")
            add("        of [1].  With 24 cycles the probability has not converged, so the")
            add("        objective is right and the horizon is too short - which is the same")
            add("        trade the lock in PROFILED_IMM makes, in the other direction.")
        add("")
        add("      Both statements are about one synthetic shape at 1600x900, and the")
        add("      opposite shape (a pass chain whose attachments are never sampled, where")
        add("      GMEM should win) has not been measured.  So this section supports")
        add("      'the default estimator misprices GMEM here' and does not support a")
        add("      shipping rule yet.")
    add("")
    arm_runs = load_arm_runs()
    pairs = arms_by_config(arm_runs)
    if pairs:
        revs = sorted({r["rev"] for r in arm_runs})
        add("[7] environment-only pairs, same .so on both arms")
        add("")
        add("      Since scripts/run-rp-bench-ab.sh writes an arm_env= line into every log,")
        add("      a pair can compare steers instead of builds: both ICDs point at")
        add("      out/sparse-tiled-guard, so the only difference is the environment, and")
        add("      the arms still alternate ABBA.  These runs are probe_rev " +
            "/".join(str(r) for r in revs) + "; the")
        add("      tables above are probe_rev 1, and a number from one revision must not be")
        add("      compared with a number from the other (the depth state changed).")
        add("")
        for pair in sorted(pairs):
            cfgs = pairs[pair]
            add(f"      {pair}")
            for cfg in sorted(cfgs):
                a = cfgs[cfg]
                add(f"         {cfg:<34}{a['n']:>3} runs"
                    f"{a['gpu']:>11.0f} ns   spread {a['spread']:>7.0f} ns")
                if a["clock_known"] and a["clean_n"] == 0:
                    add(f"              no run of this arm was at the top clock state,")
                    add(f"              so the medians above carry the clock state with them")
                elif a["clock_known"] and a["clean_n"] < a["n"]:
                    add(f"              at the top clock state only: {a['clean_n']} of"
                        f" {a['n']} runs, {a['clean_gpu']:.0f} ns,"
                        f" spread {a['clean_spread']:.0f} ns")
                elif a["clock_known"]:
                    add(f"              all {a['n']} runs at the top clock state")
            if len(cfgs) == 2:
                (c1, a1), (c2, a2) = sorted(cfgs.items())
                v1, s1, n1, w1 = arm_val(a1)
                v2, s2, n2, w2 = arm_val(a2)
                floor = max(s1, s2)
                d = v2 - v1
                flag = "* larger" if abs(d) > floor else "  inside"
                add(f"         {flag} the noise floor of {floor:.0f} ns:")
                add(f"         {c2} is {d:+.0f} ns ({d / v1 * 100:+.1f}%) against {c1}")
                add(f"         ({w1} n={n1} vs {w2} n={n2})")
            add("")
        add("      '*' marks a delta larger than the widest spread inside either arm of")
        add("      that pair, which is the only thing this may call a difference.  Where an")
        add("      arm has runs whose GPU sat below its top frequency state (the devfreq")
        add("      governor, not the driver), the delta uses only the clock-clean runs.")
        add("")

    decs = diag_decisions()
    if decs:
        add("[8] the estimator's own arithmetic, from the diagnostic build")
        add("")
        add("      out/autotune-log is the same source with the three compile-time logging")
        add("      switches on (TU_AUTOTUNE_DEBUG_LOG_BASE/BANDWIDTH/PROFILED = 1); it is a")
        add("      build for reading decisions, not for timing.  Every line below is printed")
        add("      by bandwidth_algo::get_optimal_mode (tu_autotune.cc:1067-1079).")
        add("")
        by_hash = collections.defaultdict(list)
        for e in decs:
            by_hash[e["hash"]].append(e)
        add(f"      {'renderpass hash':<20}{'draws':>6}  decisions in log order")
        for h, rows in by_hash.items():
            seq = ".".join(r["mode"][:3] for r in rows)
            add(f"      {h:<20}{rows[0]['draws']:>6}  {seq}")
        add("")
        add("      Which means: of the five renderpasses per cycle only these three are")
        add("      decided at all.  The autotuner returns SYSMEM for renderpasses under five")
        add("      draw calls (ignore_small_rp, tu_autotune.cc:1863, \"Too few draws to tune\")")
        add("      and the lighting pass has four and the tonemap pass one.  Two of the three")
        add("      flip from SYSMEM to GMEM partway through the run, and the log says why:")
        add("      mean_samples is 0 for the first cycles, so the draw-call term is 0 and")
        add("      SYSMEM wins; once the ZPASS_DONE counter reports samples, SYSMEM is")
        add("      charged them in full while GMEM is charged a tenth.  For the hashes that")
        add("      flip:")
        add("")
        for h, rows in by_hash.items():
            if len({r["mode"] for r in rows}) < 2:
                continue
            first, after = rows[0], next(r for r in rows[1:] if r["mode"] != rows[0]["mode"])
            add(f"        {h}: {first['mode']} -> {after['mode']} when mean_samples")
            add(f"          went {first['mean_samples']} -> {after['mean_samples']}"
                f" (frame is {1600 * 900} pixels)")
            add(f"          sysmem_bw {first['sysmem_bw']:>9} -> {after['sysmem_bw']:>9}"
                f"   gmem_bw {first['gmem_bw']:>9} -> {after['gmem_bw']:>9}")
            add(f"          per-pixel: sysmem {first['sysmem_pp']} B, gmem {first['gmem_pp']}"
                f" B; draw bandwidth {first['draw_bw']:g} B/sample")
        add("")
        add("      mean_samples is samples_end - samples_start from a ZPASS_DONE sample")
        add("      counter for the whole renderpass (tu_autotune.cc:584-589), and here it")
        add("      lands on exactly one full frame.  So the estimator charges SYSMEM the")
        add("      bandwidth of one full-frame write per draw-call-average and divides the")
        add("      same term by ten for GMEM: the two hashes flip on that arithmetic alone.")
        forced = diag_forced()
        if forced:
            add("")
            add("      The same build under the two forced algorithms prints which hashes")
            add("      the early return takes over, and therefore which renderpasses an")
            add("      algorithm can move at all:")
            add("")
            for name, hits in forced:
                add(f"        {name}")
                for h, draws, mode in hits:
                    add(f"          {h}  {draws} draws -> {mode} (early return)")
            add("")
            add("        The passes that never appear are those with fewer than five draw")
            add("        calls: they return before any algorithm is consulted, in the default")
            add("        configuration and in the forced ones alike.  That is what makes the")
            add("        default-versus-prefer_gmem pair of [7] a comparison over exactly one")
            add("        renderpass rather than over a whole mode.")
        add("      Section [7] measures what the flip costs.")
        add("")


    lrz = {s: arms_for_suffix(arm_runs, s)
           for s in ("lrz-on-0-vs-1", "lrz-on-0-vs-2",
                     "lrz-off-0-vs-1", "lrz-off-0-vs-2")}
    lrz = {k: v for k, v in lrz.items() if v}
    if lrz.get("lrz-on-0-vs-1") and "RP_LRZ_CASE=0" in lrz["lrz-on-0-vs-1"]:
        add("[9] what one LRZ-hostile draw costs the rest of the frame")
        add("")
        add("      tu_lrz_invalidate() (tu_lrz.cc:87-93) drops the LRZ grid for the whole")
        add("      renderpass and also sets lrz_disable_for_next_rp, so the next pass starts")
        add("      without LRZ too.  RP_LRZ_CASE 1 makes the shadow pass write depth with")
        add("      ALWAYS (:1419), case 2 changes the compare direction mid-pass (:1462);")
        add("      Both were confirmed to fire once per cycle from TU_DEBUG=perf:")
        add("")
        add("        Disabling LRZ because 'Depth write + ALWAYS/NOT_EQUAL' at draw 1")
        add("        Disabling LRZ because 'Depth write + compare-op direction change' at draw 5")
        add("")
        add("      Arms pooled over every series of the same experiment (rev2, rev2b,")
        add("      rev2c); the quoted value is the clock-clean subset where one exists:")
        add("")
        add(f"      {'experiment':<18}{'case':<16}{'runs':>5}{'gpu_ns':>10}{'spread':>9}   basis")
        for p in sorted(lrz):
            for cfg in sorted(lrz[p]):
                a = lrz[p][cfg]
                g, s, n, basis = arm_val(a)
                add(f"      {p:<18}{cfg:<16}{n:>5}{g:>10.0f}{s:>9.0f}   {basis}")
        add("")
        add("      ALWAYS and GREATER also let through fragments that LESS would reject, so")
        add("      the raw difference is not an LRZ number.  Subtracting the same difference")
        add("      measured with LRZ already off (TU_DEBUG=nolrz) leaves the invalidation:")
        add("")
        for n_case in (1, 2):
            on, off = lrz.get(f"lrz-on-0-vs-{n_case}"), lrz.get(f"lrz-off-0-vs-{n_case}")
            if not on or not off:
                continue
            arms = [on.get("RP_LRZ_CASE=0"), on.get(f"RP_LRZ_CASE={n_case}"),
                    off.get("RP_LRZ_CASE=0"), off.get(f"RP_LRZ_CASE={n_case}")]
            if any(a is None for a in arms):
                continue
            v = [arm_val(a) for a in arms]
            d_on = v[1][0] - v[0][0]
            d_off = v[3][0] - v[2][0]
            attrib = d_on - d_off
            # Conservative bound: the worst case of a difference of differences,
            # from the observed same-arm spreads rather than from a variance
            # nobody measured.
            bound = sum(x[1] for x in v)
            verdict = ("a real effect" if abs(attrib) > bound
                       else "not separable from the spread of the arms")
            add(f"        case {n_case}: the hostile pass costs {d_on:+.0f} ns with LRZ live and")
            add(f"          {d_off:+.0f} ns with LRZ already off, so what the invalidation adds")
            add(f"          on top of the extra depth rejection is {attrib:+.0f} ns; the four")
            add(f"          arms' spreads add up to {bound:.0f} ns, so it is {verdict}.")
        add("")

    add("One GPU workload at a time: none of the above ran alongside CTS, a game, or a")
    add("second instance of the runner.")

    print("\n".join(out))


if __name__ == "__main__":
    main()

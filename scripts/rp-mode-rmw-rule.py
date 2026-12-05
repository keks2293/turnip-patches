#!/usr/bin/env python3
"""Ask whether the render-mode estimator's 10x discount of draw traffic should be keyed
on read-modify-write, and price the answer.

The shipped model (src/freedreno/vulkan/tu_autotune.cc, bandwidth_algo::get_optimal_mode)
charges the draw-call traffic to SYSMEM whole and to GMEM at one tenth:

    sysmem = sysmem_pp * pixels + D
    gmem   = (gmem_pp * pixels * 11 + D) / 10          choose SYSMEM iff sysmem <= gmem
    D      = mean_samples * drawcall_bandwidth_per_sample_sum / drawcall_count

with the comment "Drawcalls access GMEM in GMEM rendering, but we do not want to ignore
them completely ... The magic numbers of 11 and 10 are randomly chosen."  The crossover
map (results/rp-mode-map.log) and the feature matrix (results/rp-mode-feature.log)
measure which mode is faster for the same inputs, and the diagnostic driver prints every
term, so each cell is one point of (inputs, measured sign) and the models can be scored
without running anything.

The feature matrix separates the features by holding everything but one fixed:

    RP_PIPE=0  colour+depth, depth test and write on, no blend   SYSMEM  7..65% faster
    RP_PIPE=1  the same with the depth test off                  SYSMEM  7..18% faster
    RP_PIPE=3  colour only, no depth                             SYSMEM  2..3% faster
    RP_PIPE=5  depth test on, write off, no blend                SYSMEM 10..21% faster
    RP_PIPE=2  blend on, depth test AND write on (rejecting)     SYSMEM 19..65% faster
    RP_PIPE=4  blend on, depth test on, write off (nothing
               rejects)                                          GMEM  23..28% faster
    shape 3    blend, no depth, 1 / 2 / 4 / 8 draws per pass     SYSMEM at 1, GMEM at 4+

Blending alone does not make GMEM win (RP_PIPE=2 blends and loses), and overdraw alone
does not either (RP_PIPE=5 has eight surviving samples per pixel and loses).  GMEM wins
only where both hold: traffic that *reads* the destination (blending or a read-back logic
op) and enough surviving samples per pixel that the reads repeat.  That is the one thing
the on-chip buffer actually removes from memory - a pixel touched k times reads and
writes its colour k times in the tiled path and pays for it in GMEM, while in SYSMEM each
of those k rounds goes to memory.  So the discount should be priced as that repeated
traffic rather than as a constant factor on all of it:

    coalesced = F * (mean_samples - pixels) * rmw_cpp        (rmw_cpp: bytes read per
                                                              sample by blending)
    gmem      = gmem_pp * pixels * 11/10 + (D - coalesced)

F = 1 counts only the repeated reads, F = 2 counts the repeated reads and the intermediate
writes they imply.  Both are printed below, with and without the 0056 tile-replay charge
they now sit on top of.  (mean_samples - pixels) is a *lower bound* on the repeated
traffic: the driver measures samples that passed, never how many distinct pixels they hit,
so a pass that blends the same tenth of the frame eight times is credited nothing here
and falls back to SYSMEM, the default.

Each cell's own run-to-run spread decides whether its measurement says anything at all:
a cell whose |sysmem - gmem| is within the largest same-arm spread is scored "tie" and
excluded.  The price of a wrong decision is the regret, the difference between the mode
the model picks and the faster of the two, in ns and as a share of the faster mode.

Usage: scripts/rp-mode-rmw-rule.py [--cells substring] [--markup N/M]

--markup N/M replaces the per-pixel penalty on the tiled path (upstream's 11/10, the one
constant of the estimator no measurement here has re-priced) in every model, so the penalty
can be scored against the same cells the shipped rule was scored against.  Without the
option the models are scored exactly as they ship.
"""
import os
import re
import statistics
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RAWDATA = os.path.join(REPO, "results", "raw", "rp-bench")
MEASURED = [("map", os.path.join(RAWDATA, "map")),
            ("feature", os.path.join(RAWDATA, "feature"))]
# The three diagnostic runs that printed the model's terms: the crossover map, the same
# cells with the tile count added, and the feature matrix.
TERMS = [os.path.join(RAWDATA, "map-decisions"),
         os.path.join(RAWDATA, "tile-counts"),
         os.path.join(RAWDATA, "feature-decisions")]

TILE_REPLAY_BANDWIDTH = 2 << 20   # 0056, the shipped charge per draw per extra tile

# The destination-read bytes per sample of each probe variant.  tu_calc_bandwidth
# (tu_pipeline.cc:3116) adds write_bpp a second time for a sample when the blend state or
# a read-back logic op makes the ROP read what is already in the attachment; the probe
# draws one RGBA8 target, so that is 4 B/sample for the blended pipelines and 0 otherwise.
# It is a property of the pipeline the probe records, which is what RP_PIPE and RP_SHAPE
# select, and it is the number a real patch would carry in the render-pass state.
RMW_CPP = {"s2": 0, "p0": 0, "p1": 0, "p3": 0, "p5": 0, "s3": 4, "p2": 4, "p4": 4}


def shape_of(cell):
    """The probe variant a cell name belongs to, for the RMW table above."""
    m = re.match(r"^(s\d|p\d)", cell)
    return m.group(1) if m else None


def parse_terms(path):
    """The steady-state printout of the estimator for one cell.

    The estimator runs once per frame and its sample counter comes from the previous
    frames, so the first prints have mean_samples=0.  The last print with samples is the
    one that governs the steady state the measurement was taken over.
    """
    text = open(path, errors="replace").read()
    blocks = re.findall(r"selecting (SYSMEM|GMEM)\n\s*(.*)", text)
    fields = []
    for mode, body in blocks:
        t = dict(re.findall(r"(\w+)=([0-9.]+)", body))
        if "mean_samples" not in t:
            continue
        t["printed_mode"] = mode
        fields.append(t)
    steady = [t for t in fields if float(t["mean_samples"]) > 0]
    if not steady:
        return None
    t = steady[-1]
    w, h = re.search(r"render_areas\[0\]=(\d+)x(\d+)", body).groups()
    return {
        "pixels": int(w) * int(h),
        "mean_samples": int(float(t["mean_samples"])),
        "D": int(float(t["total_draw_call_bandwidth"])),
        "sp": int(float(t["sysmem_bandwidth_per_pixel"])),
        "gp": int(float(t["gmem_bandwidth_per_pixel"])),
        "per_sample": float(t["draw_bandwidth_per_sample"]),
        "tiles": int(float(t["vsc_tile_count"])) if "vsc_tile_count" in t else None,
        "printed_mode": t["printed_mode"],
    }


def parse_measured(dirpath):
    """Median gpu_ns per forced mode, the widest same-arm spread, and the clock state.

    A run whose dominant clock was below the top clock is counted rather than hidden: a
    difference measured while one of the arms was clocked down is not a difference.
    """
    runs = {}
    below_top = 0
    nruns = 0
    for name in sorted(os.listdir(dirpath)):
        if not name.endswith(".log"):
            continue
        text = open(os.path.join(dirpath, name), errors="replace").read()
        m = re.search(r"^gpu_ns\s+median=(\d+)", text, re.M)
        arm = re.search(r"^arm_env=(.*)$", text, re.M)
        if not m or not arm:
            continue
        mode = "SYSMEM" if "prefer_sysmem" in arm.group(1) else "GMEM"
        runs.setdefault(mode, []).append(int(m.group(1)))
        dom = re.search(r"^gpu_clock dominant_mhz=(\d+|\?)", text, re.M)
        top = re.search(r"top_mhz=(\d+)", text)
        if dom and top:
            nruns += 1
            if (int(dom.group(1)) if dom.group(1) != "?" else 0) != int(top.group(1)):
                below_top += 1
    if "SYSMEM" not in runs or "GMEM" not in runs:
        return None
    spread = max(max(v) - min(v) for v in runs.values())
    med = {k: statistics.median(v) for k, v in runs.items()}
    verdict = "tie"
    if med["SYSMEM"] + spread < med["GMEM"]:
        verdict = "SYSMEM"
    elif med["GMEM"] + spread < med["SYSMEM"]:
        verdict = "GMEM"
    return {"SYSMEM": med["SYSMEM"], "GMEM": med["GMEM"], "spread": spread,
            "verdict": verdict, "below_top": below_top, "nruns": nruns}


# Where a terms file's cell is measured, if anywhere.  The three naming schemes come from
# the three runner invocations (rp-mode-map.sh, and the two feature matrices of
# results/rp-mode-feature.log); the -ts cells were measured with tune_small, which is why
# they are in a directory of their own rather than next to the map's d4 cells.
def measured_dir(cell):
    cands = [os.path.join(RAWDATA, "map", cell)]
    m = re.match(r"^p(\d)-(\d+x\d+)-d(\d+)$", cell)
    if m:
        cands.append(os.path.join(RAWDATA, "feature", "feat-p%s-%s" % (m.group(1), m.group(2))))
    m = re.match(r"^s3-(\d+x\d+)-d(\d+)-ts$", cell)
    if m:
        cands.append(os.path.join(RAWDATA, "feature",
                                  "s3ts-blend-d%s-%s" % (m.group(2), m.group(1))))
    for d in cands:
        if os.path.isdir(d):
            return d
    return None


def collect():
    cells = {}
    for d in TERMS:
        if not os.path.isdir(d):
            continue
        for name in sorted(os.listdir(d)):
            if not name.endswith(".txt"):
                continue
            cell = name[:-4]
            t = parse_terms(os.path.join(d, name))
            if t is None:
                continue
            md = measured_dir(cell)
            m = parse_measured(md) if md else None
            if m is None or t["tiles"] is None or t["D"] == 0:
                # Keep it only to report it as skipped, never over a scored entry.
                cells.setdefault(cell, {"cell": cell, "terms": t, "measured": m,
                                        "skip": True})
                continue
            shape = shape_of(cell)
            t["rmw"] = RMW_CPP.get(shape, 0)
            t["draws"] = None   # filled from the cell name below
            t["cell"] = cell
            t["shape"] = shape
            mm = re.search(r"-d(\d+)", cell)
            t["draws"] = int(mm.group(1)) if mm else 0
            t.update(m)
            # A cell printed by two diagnostic runs is scored once: the terms are the
            # same pass, and the first entry found wins.
            if cell in cells and not cells[cell]["skip"]:
                continue
            cells[cell] = {"cell": cell, "terms": t, "measured": m, "skip": False}
    return list(cells.values())


def choose(t, rmw_factor, replay_k, markup=(11, 10)):
    """The mode a candidate model picks, from the cell's printed inputs.

    markup is the per-pixel penalty on the tiled path, the (11, 10) of upstream's comment
    "the magic numbers of 11 and 10 are randomly chosen".  It is a parameter here because
    it is the last constant in the estimator that no measurement of this repository has
    touched: 0057 replaced the discount of the draw traffic (the /10 that used to apply to
    D as well) with the coalesced credit, and left the penalty on the attachment term in
    place.  See the "--markup" option.
    """
    num, den = markup
    sysmem = t["sp"] * t["pixels"] + t["D"]
    if rmw_factor is None:
        gmem = (t["gp"] * t["pixels"] * num + t["D"]) // den
    else:
        repeated = max(t["mean_samples"] - t["pixels"], 0)
        coalesced = min(rmw_factor * repeated * t["rmw"], t["D"])
        gmem = t["gp"] * t["pixels"] * num // den + t["D"] - coalesced
    if replay_k and t["tiles"] > 1:
        gmem += (t["tiles"] - 1) * t["draws"] * replay_k
    return ("SYSMEM" if sysmem <= gmem else "GMEM"), sysmem, gmem


MODELS = [
    ("shipped",        dict(rmw_factor=None, replay_k=0)),
    ("shipped+replay", dict(rmw_factor=None, replay_k=TILE_REPLAY_BANDWIDTH)),
    ("rmw1",           dict(rmw_factor=1, replay_k=0)),
    ("rmw1+replay",    dict(rmw_factor=1, replay_k=TILE_REPLAY_BANDWIDTH)),
    ("rmw2",           dict(rmw_factor=2, replay_k=0)),
    ("rmw2+replay",    dict(rmw_factor=2, replay_k=TILE_REPLAY_BANDWIDTH)),
]


def main():
    filt = None
    if "--cells" in sys.argv:
        filt = sys.argv[sys.argv.index("--cells") + 1]
    # --markup N/M re-scores every model with a different per-pixel penalty on the tiled
    # path, which is the one constant here that upstream picked by hand and nothing since
    # has re-priced.  The default is upstream's 11/10, so a run without the option scores
    # exactly the models as they ship.
    models = MODELS
    markup = (11, 10)
    if "--markup" in sys.argv:
        num, den = sys.argv[sys.argv.index("--markup") + 1].split("/")
        markup = (int(num), int(den))
        models = [(name, dict(kw, markup=markup)) for name, kw in MODELS]
    print("per-pixel markup on the tiled path: %d/%d" % markup)
    cells = collect()
    rows = [c for c in cells if not c["skip"]]
    if filt:
        rows = [c for c in rows if filt in c["cell"]]
    # A cell whose |sysmem - gmem| is inside its own run-to-run spread says nothing about
    # the sign, so it cannot grade a model: it is printed and left out of the scoring.
    scored = [c for c in rows if c["measured"]["verdict"] != "tie"]
    skipped = [c for c in cells if c["skip"] or (filt and filt not in c["cell"])]

    print("Columns: sysmem and gmem are the gpu_ns medians of the two forced-mode arms;")
    print("samp/px = mean_samples / pixels and B/samp the per-sample traffic the pipeline")
    print("reports, both as the estimator saw them; sp/gp the per-pixel attachment terms;")
    print("d% the price of GMEM against SYSMEM; cost what choosing the wrong mode would")
    print("cost; spread the widest same-arm spread in the cell; clk runs whose dominant")
    print("clock was below the top clock.  X marks a model that disagrees with a")
    print("measurement the cell can decide; a cell whose measurement cannot decide the")
    print("sign is left unmarked and out of the totals.\n")
    print("%-22s %5s %7s %6s %2s %2s %9s %9s %5s %5s %7s %4s %-6s | %s" % (
        "cell", "tiles", "samp/px", "B/samp", "sp", "gp", "sysmem", "gmem", "d%",
        "cost", "spread", "clk", "meas", " ".join("%-8s" % name for name, _ in models)))
    totals = {name: [0, 0, 0, 0] for name, _ in models}   # wrong, regret ns, base ns, n
    for c in sorted(rows, key=lambda c: (c["terms"]["shape"], c["cell"])):
        t = c["terms"]
        faster = min(c["measured"]["SYSMEM"], c["measured"]["GMEM"])
        slower = max(c["measured"]["SYSMEM"], c["measured"]["GMEM"])
        marks = []
        for name, kw in models:
            pick, _s, _g = choose(t, **kw)
            reg = abs(c["measured"][pick] - faster)
            if c["measured"]["verdict"] == "tie":
                marks.append("%-8s" % pick[0])
                continue
            wrong = pick != c["measured"]["verdict"]
            marks.append("%-8s" % (("X" if wrong else "") + pick[0]))
            totals[name][0] += 1 if wrong else 0
            totals[name][1] += reg
            totals[name][2] += faster
            totals[name][3] += 1
        m = c["measured"]
        print("%-22s %5d %7.1f %6.2f %2d %2d %9d %9d %+4.0f%% %4.0f%% %7d %d/%-2d %-6s | %s" % (
            c["cell"], t["tiles"], t["mean_samples"] / t["pixels"], t["per_sample"],
            t["sp"], t["gp"], m["SYSMEM"], m["GMEM"],
            100.0 * (m["GMEM"] - m["SYSMEM"]) / m["SYSMEM"],
            100.0 * (slower - faster) / faster, m["spread"], m["below_top"],
            m["nruns"], m["verdict"], " ".join(marks)))

    def summarize(subset, label):
        print()
        print("Scoring the %d decidable cells of this subset." % len(subset))
        print("%-16s %6s %10s %10s   %s" % ("model", "wrong", "regret", "of base",
                                            "cells where it is wrong"))
        for name, _kw in models:
            wrong = reg = base = n = 0
            where = []
            for c in sorted(subset, key=lambda c: (c["terms"]["shape"], c["cell"])):
                pick, _s, _g = choose(c["terms"], **_kw)
                faster = min(c["measured"]["SYSMEM"], c["measured"]["GMEM"])
                wrong += 1 if pick != c["measured"]["verdict"] else 0
                reg += abs(c["measured"][pick] - faster)
                base += faster
                n += 1
                if pick != c["measured"]["verdict"]:
                    where.append("%s(%.0f%%)" % (c["cell"],
                                                 100.0 * abs(c["measured"][pick] - faster) / faster))
            print("%-16s %3d/%-3d %9d ns %9.2f%%   %s" % (
                name, wrong, n, reg, 100.0 * reg / base if base else 0.0, ", ".join(where)))

    summarize(scored, "run above")
    # A difference measured while one of the arms was clocked below the top clock is not a
    # difference, so the small cells of the crossover map, which are the ones the governor
    # clocked down most often, are graded a second time on their own.
    clean = [c for c in scored if c["measured"]["below_top"] <= 1]
    summarize(clean, "%d cells whose runs held the top clock" % len(clean))

    # How much room the tile-replay charge has under each draw-term rule: the largest k
    # that keeps every scored cell on the measured side.  It is reported at the markup this
    # run scored, because the two constants trade against each other: a bigger per-pixel
    # penalty on the tiled path leaves less room for the per-tile charge.
    print()
    for label, factor in (("shipped /10", None), ("rmw1", 1), ("rmw2", 2)):
        best = None
        step = 1 << 17
        for k in range(0, 8 * (1 << 20), step):
            ok = all(choose(c["terms"], rmw_factor=factor, replay_k=k, markup=markup)[0]
                     == c["measured"]["verdict"] for c in scored)
            if ok:
                best = k
            else:
                break
        print("largest tile-replay charge that keeps every cell right, %s: %.2f MiB" % (
            label, (best or 0) / 2.0 ** 20))

    print()
    print("skipped (no steady-state terms, no tile count, or no forced-mode measurement):")
    for c in skipped:
        m = c["measured"]
        print("   %-26s terms=%s measured=%s%s" % (
            c["cell"], "yes" if c["terms"] else "no",
            m["verdict"] if m else "no",
            "" if not m else " spread=%d" % m["spread"]))


if __name__ == "__main__":
    main()

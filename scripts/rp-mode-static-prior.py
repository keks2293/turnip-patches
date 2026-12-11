#!/usr/bin/env python3
"""Ask whether the render-mode estimator can drop its one measured input.

The shipped rule (src/freedreno/vulkan/tu_autotune.cc, bandwidth_algo::model, with the
0053/0056 tile-replay charge and the 0057/0058 read-modify-write credit) is

    sysmem = S_pp * pixels + D
    gmem   = 11/10 * G_pp * pixels + D - C + R      choose SYSMEM iff sysmem <= gmem
    D = mean_samples * drawcall_bandwidth_per_sample_sum / drawcall_count
    C = min(2 * (mean_samples - pixels) * rmw_cpp, D)
    R = (tiles - 1) * drawcall_count * 2 MiB

Everything in it is known from the render pass, the framebuffer and the recorded draws
except one number: `mean_samples`, the exponential average of the CP_EVENT_WRITE7 samples
counter of that render pass identity.  It is 0 until the identity has been recorded,
measured and submitted, so an identity's first instances are decided without it.

The question scored here: can that number be replaced by `pixels * drawcall_count`, which
the driver holds at CmdBeginRendering time without a counter, a history entry or an
average?  Cells come from measurements that force both modes (results/raw/rp-bench/map and
.../feature: prefer_gmem against prefer_sysmem medians) and from the estimator's own
printed terms for the same cells (.../map-decisions and .../feature-decisions), so a cell
is one point of (inputs, measured faster mode) and rules can be scored offline.

Rules scored:

    cold         mean_samples = 0            what an identity's first instances see
    warm         mean_samples = the dumped converged value, i.e. what the shipped rule
                 answers once its counter has run
    prior        mean_samples = pixels * drawcall_count, everywhere
    prior_gated  that prior only where a pass cannot reject its own samples - it blends
                 and nothing writes depth or stencil - which is the condition under
                 which samples/pixel is pixels * draws and not an over-credit

A wrong answer costs the difference between the cell's two forced-mode medians, so the
score prices the difference rather than only counting it.

rmw_cpp, the per-sample bytes a draw reads of the destination, is not printed by the
diagnostic build these dumps come from.  It is taken as draw_bandwidth_per_sample for a
family that blends and 0 for one that does not, which is what
tu_cmd_buffer.cc's color_rmw_bandwidth_per_sample holds there; the family table below
copies the definitions of results/rp-mode-feature.log lines 20-32 and the shape
descriptions of results/rp-mode-map.log.

Usage: scripts/rp-mode-static-prior.py [--raw results/raw/rp-bench]
"""

import argparse
import re
import statistics
import sys
from pathlib import Path

TILE_REPLAY_BANDWIDTH = 2 << 20
ROOT = Path(__file__).resolve().parent.parent

# family -> (blends, writes_depth_or_stencil), from results/rp-mode-feature.log:20-32
# and the shape headings of results/rp-mode-map.log.
FAMILIES = {
    "s2": (False, True),   # one forward pass, colour+depth, depth test and write
    "s3": (True, False),   # one blended pass, colour loaded and stored, no depth
    "p0": (False, True),   # colour+depth, depth test and write on, no blend
    "p1": (False, False),  # the same with the depth test off
    "p2": (True, True),    # blend on, depth test AND write on: samples get rejected
    "p3": (False, False),  # colour only, no depth
    "p4": (True, False),   # blend on, depth test on, write off: nothing rejects
    "p5": (False, False),  # depth test on, write off, no blend
}


def parse_terms(text):
    """Every `autotune-bw ... selecting` block of a dump, in record order."""
    out = []
    for m in re.finditer(r"autotune-bw ([0-9a-f]+): (\d+) selecting (SYSMEM|GMEM)\n\s*([^\n]+)", text):
        t = dict(re.findall(r"(\w+)=([0-9.]+)", m.group(4)))
        area = re.search(r"render_areas\[0\]=(\d+)x(\d+)", m.group(4))
        if "mean_samples" not in t or not area:
            continue
        out.append(
            {
                "mode": m.group(3),
                "draws": int(m.group(2)),
                "mean_samples": float(t["mean_samples"]),
                "bw_per_sample": float(t["draw_bandwidth_per_sample"]),
                "S_pp": float(t["sysmem_bandwidth_per_pixel"]),
                "G_pp": float(t["gmem_bandwidth_per_pixel"]),
                "tiles": int(float(t["vsc_tile_count"])) if "vsc_tile_count" in t else None,
                "replay": float(t.get("tile_replay_bandwidth", 0.0)),
                "print_sysmem": float(t["sysmem_bandwidth"]) if "sysmem_bandwidth" in t else None,
                "print_gmem": float(t["gmem_bandwidth"]) if "gmem_bandwidth" in t else None,
                "w": int(area.group(1)),
                "h": int(area.group(2)),
            }
        )
    return out


def parse_measured_forced(dirpath, keyfrom):
    """Median of per-round medians per forced arm, plus the widest same-arm spread."""
    out = {}
    for cell in sorted(p for p in dirpath.iterdir() if p.is_dir()):
        arms = {}
        for log in sorted(cell.glob("*.log")):
            text = log.read_text(encoding="utf-8", errors="replace")
            env = re.search(r"^arm_env=(.*)$", text, re.M)
            med = re.search(r"^gpu_ns\s+median=(\d+)", text, re.M)
            if not env or not med:
                continue
            env = env.group(1)
            arm = "gmem" if "prefer_gmem" in env else "sysmem" if "prefer_sysmem" in env else None
            key = keyfrom(cell.name, env)
            if arm is None or key is None:
                continue
            arms.setdefault(arm, []).append(int(med.group(1)))
        if len(arms) != 2:
            continue
        med = {a: statistics.median(v) for a, v in arms.items()}
        floor = max(max(max(v) - min(v) for v in arms.values()), 1)
        diff = med["gmem"] - med["sysmem"]
        out[key] = {
            "med": med,
            "floor": floor,
            "faster": "gmem" if diff < -floor else "sysmem" if diff > floor else None,
        }
    return out


def parse_map_log(path):
    """shape/area/draws -> tile count, from the crossover map's tables."""
    tiles = {}
    shape = None
    for line in path.read_text(encoding="utf-8").splitlines():
        m = re.match(r"^shape (\d+) ", line)
        if m:
            shape = int(m.group(1))
            continue
        m = re.match(r"^\s*(\d+x\d+)\s+(\d+)\s+\d+/\d+", line)
        if m and shape is not None:
            tiles.setdefault(("s" + str(shape), m.group(1)), int(m.group(2)))
    return tiles


def sums(t, mean_samples, tiles, blends, charge_replay=True, rule="credit"):
    """(sysmem, gmem) of the estimator's arithmetic, with mean_samples from outside.

    `rule="credit"` is the shipped p79 form (0057/0058 credit for repeated read-modify-write,
    0053/0056 tile-replay charge).  `rule="discount"` is the form the dumped builds used -
    the draw traffic discounted tenfold on the GMEM side and no credit - which their own
    printed line shows: `gmem_bandwidth=(11*G_pp*pixels + D)/10`, and
    `tile_replay_bandwidth=0` where the tile count is above one.
    """
    pixels = t["w"] * t["h"]
    D = mean_samples * t["bw_per_sample"]  # mean_samples * sum_bw / draws, as the print shows
    G = t["G_pp"] * pixels
    S = t["S_pp"] * pixels
    R = (
        (tiles - 1) * t["draws"] * TILE_REPLAY_BANDWIDTH
        if charge_replay and tiles and tiles > 1
        else 0
    )
    if rule == "discount":
        return S + D, (11.0 * G + D) / 10.0 + R
    rmw_cpp = t["bw_per_sample"] if blends else 0.0
    C = min(2.0 * max(mean_samples - pixels, 0.0) * rmw_cpp, D)
    return S + D, 11.0 / 10.0 * G + D - C + R


def decide(t, mean_samples, tiles, blends, charge_replay=True, rule="credit"):
    sysmem, gmem = sums(t, mean_samples, tiles, blends, charge_replay, rule)
    return "sysmem" if sysmem <= gmem else "gmem"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--raw", default=str(ROOT / "results/raw/rp-bench"))
    ap.add_argument("--map", default=str(ROOT / "results/rp-mode-map.log"))
    args = ap.parse_args()
    raw = Path(args.raw)

    map_tiles = parse_map_log(Path(args.map))
    meas_map = parse_measured_forced(
        raw / "map",
        lambda name, env: (
            (f"s{re.search('RP_SHAPE=(\\d+)', env).group(1)}",
             f"{re.search('RP_W=(\\d+)', env).group(1)}x{re.search('RP_H=(\\d+)', env).group(1)}",
             int(re.search("RP_DRAWS=(\\d+)", env).group(1)))
            if all(k in env for k in ("RP_SHAPE", "RP_W", "RP_DRAWS")) else None
        ),
    )
    meas_feat = parse_measured_forced(
        raw / "feature",
        lambda name, env: tuple(name.split("-")[1:]) if name.startswith("feat-p") else None,
    )

    rows = []
    dumped = []
    for sub, kind in (("map-decisions", "map"), ("feature-decisions", "feat")):
        for f in sorted((raw / sub).glob("*.txt")):
            inst = parse_terms(f.read_text(encoding="utf-8", errors="replace"))
            if not inst:
                continue
            fam = f.stem.split("-")[0]
            if fam not in FAMILIES:
                continue
            dumped.append((f.stem, fam, inst))
            t = max(inst, key=lambda i: i["mean_samples"])
            area = f"{t['w']}x{t['h']}"
            if kind == "map":
                key = (fam, area, t["draws"])
                meas = meas_map.get(key)
                cell = f.stem
            else:
                key = (fam, area)
                meas = meas_feat.get(key)
                cell = f.stem
            if not meas or not meas["faster"]:
                continue
            tiles = t["tiles"] or map_tiles.get((fam, area))
            if not tiles:
                continue
            blends, writes_depth = FAMILIES[fam]
            pixels = t["w"] * t["h"]
            prior_samples = pixels * t["draws"]
            licensed = blends and not writes_depth
            rules = {
                "cold": decide(t, 0.0, tiles, blends),
                "warm": decide(t, t["mean_samples"], tiles, blends),
                "prior": decide(t, prior_samples, tiles, blends),
                "prior_gated": decide(t, prior_samples if licensed else 0.0, tiles, blends),
            }
            first = inst[0]
            last = inst[-1]
            rows.append(
                {
                    "cell": cell,
                    "fam": fam,
                    "area": area,
                    "draws": t["draws"],
                    "tiles": tiles,
                    "samples": t["mean_samples"],
                    "prior": prior_samples,
                    "licensed": licensed,
                    "faster": meas["faster"],
                    "price": abs(meas["med"]["gmem"] - meas["med"]["sysmem"]),
                    "rules": rules,
                    "cold_inst": sum(1 for i in inst if i["mean_samples"] == 0),
                    "inst": len(inst),
                }
            )

    if not rows:
        print("no cell matched a dump and a measured forced pair; nothing to score")
        return 1

    print(f"scored cells: {len(rows)}")
    print("cell                    fam  area       draws tiles lic  samples/px  measured  "
          "cold      warm      prior     prior_gated  price")
    for r in rows:
        px = r["area"].split("x")
        pixels = int(px[0]) * int(px[1])
        print(
            f"{r['cell']:<23} {r['fam']:<4} {r['area']:<10} {r['draws']:>5} {r['tiles']:>5} "
            f"{'y' if r['licensed'] else '.'!s:<3} {r['samples'] / pixels:>10.2f}  "
            f"{r['faster']:<9} "
            + "  ".join(
                ("ok " if r["rules"][k] == r["faster"] else "BAD") + r["rules"][k][:6].ljust(6)
                for k in ("cold", "warm", "prior", "prior_gated")
            )
            + f" {r['price']:>9,}"
        )

    print()
    for rule in ("cold", "warm", "prior", "prior_gated"):
        right = sum(1 for r in rows if r["rules"][rule] == r["faster"])
        wrong = sum(r["price"] for r in rows if r["rules"][rule] != r["faster"])
        print(f"{rule:<12}: {right}/{len(rows)} right, summed wrong-mode price {wrong:,} ns")

    print()
    for a, b in (("cold", "prior_gated"), ("warm", "prior"), ("warm", "prior_gated")):
        fixed = [r for r in rows if r["rules"][a] != r["faster"] and r["rules"][b] == r["faster"]]
        broke = [r for r in rows if r["rules"][a] == r["faster"] and r["rules"][b] != r["faster"]]
        print(
            f"{b} vs {a}: fixes {len(fixed)} cells ({sum(r['price'] for r in fixed):,} ns), "
            f"breaks {len(broke)} cells ({sum(r['price'] for r in broke):,} ns)"
        )

    print()
    print("the prior's error where it is not licensed (measured samples per pixel vs pixels*draws/pixel = draws):")
    for r in rows:
        if r["licensed"]:
            continue
        pixels = int(r["area"].split("x")[0]) * int(r["area"].split("x")[1])
        if r["samples"]:
            print(
                f"  {r['cell']:<23} blends={'y' if FAMILIES[r['fam']][0] else '.'} "
                f"measured {r['samples'] / pixels:.2f} samples/px, prior would say {r['draws']}"
            )

    print()
    print("reconstruction check - recomputed arithmetic against the sums and the mode the driver printed.")
    print("The dumped builds predate 0053/0056/0057/0058, so the form of the rule is not assumed:")
    print("the form is the one that reproduces the printed sums of that dump, and the decisions are")
    print("then checked against that same form.")
    dec_ok = dec_n = sum_ok = sum_n = 0
    forms = {}
    warmups = 0
    margins = []
    for stem, fam, inst in dumped:
        blends, _ = FAMILIES[fam]
        tN = inst[-1]
        tiles = tN["tiles"] or map_tiles.get((fam, f"{tN['w']}x{tN['h']}"))
        if not tiles:
            continue
        form = None
        if tN["print_gmem"] is not None:
            for cand in (("credit", True), ("credit", False), ("discount", True), ("discount", False)):
                s, g = sums(tN, tN["mean_samples"], tiles, blends, cand[1], cand[0])
                if abs(s - tN["print_sysmem"]) <= 1 and abs(g - tN["print_gmem"]) <= 1:
                    form = cand
                    break
        if form is None:
            continue
        forms[form] = forms.get(form, 0) + 1
        for i in inst:
            dec_n += 1
            dec_ok += decide(i, i["mean_samples"], tiles, blends, form[1], form[0]) == i["mode"].lower()
            s, g = sums(i, i["mean_samples"], tiles, blends, form[1], form[0])
            if i["print_gmem"] is not None:
                sum_n += 1
                sum_ok += abs(s - i["print_sysmem"]) <= 1 and abs(g - i["print_gmem"]) <= 1
        warmups += sum(1 for i in inst if i["mean_samples"] == 0)
        s, g = sums(tN, tN["mean_samples"], tiles, blends, False, "credit")
        margins.append(abs(s - g))
    print(f"  rule form identified for {sum(forms.values())}/{len(dumped)} dumps: "
          + ", ".join(f"{k[0]}+replay={int(k[1])}: {v}" for k, v in sorted(forms.items())))
    print(f"  printed sums reproduced: {sum_ok}/{sum_n}")
    print(f"  printed decisions reproduced with that form: {dec_ok}/{dec_n}")
    print(f"  logged instances with mean_samples=0: {warmups} of {sum(len(i) for _, _, i in dumped)}")
    if margins:
        margins.sort()
        print(
            f"  |sysmem - gmem| of the current rule at the warm decision, in 2 MiB units: "
            f"min {margins[0] / TILE_REPLAY_BANDWIDTH:.2f}, "
            f"median {margins[len(margins) // 2] / TILE_REPLAY_BANDWIDTH:.2f}, "
            f"max {margins[-1] / TILE_REPLAY_BANDWIDTH:.2f}"
        )

    print()
    print("cold start as the dumps show it (instances logged with mean_samples=0):")
    for r in rows:
        print(f"  {r['cell']:<23} {r['cold_inst']}/{r['inst']} instances decided with no samples")
    return 0


if __name__ == "__main__":
    sys.exit(main())

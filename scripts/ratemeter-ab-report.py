#!/usr/bin/env python3
"""Summarize gpu-ratemeter AB logs: per-test baseline-vs-candidate deltas.

Reads the raw logs written by scripts/run-ratemeter-ab.sh
(<outdir>/<test>.r<N>-<arm>.log and <test>.warmup-<arm>.log) and prints, for
every test and every measured row, the per-column values per arm and the
candidate-vs-baseline percentage delta. A row's numbers are only comparable
within one test; the delta is the median across rounds of the per-column ratio.

Usage:
  scripts/ratemeter-ab-report.py results/raw/ratemeter/47704 [--threshold 5]

Rows are grouped by their first subtest component (vk.imgbw.copy.2d.... ->
copy) because a full imgbw has thousands of rows; the default table gives one
row per group (median delta, spread, flagged count). --detail prints every
row. Output is stdout markdown; the script writes nothing.
"""

import argparse
import re
import statistics
import sys
from pathlib import Path

ROW = re.compile(r"^(vk\.\S+)\s*,\s*(.*)$")


def parse_log(path):
    """Return {row_name: [float|None, ...]} from one ratemeter log.

    n/a cells keep their column slot as None so rows stay column-aligned.
    """
    rows = {}
    for line in path.read_text(errors="replace").splitlines():
        m = ROW.match(line.strip())
        if not m:
            continue
        name, rest = m.group(1), m.group(2)
        vals = []
        for v in rest.split(","):
            v = v.strip()
            if not v:
                continue
            try:
                vals.append(float(v))
            except ValueError:
                vals.append(None)
        if vals:
            rows.setdefault(name, []).extend(vals)
    return rows


def medians_per_arm(outdir, test, arms):
    """{arm: {row: median-per-column}} using measured rounds only."""
    out = {}
    for arm in arms:
        per_round = []
        for rlog in sorted(outdir.glob(f"{test}.r*-{arm}.log")):
            rows = parse_log(rlog)
            if rows:
                per_round.append(rows)
        out[arm] = _merge_rows(per_round)
    return out


def _merge_rows(per_round):
    """Median across rounds of each column, per row; None where all are n/a."""
    acc = {}
    for rows in per_round:
        for row, vals in rows.items():
            acc.setdefault(row, []).append(vals)
    merged = {}
    for row, lists in acc.items():
        ncols = max(len(v) for v in lists)
        col = []
        for i in range(ncols):
            nums = [v[i] for v in lists if len(v) > i and v[i] is not None]
            col.append(statistics.median(nums) if nums else None)
        merged[row] = col
    return merged


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("outdir")
    ap.add_argument("--threshold", type=float, default=5.0,
                    help="percent delta above which a cell is flagged")
    ap.add_argument("--arms", default=None,
                    help="comma-separated arm names in order; default: discover "
                         "from the baseline's log directory layout")
    ap.add_argument("--detail", action="store_true",
                    help="print every row instead of the per-group summary")
    args = ap.parse_args()

    outdir = Path(args.outdir)
    tests = sorted({p.name.split(".")[0] for p in outdir.glob("*.r*-*.log")})
    if not tests:
        print(f"no measured rounds under {outdir}", file=sys.stderr)
        return 1

    # Arm names come from the round log filenames; arms.txt (written by the
    # runner) fixes the order, first line is the baseline.
    armset = set()
    for p in outdir.glob("*.r*-*.log"):
        stem = p.name[: -len(".log")]
        test, rest = stem.split(".r", 1)
        arm = rest.split("-", 1)[1]
        armset.add(arm)
    manifest = outdir / "arms.txt"
    if manifest.exists():
        ordered = [a for a in manifest.read_text().split() if a in armset]
        arms = ordered if len(ordered) >= 2 else sorted(armset)
    else:
        arms = args.arms.split(",") if args.arms else sorted(armset)
    if len(arms) < 2:
        print(f"need at least two arms, found {arms}", file=sys.stderr)
        return 1
    base, cands = arms[0], arms[1:]

    def row_deltas(row, data):
        """Per-candidate delta of one row: median over columns of (cand-base)/base."""
        bv = data[base].get(row)
        out = []
        for cand in cands:
            cv = data[cand].get(row)
            if not bv or not cv:
                continue
            n = min(len(bv), len(cv))
            ds = [
                100.0 * (cv[i] - bv[i]) / bv[i]
                for i in range(n)
                if bv[i] is not None and cv[i] is not None and bv[i] != 0
            ]
            if ds:
                out.append((cand, statistics.median(ds)))
        return out

    flagged = 0
    for test in tests:
        data = medians_per_arm(outdir, test, arms)
        rows = sorted(set(data[base]) & set().union(*(set(data[c]) for c in cands)))
        if not rows:
            print(f"\n## {test}: no comparable rows", file=sys.stdout)
            continue

        per_row = {row: row_deltas(row, data) for row in rows}
        if args.detail:
            print(f"\n## {test}", file=sys.stdout)
            print(f"| row | {' | '.join(arms)} | delta vs {base} |", file=sys.stdout)
            print("|" + "---|" * (len(arms) + 2), file=sys.stdout)
            for row in rows:
                deltas = per_row[row]
                fmt = " | ".join(
                    f"{statistics.median(v for v in data[a][row] if v is not None):.2f}"
                    if any(v is not None for v in data.get(a, {}).get(row, []))
                    else "-"
                    for a in arms
                )
                dtxt = ", ".join(f"{c}: {d:+.1f}%" for c, d in deltas)
                hit = any(abs(d) >= args.threshold for _, d in deltas)
                flagged += sum(abs(d) >= args.threshold for _, d in deltas)
                mark = " **" if hit else ""
                print(f"| {row} | {fmt} | {dtxt}{mark} |", file=sys.stdout)
            continue

        # Group summary: first subtest component of the row name.
        groups = {}
        for row in rows:
            parts = row.split(".")
            groups.setdefault(parts[2] if len(parts) > 2 else parts[1], []).append(row)
        print(f"\n## {test} ({len(rows)} rows, grouped)", file=sys.stdout)
        head = "| group | rows | " + " | ".join(
            f"{c} delta vs {base} med [min..max]" for c in cands
        ) + " | flagged |"
        print(head, file=sys.stdout)
        print("|" + "---|" * (len(cands) + 3), file=sys.stdout)
        for g in sorted(groups):
            grows = groups[g]
            cells = []
            gflag = 0
            for cand in cands:
                ds = [d for row in grows
                      for (c, d) in per_row[row] if c == cand]
                if not ds:
                    cells.append("-")
                    continue
                gflag += sum(abs(d) >= args.threshold for d in ds)
                lo, hi = min(ds), max(ds)
                cells.append(f"{statistics.median(ds):+.1f} [{lo:+.1f}..{hi:+.1f}]")
            flagged += gflag
            print(f"| {g} | {len(grows)} | " + " | ".join(cells) +
                  f" | {gflag} |", file=sys.stdout)
    print(f"\nflagged cells (|delta| >= {args.threshold}%): {flagged}",
          file=sys.stdout)
    return 0


if __name__ == "__main__":
    sys.exit(main())
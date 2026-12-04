#!/usr/bin/env python3
"""Summarize deterministic A740 benchmark logs and pair candidate/baseline rounds."""
import argparse
import os
import re
import sys

STAT = re.compile(r"^(cpu|gpu)_ns median=(\d+) p5=(\d+) p95=(\d+)$", re.M)


def read(path):
    text = open(path).read()
    out = {}
    for kind, med, p5, p95 in STAT.findall(text):
        out[kind] = (int(med), int(p5), int(p95))
    return out


def median(values):
    values = sorted(values)
    n = len(values)
    if not n:
        return 0
    if n % 2:
        return values[n // 2]
    return (values[n // 2 - 1] + values[n // 2]) // 2


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("logs", nargs="+", help="benchmark logs or a directory")
    args = ap.parse_args()

    paths = []
    for item in args.logs:
        if os.path.isdir(item):
            paths.extend(os.path.join(item, f) for f in sorted(os.listdir(item))
                         if f.endswith(".log"))
        else:
            paths.append(item)

    by_round = {}
    for path in paths:
        m = re.search(r"r(\d+)-(candidate|baseline)\.log$", path)
        if not m:
            print("skip %s (unexpected name)" % path)
            continue
        by_round.setdefault(int(m.group(1)), {})[m.group(2)] = (path, read(path))

    complete = []
    for rnd in sorted(by_round):
        pair = by_round[rnd]
        if len(pair) != 2:
            print("round %d incomplete" % rnd)
            continue
        complete.append(pair)
        print("== round %d" % rnd)
        for kind in ("gpu", "cpu"):
            c = pair["candidate"][1].get(kind)
            b = pair["baseline"][1].get(kind)
            if not c or not b:
                continue
            ratio = (float(c[0]) / b[0] - 1.0) * 100.0
            print("  %s median candidate=%7d baseline=%7d delta=%+6.2f%%" %
                  (kind, c[0], b[0], ratio))
            print("  %s p5      candidate=%7d baseline=%7d" % (kind, c[1], b[1]))
            print("  %s p95     candidate=%7d baseline=%7d" % (kind, c[2], b[2]))

    if complete:
        print("== aggregate over %d round(s)" % len(complete))
        for kind in ("gpu", "cpu"):
            for label, idx in (("median", 0), ("p5", 1), ("p95", 2)):
                c_vals = [p["candidate"][1][kind][idx] for p in complete
                          if kind in p["candidate"][1]]
                b_vals = [p["baseline"][1][kind][idx] for p in complete
                          if kind in p["baseline"][1]]
                if not c_vals or not b_vals:
                    continue
                c, b = median(c_vals), median(b_vals)
                ratio = (float(c) / b - 1.0) * 100.0
                wins = sum(1 for p in complete
                           if kind in p["candidate"][1] and
                           kind in p["baseline"][1] and
                           p["candidate"][1][kind][idx] <
                           p["baseline"][1][kind][idx])
                print("  %s %s-of-rounds candidate=%7d baseline=%7d "
                      "delta=%+6.2f%% faster_rounds=%d/%d" %
                      (kind, label, c, b, ratio, wins, len(complete)))


if __name__ == "__main__":
    main()

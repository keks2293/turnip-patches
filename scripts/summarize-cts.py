#!/usr/bin/env python3
"""Summarize deqp-vk .qpa logs, optionally diffing candidate against baseline."""
import argparse
import collections
import os
import sys

CTS_SRC = os.environ.get("CTS_SRC", "/var/home/armada/opencode/cts/VK-GL-CTS")
sys.path.insert(0, os.path.join(CTS_SRC, "scripts", "log"))

from log_parser import BatchResultParser  # noqa: E402

ORDER = [
    "Pass",
    "Fail",
    "NotSupported",
    "QualityWarning",
    "CompatibilityWarning",
    "Pending",
    "ResourceError",
    "InternalError",
    "Crash",
    "Timeout",
]


def load(path):
    return BatchResultParser().parseFile(path)


def brief(detail):
    return " ".join((detail or "").split())[:160]


def summarize(path, results, show_all):
    counts = collections.Counter(r.statusCode for r in results)
    print("== %s" % path)
    print("total %d" % len(results))
    for status in ORDER:
        if counts.get(status):
            print("  %-22s %d" % (status, counts[status]))
    for status in sorted(set(counts) - set(ORDER)):
        print("  %-22s %d" % (status, counts[status]))

    bad = [r for r in results if r.statusCode != "Pass" and r.statusCode != "NotSupported"]
    if bad:
        print("non-pass:")
        for r in bad:
            print("  %-22s %s -- %s" % (r.statusCode, r.name, brief(r.statusDetails)))
    elif not show_all:
        print("non-pass: none")
    print()


def diff(candidate, baseline):
    base = {r.name: r.statusCode for r in load(baseline)}
    cand = {r.name: r.statusCode for r in load(candidate)}
    print("== diff %s vs %s" % (candidate, baseline))
    changed = []
    for name in sorted(set(base) & set(cand)):
        if base[name] != cand[name]:
            changed.append((name, base[name], cand[name]))
    if changed:
        for name, old, new in changed:
            print("  %s: %s -> %s" % (name, old, new))
    else:
        print("no shared-case status changes")
    only_c = sorted(set(cand) - set(base))
    only_b = sorted(set(base) - set(cand))
    if only_c:
        print("only in candidate: %d" % len(only_c))
    if only_b:
        print("only in baseline: %d" % len(only_b))
    print()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("logs", nargs="+", help=".qpa logs to summarize")
    ap.add_argument("--baseline", help="baseline .qpa to diff against the last log")
    ap.add_argument("--show-all", action="store_true")
    args = ap.parse_args()

    loaded = []
    for path in args.logs:
        results = load(path)
        loaded.append((path, results))
        summarize(path, results, args.show_all)

    if args.baseline:
        diff(loaded[-1][0], args.baseline)


if __name__ == "__main__":
    main()

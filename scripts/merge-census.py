#!/usr/bin/env python3
"""Merge chunk census JSONs (blit-geometry-census.py --json) into one report.

usage: merge-census.py '<glob-or-dir>/*.json'
"""
import glob
import importlib.util
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location(
    "bgc", os.path.join(HERE, "blit-geometry-census.py"))
bgc = importlib.util.module_from_spec(spec)
spec.loader.exec_module(bgc)

files = sorted(glob.glob(sys.argv[1]))
if not files:
    sys.exit("no input JSONs: %s" % sys.argv[1])

total = bgc.BlitCensus()
for f in files:
    d = json.load(open(f))
    total.opcodes.update(d["opcodes"])
    total.events.update(d["events"])
    total.cls.update(d["cls"])
    for k, v in d["rows_hist"].items():
        cls, rows = k.split("|")
        total.rows_hist[(cls, int(rows))] += v
    for k in bgc.SCALARS:
        setattr(total, k, getattr(total, k) + d[k])
    for k, v in d["examples"].items():
        total.examples.setdefault(tuple(k.split("|")), v)

print("== merged %d chunk files ==" % len(files))
total.report()

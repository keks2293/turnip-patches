#!/usr/bin/env python3
"""Pick a deterministic, bounded subset of deqp-vk cases for candidate validation."""
import argparse
import os
import sys

# (case-name prefix, maximum number of cases to keep)
RULES = [
    ("dEQP-VK.api.command_buffers.", 140),
    ("dEQP-VK.api.copy_and_blit.sparse.", 60),
    ("dEQP-VK.api.copy_and_blit.reinterpret.", 10),
    ("dEQP-VK.api.copy_and_blit.core.image_to_buffer", 80),
    ("dEQP-VK.api.copy_and_blit.core.buffer_to_image", 50),
    ("dEQP-VK.api.copy_and_blit.core.image_to_image.", 100),
    ("dEQP-VK.api.copy_and_blit.core.blit_image.", 60),
    ("dEQP-VK.api.copy_and_blit.core.depth_stencil_msaa_copy.", 30),
    ("dEQP-VK.api.copy_and_blit.core.resolve_image.", 30),
    ("dEQP-VK.api.image_clearing.", 80),
    ("dEQP-VK.image.mutable.", 60),
    ("dEQP-VK.image.format_reinterpret.", 60),
    ("dEQP-VK.image.store.", 30),
    ("dEQP-VK.synchronization.smoke.", 20),
    ("dEQP-VK.synchronization.basic.", 30),
    ("dEQP-VK.synchronization.implicit.", 50),
    ("dEQP-VK.synchronization.op.", 50),
    ("dEQP-VK.multiview.", 40),
    # Not "dEQP-VK.renderpass.": this CTS names the render-pass root `renderpasses`
    # (vktTestPackage.cpp:1461), so that prefix matched nothing and the case file
    # shipped with no render-pass coverage. See docs/a740-cts-bench-validation.md.
    ("dEQP-VK.renderpasses.renderpass1.", 60),
    ("dEQP-VK.renderpasses.renderpass2.", 60),
    ("dEQP-VK.renderpasses.dynamic_rendering.", 60),
]


def evenly_spaced(names, limit):
    n = len(names)
    if n <= limit:
        return names
    if limit == 1:
        return [names[0]]
    idx = [round(i * (n - 1) / (limit - 1)) for i in range(limit)]
    return [names[i] for i in sorted(set(idx))]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("caselist", help="txt-caselist exported from deqp-vk")
    ap.add_argument("-o", "--output", required=True, help="output file, one case per line")
    args = ap.parse_args()

    buckets = {prefix: [] for prefix, _ in RULES}
    with open(args.caselist, "r", errors="replace") as f:
        for line in f:
            if not line.startswith("TEST: "):
                continue
            name = line[6:].strip()
            for prefix in buckets:
                if name.startswith(prefix):
                    buckets[prefix].append(name)
                    break

    selected = set()
    for prefix, limit in RULES:
        names = sorted(buckets[prefix])
        chosen = evenly_spaced(names, limit)
        selected.update(chosen)
        print("%-60s %6d / %6d" % (prefix, len(chosen), len(names)))

    with open(args.output, "w") as f:
        for name in sorted(selected):
            f.write(name + "\n")
    print("selected: %d -> %s" % (len(selected), args.output))


if __name__ == "__main__":
    main()

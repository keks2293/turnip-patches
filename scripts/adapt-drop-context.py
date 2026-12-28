#!/usr/bin/env python3
"""Drop 0071-only context lines from adapted patch copies, fixing hunk counts.

The A/B tree applies the release stack minus 0066/0071.  Two later patches carry
0071's lines as pure context (tu_util.cc/h debug table, tu_image.h struct field);
without 0071 applied those lines do not exist, so they are removed here and the
hunk counters recomputed.  Content matching stays exact -- this only deletes
context lines, it never rewrites what a patch adds.
"""
import re, sys

DROP = (
    '   { "no_lrz_memo", TU_DEBUG_NO_LRZ_MEMO },',
    '   TU_DEBUG_NO_LRZ_MEMO               = BITFIELD64_BIT(40),',
    '   bool lrz_memory_initialised;',
)

def adapt(path):
    lines = open(path).read().split('\n')
    out, i, dropped = [], 0, 0
    while i < len(lines):
        m = re.match(r'^@@ -(\d+)(?:,(\d+))? \+(\d+)(?:,(\d+))? @@(.*)$', lines[i])
        if not m:
            out.append(lines[i]); i += 1
            continue
        # collect hunk body
        j = i + 1
        body = []
        while j < len(lines) and not lines[j].startswith('@@') and \
              not lines[j].startswith('diff --git') and \
              not (lines[j].startswith('--- ') and j + 1 < len(lines) and lines[j+1].startswith('+++ ')):
            body.append(lines[j]); j += 1
        old = sum(1 for b in body if b.startswith((' ', '-')))
        new = sum(1 for b in body if b.startswith((' ', '+')))
        kept = []
        drop_stripped = {d.strip() for d in DROP}
        for b in body:
            if b.startswith(' ') and b[1:].strip() in drop_stripped:
                dropped += 1
                continue
            kept.append(b)
        old2 = sum(1 for b in kept if b.startswith((' ', '-')))
        new2 = sum(1 for b in kept if b.startswith((' ', '+')))
        o = f'-{m.group(1)},{old2}' if old2 != 1 else f'-{m.group(1)}'
        n = f'+{m.group(3)},{new2}' if new2 != 1 else f'+{m.group(3)}'
        out.append(f'@@ {o} {n} @@{m.group(5)}')
        out.extend(kept)
        i = j
    open(path, 'w').write('\n'.join(out))
    print(f'{path}: dropped {dropped} 0071-context lines')

for p in sys.argv[1:]:
    adapt(p)

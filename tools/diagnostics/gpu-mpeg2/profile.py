#!/usr/bin/env python3
"""Resolve cpu-bench samples: profile.py BINARY SAMPLES..."""
import bisect, collections, subprocess, sys
symbols = []
for line in subprocess.check_output(["nm", "-n", sys.argv[1]], text=True).splitlines():
    parts = line.split()
    if len(parts) == 3 and parts[1] in "tTwW" and not parts[2].startswith("$"):
        symbols.append((int(parts[0], 16), parts[2]))
starts = [s[0] for s in symbols]
for path in sys.argv[2:]:
    counts = collections.Counter()
    for line in open(path):
        i = bisect.bisect_right(starts, int(line, 16)) - 1
        counts[symbols[i][1] if i >= 0 else "?"] += 1
    total = sum(counts.values())
    print(f"{path}: {total} samples")
    for name, n in counts.most_common(28):
        print(f"  {100 * n / total:5.1f}%  {name}")

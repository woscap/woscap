#!/usr/bin/env python3
"""Estimate 1080p GPU time per frame on one shader core of each GPU, at the
B5's 796.5 MHz, by scaling the B5's measured stage times with malioc's bound
cycles (max of the arithmetic, load/store and texture columns) against the G57.
B5 stage times (ms, 1080p, docs/research/gpu.md): luma 1.96, chroma 1.40,
intra 2.6, smooth2 3.6; the other 3.94 ms of the 13.5 ms total split like the
1440p run (search 4.7 vs pyramid+wide+coarse 2.2)."""
import re, sys, pathlib
out = pathlib.Path(sys.argv[1]) / "reports"
cores = sys.argv[2].split()
rest = 13.5 - (1.96 + 1.40 + 2.6 + 3.6)
stage = {"h264-luma": 1.96, "h264-chroma": 1.40, "h264-intra": 2.6, "smooth2": 3.6,
         "search": rest * 4.7 / 6.9, "pyramid": rest * 2.2 / 6.9 / 3, "wide": rest * 2.2 / 6.9 / 3,
         "coarse": rest * 2.2 / 6.9 / 3}
def bound(core, s):
    t = (out / f"{core}-{s}.txt").read_text()
    m = re.search(r"Total instruction cycles:\s+([\d.]+)\s+([\d.]+)\s+([\d.]+)", t)
    regs = int(re.search(r"Work registers: (\d+)", t).group(1))
    return max(map(float, m.groups())), regs
base = {s: bound("Mali-G57", s)[0] for s in stage}
print("| GPU | Per-core estimate, ms at 796.5 MHz | vs G57 | Shaders above 32 registers |")
print("| --- | ---: | ---: | --- |")
for core in cores:
    total, heavy = 0.0, []
    for s, ms in stage.items():
        b, regs = bound(core, s)
        total += ms * b / base[s]
        if regs > 32:
            heavy.append(s)
    print(f"| {core} | {total:.1f} | {total / 13.5:.2f}x | {len(heavy)} of 8 |")

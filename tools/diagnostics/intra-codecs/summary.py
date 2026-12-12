#!/usr/bin/env python3
"""Average byte change against libjpeg-turbo at equal quality (BD-rate style, piecewise
linear in log bytes over the overlapping quality range), per clip, for PSNR and VMAF."""
import csv, math, sys
from collections import defaultdict

rows = list(csv.DictReader(open(sys.argv[1] if len(sys.argv) > 1 else "build/avif-heic-eval/results.csv")))
curves = defaultdict(list)
speed = defaultdict(list)
for r in rows:
    key = (r["clip"], f'{r["codec"]} {r["layout"]}')
    curves[key].append((float(r["bytes_per_frame"]), float(r["psnr_y"]), float(r["vmaf"])))
    speed[key].append(float(r["encode_s_per_frame"]))


def log_bytes_at(points, metric, value):
    pts = sorted((p[metric], math.log(p[0])) for p in points)
    for (q0, b0), (q1, b1) in zip(pts, pts[1:]):
        if q0 <= value <= q1 and q1 > q0:
            return b0 + (b1 - b0) * (value - q0) / (q1 - q0)
    return None


def bd(test, ref, metric):
    lo = max(min(p[metric] for p in test), min(p[metric] for p in ref))
    hi = min(max(p[metric] for p in test), max(p[metric] for p in ref))
    if hi <= lo:
        return None
    diffs = []
    for i in range(41):
        v = lo + (hi - lo) * i / 40
        a, b = log_bytes_at(test, metric, v), log_bytes_at(ref, metric, v)
        if a is not None and b is not None:
            diffs.append(a - b)
    return (math.exp(sum(diffs) / len(diffs)) - 1) * 100 if diffs else None


clips = sorted({c for c, _ in curves}, key=["stills", "pan", "game1", "game2"].index)
codecs = sorted({k for _, k in curves if not k.startswith("jpeg")})
fmt = lambda v: "   n/a" if v is None else f"{v:+5.0f}%"
print(f'{"codec":28}' + "".join(f"{c:>16}" for c in clips) + "   encode s/frame (PC, threaded)")
print(f'{"":28}' + "".join(f'{"PSNR  VMAF":>16}' for _ in clips))
for k in codecs:
    line = f"{k:28}"
    for c in clips:
        t, j = curves.get((c, k)), curves.get((c, "jpeg-turbo whole"))
        line += f"{(fmt(bd(t, j, 1)) + ' ' + fmt(bd(t, j, 2))) if t and j else 'pending':>16}"
    s = [v for c in clips for v in speed.get((c, k), [])]
    print(line + (f"   {sum(s) / len(s):.3f}" if s else ""))
j = [v for c in clips for v in speed.get((c, "jpeg-turbo whole"), [])]
print(f'{"jpeg-turbo whole (reference)":28}' + " " * 16 * len(clips) + (f"   {sum(j) / len(j):.3f}" if j else ""))
print("Negative = fewer bytes than libjpeg-turbo for the same quality.")

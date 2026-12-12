"""Rate-distortion sweep for jpeg-bench configurations.

Each configuration is encoded with jpeg-bench, decoded to I420, and scored
against the source with FFmpeg's PSNR, SSIM and VMAF filters. Results print
as one line per point and as BD-rate figures against the first config.
"""
import argparse
import json
import math
import os
import re
import subprocess
import sys
import tempfile


def score(source, recon, size, fmt):
    pix = "nv12" if fmt == "nv12" else "yuv420p"
    raw = ["-f", "rawvideo", "-pix_fmt", "yuv420p", "-s", size, "-i", recon,
           "-f", "rawvideo", "-pix_fmt", pix, "-s", size, "-i", source]
    graph = ("[0:v]format=yuv420p,split=3[d1][d2][d3];[1:v]format=yuv420p,split=3[r1][r2][r3];"
             "[d1][r1]psnr;[d2][r2]ssim;[d3][r3]libvmaf=n_threads=8:log_fmt=json:log_path=/dev/stdout")
    out = subprocess.run(["ffmpeg", "-hide_banner", "-nostats", *raw, "-lavfi", graph, "-f", "null", "-"],
                         capture_output=True, text=True, check=True)
    text = out.stderr + out.stdout
    psnr = float(re.search(r"PSNR y:([\d.inf]+)", text).group(1))
    ssim = float(re.search(r"SSIM Y:([\d.]+)", text).group(1))
    vmaf = float(re.search(r"VMAF score: ([\d.]+)", text).group(1))
    return psnr, ssim, vmaf


def bd_rate(base, test, key):
    """Bjontegaard-style delta rate: mean log-rate difference over the shared
    score range, using piecewise-linear interpolation instead of cubic fits."""
    def curve(points):
        pts = sorted((p[key], math.log(p["bytes"])) for p in points)
        return pts

    def at(pts, q):
        for (q0, r0), (q1, r1) in zip(pts, pts[1:]):
            if q0 <= q <= q1:
                return r0 if q1 == q0 else r0 + (r1 - r0) * (q - q0) / (q1 - q0)
        return None

    c1, c2 = curve(base), curve(test)
    lo, hi = max(c1[0][0], c2[0][0]), min(c1[-1][0], c2[-1][0])
    if lo >= hi:
        return float("nan")
    steps = 200
    diff = sum(at(c2, lo + (hi - lo) * i / steps) - at(c1, lo + (hi - lo) * i / steps)
               for i in range(steps + 1)) / (steps + 1)
    return (math.exp(diff) - 1) * 100


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bench")
    parser.add_argument("input")
    parser.add_argument("--size", default="1920x1080")
    parser.add_argument("--format", default="i420")
    parser.add_argument("--qualities", default="30,40,50,60,70,80")
    parser.add_argument("--config", action="append", required=True,
                        help="name=jpeg-bench options; use {q} for the swept quality")
    parser.add_argument("--json")
    args = parser.parse_args()
    qualities = [int(q) for q in args.qualities.split(",")]
    results = {}
    with tempfile.TemporaryDirectory() as tmp:
        recon = os.path.join(tmp, "recon.yuv")
        for config in args.config:
            name, options = config.split("=", 1)
            points = []
            for q in qualities:
                cmd = [args.bench, "--size", args.size, "--format", args.format, "--recon", recon,
                       *options.format(q=q, qc=q).split(), args.input]
                line = subprocess.run(cmd, capture_output=True, text=True, check=True).stdout
                stats = dict(kv.split("=") for kv in line.split())
                psnr, ssim, vmaf = score(args.input, recon, args.size, args.format)
                point = {"q": q, "bytes": float(stats["mean_bytes"]), "mbps60": float(stats["mbps60"]),
                         "cpu_ms": float(stats["cpu_ms"]), "psnr": psnr, "ssim": ssim, "vmaf": vmaf}
                points.append(point)
                print(f"{name:24s} q={q:3d} bytes={point['bytes']:9.0f} mbps60={point['mbps60']:6.2f} "
                      f"psnr={psnr:6.2f} ssim={ssim:.5f} vmaf={vmaf:6.2f}", flush=True)
            results[name] = points
    names = list(results)
    print("\nBD-rate vs", names[0], "(negative = fewer bytes for the same score)")
    for name in names[1:]:
        print(f"  {name:24s} " + " ".join(
            f"{key}={bd_rate(results[names[0]], results[name], key):+6.1f}%" for key in ("psnr", "ssim", "vmaf")))
    if args.json:
        with open(args.json, "w") as f:
            json.dump(results, f, indent=1)


if __name__ == "__main__":
    sys.exit(main())

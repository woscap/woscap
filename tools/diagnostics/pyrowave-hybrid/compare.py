"""Run from build/pw-hybrid. Compare at the actual cached JPEG sizes."""
import csv
import os
from pathlib import Path
import re
import subprocess as sp

root = Path("../pyrowave-eval")
base = list(csv.DictReader((root / "results.csv").open()))
os.environ["VERIFY"] = "1"


def run(*args):
    return sp.run([str(a) for a in args], check=True, stdout=sp.PIPE,
                  stderr=sp.STDOUT, text=True).stdout


def score(src, w, h, fps, dist):
    args = ["-s", f"{w}x{h}", "-r", fps, "-pix_fmt", "yuv420p", "-f", "rawvideo", "-i"]
    report = run("ffmpeg", "-nostats", *args, dist, *args, src, "-lavfi",
                 "[0:v]split[a][b];[1:v]split[c][d];[a][c]psnr;[b][d]libvmaf=n_threads=8",
                 "-f", "null", "-")
    return re.search(r"PSNR y:([\d.]+)", report)[1], re.search(r"VMAF score: ([\d.]+)", report)[1]


def jpeg_tiles():
    with open("tiles.csv", "w") as out:
        rows = csv.writer(out)
        rows.writerow(["clip", "target", "quality", "bytes", "psnr_y", "vmaf"])
        for name in ("game1", "game2", "stills1440"):
            path = root / "in" / (name + ".yuv")
            w, h = (2560, 1440) if name.startswith("stills") else (1920, 1080)
            n = path.stat().st_size // (w*h*3//2)
            fps = run("ffprobe", "-v", "error", "-show_entries", "stream=r_frame_rate",
                      "-of", "csv=p=0", path.with_suffix(".y4m")).strip()

            def encode(q):
                text = run("../jpeg-tiles/jpeg-bench-host", "--size", f"{w}x{h}",
                           "--mode", "tiles", "--format", "i420", "--huffman", "cached",
                           "--q", q, "--frames", n, "--recon", "tiles.raw", path)
                return int(re.search(r"mean_bytes=(\d+)", text)[1])

            for quality in ("40", "70"):
                target = next(int(x["bytes_per_frame"]) for x in base
                              if x["clip"] == name and x["codec"] == "jpeg" and x["setting"] == quality)
                lo, hi = 15, 95
                while hi-lo > 1:
                    q = (lo+hi)//2
                    if encode(q) > target:
                        hi = q
                    else:
                        lo = q
                q = min([lo, hi], key=lambda k: abs(encode(k)-target))
                size = encode(q)
                row = [name, target, q, size, *score(path, w, h, fps, "tiles.raw")]
                rows.writerow(row)
                print(*row, flush=True)


if os.getenv("TILES"):
    jpeg_tiles()
    raise SystemExit

match = int(os.getenv("MATCH_PREDICTION", "0"))
prefix = "pred-" if match else ""
with open(prefix+"results.csv", "w") as out:
    csvout = csv.writer(out)
    csvout.writerow(["clip", "target", "wave", "step", "skip", "bytes", "psnr_y", "vmaf"])
    for name in ("game1", "game2", "stills1440"):
        path = root / "in" / (name + ".yuv")
        w, h = (2560, 1440) if name.startswith("stills") else (1920, 1080)
        n = path.stat().st_size // (w*h*3//2)
        fps = run("ffprobe", "-v", "error", "-show_entries", "stream=r_frame_rate",
                  "-of", "csv=p=0", path.with_suffix(".y4m")).strip()
        for quality in ("40", "70"):
            target = next(int(x["bytes_per_frame"]) for x in base
                          if x["clip"] == name and x["codec"] == "jpeg" and x["setting"] == quality)
            for wave in (97, 53):
                lo, hi = 3., 40.
                for k in range(10):
                    step = (lo+hi)/2
                    run("./host", w, h, n, wave, step, match, 0, path, prefix+"dist.pwh")
                    size = Path(prefix+"dist.pwh").stat().st_size/n
                    if abs(size-target) < 0.004*target:
                        break
                    if size > target:
                        lo = step
                    else:
                        hi = step
                run("./host", "decode", prefix+"dist.pwh", prefix+"dist.raw")
                metrics = score(path, w, h, fps, prefix+"dist.raw")
                for skip in ((match,) if match else (0, 1, 2)):
                    if skip != match:
                        run("./host", w, h, n, wave, step, skip, 0, path, "delta.pwh")
                        size = Path("delta.pwh").stat().st_size/n
                        run("./host", "decode", "delta.pwh", "delta.raw")
                        run("cmp", prefix+"dist.raw", "delta.raw")
                    row = [name, target, wave, step, skip, round(size), *metrics]
                    print(*row, flush=True)
                    csvout.writerow(row)
                    out.flush()

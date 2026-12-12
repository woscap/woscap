#!/usr/bin/env python3
"""AVIF (AV1 all-intra, libaom) and HEIC (HEVC all-intra, x265) against libjpeg-turbo
at 2560x1440, whole-frame and as a HEIF-style grid of independent 512x512 images.
Run from the repo root inside the dev image. Writes results.csv (appends)."""
import csv, os, subprocess, sys, time

W, H, T = 2560, 1440, 512
D = "build/avif-heic-eval"
CLIPS = {"stills": "build/jpegli-eval/in/stills.nv12", "pan": "build/gpu-1440/clips/pan.nv12",
         "game1": "build/gpu-1440/clips/game1.nv12", "game2": "build/gpu-1440/clips/game2.nv12"}
FRAME = W * H * 3 // 2


def sh(cmd, **kw):
    return subprocess.run(cmd, shell=True, check=True, capture_output=True, text=True, **kw)


def prepare():
    """10 pictures per clip (every third), 4 for the stills, as I420."""
    os.makedirs(f"{D}/in", exist_ok=True)
    for name, src in CLIPS.items():
        out = f"{D}/in/{name}.yuv"
        if not os.path.exists(out):
            sel = "" if name == "stills" else "-vf select='not(mod(n\\,3))' -fps_mode passthrough -frames:v 10"
            sh(f"ffmpeg -loglevel error -f rawvideo -pix_fmt nv12 -s {W}x{H} -i {src} {sel} -f rawvideo -pix_fmt yuv420p {out}")


def frames(name):
    return os.path.getsize(f"{D}/in/{name}.yuv") // FRAME


ENCODERS = {
    # name: (ffmpeg output options with {q}, container extension)
    "avif-cpu6": ("-c:v libaom-av1 -usage allintra -cpu-used 6 -crf {q} -row-mt 1", "ivf"),
    "avif-cpu8": ("-c:v libaom-av1 -usage allintra -cpu-used 8 -crf {q} -row-mt 1", "ivf"),
    "h264-ultrafast": ("-c:v libx264 -preset ultrafast -crf {q} -x264-params keyint=1", "264"),
    "h264-baseline": ("-c:v libx264 -preset medium -profile:v baseline -crf {q} -x264-params keyint=1", "264"),
    "h264-medium": ("-c:v libx264 -preset medium -crf {q} -x264-params keyint=1", "264"),
    "av1p-core": ("-c:v libaom-av1 -usage allintra -cpu-used 8 -crf {q} -row-mt 1 -aom-params max-partition-size=16:enable-tx64=0:enable-rect-partitions=0:enable-ab-partitions=0:enable-1to4-partitions=0:enable-rect-tx=0:use-intra-dct-only=1:enable-filter-intra=0:enable-cfl-intra=0:enable-diagonal-intra=0:enable-angle-delta=0:enable-intra-edge-filter=0:enable-palette=0:enable-intrabc=0:enable-cdef=0:enable-restoration=0:enable-qm=0:deltaq-mode=0:enable-chroma-deltaq=0", "ivf"),
    "av1p-core8": ("-c:v libaom-av1 -usage allintra -cpu-used 8 -crf {q} -row-mt 1 -aom-params max-partition-size=8:enable-tx64=0:enable-rect-partitions=0:enable-ab-partitions=0:enable-1to4-partitions=0:enable-rect-tx=0:use-intra-dct-only=1:enable-filter-intra=0:enable-cfl-intra=0:enable-diagonal-intra=0:enable-angle-delta=0:enable-intra-edge-filter=0:enable-palette=0:enable-intrabc=0:enable-cdef=0:enable-restoration=0:enable-qm=0:deltaq-mode=0:enable-chroma-deltaq=0", "ivf"),
    "av1p-core32": ("-c:v libaom-av1 -usage allintra -cpu-used 8 -crf {q} -row-mt 1 -aom-params max-partition-size=32:enable-tx64=0:enable-rect-partitions=0:enable-ab-partitions=0:enable-1to4-partitions=0:enable-rect-tx=0:use-intra-dct-only=1:enable-filter-intra=0:enable-cfl-intra=0:enable-diagonal-intra=0:enable-angle-delta=0:enable-intra-edge-filter=0:enable-palette=0:enable-intrabc=0:enable-cdef=0:enable-restoration=0:enable-qm=0:deltaq-mode=0:enable-chroma-deltaq=0", "ivf"),
    "av1p-cfl": ("-c:v libaom-av1 -usage allintra -cpu-used 8 -crf {q} -row-mt 1 -aom-params max-partition-size=16:enable-tx64=0:enable-rect-partitions=0:enable-ab-partitions=0:enable-1to4-partitions=0:enable-rect-tx=0:use-intra-dct-only=1:enable-filter-intra=0:enable-cfl-intra=1:enable-diagonal-intra=0:enable-angle-delta=0:enable-intra-edge-filter=0:enable-palette=0:enable-intrabc=0:enable-cdef=0:enable-restoration=0:enable-qm=0:deltaq-mode=0:enable-chroma-deltaq=0", "ivf"),
    "av1p-cdef": ("-c:v libaom-av1 -usage allintra -cpu-used 8 -crf {q} -row-mt 1 -aom-params max-partition-size=16:enable-tx64=0:enable-rect-partitions=0:enable-ab-partitions=0:enable-1to4-partitions=0:enable-rect-tx=0:use-intra-dct-only=1:enable-filter-intra=0:enable-cfl-intra=0:enable-diagonal-intra=0:enable-angle-delta=0:enable-intra-edge-filter=0:enable-palette=0:enable-intrabc=0:enable-cdef=1:enable-restoration=0:enable-qm=0:deltaq-mode=0:enable-chroma-deltaq=0", "ivf"),
    "av1p-txtypes": ("-c:v libaom-av1 -usage allintra -cpu-used 8 -crf {q} -row-mt 1 -aom-params max-partition-size=16:enable-tx64=0:enable-rect-partitions=0:enable-ab-partitions=0:enable-1to4-partitions=0:enable-rect-tx=0:use-intra-dct-only=0:enable-filter-intra=0:enable-cfl-intra=0:enable-diagonal-intra=0:enable-angle-delta=0:enable-intra-edge-filter=0:enable-palette=0:enable-intrabc=0:enable-cdef=0:enable-restoration=0:enable-qm=0:deltaq-mode=0:enable-chroma-deltaq=0", "ivf"),
    "av1p-angles": ("-c:v libaom-av1 -usage allintra -cpu-used 8 -crf {q} -row-mt 1 -aom-params max-partition-size=16:enable-tx64=0:enable-rect-partitions=0:enable-ab-partitions=0:enable-1to4-partitions=0:enable-rect-tx=0:use-intra-dct-only=1:enable-filter-intra=0:enable-cfl-intra=0:enable-diagonal-intra=1:enable-angle-delta=1:enable-intra-edge-filter=1:enable-palette=0:enable-intrabc=0:enable-cdef=0:enable-restoration=0:enable-qm=0:deltaq-mode=0:enable-chroma-deltaq=0", "ivf"),
    "av1p-bundle": ("-c:v libaom-av1 -usage allintra -cpu-used 8 -crf {q} -row-mt 1 -aom-params max-partition-size=16:enable-tx64=0:enable-rect-partitions=0:enable-ab-partitions=0:enable-1to4-partitions=0:enable-rect-tx=0:use-intra-dct-only=0:enable-filter-intra=0:enable-cfl-intra=1:enable-diagonal-intra=0:enable-angle-delta=0:enable-intra-edge-filter=0:enable-palette=0:enable-intrabc=0:enable-cdef=1:enable-restoration=0:enable-qm=0:deltaq-mode=0:enable-chroma-deltaq=0", "ivf"),
    "hevcp-core": ("-c:v libx265 -preset ultrafast -crf {q} -x265-params keyint=1:ctu=32:min-cu-size=8:max-tu-size=8:tu-intra-depth=1:rdoq-level=0:sao=0:strong-intra-smoothing=0:log-level=error", "hevc"),
    "hevcp-tu16": ("-c:v libx265 -preset ultrafast -crf {q} -x265-params keyint=1:ctu=32:min-cu-size=8:max-tu-size=16:tu-intra-depth=1:rdoq-level=0:sao=0:strong-intra-smoothing=0:log-level=error", "hevc"),
    "hevcp-sao": ("-c:v libx265 -preset ultrafast -crf {q} -x265-params keyint=1:ctu=32:min-cu-size=8:max-tu-size=8:tu-intra-depth=1:rdoq-level=0:sao=1:strong-intra-smoothing=0:log-level=error", "hevc"),
    "hevcp-coremedium": ("-c:v libx265 -preset medium -crf {q} -x265-params keyint=1:ctu=32:min-cu-size=8:max-tu-size=8:tu-intra-depth=1:rdoq-level=0:sao=0:strong-intra-smoothing=0:log-level=error", "hevc"),
    "heic-medium": ("-c:v libx265 -preset medium -crf {q} -x265-params keyint=1:log-level=error", "hevc"),
    "heic-ultrafast": ("-c:v libx265 -preset ultrafast -crf {q} -x265-params keyint=1:log-level=error", "hevc"),
}
QUALITIES = {"avif": [16, 22, 28, 34, 40], "heic": [14, 18, 22, 26, 30], "h264": [12, 16, 20, 24, 28], "av1p": [16, 22, 28, 34, 40], "hevcp": [14, 18, 22, 26, 30]}


def encode(enc, q, src, w, h, out):
    opts, _ = ENCODERS[enc]
    start = time.time()
    sh(f"ffmpeg -loglevel error -y -f rawvideo -pix_fmt yuv420p -s {w}x{h} -r 30 -i {src} {opts.format(q=q)} {out}")
    return time.time() - start


def decode(path, out):
    sh(f"ffmpeg -loglevel error -y -i {path} -f rawvideo -pix_fmt yuv420p {out}")


def score(dist, ref):
    r = sh(f"ffmpeg -hide_banner -nostats -f rawvideo -pix_fmt yuv420p -s {W}x{H} -r 30 -i {dist} "
           f"-f rawvideo -pix_fmt yuv420p -s {W}x{H} -r 30 -i {ref} "
           f"-lavfi '[0:v]split[a][b];[1:v]split[c][d];[a][c]psnr;[b][d]libvmaf=n_threads=12' -f null -")
    psnr = vmaf = None
    for line in r.stderr.splitlines():
        if "PSNR y:" in line:
            psnr = float(line.split("PSNR y:")[1].split()[0])
        if "VMAF score:" in line:
            vmaf = float(line.split("VMAF score:")[1].split()[0])
    return psnr, vmaf


def tiles():
    for y in range(0, H, T):
        for x in range(0, W, T):
            yield x, y, min(T, W - x), min(T, H - y)


def run_whole(name, enc, q):
    src, n = f"{D}/in/{name}.yuv", frames(name)
    ext = ENCODERS[enc][1]
    out = f"{D}/out/{name}-{enc}-{q}.{ext}"
    secs = encode(enc, q, src, W, H, out)
    size = os.path.getsize(out)
    decode(out, f"{D}/out/dec.yuv")
    psnr, vmaf = score(f"{D}/out/dec.yuv", src)
    os.remove(out)
    return size / n, psnr, vmaf, secs / n


def run_grid(name, enc, q):
    """Independent 512x512 images, like a HEIF grid; bytes summed, decoded tiles stitched."""
    src, n = f"{D}/in/{name}.yuv", frames(name)
    ext = ENCODERS[enc][1]
    total, secs, parts = 0, 0.0, []
    for i, (x, y, w, h) in enumerate(tiles()):
        part = f"{D}/out/tile{i}.yuv"
        sh(f"ffmpeg -loglevel error -y -f rawvideo -pix_fmt yuv420p -s {W}x{H} -i {src} "
           f"-vf crop={w}:{h}:{x}:{y} -f rawvideo -pix_fmt yuv420p {part}")
        out = f"{D}/out/tile{i}.{ext}"
        secs += encode(enc, q, part, w, h, out)
        total += os.path.getsize(out)
        decode(out, f"{D}/out/tile{i}.dec.yuv")
        parts.append((x, y, w, h))
        os.remove(out)
    inputs = " ".join(f"-f rawvideo -pix_fmt yuv420p -s {w}x{h} -i {D}/out/tile{i}.dec.yuv" for i, (x, y, w, h) in enumerate(parts))
    layout = "|".join(f"{x}_{y}" for x, y, _, _ in parts)
    sh(f"ffmpeg -loglevel error -y {inputs} -filter_complex 'xstack=inputs={len(parts)}:layout={layout}' "
       f"-f rawvideo -pix_fmt yuv420p {D}/out/dec.yuv")
    for i in range(len(parts)):
        os.remove(f"{D}/out/tile{i}.yuv")
        os.remove(f"{D}/out/tile{i}.dec.yuv")
    psnr, vmaf = score(f"{D}/out/dec.yuv", src)
    return total / n, psnr, vmaf, secs / n


def run_jpeg(name, q):
    src, n = f"{D}/in/{name}.yuv", frames(name)
    nv12 = f"{D}/out/src.nv12"
    sh(f"ffmpeg -loglevel error -y -f rawvideo -pix_fmt yuv420p -s {W}x{H} -i {src} -f rawvideo -pix_fmt nv12 {nv12}")
    start = time.time()
    bpf = int(sh(f"build/jpegli-eval/host/encode-turbo {W} {H} {nv12} {q} {D}/out/j.mjpeg optimize").stdout)
    secs = time.time() - start
    sh(f"ffmpeg -loglevel error -y -f mjpeg -i {D}/out/j.mjpeg -f rawvideo -pix_fmt yuvj420p {D}/out/dec.yuv")
    psnr, vmaf = score(f"{D}/out/dec.yuv", src)
    return bpf, psnr, vmaf, secs / n


def main():
    prepare()
    os.makedirs(f"{D}/out", exist_ok=True)
    path = f"{D}/results.csv"
    new = not os.path.exists(path)
    with open(path, "a", newline="") as f:
        out = csv.writer(f)
        if new:
            out.writerow(["clip", "codec", "layout", "setting", "bytes_per_frame", "psnr_y", "vmaf", "encode_s_per_frame"])
        jobs = sys.argv[1:] or ["jpeg", "whole", "grid"]
        for name in CLIPS:
            if "jpeg" in jobs:
                for q in [40, 50, 60, 70, 80, 90]:
                    row = [name, "jpeg-turbo", "whole", q, *run_jpeg(name, q)]
                    out.writerow(row); f.flush(); print(row, flush=True)
            for enc in [e for e in ENCODERS if not os.environ.get("ONLY") or e.startswith(os.environ["ONLY"])]:
                for layout, fn in (("whole", run_whole), ("grid512", run_grid)):
                    if layout.rstrip("512") not in jobs and layout not in jobs:
                        continue
                    if layout == "grid512" and enc not in ("avif-cpu8", "heic-ultrafast"):
                        continue  # grid only for the fast settings a TV could hope to run
                    for q in QUALITIES[enc.split("-")[0]]:
                        row = [name, enc, layout, q, *fn(name, enc, q)]
                        out.writerow(row); f.flush(); print(row, flush=True)


if __name__ == "__main__":
    main()

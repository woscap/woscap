#!/usr/bin/env bash
# sweep.sh: jpegli vs libjpeg-turbo (both optimized Huffman, 4:2:0, baseline) at 1440p.
set -uo pipefail
cd build/jpegli-eval
mkdir -p in out
[[ -f in/stills.nv12 ]] || ffmpeg -loglevel error -i ../pyrowave-eval/in/stills1440.y4m -f rawvideo -pix_fmt nv12 in/stills.nv12
csv=results.csv; echo "clip,encoder,quality,bytes_per_frame,psnr_y,vmaf" > $csv
for clip in stills pan game1 game2; do
  src=in/$clip.nv12; [[ $clip == stills ]] || src=../gpu-1440/clips/$clip.nv12
  for enc in turbo jpegli; do for q in 40 50 60 65 75 85 90; do
    o=out/$clip-$enc-$q
    bpf=$(host/encode-$enc 2560 1440 $src $q $o.mjpeg optimize) || { echo "encode failed $o"; continue; }
    ffmpeg -loglevel error -y -f mjpeg -i $o.mjpeg -f rawvideo -pix_fmt yuvj420p $o.yuv
    s=$(ffmpeg -hide_banner -nostats -f rawvideo -pix_fmt yuv420p -s 2560x1440 -r 30 -i $o.yuv -f rawvideo -pix_fmt nv12 -s 2560x1440 -r 30 -i $src \
      -lavfi "[0:v]split[a][b];[1:v]split[c][d];[a][c]psnr;[b][d]libvmaf=n_threads=12" -f null - 2>&1 | grep -oE "PSNR y:[0-9.]+|VMAF score: [0-9.]+" | grep -oE "[0-9.]+$" | paste -sd,)
    echo "$clip,$enc,$q,$bpf,$s" | tee -a $csv
    rm -f $o.yuv $o.mjpeg
  done; done
done

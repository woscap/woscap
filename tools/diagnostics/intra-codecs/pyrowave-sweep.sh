#!/usr/bin/env bash
# sweep.sh: PyroWave vs whole-frame JPEG (cached Huffman, with and without the
# client's deblock), all intra, on the same y4m inputs. Run from the repo root
# inside the distrobox (PyroWave needs the GPU). Writes results.csv.
set -euo pipefail
cd build/pyrowave-eval
P=host J=../jpeg-tiles/jpeg-bench-host
out=out; mkdir -p "$out"; csv=results.csv
echo "clip,codec,setting,bytes_per_frame,psnr_y,vmaf" > "$csv"

score() { # score REF.y4m DIST(raw i420 or y4m) W H -> "psnr,vmaf"
  local ref=$1 dist=$2 w=$3 h=$4 din
  if [[ $dist == *.y4m ]]; then din=(-i "$dist"); else din=(-f rawvideo -pix_fmt yuv420p -s ${w}x$h -r "$(ffprobe -v error -show_entries stream=r_frame_rate -of csv=p=0 "$ref")" -i "$dist"); fi
  local log; log=$(ffmpeg -hide_banner -nostats "${din[@]}" -i "$ref" -lavfi \
    "[0:v]setpts=PTS-STARTPTS,split[d1][d2];[1:v]setpts=PTS-STARTPTS,split[r1][r2];[d1][r1]psnr;[d2][r2]libvmaf=n_threads=12" -f null - 2>&1)
  local psnr vmaf
  psnr=$(grep -o 'PSNR y:[0-9.]*' <<<"$log" | tail -1 | cut -d: -f2)
  vmaf=$(grep -o 'VMAF score: [0-9.]*' <<<"$log" | tail -1 | awk '{print $3}')
  echo "$psnr,$vmaf"
}

for spec in "game1:1920:1080:60000 80000 104000 140000 185000" \
            "game2:1920:1080:60000 80000 104000 140000 185000" \
            "stills1440:2560:1440:150000 185000 250000 330000 450000"; do
  IFS=: read -r clip w h budgets <<<"$spec"
  ref=in/$clip.y4m
  n=$(ffprobe -v error -count_frames -show_entries stream=nb_read_frames -of csv=p=0 "$ref")
  raw=in/$clip.yuv; [[ -f $raw ]] || ffmpeg -loglevel error -i "$ref" -f rawvideo -pix_fmt yuv420p "$raw"
  for b in $budgets; do
    f=$out/$clip-pw-$b
    $P/pyrowave-encode "$ref" "$f.pwv" "$b" >/dev/null 2>&1
    $P/pyrowave-decode "$f.pwv" "$f.y4m" >/dev/null 2>&1
    bpf=$(( $(stat -c %s "$f.pwv") / n ))
    echo "$clip,pyrowave,$b,$bpf,$(score "$ref" "$f.y4m" $w $h)" | tee -a "$csv"
    rm -f "$f.y4m"
  done
  for q in 30 40 50 60 70 75 80 85 90; do
    for db in 0 1; do
      f=$out/$clip-jpeg-$q-$db
      $J --size ${w}x$h --format i420 --frames "$n" --mode full --huffman cached --q $q \
        --recon "$f.yuv" --sizes "$f.sizes" $([[ $db == 1 ]] && echo --deblock) "$raw" >/dev/null 2>&1
      bpf=$(awk '{s+=$2} END {printf "%d", s/NR}' "$f.sizes")
      echo "$clip,jpeg$([[ $db == 1 ]] && echo +deblock),$q,$bpf,$(score "$ref" "$f.yuv" $w $h)" | tee -a "$csv"
      rm -f "$f.yuv"
    done
  done
done

#!/usr/bin/env bash
# tv-1440p.sh: GPU stage times on the idle B5 for the 1440p build (30 fps delivery) and
# a 1080p build (60 fps delivery, same session reference; REF_BUILD, default
# build/gpu-res/new1080). Run from the
# repo root. Each clip is copied to /tmp (RAM) on the TV, used, then removed.
set -uo pipefail
T=root@192.168.1.166 R=/tmp/gpu-1440
idle() { tools/dev/tv.sh 192.168.1.166 status 2>/dev/null | grep -q '"streaming":false'; }
idle || { echo "TV busy or status unavailable"; exit 1; }
ssh -o BatchMode=yes $T "rm -rf $R && mkdir -p $R/b1440 $R/b1080"
tar -cf - -C build/gpu-1440 gpu-h264 spv | ssh $T "tar -xf - -C $R/b1440"
tar -cf - -C "${REF_BUILD:-build/gpu-res/new1080}" gpu-h264 spv | ssh $T "tar -xf - -C $R/b1080"

run() { # LABEL BUILD CLIP FPS MBPS FRAMES
  idle || { echo "TV busy, stopping"; return 1; }
  echo "== $1 ($6 pictures, ${4} fps, ${5} Mbps)"
  ssh -n $T "cd $R/$2 && ./gpu-h264 ../clip.nv12 spv --frames $6 --fps $4 --rate-fps $4 --mbps $5 --qp 14 --threads 3 --search half=0" 2>&1
}

for c in game1 pan; do
  gzip -1 -c build/gpu-1440/clips/$c.nv12 | ssh $T "gzip -d > $R/clip.nv12"
  for pass in 1 2; do run "1440p $c pass $pass" b1440 $c 30 40 300 || break 2; done
  ssh -n $T "rm -f $R/clip.nv12"
done

head -c $((3110400 * 30)) build/gpu-mpeg2/game1.nv12 | gzip -1 | ssh $T "gzip -d > $R/clip.nv12"
for pass in 1 2; do run "1080p game1 pass $pass" b1080 game1 60 40 300 || break; done
ssh -n $T "rm -rf $R"

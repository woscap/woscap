#!/bin/bash
# Run in the build directory. Only generated patterns are used.
set -euo pipefail
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
ffmpeg -loglevel error -f lavfi -i testsrc2=size=638x354:rate=60 -frames:v 9 \
    -pix_fmt yuv420p -f rawvideo "$tmp/test.i420"
for w in 97 53; do
    for mode in 0 1 2; do
        VERIFY=1 ./host 638 354 63 "$w" 14 "$mode" 0 "$tmp/test.i420" "$tmp/out.pwh"
        ./host decode "$tmp/out.pwh" "$tmp/$mode.raw"
        cmp "$tmp/0.raw" "$tmp/$mode.raw"
    done
    if [[ -e check-$w-0.pwh ]]; then
        for mode in 0 2; do
            ./host decode "check-$w-$mode.pwh" "$tmp/tv-$mode.raw"
        done
        cmp "$tmp/tv-0.raw" "$tmp/tv-2.raw"
    fi
done

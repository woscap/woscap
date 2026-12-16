#!/bin/sh
# Expects generated testsrc2 I420 files and build outputs in a scratch directory.
set -eu
for w in 97 53; do
    for mode in 0 2; do
        VERIFY=1 ./tv 1920 1080 12 "$w" 14 "$mode" 0 synthetic.i420 "check-$w-$mode.pwh"
    done
    for mode in 0 1 2; do
        echo "1080p $w mode=$mode"
        ./tv 1920 1080 180 "$w" 14 "$mode" 0 synthetic.i420 test.pwh
    done
    for bin in tv scalar; do
        echo "1080p $w $bin feedback"
        ./"$bin" 1920 1080 180 "$w" 14 0 125000 synthetic.i420 test.pwh
        sha256sum test.pwh
    done
    echo "1440p $w feedback"
    ./tv 2560 1440 90 "$w" 14 0 166666 large.i420 test.pwh
done

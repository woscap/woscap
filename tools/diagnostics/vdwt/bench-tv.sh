#!/bin/sh
# Run in a temporary directory on the B5 with the build and synthetic input.
set -eu
run() {
    echo "RUN $1"
    cat /proc/uptime
    VDWT_GPU=$1 ./vdwt encode test.y4m out.vdwt --realtime --threads 4 --bitrate 12M --max-delay 1 --frame-log frames.csv
    cat /proc/uptime
    sha256sum out.vdwt
    cat frames.csv
}
run cpu
cp out.vdwt cpu.vdwt
for mode in dqi dq d; do
    run "$mode"
    cmp cpu.vdwt out.vdwt
done
./vdwt decode out.vdwt /dev/null

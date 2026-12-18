#!/bin/sh
# Runs inside the firmware guest. Opening arbitrary ALSA PCMs is outside this probe.
app=/media/developer/apps/usr/palm/applications/org.webosbrew.woscap
service=/media/developer/apps/usr/palm/services/org.webosbrew.woscap.service
echo '[kernel]'
uname -rm
grep -E '^(Features|CPU part)' /proc/cpuinfo | sort -u
echo '[firmware]'
luna-send -n 1 luna://com.webos.service.tv.systemproperty/getSystemInfo \
    '{"keys":["modelName","firmwareVersion","sdkVersion"]}' 2>&1
echo '[firmware files]'
for dir in /lib /usr/lib /usr/lib32; do
    for file in "$dir"/ld-linux.so* "$dir"/ld-linux-armhf.so* "$dir"/ld-linux-aarch64.so* \
        "$dir"/libc.so.6 "$dir"/libstdc++.so.6 "$dir"/libvtcapture.so* "$dir"/libdile_vt.so* \
        "$dir"/libgm.so* "$dir"/libhalgal.so* "$dir"/libdile_audio_pcm.so* \
        "$dir"/libasound.so* "$dir"/libpulse.so*; do
        [ -f "$file" ] && ls -l "$file"
    done
done
echo '[audio inventory]'
for file in /proc/asound/cards /proc/asound/pcm; do
    if [ -r "$file" ]; then
        cat "$file"
    else
        printf '%s absent\n' "$file"
    fi
done
command -v arecord || echo 'arecord absent'
echo '[video inventory]'
for path in /dev/gfx /sys/class/video4linux/*/name; do
    if [ "$path" = /dev/gfx ]; then
        [ ! -e "$path" ] || ls -l "$path"
    elif [ -r "$path" ]; then
        printf '%s: ' "$path"
        cat "$path"
    fi
done
echo '[installed ABI]'
if [ -x "$app/bin/tv-probe" ]; then
    "$app/bin/tv-probe" elf "$service/woscapd" "$app/bin/woscap-control" "$app/bin/woscap-worker"
    printf 'ARM32 probe exit: %s\n' "$?"
else
    echo 'Package unavailable'
fi
if [ -x "$app/bin/woscap-control" ]; then
    "$app/bin/woscap-control" interfaces
    printf 'Controller exit: %s\n' "$?"
fi

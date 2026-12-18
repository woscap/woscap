#!/usr/bin/env bash
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd -P)
root=$(cd -- "$here/../.." && pwd -P)
[[ -n ${WOSCAP_BUILDER:-} ]] || exec "$root/tools/tv-build/run.sh" "$here/tv-package.sh" "$@"
sources="$root/apps/tv"
out="$root/build/paired"
stage="$root/build/4k30-test/build"
wavelet="$root/build/pw-hybrid"
control="$out/woscap-control-arm64"
worker="$out/woscap-worker-arm64"
capture="$out/woscapd-arm32"
capture_1440p="$out/capture-1440p-arm32.so"
probe_helper="$out/tv-probe-arm32"
x264_1440p="$root/build/1440p-stream/x264-shared"
jpeg_1440p="$root/build/1440p-stream/jpeg-1440p"
# No default: build/gpu-mpeg2 is overwritten by every plain build-gpu.sh run,
# and packaging an old sender silently undid GPU fixes in 0.2.11.
gpu=${H264_GPU_BINARY:-}
if [[ -z "$gpu" ]]; then
    echo "Set H264_GPU_BINARY to the GPU sender to package. Recent builds:" >&2
    ls -t "$root"/build/gpu-*/gpu-shared "$root"/build/gpu-*/*/gpu-shared 2>/dev/null | head -n 5 >&2
    echo "docs/handoff.md (Builds) names the accepted one." >&2
    exit 2
fi
app_id=org.webosbrew.woscap
service_id=$app_id.service
for file in "$control" "$worker" "$out"/arm32/{woscap-control,woscap-worker,jpeg-shared,pcm-sender} "$capture" "$capture_1440p" "$x264_1440p" "$jpeg_1440p" "$probe_helper" \
    "$stage"/{jpeg-shared,htj2k-shared,x264-shared,pcm-sender} "$wavelet"/pyro-{shared,1440p} "$gpu"; do
    [[ -f "$file" ]] || { printf 'Missing package input %s\n' "$file" >&2; exit 1; }
done
version=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["version"])' "$sources/webos-app/appinfo.json")
work=$(mktemp -d "$out/.package.XXXXXX")
trap 'rm -rf -- "$work"' EXIT
mkdir -p "$work/data" "$work/control"
app="$work/data/usr/palm/applications/$app_id"
package="$work/data/usr/palm/packages/$app_id"
service="$work/data/usr/palm/services/$service_id"
mkdir -p "$app/bin" "$app/licenses" "$package" "$service"
printf '{"id":"%s","version":"%s","app":"%s","services":["%s"]}\n' \
    "$app_id" "$version" "$app_id" "$service_id" > "$package/packageinfo.json"
install -m 644 "$sources/webos-app/"{appinfo.json,index.html} "$app/"
install -m 755 "$sources/webos-app/"{manage.sh,startup.sh} "$app/"
install -m 644 "$sources/webos-app/services.json" "$service/"
install -D -m 755 "$control" "$app/bin/woscap-control"
install -m 755 "$worker" "$app/bin/woscap-worker"
mkdir "$app/bin/arm32"
install -m 755 "$out"/arm32/{woscap-control,woscap-worker,jpeg-shared,pcm-sender} "$app/bin/arm32/"
install -m 755 "$capture" "$service/woscapd"
install -m 644 "$capture_1440p" "$service/capture-1440p.so"
install -m 644 "$sources/capture/"LICENSE.* "$app/licenses/"
install -m 644 "$root/LICENSE" "$app/licenses/LICENSE.woscap"
install -m 644 "$root/licenses/browser/"* "$root/licenses/tv/"* "$app/licenses/"
install -m 644 "$root/apps/player/web/fsr/LICENSE.txt" "$app/licenses/LICENSE.fsr"
install -m 644 "$root/apps/player/web/icons/LICENSE.txt" "$app/licenses/LICENSE.icons"
install -m 644 "$root/apps/player/web/vendor/LICENSE-noble.txt" "$app/licenses/LICENSE.noble"
install -m 755 "$stage"/{jpeg-shared,htj2k-shared,x264-shared,pcm-sender} "$app/bin/"
install -m 755 "$x264_1440p" "$app/bin/x264-1440p"
install -m 755 "$jpeg_1440p" "$app/bin/jpeg-1440p"
install -m 755 "$wavelet"/pyro-{shared,1440p} "$app/bin/"
install -m 644 "$root/third_party/pyrowave/LICENSE" "$app/licenses/LICENSE.pyrowave"
install -m 755 "$gpu" "$app/bin/gpu-shared"
install -m 755 "$probe_helper" "$app/bin/tv-probe"
install -m 755 "$sources/probe/woscap-probe.sh" "$app/bin/woscap-probe"
for item in icon:80 largeIcon:130 store-icon:400; do
    name=${item%%:*}
    size=${item##*:}
    # ImageMagick's own SVG reader draws the mark wrong, so it only scales.
    rsvg-convert --zoom 4 "$sources/assets/mark.svg" | magick -background none png:- -resize "${size}x${size}" \
        -background black -alpha remove -alpha off -strip "PNG24:$app/$name.png"
done
magick -size 1920x1080 xc:black "$app/store-icon.png" -gravity center -composite -strip "PNG24:$app/splash.png"
install -m 644 "$app/store-icon.png" "$out/store-icon.png"
if [[ ${1:-} == --ares ]]; then
    ares-package -o "$work" "$app" "$service" >&2
    ipk="${app_id}_${version}_arm.ipk"
else
    printf 'Package: %s\nVersion: %s\nSection: misc\nPriority: optional\nArchitecture: all\nwebOS-Package-Format-Version: 2\n' \
        "$app_id" "$version" > "$work/control/control"
    printf '2.0\n' > "$work/debian-binary"
    tar --sort=name --mtime="@${SOURCE_DATE_EPOCH:-1704067200}" --owner=0 --group=0 --numeric-owner -czf "$work/control.tar.gz" -C "$work/control" control
    tar --sort=name --mtime="@${SOURCE_DATE_EPOCH:-1704067200}" --owner=0 --group=0 --numeric-owner -czf "$work/data.tar.gz" -C "$work/data" usr
    ipk="${app_id}_${version}_all.ipk"
    (cd "$work" && python3 "$root/tools/tv-build/ipk.py" "$ipk" debian-binary control.tar.gz data.tar.gz)
fi
mv -- "$work/$ipk" "$out/$ipk"
printf 'GPU sender: %s (md5 %s)\n' "$gpu" "$(md5sum < "$gpu" | cut -d' ' -f1)" >&2
printf '%s\n' "$out/$ipk"

#!/usr/bin/env bash
# Fetch one official LG USB update or use the verified copy in the build cache.
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd -P)
if [[ $# != 2 ]]; then
    echo "Usage: $0 GUEST CACHE_DIRECTORY" >&2
    exit 2
fi
entry=$(awk -F '\t' -v guest="$1" 'NR > 1 && $1 == guest {print; exit}' "$here/firmware.tsv")
if [[ -z $entry ]]; then
    echo "Unknown firmware guest: $1" >&2
    exit 2
fi
IFS=$'\t' read -r guest _model version _target _support url hash <<<"$entry"
if [[ ! $hash =~ ^[0-9a-f]{64}$ || $url != https://gscs-b2c.lge.com/downloadFile\?fileId=* ]]; then
    echo "Firmware must have a pinned LG download URL and SHA-256: $guest" >&2
    exit 2
fi
mkdir -p "$2"
cache=$(cd -- "$2" && pwd -P)
zip="$cache/lg-$guest-$version.zip"
if [[ ! -f $zip ]]; then
    temp=$(mktemp "$cache/.firmware.XXXXXX")
    trap 'rm -f -- "$temp"' EXIT
    curl --disable --fail --location --proto '=https' --proto-redir '=https' --retry 2 --connect-timeout 20 \
        --output "$temp" "$url"
    printf '%s  %s\n' "$hash" "$temp" | sha256sum --status -c -
    mv -- "$temp" "$zip"
    trap - EXIT
fi
if ! printf '%s  %s\n' "$hash" "$zip" | sha256sum --status -c -; then
    echo "Firmware ZIP checksum mismatch: $zip" >&2
    exit 1
fi
mapfile -t images < <(unzip -Z -1 "$zip" | awk 'tolower($0) ~ /\.epk$/')
if (( ${#images[@]} != 1 )); then
    echo "Expected exactly one EPK in $zip" >&2
    exit 1
fi
# Use a fresh temporary file and the verified ZIP. Keep the firmware basename
# because Beanjar and its extraction tools can use it when identifying the image.
image="$cache/${images[0]##*/}"
temp=$(mktemp "$cache/.epk.XXXXXX")
trap 'rm -f -- "$temp"' EXIT
unzip -p "$zip" "${images[0]}" >"$temp"
mv -- "$temp" "$image"
printf '%s\n' "$image"

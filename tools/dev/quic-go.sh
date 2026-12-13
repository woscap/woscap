#!/usr/bin/env bash
# Writes build/quic-go: quic-go at the version below, checked against its
# go.sum hash, with third_party/quic-go.patch applied. apps/paired/go.mod
# points its replace directive there. See third_party/quic-go.md.
# Run it before building apps/paired; it does nothing when already current.
set -euo pipefail
root=$(cd -- "$(dirname -- "$0")/../.." && pwd -P)
module=github.com/quic-go/quic-go
version=v0.66.0
sum=h1:NCsBBGZrI2HZC6aKt4I89T5i4Crt39EYNqkh0w2Wgmg=
patch=$root/third_party/quic-go.patch
dest=$root/build/quic-go

stamp="$version $(sha256sum <"$patch" | cut -d' ' -f1)"
[[ -f $dest/.tv-stream-patch && $(<"$dest/.tv-stream-patch") == "$stamp" ]] && exit 0

mkdir -p "$root/build"
work=$(mktemp -d "$root/build/quic-go.XXXXXX")
trap 'chmod -R u+w "$work" 2>/dev/null; rm -rf "$work"' EXIT
info=$(cd "$work" && GOWORK=off GOFLAGS=-mod=mod go mod download -json "$module@$version")
dir=$(sed -n 's/^\s*"Dir": "\(.*\)",\?$/\1/p' <<<"$info")
got=$(sed -n 's/^\s*"Sum": "\(.*\)",\?$/\1/p' <<<"$info")
[[ $got == "$sum" ]] || { echo "quic-go $version: hash $got, expected $sum" >&2; exit 1; }

cp -r "$dir" "$work/src"
chmod -R u+w "$work/src"
# The ceiling stops git from finding this repository above build/.
(cd "$work/src" && GIT_CEILING_DIRECTORIES="$work" git apply "$patch")
printf '%s\n' "$stamp" >"$work/src/.tv-stream-patch"
rm -rf "$dest"
mv "$work/src" "$dest"

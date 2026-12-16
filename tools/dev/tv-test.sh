#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "$0")/../.."
root=$PWD
export GOTELEMETRY=off

run() {
    printf '+'
    printf ' %q' "$@"
    printf '\n'
    "$@"
}

go_suite() (
    run tools/dev/quic-go.sh
    cd apps/paired
    run go test -mod=readonly ./...
    run go test -mod=readonly -tags tvcontrol ./...
)
browser_suite() {
    run node --test apps/paired/webtest/*.test.mjs
}
native_suite() {
    local campaign=$1 fixture output="$root/build/fuzz"
    mkdir -p "$output/corpus" "$output/failures"
    run "${CC:-clang}" -g -O1 -fno-sanitize-recover=all -fsanitize=fuzzer,address,undefined \
        -Itools/diagnostics/jpeg-tiles tools/fuzz/fuzz_tile_decoder.c -ljpeg -o "$output/tile-decoder"
    run "$output/tile-decoder" tools/fuzz/seeds/tile-decoder/* tools/fuzz/regressions/*
    if [[ $campaign == no ]]; then
        run "${CC:-clang}" -g -O1 -fno-sanitize-recover=all -fsanitize=address,undefined \
            -Itools/diagnostics/jpeg-tiles tools/fuzz/compare_tile_decoder.c -ljpeg -o "$output/compare-tiles"
        mkdir -p "$output/expected"
        for fixture in tools/fuzz/seeds/tile-decoder/* tools/fuzz/regressions/*; do
            "$output/compare-tiles" "$fixture" > "$output/expected/${fixture##*/}"
        done
        run node apps/paired/webtest/compare-tiles.mjs "$output/expected" \
            tools/fuzz/seeds/tile-decoder/* tools/fuzz/regressions/*
    fi
    if [[ $campaign == yes ]]; then
        run "$output/tile-decoder" -max_total_time="${WOSCAP_FUZZ_SECONDS:-5}" -timeout=5 -rss_limit_mb=1024 \
            -max_len=65536 -artifact_prefix="$output/failures/" "$output/corpus" tools/fuzz/seeds/tile-decoder
    fi
}
go_fuzz() (
    run tools/dev/quic-go.sh
    cd apps/paired
    local targets target
    targets=$(go test -mod=readonly -list '^Fuzz' .)
    while IFS= read -r target; do
        [[ $target == Fuzz* ]] || continue
        run go test -mod=readonly -run='^$' -fuzz="^${target}$" -fuzztime="${WOSCAP_GO_FUZZ_TIME:-5s}" -parallel=2 .
    done <<< "$targets"
)
case "${1:-host}" in
    host) go_suite; browser_suite; native_suite no ;;
    go) go_suite ;;
    browser) browser_suite ;;
    native) native_suite no ;;
    race)
        run tools/dev/quic-go.sh
        cd apps/paired
        run go test -mod=readonly -race -tags tvcontrol ./...
        ;;
    roles)
        run tools/dev/quic-go.sh
        cd apps/paired
        for role in tvcontrol tvworker; do
            run env CGO_ENABLED=0 GOOS=linux GOARCH=arm64 go build -mod=readonly -tags "$role" -o /dev/null .
        done
        ;;
    fuzz) native_suite yes; go_fuzz ;;
    package)
        [[ $# == 2 ]] || { echo "Usage: tools/dev/tv.sh test package IPK" >&2; exit 2; }
        run python3 tools/tv-build/verify.py "$2"
        ;;
    *) echo "Usage: tools/dev/tv.sh test [host|go|browser|native|race|roles|fuzz|package IPK|container]" >&2; exit 2 ;;
esac

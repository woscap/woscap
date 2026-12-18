#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "$0")/../.."
root=$PWD
# Every suite runs in the pinned build image. Only vuln needs the network.
if [[ -z ${WOSCAP_BUILDER:-} ]]; then
    options=()
    case "${1:-host}" in
        host|go|race|roles|fuzz|vuln) tools/dev/go-modules.sh ;;
    esac
    case "${1:-host}" in
        vuln) options=(--tools --net) ;;
        wasm) ;;
        app) options=(--browsers) ;;
        *) options=(--tools) ;;
    esac
    exec tools/tv-build/run.sh "${options[@]}" tools/dev/tv-test.sh "$@"
fi

run() {
    printf '+'
    printf ' %q' "$@"
    printf '\n'
    "$@"
}

go_suite() (
    cd apps
    run go vet -mod=readonly ./...
    run go test -mod=readonly ./...
)
browser_suite() {
    run node --test apps/player/webtest/*.test.mjs
}
native_suite() {
    local campaign=$1 fixture output="$root/build/fuzz"
    mkdir -p "$output/corpus" "$output/failures"
    run clang "@$root/tools/tv-build/warnings.flags" -g -O1 -fno-sanitize-recover=all -fsanitize=fuzzer,address,undefined \
        -Itools/diagnostics/jpeg-tiles tools/fuzz/fuzz_tile_decoder.c -ljpeg -o "$output/tile-decoder"
    run "$output/tile-decoder" tools/fuzz/seeds/tile-decoder/* tools/fuzz/regressions/*
    if [[ $campaign == no ]]; then
        run clang "@$root/tools/tv-build/warnings.flags" -g -O1 -fno-sanitize-recover=all -fsanitize=address,undefined \
            -Itools/diagnostics/jpeg-tiles tools/fuzz/compare_tile_decoder.c -ljpeg -o "$output/compare-tiles"
        mkdir -p "$output/expected"
        for fixture in tools/fuzz/seeds/tile-decoder/* tools/fuzz/regressions/*; do
            "$output/compare-tiles" "$fixture" > "$output/expected/${fixture##*/}"
        done
        run node apps/player/webtest/compare-tiles.mjs "$output/expected" \
            tools/fuzz/seeds/tile-decoder/* tools/fuzz/regressions/*
    fi
    if [[ $campaign == yes ]]; then
        run "$output/tile-decoder" -max_total_time="${WOSCAP_FUZZ_SECONDS:-5}" -timeout=5 -rss_limit_mb=1024 \
            -max_len=65536 -artifact_prefix="$output/failures/" "$output/corpus" tools/fuzz/seeds/tile-decoder
    fi
}
go_fuzz() (
    cd apps
    local package targets target
    for package in ./cli ./internal/protocol ./tv/stream; do
        targets=$(go test -mod=readonly -list '^Fuzz' "$package")
        while IFS= read -r target; do
            [[ $target == Fuzz* ]] || continue
            run go test -mod=readonly -run='^$' -fuzz="^${target}$" -fuzztime="${WOSCAP_GO_FUZZ_TIME:-5s}" -parallel=2 "$package"
        done <<< "$targets"
    done
)
case "${1:-host}" in
    host) go_suite; browser_suite; native_suite no ;;
    go) go_suite ;;
    browser) browser_suite ;;
    native) native_suite no ;;
    race)
        cd apps
        run go test -mod=readonly -race ./...
        ;;
    vuln)
        # The tool is pinned; its advisory database is always the current one.
        cd apps
        run go run golang.org/x/vuln/cmd/govulncheck@v1.11.0 ./...
        ;;
    wasm)
        mkdir -p build/wasm-check
        run apps/player/wasm/build.sh "$root/build/wasm-check/tiles.wasm"
        run bash tools/diagnostics/pyrowave-hybrid/browser/build.sh "$root/build/wasm-check/pyro.wasm"
        for name in tiles pyro; do
            cmp "build/wasm-check/$name.wasm" "apps/player/web/$name.wasm" || {
                echo "apps/player/web/$name.wasm does not match its sources. Run tools/dev/tv.sh wasm." >&2
                exit 1
            }
        done
        ;;
    roles)
        cd apps
        run env CGO_ENABLED=0 GOOS=linux GOARCH=arm64 go build -mod=readonly ./tv/control ./tv/worker
        run env CGO_ENABLED=0 GOOS=linux GOARCH=arm GOARM=7 go build -mod=readonly ./tv/control ./tv/worker
        ;;
    app) run python3 tools/diagnostics/tv-app/run.py "${@:2}" ;;
    fuzz) native_suite yes; go_fuzz ;;
    package)
        [[ $# == 2 ]] || { echo "Usage: tools/dev/tv.sh test package IPK" >&2; exit 2; }
        run python3 tools/tv-build/verify.py "$2"
        ;;
    *) echo "Usage: tools/dev/tv.sh test [host|go|browser|native|race|roles|wasm|app|fuzz|vuln|package IPK]" >&2; exit 2 ;;
esac

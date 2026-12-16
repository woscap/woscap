#!/bin/bash
# From repo root with upstream checked out in build/vdwt.
set -euo pipefail
dest=build/vdwt-trace
mkdir -p "$dest"
cp -r build/vdwt/{Cargo.toml,Cargo.lock,crates} "$dest/"
file="$dest/crates/vdwt/src/quant.rs"
sed -i '/pub fn quantize_row_stats(/,/^    }/c\    pub fn quantize_row_stats(\&self, src: \&[i16], dst: \&mut [i32]) -> (u32, u64) { trace_row(self, src, dst) }' "$file"
cat tools/diagnostics/vdwt/trace.rs >> "$file"
cd "$dest"
cargo build --release --frozen
target/release/vdwt encode ../vdwt/sample.y4m trace.vdwt --frames 2 --threads 1 --realtime --bitrate 40M --max-delay 1

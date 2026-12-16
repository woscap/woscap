import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { basename, join } from "node:path";
import { TileDecoder, APPLY_FAILED } from "../web/tiles.js";

const [expectedDir, ...fixtures] = process.argv.slice(2);
assert.ok(expectedDir && fixtures.length, "supply the native results directory and fixtures");
const wasm = readFileSync(new URL("../web/tiles.wasm", import.meta.url));
const decoder = await TileDecoder.create(`data:application/wasm;base64,${wasm.toString("base64")}`);
for (const fixture of fixtures) {
  decoder.reset();
  const records = readFileSync(fixture);
  const nativePictures = readFileSync(join(expectedDir, basename(fixture)), "utf8").trim().split("\n");
  const browserPictures = [];
  for (let offset = 0, sequence = 1; offset + 4 <= records.length; sequence++) {
    const declared = records.readUInt32BE(offset);
    offset += 4;
    const size = Math.min(declared, records.length - offset);
    assert.ok(size <= 1920 * 1080 * 3 / 2, fixture);
    const status = size ? decoder.apply(records.subarray(offset, offset + size), sequence) : APPLY_FAILED;
    if (status === APPLY_FAILED) {
      browserPictures.push("rejected");
    } else {
      const { width, height, data } = decoder.picture();
      let hash = 2166136261;
      for (const byte of data) hash = Math.imul(hash ^ byte, 16777619);
      browserPictures.push(`${width} ${height} ${hash >>> 0}`);
    }
    offset += size;
  }
  assert.deepEqual(browserPictures, nativePictures, fixture);
  console.log(`${fixture}: ${browserPictures.length} shared decoder results`);
}

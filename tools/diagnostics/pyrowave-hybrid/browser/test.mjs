// node test.mjs FILE.pwh REFERENCE.i420 [WASM]: accuracy against `host decode`, timing, damage.
import { openSync, readSync, readFileSync } from "node:fs";
import { PyroDecoder } from "./pyro.js";
import { packets } from "./live-file.mjs";
const wasm = readFileSync(process.argv[4] ?? new URL("pyro.wasm", import.meta.url));
const { w, h, out } = packets(process.argv[2]);
const decoder = await PyroDecoder.create(wasm);
const fd = openSync(process.argv[3]), n = w * h * 3 / 2, want = new Uint8Array(n);
let worst = 0, sum = 0, same = 0; const ms = [];
out.forEach((p, i) => {
  const t = performance.now(), r = decoder.apply(p, i);
  ms.push(performance.now() - t);
  if (!r || !decoder.ready) throw new Error(`picture ${i} result ${r}`);
  same += r === 1;
  readSync(fd, want, 0, n, i * n);
  const got = decoder.picture().data;
  for (let k = 0; k < n; k++) { const d = Math.abs(got[k] - want[k]); if (d > worst) worst = d; sum += d * d; }
});
const s = ms.slice(10).sort((a, b) => a - b), q = (f) => s[Math.floor(f * (s.length - 1))].toFixed(2);
console.log(`${w}x${h} ${out.length} pictures: max difference ${worst}, PSNR to reference ${(10 * Math.log10(65025 * n * out.length / (sum || 1))).toFixed(1)} dB, unchanged ${same}; decode ms p50 ${q(.5)} p95 ${q(.95)} max ${q(1)}; tables ${(decoder.exports.pyro_tables() >>> 0).toString(16)}`);
// Damage must neither trap nor stop later pictures from decoding.
let seed = 1, failed = 0, trials = 0;
const rand = (k) => (seed = (Math.imul(seed, 1103515245) + 12345) >>> 0) % k;
for (let t = 0; t < 400; t++) {
  let p = out[rand(out.length)].slice();
  if (t % 3 === 0) p = p.subarray(0, rand(p.length));
  else for (let k = rand(20) + 1; k--;) p[rand(t % 3 === 1 ? Math.min(400, p.length) : p.length)] = rand(256);
  failed += decoder.apply(p, t) === 0; trials++;
}
decoder.reset();
if (!decoder.apply(out[0], 0) || !decoder.ready) throw new Error("did not recover");
console.log(`damage: ${failed} of ${trials} rejected, no traps`);

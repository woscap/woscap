// node receive.mjs PORT WASM [LOSE_EVERY]: receives live.c's UDP stream directly, without
// the paired worker. A second decoder misses every LOSE_EVERYth picture and reports it,
// to measure recovery against the first.
import dgram from "node:dgram";
import { readFileSync } from "node:fs";
import { PyroDecoder } from "./pyro.js";
const [port, wasm, every = 0] = process.argv.slice(2);
const bytes = readFileSync(wasm);
const good = await PyroDecoder.create(bytes), lossy = await PyroDecoder.create(bytes);
const socket = dgram.createSocket({ type: "udp4", recvBufferSize: 8 << 20 });
let picture = null, count = 0, missing = 0, failed = 0, total = 0, sender = null, lostAt = -1, idle;
const decode = [], receive = [], damaged = [];
const q = (a, f) => a.length ? a.sort((x, y) => x - y)[Math.floor(f * (a.length - 1))].toFixed(2) : "-";
socket.on("message", (m, from) => {
  sender = from;
  clearTimeout(idle);
  idle = setTimeout(finish, 1500);
  const number = m.readUInt32BE(0), field = m.readUInt32BE(4), at = m.readUInt32BE(8);
  const index = (field >>> 28) & 7, size = field & 0x0fffffff;
  if (!picture || number > picture.number) {
    if (picture && (picture.left || number > picture.number + 1)) missing += number - picture.number - (picture.left ? 0 : 1);
    picture = { number, left: 6, parts: [], start: performance.now() };
  }
  if (number !== picture.number) return;
  const part = picture.parts[index] ??= { left: size, data: new Uint8Array(size) };
  part.data.set(m.subarray(12), at);
  if ((part.left -= m.length - 12) || --picture.left) return;
  const slices = picture.parts.map((p) => p.data);
  count++; total += slices.reduce((sum, slice) => sum + slice.length, 0);
  receive.push(performance.now() - picture.start);
  const t = performance.now();
  if (!slices.every((slice, i) => good.applySlice(slice, i, number)) || !good.commit()) failed++;
  decode.push(performance.now() - t);
  if (!+every) return;
  if (number % every === 0) {
    lostAt = number;
    const report = Buffer.alloc(4);
    report.writeUInt32BE(number + 1);
    socket.send(report, sender.port, sender.address);
    return;
  }
  lossy.apply(Buffer.concat(slices), number);
  const a = good.picture().data, b = lossy.picture().data;
  if (lostAt > 0) {
    const bad = Buffer.compare(a, b) !== 0;
    if (!bad) { damaged.push(number - lostAt); lostAt = -1; }
  }
});
function finish() {
  console.log(`received ${count} pictures, missing ${missing}, failed ${failed}, mean ${Math.round(total / count)} bytes, ready ${good.ready}`);
  console.log(`receive ms p50 ${q(receive, .5)} p95 ${q(receive, .95)}; decode ms p50 ${q(decode, .5)} p95 ${q(decode, .95)}`);
  if (+every) console.log(`pictures until exact after a loss: ${damaged.join(" ")}${lostAt > 0 ? ` (last loss at ${lostAt} open)` : ""}`);
  process.exit();
}
socket.bind(+port, () => console.log("listening"));

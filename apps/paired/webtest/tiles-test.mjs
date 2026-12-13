// Checks the browser's JPEG path in headless Chromium against the desktop's
// C code, on a recorded tile stream:
//   - tiles.wasm decodes every update (the C decoder it wraps matches the
//     desktop bit for bit; see capture-tiles.py),
//   - the renderer's GPU deblocking (JPEG_DEBLOCK in renderer.js) gives the
//     same planes as deblock.h run on the CPU inside tiles.wasm,
// and reports decode and GPU filter times.
//
// Record a stream first (see capture-tiles.py), then from the repository root:
//   node apps/paired/webtest/tiles-test.mjs build/webtest/game1.tiles
// CHROME overrides the browser command (default: the Chromium flatpak).
// The page runs with the bridge's headers: cross-origin isolation and the
// same Content-Security-Policy, so a blocked WebAssembly compile shows here.

import { createServer } from "node:http";
import { readFileSync, mkdirSync } from "node:fs";
import { spawn } from "node:child_process";
import { resolve, dirname, extname, join } from "node:path";
import { fileURLToPath } from "node:url";

const root = resolve(dirname(fileURLToPath(import.meta.url)), "../../..");
const web = join(root, "apps/paired/web");
const stream = process.argv[2];
if (!stream) {
  console.error("usage: node apps/paired/webtest/tiles-test.mjs RECORDING.tiles");
  process.exit(2);
}

const PAGE = `<!DOCTYPE html><meta charset="utf-8"><title>tiles test</title>
<canvas id="c"></canvas><script type="module" src="/test.js"></script>`;

// Runs in the page. Posts its result to window.result.
const TEST = `
import { TileDecoder, APPLY_FAILED } from "/web/tiles.js";
import { GlRenderer } from "/web/renderer.js";
const fnv = (p) => { let h = 2166136261; for (let i = 0; i < p.length; i++) h = Math.imul(h ^ p[i], 16777619) >>> 0; return h; };
try {
  const renderer = GlRenderer.create(document.getElementById("c"), () => {}, () => {});
  const gl = renderer.gl;
  const decoder = await TileDecoder.create();
  const data = new Uint8Array(await (await fetch("/stream")).arrayBuffer());
  const view = new DataView(data.buffer);
  let compared = 0, mismatches = [], failed = 0, decodeMs = [], filterMs = [];
  for (let at = 0; at + 8 <= data.length;) {
    const number = view.getUint32(at, true), size = view.getUint32(at + 4, true);
    const bytes = data.subarray(at + 8, at + 8 + size);
    at += 8 + size;
    let t = performance.now();
    if (decoder.apply(bytes, number) === APPLY_FAILED) { failed++; continue; }
    decodeMs.push(performance.now() - t);
    if (!decoder.ready) continue;
    const image = decoder.picture();
    t = performance.now();
    renderer.stageI420(image, true);
    renderer.draw(null, image.width, image.height, { deblock: false, scaling: "linear", outputWidth: 0, outputHeight: 0 });
    gl.finish();
    filterMs.push(performance.now() - t);
    // Read the filtered planes back and compare them with deblock.h.
    const { width, height } = image;
    const sizes = [[width, height], [width / 2, height / 2], [width / 2, height / 2]];
    const gpu = new Uint8Array(width * height * 3 / 2);
    const fb = gl.createFramebuffer();
    gl.bindFramebuffer(gl.FRAMEBUFFER, fb);
    let offset = 0;
    sizes.forEach(([w, h], i) => {
      gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, renderer.filtered[i], 0);
      const rgba = new Uint8Array(w * h * 4);
      gl.readPixels(0, 0, w, h, gl.RGBA, gl.UNSIGNED_BYTE, rgba);
      for (let k = 0; k < w * h; k++) gpu[offset + k] = rgba[k * 4];
      offset += w * h;
    });
    gl.bindFramebuffer(gl.FRAMEBUFFER, null);
    gl.deleteFramebuffer(fb);
    const cpu = decoder.picture({ cpuDeblock: true }).data;
    compared++;
    if (fnv(gpu) !== fnv(cpu)) {
      let first = -1;
      for (let k = 0; k < cpu.length; k++) if (cpu[k] !== gpu[k]) { first = k; break; }
      mismatches.push({ number, first, cpu: cpu[first], gpu: gpu[first] });
    }
  }
  const stat = (a) => { a.sort((x, y) => x - y); return a.length ? { mean: a.reduce((x, y) => x + y, 0) / a.length, p95: a[Math.floor(a.length * 0.95)], max: a[a.length - 1] } : null; };
  window.result = { renderer: renderer.describe(), compared, failed, mismatches: mismatches.slice(0, 5), mismatchCount: mismatches.length,
    decode: stat(decodeMs), filter: stat(filterMs), isolated: crossOriginIsolated };
} catch (error) {
  window.result = { error: String(error && error.stack || error) };
}`;

const csp = "default-src 'none'; script-src 'self' 'wasm-unsafe-eval'; worker-src 'self'; style-src 'self'; " +
  "img-src 'self' data:; connect-src 'self'; base-uri 'none'; form-action 'none'; frame-ancestors 'none'";
const types = { ".js": "text/javascript", ".wasm": "application/wasm", ".html": "text/html" };
const server = createServer((req, res) => {
  const headers = {
    "Cross-Origin-Opener-Policy": "same-origin", "Cross-Origin-Embedder-Policy": "require-corp",
    "Content-Security-Policy": csp, "X-Content-Type-Options": "nosniff",
  };
  try {
    let body, type;
    if (req.url === "/") [body, type] = [PAGE, "text/html"];
    else if (req.url === "/test.js") [body, type] = [TEST, "text/javascript"];
    else if (req.url === "/stream") [body, type] = [readFileSync(stream), "application/octet-stream"];
    else if (req.url.startsWith("/web/") && !req.url.includes("..")) {
      const path = join(web, req.url.slice(5));
      [body, type] = [readFileSync(path), types[extname(path)] ?? "application/octet-stream"];
    } else throw new Error("not found");
    res.writeHead(200, { ...headers, "Content-Type": type });
    res.end(body);
  } catch {
    res.writeHead(404, headers);
    res.end();
  }
});
await new Promise((ok) => server.listen(0, "127.0.0.1", ok));
const url = `http://127.0.0.1:${server.address().port}/`;

const profile = join(root, "build/webtest/chromium-profile");
mkdirSync(profile, { recursive: true });
const port = 9300 + Math.floor(Math.random() * 600);
const command = (process.env.CHROME ?? "flatpak run org.chromium.Chromium").split(" ");
const chrome = spawn(command[0], [...command.slice(1), "--headless=new", `--remote-debugging-port=${port}`,
  `--user-data-dir=${profile}`, "--no-first-run", "--enable-unsafe-swiftshader", "about:blank"], { stdio: "ignore" });

const finish = (code) => { chrome.kill(); server.close(); process.exit(code); };
try {
  let target;
  for (let i = 0; i < 100 && !target; i++) {
    await new Promise((ok) => setTimeout(ok, 200));
    try {
      target = (await (await fetch(`http://127.0.0.1:${port}/json/list`)).json()).find((t) => t.type === "page");
    } catch {}
  }
  if (!target) throw new Error("Chromium did not start");
  const socket = new WebSocket(target.webSocketDebuggerUrl);
  await new Promise((ok, fail) => { socket.onopen = ok; socket.onerror = fail; });
  let id = 0;
  const pending = new Map();
  socket.onmessage = ({ data }) => {
    const message = JSON.parse(data);
    if (pending.has(message.id)) { pending.get(message.id)(message); pending.delete(message.id); }
  };
  const send = (method, params = {}) => new Promise((ok) => { pending.set(++id, ok); socket.send(JSON.stringify({ id, method, params })); });
  await send("Page.navigate", { url });
  let result;
  for (let i = 0; i < 600 && !result; i++) {
    await new Promise((ok) => setTimeout(ok, 500));
    const reply = await send("Runtime.evaluate", { expression: "JSON.stringify(window.result ?? null)", returnByValue: true });
    result = JSON.parse(reply.result?.result?.value ?? "null");
  }
  if (!result) throw new Error("the page did not finish");
  console.log(JSON.stringify(result, null, 2));
  finish(result.error || result.mismatchCount || !result.compared ? 1 : 0);
} catch (error) {
  console.error(error.message);
  finish(1);
}

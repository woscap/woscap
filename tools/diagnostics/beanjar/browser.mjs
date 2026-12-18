// Exercise the stock browser player through Chromium's DevTools endpoint.
// Usage: node browser.mjs CDP_ORIGIN INVITE_URL mjpeg|mjpeg-tiles-adaptive
// Read the one-time pairing words from stdin and keep them out of logs.
import { readFileSync } from "node:fs";
import { setTimeout as sleep } from "node:timers/promises";

const [origin, invite, codec] = process.argv.slice(2);
if (!origin || !invite || !["mjpeg", "mjpeg-tiles-adaptive"].includes(codec)) {
  throw new Error("Usage: node browser.mjs CDP_ORIGIN INVITE_URL mjpeg|mjpeg-tiles-adaptive");
}
const pairing = readFileSync(0, "utf8").trim();
const words = pairing ? JSON.parse(pairing).words : "";
const targetResponse = await fetch(new URL("/json/new?about:blank", origin), { method: "PUT" });
if (!targetResponse.ok) throw new Error("Chromium refused to open a tab");
const target = await targetResponse.json();
const ws = new WebSocket(target.webSocketDebuggerUrl);
await new Promise((resolve, reject) => {
  ws.addEventListener("open", resolve, { once: true });
  ws.addEventListener("error", reject, { once: true });
});
let serial = 0;
const pending = new Map();
ws.addEventListener("message", ({ data }) => {
  const response = JSON.parse(data);
  const complete = pending.get(response.id);
  if (complete) complete(response);
});
function call(method, params = {}) {
  const id = ++serial;
  return new Promise((resolve, reject) => {
    const timeout = setTimeout(() => {
      pending.delete(id);
      reject(new Error(`${method} timed out`));
    }, 5000);
    pending.set(id, ({ result, error }) => {
      clearTimeout(timeout);
      pending.delete(id);
      if (error) reject(new Error(`${method}: ${error.message}`));
      else resolve(result);
    });
    ws.send(JSON.stringify({ id, method, params }));
  });
}
async function evaluate(expression) {
  const result = await call("Runtime.evaluate", { expression, returnByValue: true });
  if (result.exceptionDetails) throw new Error("Browser evaluation failed");
  return result.result.value;
}
async function waitFor(expression, name, seconds = 30) {
  const deadline = Date.now() + seconds * 1000;
  while (Date.now() < deadline) {
    const value = await evaluate(expression);
    if (value) return value;
    await sleep(400);
  }
  const status = await evaluate('document.getElementById("status")?.textContent');
  const setupTitle = await evaluate('document.getElementById("setup-title")?.textContent');
  const setup = await evaluate('document.getElementById("setup-message")?.textContent');
  throw new Error(`${name} timed out: ${[status, setupTitle, setup].filter(Boolean).join(" / ")}`);
}
try {
  await call("Page.navigate", { url: invite });
  const ready = 'document.getElementById("sub")?.textContent === "Not streaming" && !document.getElementById("play").disabled';
  await waitFor(`${ready} || document.getElementById("words-form")?.hidden === false`, "pairing prompt");
  if (!await evaluate(ready)) {
    if (!words) throw new Error("Pairing words are required");
    await evaluate(`document.getElementById("words").value = ${JSON.stringify(words)};
      document.getElementById("words-form").requestSubmit(); true`);
  }
  await waitFor(ready, "paired WebTransport");
  const selector = JSON.stringify(`[data-codec="${codec}"]`);
  const label = await evaluate(`(() => {
    const option = document.querySelector(${selector});
    if (!option || option.disabled) return "";
    document.getElementById("encoder-button").click();
    option.click();
    const audio = document.getElementById("audio");
    if (!audio.checked) audio.click(); // the player's default; guests have no capture device, so it stays silent
    return document.getElementById("encoder-button").textContent === option.textContent
      ? option.textContent : "";
  })()`);
  if (!label) throw new Error(`${codec} could not be selected in the browser player`);
  await evaluate('document.getElementById("play").click(); true');
  const hasFrames = `(() => {
    const match = document.getElementById("sub")?.textContent.match(/([0-9]+(?:\\.[0-9]+)?) fps/);
    return match && Number(match[1]) > 0;
  })()`;
  await waitFor(hasFrames, "first presented pictures", 45);
  await evaluate('document.getElementById("stats-toggle").click(); true');
  await sleep(1100);
  await waitFor(hasFrames, "second sample with presented pictures", 15);
  console.log(JSON.stringify(await evaluate(`({
    result: "presented pictures",
    browser: navigator.userAgent,
    encoder: document.getElementById("encoder-button").textContent,
    playback: document.getElementById("sub").textContent,
    stats: document.getElementById("stats-text").innerText,
    versions: document.getElementById("versions").textContent,
    audio: document.getElementById("audio").checked,
    unavailable: Object.fromEntries([...document.querySelectorAll("[data-codec]")].filter((option) => option.disabled)
      .map((option) => [option.dataset.codec, option.closest("tr").querySelector(".encoder-support").textContent])),
  })`), null, 2));
  await evaluate('document.getElementById("play").click(); true');
} finally {
  ws.close();
  await fetch(new URL(`/json/close/${target.id}`, origin));
}

// The page thread handles controls only. Media never passes through it:
// the worker owns the connection, decoding and the canvas, and audio goes
// from the worker to the AudioWorklet through shared memory.

import { createRing, RATE } from "./ring.js";
import { encoderProblem, usableCodec } from "./encoders.js";
import { reportFileName, reportIssueURL, reportSummary, stepText } from "./diagnostic.js";

const $ = (id) => document.getElementById(id);
const ui = {
  form: $("settings"), encoder: $("encoder-button"), bitrate: $("bitrate"), quality: $("quality"),
  bitrateField: $("bitrate-field"), qualityField: $("quality-field"), audio: $("audio"),
  play: $("play"), input: $("input"), screen: $("screen"), stage: $("stage"),
  status: $("status"), menu: $("menu"), stats: $("stats"), statsToggle: $("stats-toggle"),
  statsClose: $("stats-close"), statsText: $("stats-text"), logList: $("log-list"), logSave: $("log-save"),
  latencyChart: $("latency-chart"), latencyTitle: $("latency-title"), latencyTotal: $("latency-total"), latencyClock: $("latency-clock"),
  fullscreen: $("fullscreen"), scaling: $("scaling"), antialias: $("antialias"), deblock: $("deblock"),
  deblockField: $("deblock-field"),
  setup: $("setup"), setupTitle: $("setup-title"), setupText: $("setup-text"), setupSteps: $("setup-steps"),
  setupMessage: $("setup-message"), wordsForm: $("words-form"), words: $("words"),
  tvName: $("tv-name"), sub: $("sub"), forgetTV: $("forget-tv"), panelToggle: $("panel-toggle"),
  versions: $("versions"),
  more: $("more"), moreButton: $("more-button"), sourceLink: $("source-link"), bugLink: $("bug-link"),
};

// The project's public repository, for Source code and Report a bug.
// Empty hides both entries.
const REPOSITORY = "https://github.com/woscap/woscap";

const encoderOptions = [...document.querySelectorAll("[data-codec]")];
let encoder = encoderOptions[0];
// What the browser and the connected TV can do (encoders.js).
const encoderSupport = { webgl: true };
let savedCodec = encoder.dataset.codec; // the viewer's choice, kept while a TV cannot use it
for (const option of encoderOptions) {
  const support = option.closest("tr").querySelector(".encoder-support");
  support.dataset.text = support.textContent;
}

const TV_WIDTH = 1920, TV_HEIGHT = 1080;
const CURSOR_HIDE_MS = 5000;

let worker = null, audio = null, ring = null, active = false, connected = false;
let lastStats = null;
// This page's version (version.json, written by the build) and the TV's (sent at sign-in).
let playerVersion = "", tvVersion = "";
// "ui" while the TV's own screens are in front, "hdmi" while an HDMI
// source is. The TV reports it over the pointer stream.
let pointerMode = "unknown";
let inputs = null, switchingTo = 0, panelOff = false;
let lastPointer = { x: -1, y: -1 };

const control = (message) => worker?.postMessage({ type: "control", message });

// ---- Invitation: read the URL fragment once, then remove it -----------------
// Two kinds: the bridge's (#h=HASH&t=TOKEN) and the TV redirect's
// (#v=1&a=ADDRESS&c=HASHES), which carries no secret.

function fromB64u(text) {
  const binary = atob(text.replace(/-/g, "+").replace(/_/g, "/"));
  return Uint8Array.from(binary, (c) => c.charCodeAt(0));
}

function invitation() {
  const fragment = new URLSearchParams(location.hash.slice(1));
  if (/^[0-9a-f]{64}$/.test(fragment.get("h") ?? "") && /^[0-9a-f]{32}$/.test(fragment.get("t") ?? "")) {
    // Per tab, so a reload keeps working; closing the tab forgets it.
    sessionStorage.setItem("invitation", JSON.stringify({ h: fragment.get("h"), t: fragment.get("t") }));
  }
  let tvInvite = null;
  const address = fragment.get("a") ?? "";
  if (fragment.get("v") === "1" && /^[A-Za-z0-9.-]{1,253}:\d{1,5}$/.test(address)) {
    try {
      const pins = (fragment.get("c") ?? "").split(",").filter(Boolean).map(fromB64u).filter((p) => p.length === 32);
      if (pins.length && pins.length <= 4) tvInvite = { address, pins };
    } catch {}
  }
  if (location.hash) history.replaceState(null, "", location.pathname);
  return { bridge: JSON.parse(sessionStorage.getItem("invitation") ?? "null"), tvInvite };
}

function missingFeature() {
  if (!window.crossOriginIsolated) return "This page needs cross-origin isolation. Reload it; in a private window, use a normal window instead.";
  if (!("WebTransport" in window)) return "This browser does not support WebTransport. Use Chrome or Edge.";
  if (!("VideoDecoder" in window)) return "This browser does not support WebCodecs. Use Chrome or Edge.";
  if (!("transferControlToOffscreen" in HTMLCanvasElement.prototype)) return "This browser cannot draw from a worker.";
  return null;
}

// ---- Status --------------------------------------------------------------------

const messages = {
  connecting: "Connecting to the TV",
  starting: "Starting the stream",
  playing: "Waiting for the first picture",
  restarting: "Restarting the stream to recover the picture",
};

let noticeTimer = 0;

function showStatus(text, error = false) {
  clearTimeout(noticeTimer);
  ui.status.textContent = text;
  ui.status.classList.toggle("error", error);
}

// A notice disappears by itself; it never stops playback.
function showNotice(text) {
  showStatus(text, true);
  noticeTimer = setTimeout(() => showStatus(""), 6000);
}

function setActive(value) {
  active = value;
  ui.play.lastElementChild.textContent = value ? "Stop" : "Start";
  ui.play.title = value ? "Stop the stream" : "Start the stream";
  ui.play.classList.toggle("stop", value);
  keepScreenOn(value);
  if (!value) {
    setPointerMode("unknown");
    lastStats = null;
    renderStats();
  }
  updateSubtitle();
}

// ---- Keep the screen on while streaming -----------------------------------------
// Browsers keep the display awake for a playing <video>, not for a canvas,
// so ask for a screen wake lock while a stream is active. The browser
// drops it whenever the page is hidden; take it again when it comes back.

let wakeLock = null, wantWake = false, requesting = false;

async function keepScreenOn(on) {
  wantWake = on;
  if (!("wakeLock" in navigator)) return;
  if (!on) {
    const lock = wakeLock;
    wakeLock = null;
    await lock?.release().catch(() => {});
    return;
  }
  if (wakeLock || requesting || document.visibilityState !== "visible") return;
  requesting = true;
  try {
    const lock = await navigator.wakeLock.request("screen");
    if (!wantWake) { lock.release().catch(() => {}); return; }
    wakeLock = lock;
    lock.addEventListener("release", () => { if (wakeLock === lock) wakeLock = null; });
  } catch (error) {
    pageLog(`Screen wake lock refused: ${error.message}`);
  } finally {
    requesting = false;
  }
}

document.addEventListener("visibilitychange", () => { if (wantWake) keepScreenOn(true); });

// Under the TV's name: what is playing, or that nothing is.
function updateSubtitle() {
  const format = encoder.textContent;
  const latency = lastStats?.latency;
  const delay = latency ? ` · ${latency.captured ? "≈ " : ""}${latencyMs(latency.total.mean)}` : "";
  const rate = lastStats ? ` · ${lastStats.mbps.toFixed(1)} Mb/s · ${lastStats.fps} fps${delay}` : "";
  ui.sub.textContent = !connected ? "Not connected" : active ? `${format}${rate}` : "Not streaming";
}

// ---- Settings, remembered between visits -----------------------------------

function settings() {
  return {
    codec: encoder.dataset.codec,
    bitrate: clamp(ui.bitrate.valueAsNumber, 1, 80, 40),
    quality: clamp(ui.quality.valueAsNumber, 1, 100, 80),
    audio: ui.audio.checked,
  };
}

const clamp = (n, low, high, fallback) => (Number.isFinite(n) ? Math.min(high, Math.max(low, Math.round(n))) : fallback);

function restoreSettings() {
  try {
    const saved = JSON.parse(localStorage.getItem("settings") ?? "{}");
    encoder = encoderOptions.find((option) => option.dataset.codec === saved.codec) ?? encoder;
    savedCodec = encoder.dataset.codec;
    if (saved.bitrate) ui.bitrate.value = saved.bitrate;
    if (saved.quality) ui.quality.value = saved.quality;
    if (typeof saved.audio === "boolean") ui.audio.checked = saved.audio;
  } catch {}
  showCodecFields();
  syncBitrate();
}

function showEncoderSupport() {
  for (const option of encoderOptions) {
    const problem = encoderProblem(option.dataset.codec, encoderSupport);
    const support = option.closest("tr").querySelector(".encoder-support");
    option.disabled = Boolean(problem);
    support.textContent = problem ? `Unavailable · ${problem}` : support.dataset.text;
  }
  const codec = usableCodec(savedCodec, encoderOptions.map((option) => option.dataset.codec), encoderSupport);
  encoder = encoderOptions.find((option) => option.dataset.codec === codec);
  showCodecFields();
  updateSubtitle();
}

function showCodecFields() {
  const jpeg = encoder.dataset.codec.startsWith("mjpeg");
  ui.encoder.textContent = encoder.textContent;
  for (const option of encoderOptions) {
    option.setAttribute("aria-pressed", String(option === encoder));
  }
  ui.bitrateField.hidden = jpeg;
  ui.qualityField.hidden = !jpeg;
  // Adaptive tiles lower the quality under load; the field is the ceiling.
  const adaptive = encoder.dataset.codec === "mjpeg-tiles-adaptive";
  ui.qualityField.querySelector("span").textContent = adaptive ? "Max quality" : "Quality";
  ui.qualityField.title = adaptive
    ? "Highest JPEG quality, 1–100. The TV lowers it while motion would exceed the network."
    : "JPEG quality, 1–100. Higher is sharper and uses more bandwidth.";
}

// ---- Picture: scaling and deblocking in the worker's WebGL2 renderer -----------

function restorePicture() {
  try {
    const saved = JSON.parse(localStorage.getItem("picture") ?? "{}");
    if ([...ui.scaling.options].some((o) => o.value === saved.scaling)) ui.scaling.value = saved.scaling;
    if ([...ui.antialias.options].some((o) => o.value === saved.antialias)) ui.antialias.value = saved.antialias;
    if (typeof saved.deblock === "boolean") ui.deblock.checked = saved.deblock;
  } catch {}
}

function sendPicture() {
  const picture = { scaling: ui.scaling.value, antialias: ui.antialias.value, deblock: ui.deblock.checked };
  localStorage.setItem("picture", JSON.stringify(picture));
  worker?.postMessage({ type: "picture", picture });
}

// The scaling filters draw at the picture's on-screen size in device
// pixels: the canvas box, letterboxed to 16:9.
function watchPictureSize() {
  new ResizeObserver(([entry]) => {
    const box = entry.devicePixelContentBoxSize?.[0];
    const width = box ? box.inlineSize : Math.round(entry.contentRect.width * devicePixelRatio);
    const height = box ? box.blockSize : Math.round(entry.contentRect.height * devicePixelRatio);
    const scale = Math.min(width / TV_WIDTH, height / TV_HEIGHT);
    worker?.postMessage({ type: "picture", picture: {
      outputWidth: Math.max(1, Math.round(TV_WIDTH * scale)),
      outputHeight: Math.max(1, Math.round(TV_HEIGHT * scale)),
    } });
  }).observe(ui.screen);
}

// ---- Start and stop ------------------------------------------------------------

async function startAudio() {
  if (!audio) {
    audio = new AudioContext({ sampleRate: RATE, latencyHint: "interactive" });
    await audio.audioWorklet.addModule("audio-worklet.js");
    const node = new AudioWorkletNode(audio, "pcm-player", {
      numberOfInputs: 0, outputChannelCount: [2], processorOptions: ring,
    });
    node.connect(audio.destination);
  }
  await audio.resume();
}

function syncBitrate() {
  const { bitrate } = settings();
  ui.bitrate.value = bitrate;
  $("bitrate-slider").value = bitrate;
  ui.bitrateField.textContent = `${bitrate} Mb/s`;
}

function saveSettings(current) {
  try {
    // The viewer's encoder, not the one standing in for it on this TV.
    localStorage.setItem("settings", JSON.stringify({ ...current, codec: savedCodec }));
  } catch {}
}

function applyStreamSettings() {
  if (active) start();
  else saveSettings(settings());
}

function start() {
  const current = settings();
  saveSettings(current);
  setActive(true);
  showStatus(messages.connecting);
  // The AudioContext must start from the click, before any await.
  if (current.audio) startAudio().catch(() => showNotice("Audio could not start; video continues."));
  else audio?.suspend();
  worker.postMessage({ type: "start", settings: current });
}

function stop() {
  setActive(false);
  showStatus("");
  worker.postMessage({ type: "stop" });
  audio?.suspend();
}

// ---- Worker messages -----------------------------------------------------------

function onWorkerMessage({ data }) {
  switch (data.type) {
    case "picture-support":
      // Without WebGL2 the worker draws with a 2D canvas and no filters.
      ui.scaling.disabled = ui.antialias.disabled = ui.deblock.disabled = !data.webgl;
      encoderSupport.webgl = data.webgl;
      showEncoderSupport();
      if (!data.webgl) {
        ui.scaling.title = ui.antialias.title = ui.deblock.title = "This browser has no WebGL2.";
      }
      break;
    case "connected":
      if (ui.status.classList.contains("error")) showStatus("");
      hideSetup();
      ui.play.disabled = false;
      connected = true;
      tvVersion = data.tvVersion ?? "";
      encoderSupport.modes = data.modes;
      encoderSupport.unavailable = data.unavailable;
      showEncoderSupport();
      setDiagnosticSupport(data.features?.includes("report") ?? false);
      showVersions();
      if (data.tvName) {
        ui.tvName.textContent = data.tvName;
        document.title = `${data.tvName} · woscap`;
        ui.forgetTV.disabled = false;
      }
      updateSubtitle();
      break;
    case "link-closed":
      diagnosticFailed("The connection to the TV closed. Reload the page, then run the diagnostic again.");
      break;
    case "need-tv":
      connected = false;
      if (data.first) {
        ui.tvName.textContent = document.title = "woscap";
        ui.forgetTV.disabled = true;
      }
      updateSubtitle();
      showSetup(data.first ? "first" : "reconnect", data.message);
      break;
    case "need-words":
      connected = false;
      updateSubtitle();
      showSetup("words", data.message);
      break;
    case "event":
      onEvent(data.event);
      break;
    case "error":
      pageLog(`Error shown: ${data.message}`);
      setActive(false);
      showStatus(data.message, true);
      break;
    case "stats":
      // The worker reports every second, playing or not.
      lastStats = active ? data : null;
      renderStats();
      updateSubtitle();
      break;
    case "log":
      addLog(data.at, data.text);
      break;
  }
}

function onEvent(event) {
  if (event.notice) showNotice(event.notice);
  if (event.inputs) setInputs(event.inputs);
  switch (event.state) {
    case "showing":
      showStatus("");
      break;
    case "stopped":
      if (active) { setActive(false); showStatus("The stream stopped."); }
      break;
    case "waiting":
      showStatus(`Waiting for a signal on HDMI ${event.input}`);
      break;
    case "report":
      onDiagnostic(event.report);
      break;
    case "pointer":
      setPointerMode(event.pointer);
      break;
    case "input-set":
      switchingTo = 0;
      renderInputs();
      if (!active) showStatus("");
      break;
    case "panel":
      panelOff = !event.on;
      ui.panelToggle.setAttribute("aria-checked", String(panelOff));
      break;
    default:
      if (messages[event.state]) showStatus(messages[event.state]);
  }
}

// ---- Event log ------------------------------------------------------------------
// The worker, the bridge and this page add timestamped lines. The newest
// LOG_LIMIT stay in memory; Save log writes them to a text file.

const LOG_LIMIT = 2000;
const logEntries = [];

const clock = (at) => {
  const d = new Date(at);
  const two = (n) => String(n).padStart(2, "0");
  return `${two(d.getHours())}:${two(d.getMinutes())}:${two(d.getSeconds())}.${String(d.getMilliseconds()).padStart(3, "0")}`;
};

function addLog(at, text) {
  const line = `${clock(at)}  ${text}`;
  logEntries.push(line);
  console.info(line);
  if (logEntries.length > LOG_LIMIT) logEntries.shift();
  const item = document.createElement("li");
  item.textContent = line;
  const list = ui.logList;
  const atBottom = list.scrollTop + list.clientHeight >= list.scrollHeight - 4;
  list.append(item);
  while (list.childElementCount > 200) list.firstElementChild.remove();
  if (atBottom) list.scrollTop = list.scrollHeight;
}

const pageLog = (text) => addLog(Date.now(), text);

function saveText(name, text) {
  const link = document.createElement("a");
  link.href = URL.createObjectURL(new Blob([text], { type: "text/plain" }));
  link.download = name;
  link.click();
  setTimeout(() => URL.revokeObjectURL(link.href), 1000);
}

function saveLog() {
  const stamp = new Date().toISOString().slice(0, 19).replace(/[:T]/g, "-");
  saveText(`woscap-log-${stamp}.txt`, logEntries.join("\n") + "\n");
}

// ---- Diagnostic tool (diagnostic.js reads the report) ---------------------------

const diagnostic = {
  open: $("diagnostic-open"), dialog: $("diagnostic-dialog"), status: $("diagnostic-status"),
  results: $("diagnostic-results"), report: $("diagnostic-report"), text: $("diagnostic-text"),
  share: $("diagnostic-share"), run: $("diagnostic-run"), save: $("diagnostic-save"), issue: $("diagnostic-issue"),
};
let diagnosing = false;

function setDiagnosticSupport(supported) {
  diagnostic.open.disabled = !supported;
  diagnostic.open.title = supported ? "" : "Update woscap on the TV to use the diagnostic tool.";
}

function showDiagnostic(status, text = "") {
  diagnostic.status.textContent = status;
  diagnostic.run.disabled = diagnosing;
  diagnostic.run.textContent = text ? "Run again" : "Run diagnostic";
  diagnostic.results.replaceChildren(...reportSummary(text).flatMap(({ label, state, detail }) => {
    const name = document.createElement("dt"), result = document.createElement("dd");
    name.textContent = label;
    result.textContent = state[0].toUpperCase() + state.slice(1);
    if (detail) result.append(Object.assign(document.createElement("small"), { textContent: detail }));
    return [name, result];
  }));
  diagnostic.text.textContent = text;
  for (const part of ["results", "report", "save"]) diagnostic[part].hidden = !text;
  diagnostic.share.hidden = diagnostic.issue.hidden = !text || !REPOSITORY;
  if (!text) return;
  const name = reportFileName(text);
  const versions = `Player ${playerVersion || "unknown"}, TV app ${tvVersion || "unknown"}`;
  diagnostic.save.onclick = () => saveText(name, text);
  // The link opens the issue; its click also saves the file to attach.
  diagnostic.issue.onclick = diagnostic.save.onclick;
  if (REPOSITORY) diagnostic.issue.href = reportIssueURL(REPOSITORY, text, name, versions);
}

function runDiagnostic() {
  if (active) stop();
  diagnosing = true;
  showDiagnostic("Starting…");
  control({ op: "report" });
}

function diagnosticFailed(message) {
  if (!diagnosing) return;
  diagnosing = false;
  showDiagnostic(message);
}

function onDiagnostic(report) {
  if (report.state === "running") {
    diagnosing = true;
    showDiagnostic(stepText(report.step));
    return;
  }
  diagnosing = false;
  showDiagnostic(report.state === "done" ? "Finished. “Works” means the encoder kept up. It doesn't check how the picture looks."
    : `The diagnostic failed. ${report.error ?? ""}`, report.text);
}

// Rows of the Stats for nerds panel: [label, value].
function statsRows(s) {
  if (!s) return [["Video", active ? "waiting for pictures" : "not streaming"]];
  const ms = (v) => `${v.mean.toFixed(1)} / ${v.p95.toFixed(1)} ms`;
  const lost = [`${s.missing} lost`, `${s.incomplete} incomplete`];
  if (s.skipped) lost.push(`${s.skipped} skipped`);
  if (s.decodeErrors) lost.push(`${s.decodeErrors} decode errors`);
  return [
    ["Decoder", `${s.decoder} · queue ${s.queue}`],
    ["", "mean / p95"],
    ["Packet arrival", `${ms(s.receive)} (pacer budget ${ms(s.wire)})`],
    ...(s.assemblyCPU ? [["Slice assembly CPU", ms(s.assemblyCPU)]] : []),
    ...(s.videoPackets ? [["Split video packets", `${s.splitPackets} of ${s.videoPackets}`]] : []),
    ["Pictures", lost.join(" · ")],
    ["Audio", ui.audio.checked
      ? `${Math.round(s.audioMs)} ms buffered · ${s.underruns} underruns · ${s.audioDrops} trims`
      : "sound off"],
    ["Relay", `${s.relayed} datagrams/s · ${s.relayDropped} dropped · slowest ${s.relayMaxUs} µs`],
  ];
}

// The first three stages happen on the TV, the rest here. Senders that report
// no stages get one "Before arrival" block in the network slot instead.
const latencyStages = [
  ["TV queue", "Capture until the encoder picked the picture up: handoff, and waiting for a free encoder."],
  ["TV encode", "The encoder working on the picture. For sliced pictures, until the first slice is ready."],
  ["TV send", "Encoded until the first datagram leaves the TV, including the sender's pacing."],
  ["Network", "First datagram sent to first datagram received here: the link, the PC helper's relay, and the clock estimate's uncertainty."],
  ["Deliver & assemble", "First datagram to the complete picture, including pacing, link queueing and reassembly."],
  ["Decode", "Complete picture to decoded output, including decoder queueing."],
  ["Canvas draw", "Decoded output to canvas submission, including picture staging and rendering commands."],
];
const BEFORE_ARRIVAL = ["Before arrival", "Capture to the first datagram on the PC, including capture processing, encoding and initial delivery. This sender does not report its own stages."];
// Where the chart starts for each kind of timing the sender provides.
const latencyFirstStage = { tv: 0, capture: 3, receive: 4 };
const latencyTitles = { tv: "Capture to canvas", capture: "Capture to canvas", receive: "First datagram to canvas" };
const stageLabel = (latency, index) => (index === 3 && latency.mode === "capture" ? BEFORE_ARRIVAL : latencyStages[index]);
const latencyMs = (ms) => `${ms.toFixed(1)} ms`;
const latencyHeadline = ({ total }) => `${latencyMs(total.mean)} avg · ${latencyMs(total.p95)} p95`;
const clockUncertainty = ({ clockError }) => `Clock uncertainty ±${Math.ceil(clockError)} ms`;

// Keep the chart elements in place while the values refresh.
const latencyChartStages = latencyStages.map(([label, description], index) => {
  const block = document.createElement("span");
  const item = document.createElement("div");
  const name = document.createElement("dt");
  const value = document.createElement("dd");
  block.dataset.stage = item.dataset.stage = index;
  item.title = description;
  name.textContent = label;
  item.append(name, value);
  ui.latencyChart.querySelector(".latency-stack").append(block);
  ui.latencyChart.querySelector(".latency-stages").append(item);
  return { block, item, name, value };
});

function renderStats() {
  const latency = lastStats?.latency;
  updateSubtitle();
  if (ui.stats.hidden) return;
  ui.latencyChart.hidden = !latency;
  if (latency) {
    const sampled = `${latency.count} sampled in 3 s`;
    ui.latencyTitle.textContent = latencyTitles[latency.mode];
    ui.latencyTotal.textContent = latencyHeadline(latency);
    ui.latencyClock.textContent = {
      tv: `On the TV ${latencyMs(latency.stages[0] + latency.stages[1] + latency.stages[2])} avg · ${clockUncertainty(latency)} · ${sampled}`,
      capture: `Assembled in ${latencyMs(latency.stages[3] + latency.stages[4])} avg · ${clockUncertainty(latency)} · ${sampled} · ` +
        "This TV build does not report its stages; update the TV app to see them.",
      receive: `This sender sends no capture time, so TV capture and encoding are not counted · ${sampled}`,
    }[latency.mode];
    latencyChartStages.forEach(({ block, item, name, value }, index) => {
      const ms = latency.stages[index];
      block.hidden = item.hidden = index < latencyFirstStage[latency.mode];
      const [label, description] = stageLabel(latency, index);
      name.textContent = label;
      item.title = description;
      block.style.flexGrow = latency.total.mean ? ms / latency.total.mean : 0;
      value.textContent = latencyMs(ms);
    });
  }
  ui.statsText.replaceChildren(...statsRows(lastStats).flatMap(([label, value]) => {
    const term = document.createElement("dt");
    const detail = document.createElement("dd");
    term.textContent = label;
    detail.textContent = value;
    return [term, detail];
  }));
}

function showStats(show) {
  ui.stats.hidden = !show;
  ui.statsToggle.setAttribute("aria-checked", String(show));
  renderStats();
}

// ---- Inputs --------------------------------------------------------------------

function inputName(device) {
  const port = `HDMI ${device.port}`;
  const label = (device.label ?? "").trim().replace(/\s+/g, " ");
  let name = label && label !== port ? `${label} (${port})` : port;
  if (device.hdmiPlugIn === false) name += ", unplugged";
  else if (device.hdmiSignalExist === false) name += ", no signal";
  return name;
}

function setInputs(snapshot) {
  const devices = (snapshot.devices ?? []).filter((d) => d.port >= 1 && d.port <= 4).sort((a, b) => a.port - b.port);
  inputs = { current: snapshot.current ?? 0, devices };
  renderInputs();
}

function renderInputs() {
  const select = ui.input;
  select.replaceChildren();
  if (!inputs) {
    select.append(new Option("Reading inputs", ""));
    select.disabled = true;
    return;
  }
  if (switchingTo) select.append(new Option(`Switching to HDMI ${switchingTo}`, "", true, true));
  else if (!inputs.current) select.append(new Option("TV", "", true, true));
  for (const device of inputs.devices) {
    select.append(new Option(inputName(device), device.port, false, !switchingTo && device.port === inputs.current));
  }
  select.disabled = switchingTo !== 0;
}

function switchInput(port) {
  if (!port || port === inputs?.current || switchingTo) return;
  switchingTo = port;
  renderInputs();
  control({ op: "set-hdmi", input: port });
}

const refreshInputs = () => control({ op: "hdmi-status" });

// ---- Pointer ---------------------------------------------------------------------

function setPointerMode(mode) {
  const changed = mode !== pointerMode;
  pointerMode = mode;
  ui.stage.dataset.pointer = mode;
  updateCursor();
  // HDMI does not show the TV's pointer. Hide the cursor until the mouse moves.
  if (changed && mode === "hdmi" && active) ui.stage.classList.add("idle");
  // Resend the position when the TV's screens come back.
  lastPointer = { x: -1, y: -1 };
  // The foreground input changed, perhaps from the TV's own remote.
  if (changed && (mode === "ui" || mode === "hdmi")) refreshInputs();
}

// Maps a mouse position to the TV's 1920x1080 UI coordinates, inside the
// letterboxed picture. Returns null outside it.
function tvPoint(event) {
  const box = ui.screen.getBoundingClientRect();
  const scale = Math.min(box.width / TV_WIDTH, box.height / TV_HEIGHT);
  const left = box.left + (box.width - TV_WIDTH * scale) / 2;
  const top = box.top + (box.height - TV_HEIGHT * scale) / 2;
  const x = Math.floor((event.clientX - left) / scale);
  const y = Math.floor((event.clientY - top) / scale);
  if (x < 0 || y < 0 || x >= TV_WIDTH || y >= TV_HEIGHT) return null;
  return { x, y };
}

function movePointer(event) {
  if (!active || pointerMode !== "ui") return false;
  const point = tvPoint(event);
  if (!point) return false;
  if (point.x !== lastPointer.x || point.y !== lastPointer.y) {
    lastPointer = point;
    control({ op: "pointer", x: point.x, y: point.y });
  }
  return true;
}

// The system cursor sits exactly where the TV's goes, so it is the pointer.
// Hide it after a few seconds still, as the desktop does.
let cursorTimer = 0;
function wakeCursor() {
  ui.stage.classList.remove("idle");
  clearTimeout(cursorTimer);
  cursorTimer = setTimeout(() => { if (active) ui.stage.classList.add("idle"); }, CURSOR_HIDE_MS);
}

// The TV's pointer is a drop: a circle with a square top-left corner, the
// tip. Over the TV's own screens the system cursor takes that shape at the
// picture's scale, with its hotspot on the tip, so the two coincide.
// POINTER_SIZE is the drop's width in the TV's 1920x1080 UI pixels.
const POINTER_SIZE = 44;
let cursorScale = 0;

function updateCursor() {
  const box = ui.screen.getBoundingClientRect();
  const scale = Math.min(box.width / TV_WIDTH, box.height / TV_HEIGHT);
  if (pointerMode !== "ui" || !active || !(scale > 0)) {
    ui.screen.style.cursor = "";
    cursorScale = 0;
    return;
  }
  if (Math.abs(scale - cursorScale) < 0.01) return;
  cursorScale = scale;
  // Browsers cap cursor images near 128 px and ignore larger ones.
  const size = Math.max(16, Math.min(96, Math.round(POINTER_SIZE * scale)));
  const r = size / 2 - 1.5;
  const svg = `<svg xmlns="http://www.w3.org/2000/svg" width="${size}" height="${size}">` +
    `<path d="M1.5 1.5H${size / 2}A${r} ${r} 0 1 1 1.5 ${size / 2}Z" fill="rgba(70,70,110,.55)" ` +
    `stroke="#fff" stroke-width="2" stroke-linejoin="round"/></svg>`;
  ui.screen.style.cursor = `url("data:image/svg+xml,${encodeURIComponent(svg)}") 1 1, default`;
}

// ---- Context menu ----------------------------------------------------------------

function menuEntries() {
  const entries = [
    { label: "Home", run: () => press("HOME") },
    { label: "Back", run: () => press("BACK") },
    "separator",
    { heading: "Input" },
  ];
  if (!inputs) entries.push({ label: "Reading inputs", disabled: true });
  else for (const device of inputs.devices) {
    entries.push({
      label: switchingTo === device.port ? `Switching to HDMI ${device.port}` : inputName(device),
      checked: device.port === inputs.current, disabled: switchingTo !== 0,
      run: () => switchInput(device.port),
    });
  }
  entries.push(
    "separator",
    { label: "Volume up", run: () => press("VOLUMEUP") },
    { label: "Volume down", run: () => press("VOLUMEDOWN") },
    { label: "Mute", run: () => press("MUTE") },
  );
  if (!ui.scaling.disabled) {
    const choose = (apply) => () => { apply(); sendPicture(); };
    entries.push("separator", { heading: "Scaling" });
    for (const option of ui.scaling.options) {
      entries.push({ label: option.textContent, checked: ui.scaling.value === option.value,
        run: choose(() => { ui.scaling.value = option.value; }) });
    }
    entries.push("separator", { heading: "Anti-aliasing" });
    for (const option of ui.antialias.options) {
      entries.push({ label: option.textContent, checked: ui.antialias.value === option.value,
        run: choose(() => { ui.antialias.value = option.value; }) });
    }
    if (!ui.deblockField.hidden) {
      entries.push({ label: "Deblocking", checked: ui.deblock.checked,
        run: choose(() => { ui.deblock.checked = !ui.deblock.checked; }) });
    }
  }
  entries.push(
    "separator",
    { label: "Stats for nerds", checked: !ui.stats.hidden, run: () => showStats(ui.stats.hidden) },
    { label: "TV panel off", checked: panelOff, run: togglePanel },
    browserFullscreen
      ? { label: "Press F11 to leave full screen", disabled: true }
      : { label: document.fullscreenElement ? "Exit full screen" : "Full screen", run: toggleFullscreen },
  );
  return entries;
}

function renderMenu() {
  const items = menuEntries().map((entry) => {
    if (entry === "separator") {
      const line = document.createElement("hr");
      line.setAttribute("role", "separator");
      return line;
    }
    if (entry.heading) {
      const heading = document.createElement("div");
      heading.className = "heading";
      heading.setAttribute("role", "presentation");
      heading.textContent = entry.heading;
      return heading;
    }
    const item = document.createElement("button");
    item.type = "button";
    item.textContent = entry.label;
    item.disabled = Boolean(entry.disabled);
    item.tabIndex = -1;
    if ("checked" in entry) {
      item.setAttribute("role", "menuitemcheckbox");
      item.setAttribute("aria-checked", String(entry.checked));
    } else {
      item.setAttribute("role", "menuitem");
    }
    item.addEventListener("click", () => { closeMenu(); entry.run(); });
    return item;
  });
  ui.menu.replaceChildren(...items);
}

function openMenu(x, y) {
  renderMenu();
  ui.menu.hidden = false;
  const stage = ui.stage.getBoundingClientRect();
  const menu = ui.menu.getBoundingClientRect();
  ui.menu.style.left = `${Math.min(x - stage.left, stage.width - menu.width - 4)}px`;
  ui.menu.style.top = `${Math.max(0, Math.min(y - stage.top, stage.height - menu.height - 4))}px`;
  focusItem(0);
  refreshInputs();
}

function closeMenu() {
  if (ui.menu.hidden) return;
  ui.menu.hidden = true;
  ui.screen.focus({ preventScroll: true });
}

const menuItems = () => [...ui.menu.querySelectorAll("button:not(:disabled)")];

function focusItem(index) {
  const items = menuItems();
  if (items.length) items[(index + items.length) % items.length].focus();
}

function onMenuKey(event) {
  const items = menuItems();
  const at = items.indexOf(document.activeElement);
  const keys = { ArrowDown: at + 1, ArrowUp: at - 1, Home: 0, End: items.length - 1 };
  if (event.key in keys) {
    event.preventDefault();
    focusItem(keys[event.key]);
  } else if (event.key === "Escape" || event.key === "Tab") {
    event.preventDefault();
    closeMenu();
  }
}

// ---- Remote and view ---------------------------------------------------------------

const keys = { ArrowUp: "UP", ArrowDown: "DOWN", ArrowLeft: "LEFT", ArrowRight: "RIGHT", Enter: "ENTER", Backspace: "BACK", Home: "HOME" };

function press(button) {
  control({ op: "button", button });
}

const togglePanel = () => control({ op: "panel", on: panelOff });

function toggleFullscreen() {
  if (document.fullscreenElement) document.exitFullscreen();
  else ui.stage.requestFullscreen();
}

// The browser's own full screen (F11) fires no fullscreenchange and
// cannot be left from the page. Treat a window that fills the screen
// as full screen too, and hide the controls the same way.
const displayFullscreen = matchMedia("(display-mode: fullscreen)");
let browserFullscreen = false;

function updateBrowserFullscreen() {
  const fills = Math.abs(innerWidth - screen.width) <= 1 && Math.abs(innerHeight - screen.height) <= 1;
  const now = !document.fullscreenElement && (displayFullscreen.matches || fills);
  if (now === browserFullscreen) return;
  browserFullscreen = now;
  document.body.classList.toggle("immersive", now);
  closeMenu();
  pageLog(now ? "Browser full screen: controls hidden" : "Left browser full screen");
}

// ---- More: the menu under the bar's last button --------------------------------

function setUpMore() {
  // Placed under its button by hand: anchor positioning is not everywhere yet.
  ui.more.addEventListener("beforetoggle", (event) => {
    const open = event.newState === "open";
    ui.moreButton.setAttribute("aria-expanded", String(open));
    if (!open) return;
    const button = ui.moreButton.getBoundingClientRect();
    ui.more.style.top = `${button.bottom + 4}px`;
    ui.more.style.right = `${Math.max(4, innerWidth - button.right)}px`;
    if (REPOSITORY) ui.bugLink.href = bugReportURL();
  });
  ui.more.addEventListener("toggle", (event) => {
    if (event.newState === "open") ui.more.querySelector(":is(button, a):not(:disabled)")?.focus();
  });
  ui.more.addEventListener("keydown", (event) => {
    const items = [...ui.more.querySelectorAll(":is(button, a):not(:disabled):not([hidden])")];
    const at = items.indexOf(document.activeElement);
    const keys = { ArrowDown: at + 1, ArrowUp: at - 1, Home: 0, End: items.length - 1 };
    if (!(event.key in keys) || !items.length) return;
    event.preventDefault();
    items[(keys[event.key] + items.length) % items.length].focus();
  });
  ui.more.addEventListener("click", (event) => { if (event.target.closest("a")) ui.more.hidePopover(); });
  for (const item of ui.more.querySelectorAll(".project")) item.hidden = !REPOSITORY;
  if (REPOSITORY) ui.sourceLink.href = REPOSITORY;
}

// "Player 0.2.15 · TV 0.2.15" at the foot of the More menu. A TV running
// another version may not understand this page, so say so.
function showVersions() {
  const parts = [`Player ${playerVersion || "unknown"}`];
  if (tvVersion) parts.push(`TV ${tvVersion}`);
  const mismatch = playerVersion && tvVersion && playerVersion !== tvVersion;
  ui.versions.textContent = parts.join(" · ") + (mismatch ? " (versions differ)" : "");
  ui.versions.classList.toggle("mismatch", Boolean(mismatch));
}

async function loadVersion() {
  try {
    const response = await fetch("version.json", { cache: "no-store" });
    if (response.ok) playerVersion = (await response.json()).version ?? "";
  } catch {
    // An older helper or a plain file server: the version stays unknown.
  }
  showVersions();
}

// Include only selected diagnostics in the external issue URL.
function bugReportURL() {
  const s = settings();
  const report = [
    "**What happened**", "", "", "**What you expected**", "", "",
    "**Context** (filled in by the player)",
    `- Browser: ${navigator.userAgent}`,
    `- Versions: player ${playerVersion || "unknown"}, TV ${tvVersion || "unknown"}`,
    `- Stream: ${active ? "playing" : "stopped"}, ${encoder.textContent}, ` +
      (s.codec === "mjpeg" ? `quality ${s.quality}` : `${s.bitrate} Mb/s`) +
      `, scaling ${ui.scaling.value}${ui.deblock.checked ? ", deblocking" : ""}, sound ${s.audio ? "on" : "off"}`,
    `- Window: ${innerWidth}x${innerHeight} at ${devicePixelRatio}x`,
    "", "<details><summary>Stats</summary>", "", "```",
    ...(lastStats?.latency ? [
      `${latencyTitles[lastStats.latency.mode]}  ${latencyHeadline(lastStats.latency)}`,
      ...latencyStages.flatMap((_, i) => i < latencyFirstStage[lastStats.latency.mode] ? [] :
        [`${stageLabel(lastStats.latency, i)[0]}  ${latencyMs(lastStats.latency.stages[i])}`]),
      ...(lastStats.latency.captured ? [clockUncertainty(lastStats.latency)] : []),
    ] : []),
    ...statsRows(lastStats).map(([label, value]) => `${label.padEnd(9)}${value}`),
    "```", "</details>", "",
  ].join("\n");
  const url = new URL(`${REPOSITORY.replace(/\/$/, "")}/issues/new`);
  url.searchParams.set("body", report);
  return url.href;
}

// ---- Pairing and reconnecting -------------------------------------------------

const setupCopy = {
  first: {
    title: "Pair this browser with your TV",
    text: "",
    steps: [
      "On the TV, open woscap and choose Pair a device.",
      "On this computer, open the browser address the TV shows, such as http://192.168.1.20:45822.",
      "Enter the three words shown on the TV.",
    ],
  },
  reconnect: {
    title: "Reconnect to your TV",
    text: "Check that the TV is on. If it still cannot be reached, its address may have changed:",
    steps: [
      "On the TV, open woscap and choose Pair a device.",
      "On this computer, open the browser address the TV shows. You will not need the words.",
    ],
  },
  words: {
    title: "Enter the words shown on the TV",
    text: "They are on the TV screen under Pair a device, for two minutes.",
    steps: [],
  },
};

function showSetup(kind, message) {
  const copy = setupCopy[kind];
  ui.play.disabled = true;
  ui.setup.hidden = false;
  ui.setupTitle.textContent = copy.title;
  ui.setupText.textContent = copy.text;
  ui.setupText.hidden = !copy.text;
  ui.setupSteps.replaceChildren(...copy.steps.map((step) => {
    const item = document.createElement("li");
    item.textContent = step;
    return item;
  }));
  ui.setupSteps.hidden = copy.steps.length === 0;
  ui.setupMessage.textContent = message ?? "";
  ui.setupMessage.hidden = !message;
  ui.wordsForm.hidden = kind !== "words";
  ui.words.disabled = false;
  if (kind === "words") {
    ui.words.value = "";
    ui.words.focus();
  }
  showStatus("");
}

function hideSetup() {
  ui.setup.hidden = true;
}

// ---- Setup ---------------------------------------------------------------------

function init() {
  restoreSettings();
  restorePicture();
  const problem = missingFeature();
  const invite = invitation();
  if (problem) {
    showStatus(problem, true);
    ui.play.disabled = true;
    return;
  }
  // Until the worker has signed in to the TV or reached the bridge.
  ui.play.disabled = true;

  pageLog(`Page opened in ${navigator.userAgent}`);
  ring = createRing();
  worker = new Worker("worker.js", { type: "module" });
  worker.onmessage = onWorkerMessage;
  worker.onerror = (event) => {
    pageLog(`Player error: ${event.message} (${event.filename}:${event.lineno})`);
    setActive(false);
    showStatus(`Player error: ${event.message}`, true);
  };
  const canvas = ui.screen.transferControlToOffscreen();
  worker.postMessage({ type: "init", canvas, audio: ring, invitation: invite.bridge, tvInvite: invite.tvInvite,
    origin: location.origin }, [canvas]);

  ui.wordsForm.addEventListener("submit", (event) => {
    event.preventDefault();
    ui.words.disabled = true;
    ui.setupMessage.hidden = false;
    ui.setupMessage.textContent = "Pairing…";
    worker.postMessage({ type: "pair", words: ui.words.value });
  });
  ui.forgetTV.addEventListener("click", () => {
    ui.more.hidePopover();
    if (!confirm(`Forget ${ui.tvName.textContent}? You will need the words on the TV to pair again.`)) return;
    if (active) stop();
    ui.forgetTV.disabled = true;
    connected = false;
    updateSubtitle();
    showStatus("Forgetting the TV…");
    worker.postMessage({ type: "forget-tv" });
  });
  sendPicture();
  watchPictureSize();
  ui.scaling.addEventListener("change", sendPicture);
  ui.antialias.addEventListener("change", sendPicture);
  ui.deblock.addEventListener("change", sendPicture);

  // Keep Enter in the quality field from submitting the form.
  ui.form.addEventListener("submit", (event) => event.preventDefault());
  ui.play.addEventListener("click", () => { if (active) stop(); else start(); });
  const encoderDialog = $("encoder-dialog");
  ui.encoder.addEventListener("click", () => encoderDialog.showModal());
  for (const option of encoderOptions) {
    option.addEventListener("click", () => {
      encoderDialog.close();
      if (encoder === option) return;
      encoder = option;
      savedCodec = option.dataset.codec;
      showCodecFields();
      updateSubtitle();
      applyStreamSettings();
    });
  }

  const bitrateSlider = $("bitrate-slider");
  ui.bitrateField.addEventListener("click", () => $("bitrate-dialog").showModal());
  bitrateSlider.addEventListener("input", () => { ui.bitrate.value = bitrateSlider.value; });
  ui.bitrate.addEventListener("input", () => { bitrateSlider.value = settings().bitrate; });
  ui.bitrate.addEventListener("keydown", (event) => {
    if (event.key === "Enter") event.target.blur();
  });
  for (const input of [ui.bitrate, bitrateSlider]) {
    input.addEventListener("change", () => {
      syncBitrate();
      applyStreamSettings();
    });
  }
  // Changing a setting while playing restarts the stream with it.
  ui.form.addEventListener("change", (event) => {
    // These are drawn here; the TV needs no restart.
    if (event.target === ui.scaling || event.target === ui.antialias || event.target === ui.deblock) return;
    applyStreamSettings();
  });

  ui.input.addEventListener("change", () => switchInput(Number(ui.input.value)));
  ui.input.addEventListener("pointerdown", refreshInputs);

  for (const button of document.querySelectorAll("header [data-button]")) {
    button.addEventListener("click", () => press(button.dataset.button));
  }

  ui.screen.addEventListener("keydown", (event) => {
    const button = keys[event.key];
    if (!button || (event.repeat && button === "ENTER")) return;
    event.preventDefault();
    press(button);
  });
  ui.screen.addEventListener("pointermove", (event) => { wakeCursor(); movePointer(event); });
  new ResizeObserver(updateCursor).observe(ui.screen);
  ui.screen.addEventListener("pointerdown", (event) => {
    wakeCursor();
    ui.screen.focus({ preventScroll: true });
    // Move first, so the click lands where the user clicked.
    if (event.button === 0 && movePointer(event)) control({ op: "pointer", click: true });
  });

  ui.stage.addEventListener("contextmenu", (event) => {
    event.preventDefault();
    openMenu(event.clientX, event.clientY);
  });
  ui.menu.addEventListener("keydown", onMenuKey);
  ui.menu.addEventListener("contextmenu", (event) => event.preventDefault());
  document.addEventListener("pointerdown", (event) => { if (!ui.menu.contains(event.target)) closeMenu(); }, true);
  window.addEventListener("blur", closeMenu);
  window.addEventListener("resize", closeMenu);
  document.addEventListener("fullscreenchange", closeMenu);

  // Page changes that can pause or disturb playback.
  document.addEventListener("visibilitychange", () => pageLog(`Page ${document.hidden ? "hidden" : "visible"}`));
  document.addEventListener("fullscreenchange", () => pageLog(document.fullscreenElement ? "Entered full screen" : "Left full screen"));
  window.addEventListener("pagehide", () => pageLog("Page closing"));
  ui.logSave.addEventListener("click", () => { ui.more.hidePopover(); saveLog(); });
  diagnostic.open.addEventListener("click", () => { ui.more.hidePopover(); diagnostic.dialog.showModal(); });
  diagnostic.run.addEventListener("click", runDiagnostic);

  ui.statsToggle.addEventListener("click", () => { ui.more.hidePopover(); showStats(ui.stats.hidden); });
  ui.statsClose.addEventListener("click", () => showStats(false));
  ui.panelToggle.addEventListener("click", () => { ui.more.hidePopover(); togglePanel(); });
  setUpMore();
  loadVersion();
  updateSubtitle();
  ui.fullscreen.addEventListener("click", toggleFullscreen);
  window.addEventListener("resize", updateBrowserFullscreen);
  displayFullscreen.addEventListener("change", updateBrowserFullscreen);
  document.addEventListener("fullscreenchange", updateBrowserFullscreen);
  updateBrowserFullscreen();
}

init();

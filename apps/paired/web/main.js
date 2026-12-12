// The page thread handles controls only. Media never passes through it:
// the worker owns the connection, decoding and the canvas, and audio goes
// from the worker to the AudioWorklet through shared memory.

import { createRing, RATE } from "./ring.js";

const $ = (id) => document.getElementById(id);
const ui = {
  form: $("settings"), codec: $("codec"), bitrate: $("bitrate"), quality: $("quality"),
  bitrateField: $("bitrate-field"), qualityField: $("quality-field"), audio: $("audio"),
  play: $("play"), input: $("input"), remote: $("remote"), screen: $("screen"), stage: $("stage"),
  status: $("status"), menu: $("menu"), stats: $("stats"), statsToggle: $("stats-toggle"),
  statsText: $("stats-text"), logList: $("log-list"), logSave: $("log-save"),
  fullscreen: $("fullscreen"), scaling: $("scaling"), deblock: $("deblock"),
  deblockField: $("deblock-field"),
};

const TV_WIDTH = 1920, TV_HEIGHT = 1080;
const CURSOR_HIDE_MS = 5000;

let worker = null, audio = null, ring = null, active = false;
// "ui" while the TV's own screens are in front, "hdmi" while an HDMI
// source is. The TV reports it over the pointer stream.
let pointerMode = "unknown";
let inputs = null, switchingTo = 0, panelOff = false;
let lastPointer = { x: -1, y: -1 };

const control = (message) => worker?.postMessage({ type: "control", message });

// ---- Invitation: read the URL fragment once, then remove it -----------------

function invitation() {
  const fragment = new URLSearchParams(location.hash.slice(1));
  if (/^[0-9a-f]{64}$/.test(fragment.get("h") ?? "") && /^[0-9a-f]{32}$/.test(fragment.get("t") ?? "")) {
    // Per tab, so a reload keeps working; closing the tab forgets it.
    sessionStorage.setItem("invitation", JSON.stringify({ h: fragment.get("h"), t: fragment.get("t") }));
  }
  if (location.hash) history.replaceState(null, "", location.pathname);
  return JSON.parse(sessionStorage.getItem("invitation") ?? "null");
}

function missingFeature() {
  if (!window.crossOriginIsolated) return "This page must be opened from tv-stream-connect.";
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
  ui.play.textContent = value ? "Stop" : "Start";
  ui.play.classList.toggle("stop", value);
  if (!value) setPointerMode("unknown");
}

// ---- Settings, remembered between visits -----------------------------------

function settings() {
  return {
    codec: ui.codec.value,
    bitrate: clamp(ui.bitrate.valueAsNumber, 1, 80, 40),
    quality: clamp(ui.quality.valueAsNumber, 1, 100, 50),
    audio: ui.audio.checked,
  };
}

const clamp = (n, low, high, fallback) => (Number.isFinite(n) ? Math.min(high, Math.max(low, Math.round(n))) : fallback);

function restoreSettings() {
  try {
    const saved = JSON.parse(localStorage.getItem("settings") ?? "{}");
    if (saved.codec) ui.codec.value = saved.codec;
    if (saved.bitrate) ui.bitrate.value = saved.bitrate;
    if (saved.quality) ui.quality.value = saved.quality;
    if (typeof saved.audio === "boolean") ui.audio.checked = saved.audio;
  } catch {}
  showCodecFields();
}

function showCodecFields() {
  const jpeg = ui.codec.value === "mjpeg";
  ui.bitrateField.hidden = jpeg;
  ui.qualityField.hidden = !jpeg;
  // As on the desktop, deblocking applies to GPU H.264, which the TV
  // encodes without an in-loop filter.
  ui.deblockField.hidden = jpeg;
}

// ---- Picture: scaling and deblocking in the worker's WebGL2 renderer -----------

function restorePicture() {
  try {
    const saved = JSON.parse(localStorage.getItem("picture") ?? "{}");
    if ([...ui.scaling.options].some((o) => o.value === saved.scaling)) ui.scaling.value = saved.scaling;
    if (typeof saved.deblock === "boolean") ui.deblock.checked = saved.deblock;
  } catch {}
}

function sendPicture() {
  const picture = { scaling: ui.scaling.value, deblock: ui.deblock.checked };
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

function start() {
  const current = settings();
  localStorage.setItem("settings", JSON.stringify(current));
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
      ui.scaling.disabled = ui.deblock.disabled = !data.webgl;
      if (!data.webgl) ui.scaling.title = ui.deblock.title = "This browser has no WebGL2.";
      break;
    case "connected":
      if (ui.status.classList.contains("error")) showStatus("");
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
      if (!ui.stats.hidden) ui.statsText.textContent = formatStats(data);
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

function saveLog() {
  const blob = new Blob([logEntries.join("\n") + "\n"], { type: "text/plain" });
  const link = document.createElement("a");
  const stamp = new Date().toISOString().slice(0, 19).replace(/[:T]/g, "-");
  link.href = URL.createObjectURL(blob);
  link.download = `tv-stream-log-${stamp}.txt`;
  link.click();
  setTimeout(() => URL.revokeObjectURL(link.href), 1000);
}

function formatStats(s) {
  const ms = (v) => `${v.mean.toFixed(1)}/${v.p95.toFixed(1)}`;
  return [
    `Video ${s.fps} fps, ${s.mbps.toFixed(1)} Mb/s, ${s.decoder} decoder, decode queue ${s.queue}`,
    `Mean/p95 ms: receive ${ms(s.receive)} (pacer ${ms(s.wire)}), decode ${ms(s.decode)}, draw ${ms(s.draw)}, first datagram to drawn ${ms(s.total)}`,
    `Lost pictures ${s.missing}, incomplete ${s.incomplete}` +
      (s.skipped ? `, skipped ${s.skipped}` : "") + (s.decodeErrors ? `, decode errors ${s.decodeErrors}` : ""),
    `Audio ${Math.round(s.audioMs)} ms buffered, ${s.underruns} underruns, ${s.audioDrops} trims`,
    `Relay ${s.relayed} datagrams/s, ${s.relayDropped} dropped, slowest ${s.relayMaxUs} µs`,
  ].join("\n");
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
    if (!ui.deblockField.hidden) {
      entries.push({ label: "Deblocking", checked: ui.deblock.checked,
        run: choose(() => { ui.deblock.checked = !ui.deblock.checked; }) });
    }
  }
  entries.push(
    "separator",
    { label: "TV panel off", checked: panelOff, run: () => control({ op: "panel", on: panelOff }) },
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

// ---- Setup ---------------------------------------------------------------------

function init() {
  restoreSettings();
  restorePicture();
  const problem = missingFeature();
  const invite = invitation();
  if (problem || !invite) {
    showStatus(problem ?? "Open the address printed by tv-stream-connect browser.", true);
    ui.play.disabled = true;
    return;
  }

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
  worker.postMessage({ type: "init", canvas, audio: ring, invitation: invite, origin: location.origin }, [canvas]);
  sendPicture();
  watchPictureSize();
  ui.scaling.addEventListener("change", sendPicture);
  ui.deblock.addEventListener("change", sendPicture);

  ui.form.addEventListener("submit", (event) => {
    event.preventDefault();
    if (active) stop(); else start();
  });
  ui.codec.addEventListener("change", showCodecFields);
  // Changing a setting while playing restarts the stream with it.
  ui.form.addEventListener("change", () => { if (active) start(); });

  ui.input.addEventListener("change", () => switchInput(Number(ui.input.value)));
  ui.input.addEventListener("pointerdown", refreshInputs);

  ui.remote.addEventListener("click", (event) => {
    const button = event.target.closest("button[data-button]");
    if (button) press(button.dataset.button);
  });

  ui.screen.addEventListener("keydown", (event) => {
    const button = keys[event.key];
    if (!button || (event.repeat && button === "ENTER")) return;
    event.preventDefault();
    press(button);
  });
  ui.screen.addEventListener("pointermove", (event) => { wakeCursor(); movePointer(event); });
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
  ui.logSave.addEventListener("click", saveLog);

  ui.statsToggle.addEventListener("click", () => {
    ui.stats.hidden = !ui.stats.hidden;
    ui.statsToggle.setAttribute("aria-pressed", String(!ui.stats.hidden));
  });
  ui.fullscreen.addEventListener("click", toggleFullscreen);
  window.addEventListener("resize", updateBrowserFullscreen);
  displayFullscreen.addEventListener("change", updateBrowserFullscreen);
  document.addEventListener("fullscreenchange", updateBrowserFullscreen);
  updateBrowserFullscreen();
}

init();

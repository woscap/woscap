// Everything that touches media runs here, off the page's main thread:
// WebTransport, both reassembly layers, loss feedback, decoding, drawing
// and writing audio to the shared ring. The page only sends commands and
// shows the messages this worker posts.

import { Ring, RATE } from "./ring.js";
import { GlRenderer } from "./renderer.js";

const FRAGMENT_BYTES = 1100; // QUIC fragment payload (apps/paired/media.go)
const MAX_PACKET = 4096;
const CHUNK = 1200;          // picture chunk payload after the 12-byte header
const HEADER = 12;
const MAX_PICTURE = 1920 * 1080 * 3 / 2;
const MAX_SLICE = 1 << 20;
const SLICES = 6;
const PACE_BITS_PER_MS = 82e3; // the TV worker paces video at 82 Mb/s
const TRACK_VIDEO = 0, TRACK_AUDIO = 1, TRACK_FEEDBACK = 2;

let canvas, context, renderer, ring, invitation, origin;
// Picture options from the page, and the picture's on-screen size in
// device pixels, which the scaling filters draw at.
let view = { deblock: true, scaling: "linear", outputWidth: 0, outputHeight: 0 };
let transport = null, connecting = null, control = null, datagrams = null;
let settings = null, restarts = 0;
// Closed from a start until the bridge reports the new stream connecting,
// which it does only after the previous stream has stopped. Datagrams
// still queued from the old stream must not reach the new decoder.
let mediaOpen = false;

// ---- Commands from the page ------------------------------------------------

onmessage = ({ data }) => {
  switch (data.type) {
    case "init":
      canvas = data.canvas;
      try {
        renderer = GlRenderer.create(canvas, (notice) => post({ type: "event", event: { notice } }), log);
      } catch (error) {
        renderer = null;
        post({ type: "event", event: { notice: `WebGL2 failed (${error.message}). Picture options are off.` } });
      }
      // Without WebGL2 the 2D canvas draws; deblocking and scaling are off.
      if (!renderer) context = canvas.getContext("2d", { alpha: false, desynchronized: true });
      post({ type: "picture-support", webgl: Boolean(renderer) });
      log(renderer ? `Drawing with WebGL2 (${renderer.describe()})` : "Drawing with a 2D canvas: WebGL2 is unavailable");
      ring = new Ring(data.audio);
      invitation = data.invitation;
      origin = data.origin;
      // Connect now, so the remote, inputs and menu work before playback.
      connect().then(() => sendControl({ op: "hdmi-status" })).catch(() => {});
      break;
    case "start":
      settings = data.settings;
      log(`Start: ${settings.codec}, ${settings.codec === "mjpeg" ? `quality ${settings.quality}` : `${settings.bitrate} Mb/s`}, audio ${settings.audio ? "on" : "off"}`);
      restarts = 0;
      start();
      break;
    case "stop":
      log("Stop");
      settings = null;
      mediaOpen = false;
      resetMedia();
      sendControl({ op: "stop" });
      break;
    case "picture":
      Object.assign(view, data.picture);
      break;
    case "control":
      // Buttons, pointer, inputs and panel pass straight to the bridge.
      connect().then(() => sendControl(data.message)).catch(() => {});
      break;
  }
};

const post = (message) => postMessage(message);

// ---- Event log: timestamped lines for the page's log --------------------------

const now = () => performance.timeOrigin + performance.now();
function log(text) { post({ type: "log", at: now(), text }); }
// At most one line per key a second; repeats are counted into the next one.
const limited = new Map();
function logLimited(key, text) {
  const t = performance.now(), entry = limited.get(key);
  if (entry && t - entry.at < 1000) { entry.repeats++; return; }
  log(entry?.repeats ? `${text} (and ${entry.repeats} more in the last second)` : text);
  limited.set(key, { at: t, repeats: 0 });
}

// What happened between two drawn pictures, to tell a stalled network,
// decoder or renderer apart when the picture freezes.
let health = { lastData: 0, lastDrawn: 0, pictures: 0, outputs: 0, stallLogged: false, queueHigh: false };

async function start() {
  mediaOpen = false;
  resetMedia();
  try {
    await connect();
    await sendControl({ op: "start", ...settings });
  } catch (error) {
    post({ type: "error", message: `Could not reach tv-stream-connect: ${error.message}` });
  }
}

// ---- Transport -------------------------------------------------------------

function connect() {
  if (connecting) return connecting;
  connecting = (async () => {
    const hash = Uint8Array.from(invitation.h.match(/../g), (byte) => parseInt(byte, 16));
    const session = new WebTransport(`${origin.replace("http:", "https:")}/wt`, {
      serverCertificateHashes: [{ algorithm: "sha-256", value: hash }],
      requireUnreliable: true,
      congestionControl: "low-latency",
    });
    session.closed
      .then((info) => closed(session, info.reason))
      .catch((error) => closed(session, error.message));
    await session.ready;
    // Room for a large picture's burst of datagrams.
    try { session.datagrams.incomingHighWaterMark = 8192; } catch {}
    const stream = await session.createBidirectionalStream();
    control = stream.writable.getWriter();
    datagrams = session.datagrams.writable.getWriter();
    transport = session;
    readControl(stream.readable);
    readDatagrams(session.datagrams.readable);
    await sendControl({ op: "hello", token: invitation.t });
    log("Connected to tv-stream-connect");
    post({ type: "connected" });
  })();
  connecting.catch((error) => {
    connecting = null;
    post({ type: "error", message: `Could not reach tv-stream-connect: ${error.message}` });
  });
  return connecting;
}

function closed(session, reason) {
  if (session !== transport && transport) return;
  transport = connecting = control = datagrams = null;
  log(`Connection to tv-stream-connect closed${reason ? `: ${reason}` : ""}`);
  resetMedia();
  post({ type: "error", message: reason || "The connection to tv-stream-connect closed.", disconnected: true });
}

const encoder = new TextEncoder();

function sendControl(message) {
  if (!control) return Promise.resolve();
  // Writes queue in order; nothing waits for the bridge to read them.
  return control.write(encoder.encode(JSON.stringify(message) + "\n")).catch(() => {});
}

async function readControl(readable) {
  let text = "";
  const reader = readable.pipeThrough(new TextDecoderStream()).getReader();
  try {
    for (;;) {
      const { value, done } = await reader.read();
      if (done) return;
      text += value;
      let end;
      while ((end = text.indexOf("\n")) >= 0) {
        onEvent(JSON.parse(text.slice(0, end)));
        text = text.slice(end + 1);
      }
    }
  } catch {
    // closed() reports the reason.
  }
}

function onEvent(event) {
  if (event.state === "relay") {
    relay = event;
    return;
  }
  if (event.log) {
    post({ type: "log", at: now(), text: `Bridge: ${event.log}` });
    return;
  }
  if (event.error) log(`Bridge error: ${event.error}`);
  else if (event.notice) log(`Notice: ${event.notice}`);
  else if (event.state && !["pointer", "panel"].includes(event.state)) {
    log(`Stream ${event.state}${event.input ? ` (HDMI ${event.input})` : ""}`);
  }
  if (event.error) {
    mediaOpen = false;
    post({ type: "error", message: event.error });
    return;
  }
  if (event.state === "connecting") {
    resetMedia();
    mediaOpen = true;
  }
  post({ type: "event", event });
}

async function readDatagrams(readable) {
  const reader = readable.getReader();
  try {
    for (;;) {
      const { value, done } = await reader.read();
      if (done) return;
      onDatagram(value, performance.now());
    }
  } catch {
    // closed() reports the reason.
  }
}

// ---- Layer 1: QUIC fragments (track, sequence, index, count) ---------------

class Fragments {
  constructor() { this.pending = new Map(); this.newest = 0; this.started = false; }

  accept(sequence, index, count, payload) {
    // The TV sends a whole packet in one datagram when the path allows it,
    // and splits into 1100-byte fragments only when it does not.
    if (count < 1 || count > 4 || index >= count || payload.length === 0 || payload.length > MAX_PACKET) return null;
    if (count === 1) return payload;
    if (payload.length > FRAGMENT_BYTES) return null;
    if (!this.started || ((sequence - this.newest) | 0) > 0) {
      this.started = true;
      this.newest = sequence;
      for (const old of this.pending.keys()) {
        if (((this.newest - old) | 0) > 64) this.pending.delete(old);
      }
    }
    if (((this.newest - sequence) | 0) > 64) return null;
    let item = this.pending.get(sequence);
    if (!item) {
      item = { count, chunks: new Array(count), received: 0 };
      this.pending.set(sequence, item);
    }
    if (item.count !== count || item.chunks[index] || (index < count - 1 && payload.length !== FRAGMENT_BYTES)) return null;
    item.chunks[index] = payload;
    if (++item.received !== count) return null;
    this.pending.delete(sequence);
    const joined = new Uint8Array(item.chunks.reduce((sum, chunk) => sum + chunk.length, 0));
    let at = 0;
    for (const chunk of item.chunks) { joined.set(chunk, at); at += chunk.length; }
    return joined;
  }
}

let fragments = [new Fragments(), new Fragments()];

function onDatagram(datagram, arrived) {
  const track = datagram[0];
  if (!mediaOpen || datagram.length < 8 || track > TRACK_AUDIO) return;
  if (health.lastData && arrived - health.lastData > 100) {
    log(`No data from tv-stream-connect for ${Math.round(arrived - health.lastData)} ms`);
  }
  health.lastData = arrived;
  stats.bytes += datagram.length;
  const view = new DataView(datagram.buffer, datagram.byteOffset, datagram.byteLength);
  const packet = fragments[track].accept(view.getUint32(1), datagram[5], datagram[6], datagram.subarray(7));
  if (!packet) return;
  if (track === TRACK_VIDEO) onVideoPacket(packet, arrived);
  else if (ring && settings?.audio && packet.length % 4 === 0) ring.writePcm(packet);
}

// ---- Layer 2: pictures (sequence, size or slice, offset) -------------------

// One GPU picture in six slices that may finish in any order. The decoder
// needs them in index order (apps/desktop/h264-slices.hpp).
class Slices {
  reset() {
    this.parts = new Array(SLICES).fill(null);
    this.pending = SLICES; // one placeholder per slice until its size arrives
    this.total = 0;
  }

  // Returns the picture size once complete, otherwise 0.
  accept(index, size, offset, payload) {
    if (!this.pending) return 0;
    let part = this.parts[index];
    if (!part) {
      if (this.total + size > MAX_PICTURE) return 0;
      const count = Math.ceil(size / CHUNK);
      part = this.parts[index] = { bytes: new Uint8Array(size), seen: new Uint8Array(count) };
      this.total += size;
      this.pending += count - 1;
    }
    const chunk = offset / CHUNK;
    if (part.bytes.length !== size || part.seen[chunk]) return 0;
    part.seen[chunk] = 1;
    part.bytes.set(payload, offset);
    return --this.pending ? 0 : this.total;
  }

  copyTo(out) {
    let at = 0;
    for (const part of this.parts) { out.set(part.bytes, at); at += part.bytes.length; }
  }
}

const pictureBuffer = new Uint8Array(MAX_PICTURE);
const slices = new Slices();
let picture = { started: false };

function onVideoPacket(packet, arrived) {
  if (packet.length <= HEADER) return;
  const view = new DataView(packet.buffer, packet.byteOffset, packet.byteLength);
  const number = view.getUint32(0), field = view.getUint32(4), offset = view.getUint32(8);
  const length = packet.length - HEADER;
  const sliced = settings?.codec !== "mjpeg" && field >= 0x80000000;
  const index = (field >>> 28) & 7;
  const size = sliced ? field & 0x0fffffff : field;
  const limit = sliced ? MAX_SLICE : MAX_PICTURE;
  if ((sliced && index >= SLICES) || !size || size > limit || offset >= size || offset % CHUNK ||
      length !== Math.min(CHUNK, size - offset)) return;

  const delta = (number - picture.number) | 0;
  if (!picture.started || delta > 0 || delta < -64) {
    if (picture.started) {
      if (picture.remaining) stats.incomplete++;
      if (delta > 1) stats.missing += delta - 1;
      if (delta > 1 || (delta > 0 && picture.remaining)) {
        reportLoss(number);
        logLimited("loss", `Lost picture data before picture ${number}: ${delta > 1 ? `${delta - 1} missing` : "incomplete"}`);
      }
    }
    picture = { started: true, number, sliced, size, firstAt: arrived };
    if (sliced) {
      slices.reset();
      picture.remaining = 1;
    } else {
      picture.remaining = Math.ceil(size / CHUNK);
      picture.received = new Uint8Array(picture.remaining);
    }
  }
  if (number !== picture.number || sliced !== picture.sliced || !picture.remaining) return;

  let total;
  if (sliced) {
    total = slices.accept(index, size, offset, packet.subarray(HEADER));
    if (!total) return;
    slices.copyTo(pictureBuffer);
    picture.remaining = 0;
  } else {
    if (size !== picture.size || picture.received[offset / CHUNK]) return;
    picture.received[offset / CHUNK] = 1;
    pictureBuffer.set(packet.subarray(HEADER), offset);
    if (--picture.remaining) return;
    total = size;
  }
  stats.pictures++;
  health.pictures++;
  timing.receive.push(arrived - picture.firstAt);
  timing.wire.push((total * 8) / PACE_BITS_PER_MS);
  const data = pictureBuffer.subarray(0, total); // decoders copy it
  if (settings?.codec === "mjpeg") decodeJpeg(data, number, picture.firstAt, arrived);
  else decodeH264(data, picture.firstAt, arrived);
}

// A later H.264 picture builds on the lost one. The GPU encoder answers by
// refreshing the picture from top to bottom; other senders ignore this.
function reportLoss(number) {
  if (!datagrams || settings?.codec === "mjpeg") return;
  const message = new Uint8Array(5);
  message[0] = TRACK_FEEDBACK;
  new DataView(message.buffer).setUint32(1, number);
  for (let copy = 0; copy < 2; copy++) datagrams.write(message).catch(() => {});
}

// ---- H.264 through WebCodecs -----------------------------------------------

let decoder = null, awaitingKey = true, firstOutput = true;
// Chrome's VA-API decoder rejected this stream on an AMD GPU (2026-12-11),
// so after any failure the page decodes in software from then on.
let preferSoftware = false;
const arrivals = new Map(); // chunk timestamp -> first datagram time

// Returns the SPS (without start code) and whether the picture is an IDR.
function inspect(data) {
  let sps = null, idr = false;
  for (let i = 0; i + 3 < data.length; i++) {
    if (data[i] !== 0 || data[i + 1] !== 0 || data[i + 2] !== 1) continue;
    const type = data[i + 3] & 0x1f;
    if (type === 7) sps = data.subarray(i + 3, i + 8);
    if (type === 5) idr = true;
    if (type === 1 || type === 5) break; // first slice: the rest is picture data
    i += 3;
  }
  return { sps, idr };
}

function decodeH264(data, firstAt, completeAt) {
  const { sps, idr } = inspect(data);
  if (!decoder) {
    if (!sps) return;
    const hex = (byte) => byte.toString(16).padStart(2, "0");
    decoder = new VideoDecoder({ output: drawFrame, error: decoderFailed });
    // No description: the decoder takes Annex B input with in-band SPS/PPS.
    decoder.configure({
      codec: `avc1.${hex(sps[1])}${hex(sps[2])}${hex(sps[3])}`,
      optimizeForLatency: true,
      hardwareAcceleration: preferSoftware ? "prefer-software" : "no-preference",
    });
    awaitingKey = true;
    firstOutput = true;
    log(`H.264 decoder configured: avc1.${hex(sps[1])}${hex(sps[2])}${hex(sps[3])}, ${preferSoftware ? "software" : "browser's choice of hardware or software"}`);
  }
  // The GPU stream has a single IDR, its opening grey picture (sent twice).
  // Recovery never sends another, so a decoder must not be reset mid-stream.
  if (awaitingKey && !idr) return;
  awaitingKey = false;
  const timestamp = Math.round(completeAt * 1000);
  arrivals.set(timestamp, firstAt);
  if (arrivals.size > 32) arrivals.delete(arrivals.keys().next().value);
  decoder.decode(new EncodedVideoChunk({ type: idr ? "key" : "delta", timestamp, data }));
}

function decoderFailed(error) {
  log(`Decoder failed: ${error.message}`);
  if (decoder && decoder.state !== "closed") decoder.close();
  decoder = null;
  if (!preferSoftware) {
    preferSoftware = true;
    post({ type: "event", event: { notice: "Hardware decoding failed. Using software decoding." } });
  }
  // Only a fresh stream brings a new IDR, so restart it, twice at most.
  if (settings && restarts < 2) {
    restarts++;
    log(`Restarting the stream (${restarts} of 2) to get a new starting picture`);
    post({ type: "event", event: { state: "restarting" } });
    start();
  } else {
    log("Giving up after two restarts; stopping the stream");
    // Stop the TV too, or it keeps sending to a page that cannot show it.
    settings = null;
    resetMedia();
    sendControl({ op: "stop" });
    post({ type: "error", message: `The browser could not decode the picture: ${error.message}` });
  }
}

// ---- MJPEG -----------------------------------------------------------------

let jpegsInFlight = 0, newestDrawn = -1;

function decodeJpeg(data, number, firstAt, completeAt) {
  if (jpegsInFlight >= 2) { stats.skipped++; return; }
  jpegsInFlight++;
  createImageBitmap(new Blob([data], { type: "image/jpeg" }))
    .then((bitmap) => {
      if (newestDrawn < 0 || ((number - newestDrawn) | 0) > 0) {
        newestDrawn = number;
        draw(bitmap, bitmap.width, bitmap.height, firstAt, completeAt);
      }
      bitmap.close();
    })
    .catch((error) => { stats.decodeErrors++; logLimited("jpeg", `Could not decode a JPEG picture: ${error.message}`); })
    .finally(() => jpegsInFlight--);
}

// ---- Drawing: as soon as a picture is ready, no frame queue ------------------

let firstFrame = true;
// One frame copies its planes at a time. A frame decoded meanwhile waits,
// and a newer one replaces it: drawing late pictures only adds latency.
let staging = false, waiting = null;

function drawFrame(frame) {
  health.outputs++;
  if (firstOutput) {
    firstOutput = false;
    // A null format is a GPU-backed frame, typically from a hardware decoder.
    log(`First decoded frame: ${frame.format ?? "GPU frame"}, ${frame.codedWidth}x${frame.codedHeight}`);
  }
  const completeAt = frame.timestamp / 1000;
  const firstAt = arrivals.get(frame.timestamp) ?? completeAt;
  arrivals.delete(frame.timestamp);
  const item = { frame, firstAt, completeAt, decodedAt: performance.now() };
  if (!renderer?.canStage(frame)) {
    draw(frame, frame.displayWidth, frame.displayHeight, firstAt, completeAt, item.decodedAt);
    frame.close();
  } else if (staging) {
    if (waiting) { waiting.frame.close(); stats.skipped++; }
    waiting = item;
  } else {
    stagePlanes(item);
  }
}

async function stagePlanes(item) {
  staging = true;
  const { frame } = item;
  try {
    await renderer.stage(frame);
    if (decoder) draw(null, frame.visibleRect.width, frame.visibleRect.height, item.firstAt, item.completeAt, item.decodedAt);
  } catch (error) {
    stats.decodeErrors++;
    logLimited("stage", `Could not copy a decoded frame: ${error.message}`);
  } finally {
    frame.close();
    staging = false;
  }
  if (waiting) {
    const next = waiting;
    waiting = null;
    stagePlanes(next);
  }
}

function draw(image, width, height, firstAt, completeAt, decodedAt = performance.now()) {
  if (renderer) {
    renderer.draw(image, width, height, {
      ...view,
      // The desktop deblocks GPU H.264 only, which has no in-loop filter.
      deblock: view.deblock && settings?.codec === "h264-gpu-60",
    });
  } else {
    if (canvas.width !== width || canvas.height !== height) {
      canvas.width = width;
      canvas.height = height;
    }
    context.drawImage(image, 0, 0);
  }
  const drawnAt = performance.now();
  if (health.lastDrawn && drawnAt - health.lastDrawn > 150) {
    log(`Picture frozen for ${Math.round(drawnAt - health.lastDrawn)} ms; meanwhile ${health.pictures} pictures arrived and the decoder returned ${health.outputs}`);
  }
  health.lastDrawn = drawnAt;
  health.pictures = health.outputs = 0;
  health.stallLogged = false;
  stats.frames++;
  timing.decode.push(decodedAt - completeAt);
  timing.draw.push(drawnAt - decodedAt);
  timing.total.push(drawnAt - firstAt);
  if (firstFrame) {
    firstFrame = false;
    post({ type: "event", event: { state: "showing" } });
  }
}

function resetMedia() {
  if (decoder && decoder.state !== "closed") decoder.close();
  decoder = null;
  arrivals.clear();
  if (waiting) { waiting.frame.close(); waiting = null; }
  fragments = [new Fragments(), new Fragments()];
  picture = { started: false };
  newestDrawn = -1;
  firstFrame = true;
  health = { lastData: 0, lastDrawn: 0, pictures: 0, outputs: 0, stallLogged: false, queueHigh: false };
  if (renderer) renderer.clear();
  else if (context) {
    context.fillStyle = "#000";
    context.fillRect(0, 0, canvas.width, canvas.height);
  }
}

// ---- Statistics, once a second ---------------------------------------------

let stats = { bytes: 0, pictures: 0, frames: 0, incomplete: 0, missing: 0, skipped: 0, decodeErrors: 0 };
let timing = newTiming();
let relay = null, lastRelay = 0;

function newTiming() { return { receive: [], wire: [], decode: [], draw: [], total: [] }; }

function summary(values) {
  if (!values.length) return { mean: 0, p95: 0 };
  const sorted = Float64Array.from(values).sort();
  const mean = sorted.reduce((sum, v) => sum + v, 0) / sorted.length;
  return { mean, p95: sorted[Math.min(sorted.length - 1, Math.floor(sorted.length * 0.95))] };
}

setInterval(() => {
  const t = performance.now();
  if (settings && health.lastDrawn && !health.stallLogged && t - health.lastDrawn > 1000) {
    health.stallLogged = true;
    log(`No picture drawn for ${Math.round(t - health.lastDrawn)} ms: ${health.pictures} pictures arrived, ` +
      `decoder returned ${health.outputs}, decode queue ${decoder?.decodeQueueSize ?? 0}, ` +
      `last data ${health.lastData ? Math.round(t - health.lastData) : "-"} ms ago, ` +
      `renderer ${renderer?.lost ? "lost its WebGL context" : "ready"}${staging ? ", a frame copy is pending" : ""}`);
  }
  const queue = decoder?.decodeQueueSize ?? 0;
  if (!health.queueHigh && queue > 10) {
    health.queueHigh = true;
    log(`Decoder falling behind: ${queue} pictures queued`);
  } else if (health.queueHigh && queue < 3) {
    health.queueHigh = false;
    log("Decoder caught up");
  }
  if (settings && settings.codec !== "mjpeg" && stats.pictures > 30) {
    if (!decoder || awaitingKey) {
      // Both copies of the opening IDR lost: only a restart recovers.
      if (restarts < 2) {
        restarts++;
        log("No starting picture arrived; restarting the stream");
        post({ type: "event", event: { state: "restarting" } });
        start();
      }
    } else if (stats.frames === 0) {
      // Pictures go in and none come out: a stalled decoder.
      decoderFailed(new Error("The decoder stopped producing pictures."));
    }
  }
  const audio = ring?.control;
  const relayed = (relay?.sent ?? 0) - lastRelay;
  lastRelay = relay?.sent ?? 0;
  post({
    type: "stats",
    fps: stats.frames,
    mbps: (stats.bytes * 8) / 1e6,
    // First datagram to complete picture, against the pacer's own time for
    // the same bytes. A large excess means something held the picture back.
    receive: summary(timing.receive),
    wire: summary(timing.wire),
    decode: summary(timing.decode),
    draw: summary(timing.draw),
    total: summary(timing.total),
    queue: decoder ? decoder.decodeQueueSize : 0,
    decoder: settings?.codec === "mjpeg" ? "image" : preferSoftware ? "software" : "default",
    incomplete: stats.incomplete,
    missing: stats.missing,
    skipped: stats.skipped,
    decodeErrors: stats.decodeErrors,
    audioMs: ring ? ring.buffered() / (RATE / 1000) : 0,
    underruns: audio ? Atomics.load(audio, 2) : 0,
    audioDrops: audio ? Atomics.load(audio, 3) : 0,
    relayed,
    relayDropped: relay?.dropped ?? 0,
    relayMaxUs: relay?.relayMaxUs ?? 0,
  });
  stats.bytes = stats.frames = stats.pictures = 0;
  timing = newTiming();
}, 1000);

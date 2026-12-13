// Everything that touches media runs here, off the page's main thread:
// WebTransport, both reassembly layers, loss feedback, decoding, drawing
// and writing audio to the shared ring. The page only sends commands and
// shows the messages this worker posts.
//
// Two ways in:
//   - "tv": straight to the TV (docs/browser-pairing.md). One WebTransport
//     session to the controller for pairing, sign-in and controls, and one
//     per stream to the stream worker for media.
//   - "bridge": through `tv-stream-connect browser` on this PC, for
//     development. One session carries controls and the relayed media.

import { Ring, RATE } from "./ring.js";
import { GlRenderer } from "./renderer.js";
import { TileDecoder, APPLY_FAILED, APPLY_SAME } from "./tiles.js";
import {
  openLink, pair, signIn, loadTV, forgetTV, savedPins, certificateHashes, LinkError,
} from "./tvlink.js";

const FRAGMENT_BYTES = 1100; // QUIC fragment payload (apps/paired/media.go)
const MAX_PACKET = 4096;
const CHUNK = 1200;          // picture chunk payload after the 12-byte header
const HEADER = 12;
const MAX_PICTURE = 1920 * 1080 * 3 / 2;
const MAX_SLICE = 1 << 20;
const SLICES = 6;
const PACE_BITS_PER_MS = 82e3; // the TV worker paces video at 82 Mb/s
const TRACK_VIDEO = 0, TRACK_AUDIO = 1, TRACK_FEEDBACK = 2, TRACK_PROGRESS = 3;
// Formats sent as JPEG pictures or JPEG tile updates. They decode in
// WebAssembly (tiles.js) and carry a quality instead of a bitrate.
const JPEG_CODECS = new Set(["mjpeg", "mjpeg-tiles-adaptive"]);
const isJpeg = (codec) => JPEG_CODECS.has(codec);

let canvas, context, renderer, ring, invitation, origin, mode;
// Picture options from the page, and the picture's on-screen size in
// device pixels, which the scaling filters draw at.
let view = { deblock: true, scaling: "linear", outputWidth: 0, outputHeight: 0 };
let connecting = null, datagrams = null;
let settings = null, restarts = 0;
// Closed from a start until the new stream's media is connecting, which
// happens only after the previous stream has stopped. Datagrams still
// queued from the old stream must not reach the new decoder.
let mediaOpen = false;

// Bridge mode: the one session to tv-stream-connect and its control writer.
let bridge = null, bridgeControl = null;
// TV mode: the saved TV, a pairing link from the TV's redirect, the signed-in
// control link and the current stream's media session.
let tv = null, invite = null, link = null, media = null;
let progress = -1, playing = false;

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
      // Loaded now so the first JPEG picture finds it ready.
      TileDecoder.create()
        .then((decoder) => { tiles = decoder; })
        .catch((error) => log(`JPEG decoder unavailable: ${error.message}`));
      log(renderer ? `Drawing with WebGL2 (${renderer.describe()})` : "Drawing with a 2D canvas: WebGL2 is unavailable");
      ring = new Ring(data.audio);
      origin = data.origin;
      mode = data.invitation ? "bridge" : "tv";
      invitation = data.invitation;
      invite = data.tvInvite ?? null;
      // Connect now, so the remote, inputs and menu work before playback.
      if (mode === "bridge") connect().then(() => sendControl({ op: "hdmi-status" })).catch(() => {});
      else firstConnect();
      break;
    case "pair":
      pairWithWords(data.words);
      break;
    case "forget-tv":
      forgetThisTV();
      break;
    case "start":
      settings = data.settings;
      log(`Start: ${settings.codec}, ${isJpeg(settings.codec) ? `quality ${settings.quality}` : `${settings.bitrate} Mb/s`}, audio ${settings.audio ? "on" : "off"}`);
      restarts = 0;
      start();
      break;
    case "stop":
      log("Stop");
      settings = null;
      mediaOpen = false;
      resetMedia();
      closeMedia();
      sendControl({ op: "stop" });
      break;
    case "picture":
      Object.assign(view, data.picture);
      break;
    case "control":
      // Buttons, pointer, inputs and panel pass straight to the TV.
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
  closeMedia();
  try {
    await connect();
    await sendControl({ op: "start", ...settings });
  } catch (error) {
    post({ type: "error", message: error.message });
  }
}

const peerName = () => (mode === "bridge" ? "tv-stream-connect" : "the TV");

function connect() {
  return mode === "bridge" ? connectBridge() : connectTV();
}

function sendControl(message) {
  if (mode === "tv") return link ? link.send(message) : Promise.resolve();
  if (!bridgeControl) return Promise.resolve();
  // Writes queue in order; nothing waits for the bridge to read them.
  return bridgeControl.write(encoder.encode(JSON.stringify(message) + "\n")).catch(() => {});
}

const encoder = new TextEncoder();

// ---- TV mode: pairing and sign-in ------------------------------------------------

async function firstConnect() {
  try {
    tv = (await loadTV()) ?? null;
  } catch (error) {
    log(`Could not read the saved TV: ${error.message}`);
  }
  if (!tv && !invite) {
    post({ type: "need-tv", first: true });
    return;
  }
  if (!tv) {
    log(`Opened from the TV's pairing address, ${invite.address}`);
    post({ type: "need-words", address: invite.address });
    return;
  }
  connectTV().then(() => sendControl({ op: "hdmi-status" })).catch(() => {});
}

// Signs in with the saved key: through the TV's redirect when the page
// came from it, otherwise at the saved address with the saved hashes.
function connectTV() {
  if (link) return Promise.resolve();
  if (connecting) return connecting;
  connecting = (async () => {
    if (!tv) throw new LinkError("This browser is not paired with a TV.", { needTV: true });
    const target = invite ?? { address: tv.address, pins: savedPins(tv) };
    if (!target.pins.length) {
      throw new LinkError("The saved connection to the TV has expired.", { needTV: true });
    }
    log(`Signing in to ${tv.tvName ?? "the TV"} at ${target.address}`);
    const opened = await openLink(target.address, target.pins);
    try {
      tv = await signIn(opened, tv, origin, target.address);
    } catch (error) {
      opened.close();
      throw error;
    }
    invite = null;
    attach(opened);
  })();
  connecting.then(() => { connecting = null; }, (error) => {
    connecting = null;
    reportLinkError(error);
  });
  return connecting;
}

async function pairWithWords(words) {
  if (!invite) {
    post({ type: "need-tv" });
    return;
  }
  try {
    log(`Pairing with the TV at ${invite.address}`);
    const opened = await openLink(invite.address, invite.pins);
    try {
      tv = await pair(opened, words, origin, invite.address);
    } catch (error) {
      opened.close();
      throw error;
    }
    log(`Paired with ${tv.tvName}`);
    invite = null;
    attach(opened);
    sendControl({ op: "hdmi-status" });
  } catch (error) {
    reportLinkError(error);
  }
}

function attach(opened) {
  link = opened;
  link.listen(onEvent);
  link.session.closed
    .then((info) => linkClosed(opened, info.reason))
    .catch((error) => linkClosed(opened, error.message));
  log(`Signed in to ${tv.tvName ?? "the TV"}`);
  post({ type: "connected", tvName: tv.tvName });
}

function linkClosed(closed, reason) {
  if (closed !== link) return;
  link = null;
  log(`Connection to the TV closed${reason ? `: ${reason}` : ""}`);
  closeMedia();
  resetMedia();
  if (settings) post({ type: "error", message: reason || "The connection to the TV closed.", disconnected: true });
}

// Tells the page what the user has to do.
function reportLinkError(error) {
  log(`TV: ${error.message}`);
  if (error.wrongWords) {
    post({ type: "need-words", address: invite?.address, message: error.message });
  } else if ((error.unpaired || error.otherTV) && invite) {
    post({ type: "need-words", address: invite.address, message: error.message });
  } else if (error.unpaired || error.otherTV) {
    // Pairing again needs the words, so show the first-time steps.
    post({ type: "need-tv", first: true, message: error.message });
  } else if (error.needTV || error.unreachable) {
    post({ type: "need-tv", message: error.message });
  } else {
    post({ type: "error", message: error.message });
  }
}

async function forgetThisTV() {
  if (link) {
    await link.send({ op: "unpair" });
    link.close();
  }
  link = null;
  tv = null;
  await forgetTV().catch(() => {});
  log("Forgot the TV");
  post({ type: "need-tv", first: true });
}

// ---- TV mode: media ------------------------------------------------------------------

function hostOf(address) {
  const end = address.lastIndexOf(":");
  return end > 0 ? address.slice(0, end) : address;
}

async function openMedia(port, ticket) {
  closeMedia();
  if (!link || !settings) return;
  const session = new WebTransport(`https://${hostOf(tv.address)}:${port}/media`, {
    serverCertificateHashes: certificateHashes(link.pins),
    requireUnreliable: true,
    congestionControl: "low-latency",
  });
  media = session;
  session.closed
    .then((info) => mediaClosed(session, info.closeCode, info.reason))
    .catch((error) => mediaClosed(session, 1, error.message));
  try {
    await session.ready;
    if (session !== media) return;
    // Room for a large picture's burst of datagrams.
    try { session.datagrams.incomingHighWaterMark = 8192; } catch {}
    datagrams = session.datagrams.writable.getWriter();
    const stream = await session.createBidirectionalStream();
    await stream.writable.getWriter().write(encoder.encode(JSON.stringify({ op: "media", ticket }) + "\n"));
    // The TV says why a stream ended on this stream, before closing.
    readMediaReason(session, stream.readable);
  } catch (error) {
    if (session === media) onEvent({ error: `Could not open the stream: ${error.message}` });
    return;
  }
  progress = -1;
  playing = false;
  onEvent({ state: "connecting" });
  readDatagrams(session.datagrams.readable, onTVDatagram);
}

function closeMedia() {
  const session = media;
  media = null;
  if (mode === "tv") datagrams = null;
  try { session?.close(); } catch {}
}

const mediaReasons = new WeakMap();

async function readMediaReason(session, readable) {
  const reader = readable.pipeThrough(new TextDecoderStream()).getReader();
  let text = "";
  try {
    for (;;) {
      const { value, done } = await reader.read();
      if (done) return;
      text += value;
      const end = text.indexOf("\n");
      if (end >= 0) {
        const event = JSON.parse(text.slice(0, end));
        if (event.error) {
          mediaReasons.set(session, event.error);
          // The TV waits for this before closing the session itself.
          try { session.close(); } catch {}
        }
        return;
      }
    }
  } catch {}
}

function mediaClosed(session, code, reason) {
  if (session !== media) return;
  // The reason line may still be on its way when the session closes.
  if (!mediaReasons.has(session) && !session.waitedForReason) {
    session.waitedForReason = true;
    setTimeout(() => mediaClosed(session, code, reason), 200);
    return;
  }
  if (mediaReasons.has(session)) {
    code = 1;
    reason = mediaReasons.get(session);
  }
  media = null;
  datagrams = null;
  if (!settings) return;
  if (code) onEvent({ error: reason || "The stream stopped." });
  else onEvent({ state: "stopped" });
}

// The TV's stream worker sends HDMI progress on track 3; the bridge turned
// it into events, so do the same here.
function onTVDatagram(datagram, arrived) {
  if (datagram[0] === TRACK_PROGRESS) {
    if (datagram.length === 2 && datagram[1] <= 4 && datagram[1] !== progress) {
      progress = datagram[1];
      onEvent(progress === 0 ? { state: "starting" } : { state: "waiting", input: progress });
    }
    return;
  }
  if (!playing && datagram[0] <= TRACK_AUDIO && mediaOpen) {
    playing = true;
    onEvent({ state: "playing" });
  }
  onDatagram(datagram, arrived);
}

// ---- Bridge mode -----------------------------------------------------------------------

function connectBridge() {
  if (connecting) return connecting;
  connecting = (async () => {
    const hash = Uint8Array.from(invitation.h.match(/../g), (byte) => parseInt(byte, 16));
    const session = new WebTransport(`${origin.replace("http:", "https:")}/wt`, {
      serverCertificateHashes: [{ algorithm: "sha-256", value: hash }],
      requireUnreliable: true,
      congestionControl: "low-latency",
    });
    session.closed
      .then((info) => bridgeClosed(session, info.reason))
      .catch((error) => bridgeClosed(session, error.message));
    await session.ready;
    // Room for a large picture's burst of datagrams.
    try { session.datagrams.incomingHighWaterMark = 8192; } catch {}
    const stream = await session.createBidirectionalStream();
    bridgeControl = stream.writable.getWriter();
    datagrams = session.datagrams.writable.getWriter();
    bridge = session;
    readControl(stream.readable);
    readDatagrams(session.datagrams.readable, onDatagram);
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

function bridgeClosed(session, reason) {
  if (session !== bridge && bridge) return;
  bridge = connecting = bridgeControl = datagrams = null;
  log(`Connection to tv-stream-connect closed${reason ? `: ${reason}` : ""}`);
  resetMedia();
  post({ type: "error", message: reason || "The connection to tv-stream-connect closed.", disconnected: true });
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
    // bridgeClosed() reports the reason.
  }
}

// ---- Events from the TV or the bridge ----------------------------------------------

function onEvent(event) {
  if (event.state === "relay") {
    relay = event;
    return;
  }
  if (event.state === "media") {
    openMedia(event.port, event.ticket);
    return;
  }
  if (event.log) {
    post({ type: "log", at: now(), text: `Bridge: ${event.log}` });
    return;
  }
  if (event.error) log(`Error: ${event.error}`);
  else if (event.notice) log(`Notice: ${event.notice}`);
  else if (event.state && !["pointer", "panel"].includes(event.state)) {
    log(`Stream ${event.state}${event.input ? ` (HDMI ${event.input})` : ""}`);
  }
  if (event.error) {
    mediaOpen = false;
    closeMedia();
    post({ type: "error", message: event.error });
    return;
  }
  if (event.state === "connecting") {
    resetMedia();
    mediaOpen = true;
  }
  post({ type: "event", event });
}

async function readDatagrams(readable, deliver) {
  const reader = readable.getReader();
  try {
    for (;;) {
      const { value, done } = await reader.read();
      if (done) return;
      deliver(value, performance.now());
    }
  } catch {
    // The session's closed promise reports the reason.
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
    log(`No data from ${peerName()} for ${Math.round(arrived - health.lastData)} ms`);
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
  const sliced = !isJpeg(settings?.codec) && field >= 0x80000000;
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
  if (isJpeg(settings?.codec)) decodeJpeg(data, number, picture.firstAt, arrived);
  else decodeH264(data, picture.firstAt, arrived);
}

// A later H.264 picture builds on the lost one. The GPU encoder answers by
// refreshing the picture from top to bottom; other senders ignore this.
function reportLoss(number) {
  if (!datagrams || isJpeg(settings?.codec)) return;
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

// ---- JPEG pictures and tile updates -----------------------------------------

// tiles.wasm composes plain JPEG pictures and TVT1/TVM1 tile updates into raw
// I420, exactly as the desktop does, and the renderer converts and deblocks
// it on the GPU. Tile updates build on each other, so every one is applied
// in order, even when the picture it makes is never drawn.
let tiles = null, partialUpdates = 0;
let jpegsInFlight = 0, newestDrawn = -1;

function decodeJpeg(data, number, firstAt, completeAt) {
  if (!renderer || !tiles) {
    // Without WebGL2 (or before the decoder loads) only plain MJPEG plays,
    // through the browser's own decoder and colour conversion.
    if (settings?.codec === "mjpeg") decodeJpegImage(data, number, firstAt, completeAt);
    else stats.skipped++;
    return;
  }
  let result;
  try {
    result = tiles.apply(data, number);
  } catch (error) {
    stats.decodeErrors++;
    logLimited("jpeg", `JPEG decoder failed: ${error.message}`);
    return;
  }
  health.outputs++;
  if (result === APPLY_FAILED) {
    // Damaged, or a shifted copy whose reference was lost. The sender's
    // rotating refresh repairs the picture within a few seconds.
    stats.decodeErrors++;
    logLimited("jpeg", `Could not apply JPEG picture ${number}`);
    return;
  }
  // Wait for a complete picture. If the opening one was lost, show the
  // partial picture after about 2 s, as the desktop does; the sender's
  // rotating refresh completes it.
  if (!tiles.ready && ++partialUpdates < 120) return;
  if (partialUpdates === 120) log("No complete JPEG picture arrived; showing the partial picture");
  const decodedAt = performance.now();
  if (result === APPLY_SAME && !firstFrame) {
    // A repeated picture, as from a 30 fps game: nothing to redraw.
    shown(firstAt, completeAt, decodedAt, decodedAt);
    return;
  }
  const image = tiles.picture();
  renderer.stageI420(image, view.deblock);
  draw(null, image.width, image.height, firstAt, completeAt, decodedAt);
}

function decodeJpegImage(data, number, firstAt, completeAt) {
  if (jpegsInFlight >= 2) { stats.skipped++; return; }
  jpegsInFlight++;
  createImageBitmap(new Blob([data], { type: "image/jpeg" }))
    .then((bitmap) => {
      health.outputs++;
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
      // GPU H.264 has no in-loop filter, so its picture is filtered here.
      // JPEG planes were filtered before conversion (stageI420).
      deblock: view.deblock && settings?.codec === "h264-gpu-60",
    });
  } else {
    if (canvas.width !== width || canvas.height !== height) {
      canvas.width = width;
      canvas.height = height;
    }
    context.drawImage(image, 0, 0);
  }
  shown(firstAt, completeAt, decodedAt, performance.now());
}

// Bookkeeping for a picture on screen, drawn now or unchanged.
function shown(firstAt, completeAt, decodedAt, drawnAt) {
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
  tiles?.reset();
  partialUpdates = 0;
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
  if (settings && !isJpeg(settings.codec) && stats.pictures > 30) {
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
    decoder: isJpeg(settings?.codec) ? (renderer && tiles ? "WebAssembly" : "image") : preferSoftware ? "software" : "default",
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

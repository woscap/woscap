// Everything that touches media runs here, off the page's main thread:
// WebTransport, both reassembly layers, loss feedback, decoding, drawing
// and writing audio to the shared ring. The page only sends commands and
// shows the messages this worker posts.
//
// Two ways in:
//   - "tv": straight to the TV (docs/browser-pairing.md). One WebTransport
//     session to the controller for pairing, sign-in and controls, and one
//     per stream to the stream worker for media.
//   - "bridge": through `woscap browser` on this PC, for
//     development. One session carries controls and the relayed media.

import { Fragments } from "./fragments.js";
import { CaptureClock, TRACK_CLOCK, readMicros } from "./capture-clock.js";
import { Ring, RATE } from "./ring.js";
import { GlRenderer } from "./renderer.js";
import { TileDecoder, APPLY_FAILED, APPLY_SAME } from "./tiles.js";
import { PyroDecoder } from "./pyro.js";
import { WaveletPictures, WAVELET_SLICES } from "./wavelet-pictures.js";
import {
  openLink, pair, unpair, signIn, loadTV, forgetTV, savedPins, certificateHashes, LinkError,
} from "./tvlink.js";

const CHUNK = 1200;          // picture chunk payload after the 12-byte header
const HEADER = 12;
const MAX_PICTURE = 1920 * 1080 * 3 / 2;
const MAX_SLICE = 1 << 20;
const SLICES = 6; // GPU H.264 slices
const PACE_BITS_PER_MS = 82e3; // the TV worker paces video at 82 Mb/s
const LATENCY_WINDOW_MS = 3000;
const TRACK_VIDEO = 0, TRACK_AUDIO = 1, TRACK_FEEDBACK = 2, TRACK_PROGRESS = 3;
// Formats sent as JPEG pictures or JPEG tile updates. They decode in
// WebAssembly (tiles.js) and carry a quality instead of a bitrate.
const JPEG_CODECS = new Set(["mjpeg", "mjpeg-tiles-adaptive"]);
const isJpeg = (codec) => JPEG_CODECS.has(codec);
const isWavelet = (codec) => Boolean(codec?.startsWith("wavelet-"));

let canvas, context, renderer, ring, invitation, origin, mode;
// Picture options from the page, and the picture's on-screen size in
// device pixels, which the scaling filters draw at.
let view = { deblock: true, scaling: "linear", antialias: "off", outputWidth: 0, outputHeight: 0 };
let connecting = null, datagrams = null;
let settings = null, restarts = 0;
// Closed from a start until the new stream's media is connecting, which
// happens only after the previous stream has stopped. Datagrams still
// queued from the old stream must not reach the new decoder.
let mediaOpen = false;
const captureClock = new CaptureClock();
let timedMedia = false, mediaGeneration = 0;

// Bridge mode: the one session to woscap and its control writer.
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
      PyroDecoder.create()
        .then((decoder) => { wavelet = decoder; })
        .catch((error) => log(`Wavelet decoder unavailable: ${error.message}`));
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
    await sendControl({ op: "start", ...settings, captureTiming: true });
  } catch (error) {
    post({ type: "error", message: error.message });
  }
}

const peerName = () => (mode === "bridge" ? "woscap" : "the TV");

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
  post({ type: "connected", tvName: tv.tvName, tvVersion: tv.tvVersion, features: tv.features,
    modes: tv.modes, unavailable: tv.unavailable });
}

function linkClosed(closed, reason) {
  if (closed !== link) return;
  link = null;
  log(`Connection to the TV closed${reason ? `: ${reason}` : ""}`);
  post({ type: "link-closed" });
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
  let message;
  settings = null;
  try {
    if (tv && !link) await connectTV(); // the connection may have dropped
    const opened = link;
    link = null;
    closeMedia();
    if (opened) await unpair(opened);
    log("Forgot the TV");
  } catch (error) {
    // A TV that no longer knows this browser has nothing left to forget.
    if (!error.unpaired && !error.otherTV) {
      log(`Forgot the TV here only: ${error.message}`);
      message = "Forgotten in this browser, but the TV did not confirm it. " +
        "On the TV, open woscap and choose Forget next to this browser.";
    }
  }
  link = null;
  tv = null;
  await forgetTV().catch(() => {});
  post({ type: "need-tv", first: true, message });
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
    makeRoom(session.datagrams);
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
  readDatagrams(session.datagrams.readable, (datagram, arrived) => {
    if (session === media) onTVDatagram(datagram, arrived);
  });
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
    makeRoom(session.datagrams);
    const stream = await session.createBidirectionalStream();
    bridgeControl = stream.writable.getWriter();
    datagrams = session.datagrams.writable.getWriter();
    bridge = session;
    readControl(stream.readable);
    readDatagrams(session.datagrams.readable, onDatagram);
    await sendControl({ op: "hello", token: invitation.t });
    log("Connected to woscap");
    post({ type: "connected" });
  })();
  connecting.catch((error) => {
    connecting = null;
    post({ type: "error", message: `Could not reach woscap: ${error.message}` });
  });
  return connecting;
}

function bridgeClosed(session, reason) {
  if (session !== bridge && bridge) return;
  bridge = connecting = bridgeControl = datagrams = null;
  log(`Connection to woscap closed${reason ? `: ${reason}` : ""}`);
  resetMedia();
  post({ type: "error", message: reason || "The connection to woscap closed.", disconnected: true });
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
  else if (event.state && !["pointer", "panel", "report"].includes(event.state)) {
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

// Room for a large picture's burst of datagrams while this thread decodes.
// Firefox only has the standard's newer name. Its default is five.
function makeRoom(datagrams) {
  for (const name of ["incomingMaxBufferedDatagrams", "incomingHighWaterMark"]) {
    if (name in datagrams) {
      try { datagrams[name] = 8192; return; } catch {}
    }
  }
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

let fragments = [new Fragments(), new Fragments()];

function onDatagram(datagram, arrived) {
  const track = datagram[0];
  if (!mediaOpen) return;
  if (track === TRACK_CLOCK) {
    captureClock.accept(datagram, arrived);
    return;
  }
  if (datagram.length < 8 || track > TRACK_AUDIO) return;
  if (health.lastData && arrived - health.lastData > 100) {
    log(`No data from ${peerName()} for ${Math.round(arrived - health.lastData)} ms`);
  }
  health.lastData = arrived;
  stats.bytes += datagram.length;
  const view = new DataView(datagram.buffer, datagram.byteOffset, datagram.byteLength);
  const assembly = fragments[track];
  const packet = assembly.accept(view.getUint32(1), datagram[5], datagram[6], datagram.subarray(7), arrived);
  if (!packet) return;
  if (track === TRACK_VIDEO) {
    timing.videoPackets++;
    if (datagram[6] > 1) timing.splitPackets++;
    onVideoPacket(packet, assembly.firstAt);
  }
  else if (ring && settings?.audio && packet.length % 4 === 0) ring.writePcm(packet);
}

// ---- Layer 2: pictures (sequence, size or slice, offset) -------------------

// One GPU picture in six slices that may finish in any order. The decoder
// needs them in index order (tools/diagnostics/gpu-mpeg2/h264-slices.hpp).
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
const waveletPictures = new WaveletPictures(CHUNK, MAX_PICTURE, (frame, number, result) => {
  timing.assemblyCPU.push(frame.assembly);
  const { completeAt, capture } = recordPicture(frame, frame.total, frame.completeAt);
  drawWavelet(result, number, frame.firstAt, completeAt, capture);
}, (number, incomplete, missing) => {
  stats.incomplete += incomplete;
  stats.missing += missing;
  reportLoss(number);
  logLimited("loss", `Lost wavelet picture data before picture ${number}`);
});

// Milliseconds after capture at which the TV's encoder started, finished, and
// sent the first datagram; null where the sender did not know.
function readStages(view, at) {
  return [0, 4, 8].map((step) => {
    const us = view.getUint32(at + step);
    return us === 0xffffffff ? null : us / 1000;
  });
}

function onVideoPacket(packet, firstAt) {
  if (packet.length <= HEADER) return;
  const view = new DataView(packet.buffer, packet.byteOffset, packet.byteLength);
  const number = view.getUint32(0), field = view.getUint32(4), offset = view.getUint32(8);
  const length = packet.length - HEADER;
  const sliced = !isJpeg(settings?.codec) && field >= 0x80000000;
  const index = (field >>> 28) & 7;
  const size = sliced ? field & 0x0fffffff : field;
  const limit = sliced ? MAX_SLICE : MAX_PICTURE;
  const waveletVideo = isWavelet(settings?.codec);
  if ((sliced && index >= (waveletVideo ? WAVELET_SLICES : SLICES)) || !size || size > limit || offset >= size || offset % CHUNK) return;
  const payloadLength = Math.min(CHUNK, size - offset);
  // The TV's trailer: capture time (8 bytes), optionally followed by three
  // stage offsets (12 bytes). See docs/protocol.md.
  const hasStamp = (!sliced || index === 0) && offset + payloadLength === size &&
    packet.length <= 1100 && (length === payloadLength + 8 || length === payloadLength + 20);
  if (!hasStamp && length !== payloadLength) return;

  const payload = packet.subarray(HEADER, HEADER + payloadLength);
  const captureUs = hasStamp ? readMicros(view, HEADER + payloadLength) : undefined;
  const stages = hasStamp && length === payloadLength + 20 ? readStages(view, HEADER + payloadLength + 8) : undefined;
  if (waveletVideo) {
    waveletPictures.accept(wavelet, number, sliced ? index : null, size, offset, payload, firstAt, captureUs, stages);
    return;
  }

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
    picture = { started: true, number, sliced, size, firstAt };
    if (sliced) {
      slices.reset();
      picture.remaining = 1;
    } else {
      picture.remaining = Math.ceil(size / CHUNK);
      picture.received = new Uint8Array(picture.remaining);
    }
  }
  if (number !== picture.number || sliced !== picture.sliced || !picture.remaining) return;
  picture.firstAt = Math.min(picture.firstAt, firstAt);

  if (hasStamp) {
    picture.captureUs = captureUs;
    picture.stages = stages;
  }
  let total;
  if (sliced) {
    total = slices.accept(index, size, offset, payload);
    if (!total) return;
    slices.copyTo(pictureBuffer);
    picture.remaining = 0;
  } else {
    if (size !== picture.size || picture.received[offset / CHUNK]) return;
    picture.received[offset / CHUNK] = 1;
    pictureBuffer.set(payload, offset);
    if (--picture.remaining) return;
    total = size;
  }
  const { completeAt, capture } = recordPicture(picture, total);
  const data = pictureBuffer.subarray(0, total); // decoders copy it
  if (isJpeg(settings?.codec)) decodeJpeg(data, number, picture.firstAt, completeAt, capture);
  else decodeH264(data, picture.firstAt, completeAt, capture);
}

function recordPicture(picture, total, completeAt = performance.now()) {
  stats.pictures++;
  health.pictures++;
  timing.receive.push(completeAt - picture.firstAt);
  timing.wire.push((total * 8) / PACE_BITS_PER_MS);
  let capture;
  if (picture.captureUs && Number.isSafeInteger(picture.captureUs)) {
    timedMedia = true;
    const clock = captureClock.estimate(completeAt);
    if (clock) {
      const at = picture.captureUs / 1000 + clock.offset;
      if (at <= picture.firstAt + clock.error) {
        capture = { at: Math.min(at, picture.firstAt), error: clock.error, tv: picture.stages };
      }
    }
  }
  return { completeAt, capture };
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
const arrivals = new Map(); // chunk timestamp -> reassembly and TV capture times
let lastChunkTimestamp = -1;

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

function decodeH264(data, firstAt, completeAt, capture) {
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
  // Two pictures may finish within the same browser clock tick.
  const timestamp = lastChunkTimestamp = Math.max(lastChunkTimestamp + 1, Math.round(completeAt * 1000));
  arrivals.set(timestamp, { firstAt, completeAt, capture });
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

function decodeJpeg(data, number, firstAt, completeAt, capture) {
  if (!renderer || !tiles) {
    // Without WebGL2 (or before the decoder loads) only plain MJPEG plays,
    // through the browser's own decoder and colour conversion.
    if (settings?.codec === "mjpeg") decodeJpegImage(data, number, firstAt, completeAt, capture);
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
  draw(null, image.width, image.height, firstAt, completeAt, decodedAt, tiles.ready ? capture : undefined);
}

// ---- Wavelet pictures ----------------------------------------

// pyro.wasm rebuilds I420 once a complete picture can be applied in sequence.
let wavelet = null;

function drawWavelet(result, number, firstAt, completeAt, capture) {
  if (!renderer || !wavelet) {
    stats.skipped++;
    logLimited("wavelet", renderer ? "The wavelet decoder is not ready" : "Wavelet video needs WebGL2");
    return;
  }
  health.outputs++;
  if (result === APPLY_FAILED) {
    stats.decodeErrors++;
    logLimited("wavelet", `Damaged wavelet picture ${number}`);
    reportLoss(number);
    return;
  }
  if (!wavelet.ready) return;
  const decodedAt = performance.now();
  if (result === APPLY_SAME && !firstFrame) {
    shown(firstAt, completeAt, decodedAt, decodedAt);
    return;
  }
  const image = wavelet.picture();
  renderer.stageI420(image, false);
  draw(null, image.width, image.height, firstAt, completeAt, decodedAt, capture);
}

function decodeJpegImage(data, number, firstAt, completeAt, capture) {
  if (jpegsInFlight >= 2) { stats.skipped++; return; }
  const generation = mediaGeneration;
  jpegsInFlight++;
  createImageBitmap(new Blob([data], { type: "image/jpeg" }))
    .then((bitmap) => {
      try {
        if (generation !== mediaGeneration) return;
        health.outputs++;
        if (newestDrawn < 0 || ((number - newestDrawn) | 0) > 0) {
          newestDrawn = number;
          draw(bitmap, bitmap.width, bitmap.height, firstAt, completeAt, performance.now(), capture);
        }
      } finally {
        bitmap.close();
      }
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
  const arrival = arrivals.get(frame.timestamp);
  const completeAt = arrival?.completeAt ?? frame.timestamp / 1000;
  const firstAt = arrival?.firstAt ?? completeAt;
  arrivals.delete(frame.timestamp);
  const item = { frame, firstAt, completeAt, decodedAt: performance.now(), capture: arrival?.capture };
  if (!renderer?.canStage(frame)) {
    draw(frame, frame.displayWidth, frame.displayHeight, firstAt, completeAt, item.decodedAt, item.capture);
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
  const currentDecoder = decoder;
  try {
    await renderer.stage(frame);
    if (decoder && currentDecoder === decoder) {
      draw(null, frame.visibleRect.width, frame.visibleRect.height, item.firstAt, item.completeAt, item.decodedAt, item.capture);
    }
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

function draw(image, width, height, firstAt, completeAt, decodedAt, capture) {
  let submitted = true;
  if (renderer) {
    submitted = renderer.draw(image, width, height, {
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
  const drawnAt = performance.now();
  if (submitted) {
    latencySamples.push({ capture, firstAt, completeAt, decodedAt, drawnAt });
  }
  shown(firstAt, completeAt, decodedAt, drawnAt);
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
  mediaGeneration++;
  timedMedia = false;
  captureClock.reset();
  latencySamples.length = 0;
  if (decoder && decoder.state !== "closed") decoder.close();
  decoder = null;
  arrivals.clear();
  lastChunkTimestamp = -1;
  if (waiting) { waiting.frame.close(); waiting = null; }
  fragments = [new Fragments(), new Fragments()];
  picture = { started: false };
  tiles?.reset();
  waveletPictures.reset();
  wavelet?.reset();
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
let latencySamples = [];
let relay = null, lastRelay = 0;

function newTiming() {
  return { receive: [], wire: [], decode: [], draw: [], total: [], assemblyCPU: [], videoPackets: 0, splitPackets: 0 };
}

function summary(values) {
  if (!values.length) return { mean: 0, p95: 0 };
  const sorted = Float64Array.from(values).sort();
  const mean = sorted.reduce((sum, v) => sum + v, 0) / sorted.length;
  return { mean, p95: sorted[Math.min(sorted.length - 1, Math.floor(sorted.length * 0.95))] };
}

// Seven stages in order: TV queue, TV encode, TV send, network, then assembly,
// decode and canvas draw here. A sender's capture time gives capture to canvas;
// its stage offsets also split the TV's share. mode says what was available:
//   "tv"       TV queue, encode and send are known
//   "capture"  only capture time: one "before arrival" stage (network slot)
//   "receive"  no capture time: the chart starts at the first datagram
function tvStages(capture, firstAt) {
  const tv = capture?.tv;
  if (!tv || tv[1] === null || tv[2] === null) return null;
  const queue = tv[0] ?? 0;
  const encode = Math.max(0, tv[1] - queue);
  const send = Math.max(0, tv[2] - tv[1]);
  return [queue, encode, send, Math.max(0, firstAt - capture.at - queue - encode - send)];
}

function latencyStats(now) {
  latencySamples = latencySamples.filter(({ drawnAt }) => now - drawnAt <= LATENCY_WINDOW_MS);
  const withTv = latencySamples.filter(({ capture, firstAt }) => tvStages(capture, firstAt));
  const stamped = latencySamples.filter(({ capture }) => capture);
  const mode = withTv.length ? "tv" : stamped.length ? "capture" : "receive";
  const samples = mode === "tv" ? withTv : mode === "capture" ? stamped : latencySamples;
  const count = samples.length;
  if (!count) return null;
  const stages = new Array(7).fill(0);
  let clockError = 0;
  for (const { capture, firstAt, completeAt, decodedAt, drawnAt } of samples) {
    const tv = mode === "tv" ? tvStages(capture, firstAt) : null;
    if (tv) tv.forEach((ms, i) => { stages[i] += ms; });
    else if (mode === "capture") stages[3] += firstAt - capture.at;
    stages[4] += completeAt - firstAt;
    stages[5] += decodedAt - completeAt;
    stages[6] += drawnAt - decodedAt;
    if (mode !== "receive") clockError = Math.max(clockError, capture.error);
  }
  return {
    mode,
    captured: mode !== "receive",
    total: summary(samples.map(({ capture, firstAt, drawnAt }) => drawnAt - (mode === "receive" ? firstAt : capture.at))),
    stages: stages.map((ms) => ms / count),
    clockError,
    count,
  };
}

setInterval(() => {
  const t = performance.now();
  if (mediaOpen && timedMedia && datagrams) datagrams.write(captureClock.probe(t)).catch(() => {});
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
  if (settings && !isJpeg(settings.codec) && !isWavelet(settings.codec) && stats.pictures > 30) {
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
    assemblyCPU: isWavelet(settings?.codec) ? summary(timing.assemblyCPU) : null,
    videoPackets: timing.videoPackets,
    splitPackets: timing.splitPackets,
    decode: summary(timing.decode),
    draw: summary(timing.draw),
    total: summary(timing.total),
    latency: latencyStats(t),
    queue: decoder ? decoder.decodeQueueSize : 0,
    decoder: isWavelet(settings?.codec) ? "WebAssembly" : isJpeg(settings?.codec) ? (renderer && tiles ? "WebAssembly" : "image") : preferSoftware ? "software" : "default",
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

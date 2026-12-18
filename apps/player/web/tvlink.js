// Pairing with the TV and signing in, for the player worker
// (docs/browser-pairing.md). The TV side is apps/tv/stream/browser_tv.go.
//
// What the browser keeps, in IndexedDB:
//   - the TV's Ed25519 identity, learned through CPace when pairing;
//   - the TV's address and the signed hashes of its transport certificates;
//   - its own ECDSA P-256 key pair, made non-extractable, so the private
//     key can sign but can never be read out.

import { Initiator, AuthFailed, concat } from "./cpace.js";
import { ed25519, sha256 } from "./vendor/noble.js";

const utf8 = (text) => new TextEncoder().encode(text);
const AUTH = "woscap/browser-auth/1";

export const b64u = (bytes) => btoa(String.fromCharCode(...bytes)).replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, "");
export function fromB64u(text) {
  if (typeof text !== "string" || !/^[A-Za-z0-9_-]*$/.test(text)) throw new Error("invalid encoding");
  const binary = atob(text.replace(/-/g, "+").replace(/_/g, "/"));
  return Uint8Array.from(binary, (c) => c.charCodeAt(0));
}
const hex = (bytes) => Array.from(bytes, (b) => b.toString(16).padStart(2, "0")).join("");
const equal = (a, b) => a.length === b.length && a.every((v, i) => v === b[i]);

// A 4-byte big-endian length, then the bytes.
function field(bytes) {
  const out = new Uint8Array(4 + bytes.length);
  new DataView(out.buffer).setUint32(0, bytes.length);
  out.set(bytes, 4);
  return out;
}

function compare(a, b) {
  for (let i = 0; i < Math.min(a.length, b.length); i++) if (a[i] !== b[i]) return a[i] - b[i];
  return a.length - b.length;
}
const pinList = (pins) => concat(...[...pins].sort(compare));

export class LinkError extends Error {
  constructor(message, details = {}) {
    super(message);
    Object.assign(this, details);
  }
}

// ---- Saved TV ----------------------------------------------------------------

function database() {
  return new Promise((resolve, reject) => {
    const open = indexedDB.open("woscap", 1);
    open.onupgradeneeded = () => open.result.createObjectStore("tv");
    open.onsuccess = () => resolve(open.result);
    open.onerror = () => reject(open.error);
  });
}

async function transact(mode, run) {
  const db = await database();
  try {
    return await new Promise((resolve, reject) => {
      const tx = db.transaction("tv", mode);
      const request = run(tx.objectStore("tv"));
      tx.oncomplete = () => resolve(request?.result);
      tx.onerror = () => reject(tx.error);
    });
  } finally {
    db.close();
  }
}

export const loadTV = () => transact("readonly", (store) => store.get("tv"));
export const saveTV = (tv) => transact("readwrite", (store) => store.put(tv, "tv"));
export const forgetTV = () => transact("readwrite", (store) => store.delete("tv"));

// Hashes to pin: every saved certificate not yet expired.
export function savedPins(tv, now = Date.now() / 1000) {
  return (tv?.certificates ?? []).filter((c) => c.notAfter > now).map((c) => c.hash);
}

// Keeps the records the TV's identity signed; drops any other.
export function verifiedCertificates(tvIdentity, records, now = Date.now() / 1000) {
  const out = [];
  for (const record of records ?? []) {
    try {
      const hash = fromB64u(record.hash), signature = fromB64u(record.signature);
      if (hash.length !== 32 || !(record.notAfter > now)) continue;
      // Must match certRecordMessage in transport.go: prefix, hash, notBefore, notAfter.
      const prefix = utf8("woscap/transport-cert/1");
      const message = new Uint8Array(prefix.length + 32 + 16);
      message.set(prefix);
      message.set(hash, prefix.length);
      const view = new DataView(message.buffer);
      view.setBigUint64(prefix.length + 32, BigInt(record.notBefore));
      view.setBigUint64(prefix.length + 40, BigInt(record.notAfter));
      if (ed25519.verify(signature, message, tvIdentity)) {
        out.push({ hash, notBefore: record.notBefore, notAfter: record.notAfter });
      }
    } catch {}
  }
  return out;
}

// The records from a "ready" event. Records that all fail to verify mean the
// page and the TV disagree on the signed format: saving none would leave a
// pairing that can never sign in again, so this fails loudly instead.
// Returns null when the TV sent no records (for example, its clock is not set).
export function readyCertificates(tvIdentity, records, now = Date.now() / 1000) {
  if (!records?.length) return null;
  const certificates = verifiedCertificates(tvIdentity, records, now);
  if (!certificates.length) {
    throw new LinkError("The TV's connection certificates did not verify. Update woscap on the TV and reload this page.");
  }
  return certificates;
}

// ---- One control connection ------------------------------------------------------

// JSON lines over the session's first bidirectional stream.
export class Link {
  constructor(session, stream, pins) {
    this.session = session;
    this.pins = pins;
    this.writer = stream.writable.getWriter();
    this.queue = [];
    this.waiting = null;
    this.onEvent = null;
    this.read(stream.readable);
  }

  async read(readable) {
    let text = "";
    const reader = readable.pipeThrough(new TextDecoderStream()).getReader();
    try {
      for (;;) {
        const { value, done } = await reader.read();
        if (done) break;
        text += value;
        let end;
        while ((end = text.indexOf("\n")) >= 0) {
          this.deliver(JSON.parse(text.slice(0, end)));
          text = text.slice(end + 1);
        }
      }
    } catch {}
    this.deliver(null);
  }

  deliver(event) {
    if (this.onEvent) {
      if (event) this.onEvent(event);
    } else if (this.waiting) {
      const resolve = this.waiting;
      this.waiting = null;
      resolve(event);
    } else {
      this.queue.push(event);
    }
  }

  // The next event during sign-in; null when the TV closed the stream.
  next(timeout = 8000) {
    if (this.queue.length) return Promise.resolve(this.queue.shift());
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => {
        this.waiting = null;
        reject(new LinkError("The TV did not answer."));
      }, timeout);
      this.waiting = (event) => { clearTimeout(timer); resolve(event); };
    });
  }

  // After sign-in, events go to handler, including any already queued.
  listen(handler) {
    this.onEvent = handler;
    for (const event of this.queue.splice(0)) if (event) handler(event);
  }

  send(message) {
    return this.writer.write(utf8(JSON.stringify(message) + "\n")).catch(() => {});
  }

  close() {
    try { this.session.close(); } catch {}
  }
}

export const certificateHashes = (pins) => pins.map((value) => ({ algorithm: "sha-256", value }));

export async function openLink(address, pins) {
  const session = new WebTransport(`https://${address}/tv`, {
    serverCertificateHashes: certificateHashes(pins),
    requireUnreliable: true,
  });
  try {
    await session.ready;
  } catch (error) {
    throw new LinkError(`Could not reach the TV at ${address}.`, { unreachable: true, cause: error });
  }
  const stream = await session.createBidirectionalStream();
  return new Link(session, stream, pins);
}

async function expect(link, state) {
  const event = await link.next();
  if (!event) {
    // The session's close reason says why, when the TV gave one.
    const info = await Promise.race([
      link.session.closed.catch((error) => ({ reason: error.message })),
      new Promise((resolve) => setTimeout(() => resolve({}), 500)),
    ]);
    throw new LinkError(info.reason || "The TV closed the connection.");
  }
  if (event.error) throw new LinkError(event.error, { unpaired: Boolean(event.unpaired) });
  if (event.state !== state) throw new LinkError("The TV answered out of order.");
  return event;
}

// Removes this browser from the TV's paired list. The TV closes the session once
// it has; closing it here first could drop the message. Stopping a stream that
// is still running can take the TV up to 10 seconds.
export async function unpair(link, timeout = 12000) {
  let timer;
  const refused = new Promise((_, reject) => {
    link.listen((event) => { if (event.error) reject(new LinkError(event.error)); });
    timer = setTimeout(() => reject(new LinkError("The TV did not answer.")), timeout);
  });
  link.send({ op: "unpair" });
  try {
    await Promise.race([link.session.closed.catch(() => {}), refused]);
  } finally {
    clearTimeout(timer);
    link.close();
  }
}

// ---- Pairing -----------------------------------------------------------------------

export function normalizeWords(words) {
  const list = words.toLowerCase().replace(/-/g, " ").split(/\s+/).filter(Boolean);
  return list.length === 3 ? list.join(" ") : null;
}

export function browserName() {
  const agent = navigator.userAgent;
  const browser = /Edg\//.test(agent) ? "Edge" : /Firefox\//.test(agent) ? "Firefox" : /Chrome\//.test(agent) ? "Chrome" : /Safari\//.test(agent) ? "Safari" : "Browser";
  const system = /Windows/.test(agent) ? "Windows" : /Mac OS X/.test(agent) ? "macOS" : /Android/.test(agent) ? "Android" : /CrOS/.test(agent) ? "ChromeOS" : /Linux/.test(agent) ? "Linux" : "";
  return system ? `${browser} on ${system}` : browser;
}

// Runs CPace with the words on the TV screen. The CI covers the origin and
// the pinned hashes, so a connection to anything but the TV fails like a
// wrong word. Returns the TV to save.
export async function pair(link, words, origin, address) {
  const phrase = normalizeWords(words);
  if (!phrase) throw new LinkError("Enter the three words shown on the TV.", { wrongWords: true });
  const keyPair = await crypto.subtle.generateKey({ name: "ECDSA", namedCurve: "P-256" }, false, ["sign", "verify"]);
  const spki = new Uint8Array(await crypto.subtle.exportKey("spki", keyPair.publicKey));
  const sid = crypto.getRandomValues(new Uint8Array(16));
  const ci = concat(utf8("woscap/browser-pair/1\0"), field(utf8(origin)), field(pinList(link.pins)));
  const ad = utf8(JSON.stringify({ name: browserName(), key: b64u(spki) }));
  const initiator = new Initiator({ prs: utf8(phrase), ci, sid, ad });
  link.send({ op: "pair", start: b64u(initiator.start()), sid: b64u(sid), pins: link.pins.map(b64u) });
  const reply = await expect(link, "pair-reply");
  let result;
  try {
    result = initiator.finish(fromB64u(reply.reply));
  } catch (error) {
    link.close();
    if (error instanceof AuthFailed) {
      throw new LinkError("The words did not match. Check them on the TV and try again.", { wrongWords: true });
    }
    throw error;
  }
  const tvIdentity = result.peerAD;
  if (tvIdentity.length !== 32) throw new LinkError("The TV sent an invalid identity.");
  link.send({ op: "pair-confirm", confirm: b64u(result.confirm) });
  const ready = await expect(link, "ready");
  if (!equal(fromB64u(ready.tv), tvIdentity)) throw new LinkError("The TV's identity changed during pairing.");
  const tv = {
    tvIdentity, tvName: ready.tvName, tvVersion: ready.tvVersion, features: ready.features ?? [],
    modes: ready.modes, unavailable: ready.unavailable, address, keyPair, spki,
    browserId: hex(sha256(spki)), origin, pairedAt: Date.now(),
    certificates: readyCertificates(tvIdentity, ready.certificates),
  };
  if (!tv.certificates) {
    link.close();
    throw new LinkError("The TV sent no connection certificates. Check that the TV's clock is set, then pair again.");
  }
  await saveTV(tv);
  return tv;
}

// ---- Signing in --------------------------------------------------------------------

// The TV signs first, over a transcript that covers the pinned hashes, so a
// connection that reached anything but the TV fails here. Returns the saved
// TV, updated with the address used and fresh certificate records.
export async function signIn(link, tv, origin, address) {
  const nonce = crypto.getRandomValues(new Uint8Array(32));
  link.send({ op: "hello", browser: tv.browserId, nonce: b64u(nonce), pins: link.pins.map(b64u) });
  const challenge = await expect(link, "challenge");
  const identity = fromB64u(challenge.tv);
  if (!equal(identity, tv.tvIdentity)) {
    link.close();
    throw new LinkError("This is a different TV, or woscap was reinstalled on it.", { otherTV: true });
  }
  const h = sha256.create();
  for (const part of [utf8(AUTH), utf8(origin), identity, pinList(link.pins), tv.spki, nonce, fromB64u(challenge.nonce)]) {
    h.update(field(part));
  }
  const transcript = h.digest();
  if (!ed25519.verify(fromB64u(challenge.signature), concat(utf8(AUTH + "/tv"), transcript), identity)) {
    link.close();
    throw new LinkError("The TV's signature is wrong. The connection may have been intercepted.");
  }
  const signature = new Uint8Array(await crypto.subtle.sign({ name: "ECDSA", hash: "SHA-256" },
    tv.keyPair.privateKey, concat(utf8(AUTH + "/browser"), transcript)));
  link.send({ op: "auth", signature: b64u(signature) });
  const ready = await expect(link, "ready");
  const certificates = readyCertificates(identity, ready.certificates);
  const updated = { ...tv, address, tvName: ready.tvName ?? tv.tvName,
    tvVersion: ready.tvVersion, features: ready.features ?? [],
    modes: ready.modes, unavailable: ready.unavailable,
    certificates: certificates ?? tv.certificates };
  await saveTV(updated);
  return updated;
}

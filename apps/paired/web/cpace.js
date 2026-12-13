// CPace, cipher suite CPACE-RISTRETTO255-SHA512 of draft-irtf-cfrg-cpace-21,
// initiator side only. It matches github.com/mendsec/cpace, which the TV
// runs as the responder, byte for byte: the same message tags, LEB128
// length prefixes and key-confirmation tags. cpace.test.mjs checks it
// against the draft's test vectors.
//
// The group arithmetic and hashes are noble's (vendor/noble.js); nothing
// here does arithmetic of its own.

import { ristretto255, ristretto255_hasher, sha512, hmac } from "./vendor/noble.js";

const Point = ristretto255.Point;
const utf8 = (text) => new TextEncoder().encode(text);
const DSI = utf8("CPaceRistretto255");
const HASH_BLOCK = 128;
const GROUP_BYTES = 32;
const MAC_BYTES = 64;
const MAX_FIELD = 1 << 16;
const TAG_START = 0x01, TAG_REPLY = 0x02, TAG_CONFIRM = 0x03;

export function concat(...parts) {
  const out = new Uint8Array(parts.reduce((sum, part) => sum + part.length, 0));
  let at = 0;
  for (const part of parts) { out.set(part, at); at += part.length; }
  return out;
}

export function prependLen(bytes) {
  const length = [];
  let n = bytes.length;
  for (;;) {
    const b = n & 0x7f;
    n >>>= 7;
    if (n === 0) { length.push(b); break; }
    length.push(b | 0x80);
  }
  return concat(Uint8Array.from(length), bytes);
}

export const lvCat = (...args) => concat(...args.map(prependLen));

export function generatorString(prs, ci, sid) {
  const zpad = Math.max(0, HASH_BLOCK - 1 - prependLen(prs).length - prependLen(DSI).length);
  return lvCat(DSI, prs, new Uint8Array(zpad), ci, sid);
}

export function calculateGenerator(prs, ci, sid) {
  return ristretto255_hasher.deriveToCurve(sha512(generatorString(prs, ci, sid)));
}

// Random bytes with the bits above 252 cleared, read little-endian: always
// below the group order.
export function scalarFromBytes(bytes) {
  const b = Uint8Array.from(bytes);
  b[31] &= 0x0f;
  let n = 0n;
  for (let i = 31; i >= 0; i--) n = (n << 8n) | BigInt(b[i]);
  return n;
}

function sampleScalar() {
  for (;;) {
    const n = scalarFromBytes(crypto.getRandomValues(new Uint8Array(32)));
    if (n !== 0n) return n;
  }
}

export const scalarMult = (y, g) => g.multiply(y).toBytes();

// y times the element x encodes, or null for an invalid encoding or the
// identity: the draft says to abort on either.
export function scalarMultVfy(y, x) {
  let point;
  try { point = Point.fromBytes(x); } catch { return null; }
  if (point.is0()) return null;
  const k = point.multiply(y);
  return k.is0() ? null : k.toBytes();
}

export function isk(sid, k, ya, ada, yb, adb) {
  return sha512(concat(lvCat(concat(DSI, utf8("_ISK")), sid, k), lvCat(ya, ada), lvCat(yb, adb)));
}

const macKey = (sid, key) => sha512(concat(utf8("CPaceMac"), sid, key));
const tag = (mk, y, ad) => hmac(sha512, mk, lvCat(y, ad));

function equal(a, b) {
  if (a.length !== b.length) return false;
  let diff = 0;
  for (let i = 0; i < a.length; i++) diff |= a[i] ^ b[i];
  return diff === 0;
}

// A message: its tag, then exactly n length-prefixed fields.
function parse(message, want, n) {
  if (message.length === 0 || message[0] !== want) return null;
  const fields = [];
  let at = 1;
  while (at < message.length) {
    if (fields.length === n) return null;
    let length = 0, used = 0, ended = false;
    for (; used < 3 && at + used < message.length; used++) {
      length |= (message[at + used] & 0x7f) << (7 * used);
      if ((message[at + used] & 0x80) === 0) { used++; ended = true; break; }
    }
    if (!ended || length > MAX_FIELD || length > message.length - at - used) return null;
    fields.push(message.subarray(at + used, at + used + length));
    at += used + length;
  }
  return fields.length === n ? fields : null;
}

// One exchange. prs, ci, sid and ad are byte arrays; the scalar is for
// tests only.
export class Initiator {
  constructor({ prs, ci, sid, ad }, scalar = sampleScalar()) {
    if (!prs?.length) throw new Error("cpace: no password");
    if (ad.length > MAX_FIELD) throw new Error("cpace: associated data too long");
    this.sid = sid;
    this.ad = ad;
    this.y = scalar;
    this.ya = scalarMult(scalar, calculateGenerator(prs, ci, sid));
    this.done = false;
  }

  // The first message, for the responder.
  start() {
    return concat(Uint8Array.of(TAG_START), lvCat(this.ya, this.ad));
  }

  // Checks the responder's reply. It returns the confirmation to send and
  // the responder's associated data, or throws if the responder does not
  // hold the same password.
  finish(reply) {
    if (this.done) throw new Error("cpace: malformed message");
    this.done = true;
    const fields = parse(reply, TAG_REPLY, 3);
    if (!fields || fields[0].length !== GROUP_BYTES || fields[2].length !== MAC_BYTES) {
      throw new Error("cpace: malformed message");
    }
    const [yb, adb, tb] = fields;
    const k = scalarMultVfy(this.y, yb);
    if (!k) throw new AuthFailed();
    const key = isk(this.sid, k, this.ya, this.ad, yb, adb);
    const mk = macKey(this.sid, key);
    if (!equal(tb, tag(mk, yb, adb))) throw new AuthFailed();
    const confirm = concat(Uint8Array.of(TAG_CONFIRM), lvCat(tag(mk, this.ya, this.ad)));
    return { confirm, isk: key, peerAD: Uint8Array.from(adb) };
  }
}

export class AuthFailed extends Error {
  constructor() { super("cpace: the other party does not hold the same password"); }
}

// Checks web/cpace.js against draft-irtf-cfrg-cpace-21 appendix B.3, the
// same vectors github.com/mendsec/cpace tests against. Run with
// `node --test apps/player/webtest/`.

import { test } from "node:test";
import assert from "node:assert/strict";
import {
  prependLen, lvCat, generatorString, calculateGenerator, scalarMult, scalarMultVfy,
  scalarFromBytes, isk, concat, Initiator,
} from "../web/cpace.js";
import { sha512, hmac } from "../web/vendor/noble.js";

const hex = (s) => Uint8Array.from(s.replace(/\s+/g, "").match(/../g) ?? [], (b) => parseInt(b, 16));
const toHex = (b) => Buffer.from(b).toString("hex");
const utf8 = (s) => new TextEncoder().encode(s);
const scalar = (s) => {
  const b = hex(s);
  let n = 0n;
  for (let i = 31; i >= 0; i--) n = (n << 8n) | BigInt(b[i]);
  return n;
};
const countUp = (n) => Uint8Array.from({ length: n }, (_, i) => i);

test("prepend_len and lv_cat (A.1.2, A.1.4)", () => {
  assert.equal(toHex(prependLen(new Uint8Array())), "00");
  assert.equal(toHex(prependLen(utf8("1234"))), "0431323334");
  assert.equal(toHex(prependLen(countUp(127))), "7f" + toHex(countUp(127)));
  assert.equal(toHex(prependLen(countUp(128))), "8001" + toHex(countUp(128)));
  assert.equal(toHex(lvCat(utf8("1234"), utf8("5"), new Uint8Array(), utf8("678"))), "043132333401350003363738");
});

const PRS = utf8("Password");
const CI = utf8("\x0bA_initiator\x0bB_responder");
const ADa = utf8("ADa"), ADb = utf8("ADb");
const SID = hex("7e4b4791d6a8ef019b936c79fb7f2c57");
const ya = scalar("da3d23700a9e5699258aef94dc060dfda5ebb61f02a5ea77fad53f4ff0976d08");
const yb = scalar("d2316b454718c35362d83d69df6320f38578ed5984651435e2949762d900b80d");

test("CPace ristretto255 vectors (B.3.1 to B.3.5)", () => {
  const gs = generatorString(PRS, CI, SID);
  assert.equal(toHex(gs), toHex(hex(`11435061636552697374726574746f3235350850617373776f726464
    00000000000000000000000000000000000000000000000000000000
    00000000000000000000000000000000000000000000000000000000
    00000000000000000000000000000000000000000000000000000000
    00000000000000000000000000000000180b415f696e69746961746f
    720b425f726573706f6e646572107e4b4791d6a8ef019b936c79fb7f
    2c57`)));
  assert.equal(toHex(sha512(gs)), toHex(hex(`da6d3ddc8802fca9058755ffd3ebde08a9c2c74945901a258482a288
    b6663af06bf645c93cd1c51512307199c80e84908916d983b34af772
    05f90851a657ee27`)));
  const g = calculateGenerator(PRS, CI, SID);
  assert.equal(toHex(g.toBytes()), "222b6b195fe84b1652badb6f6a3ae3d24341e7306967f0b8115b40d5698c7e56");
  const Ya = scalarMult(ya, g), Yb = scalarMult(yb, g);
  assert.equal(toHex(Ya), "d6bac480f2c386c394efc7c47adb9925dcd2630b64f240c50f8d0eec482b9157");
  assert.equal(toHex(Yb), "3ea7e0b19560d7c0b0f5734f63b955286dfa8232b5ebe63324e2d9e7433f7258");
  const K = "80b69a8a76457ab6a4d7f887a4bf6b55a2f80ac19c333f917a05fc9887c8b40f";
  assert.equal(toHex(scalarMultVfy(ya, Yb)), K);
  assert.equal(toHex(scalarMultVfy(yb, Ya)), K);
  assert.equal(toHex(isk(SID, hex(K), Ya, ADa, Yb, ADb)), toHex(hex(`b69effbf61b51d56401c0f65601abe428de8206feaaf0e32198896dc
    ae7b35cd2b38950a39dfd5d4a79164614c2984f7daa460b588c1e80c
    3fa2068af7900447`)));
});

test("scalar_mult_vfy (B.3.10, B.3.11)", () => {
  const s = scalar("7cd0e075fa7955ba52c02759a6c90dbbfc10e6d40aea8d283e407d88cf538a05");
  assert.equal(toHex(scalarMultVfy(s, hex("2c3c6b8c4f3800e7aef6864025b4ed79bd599117e427c41bd47d93d654b4a51c"))),
    "7c13645fe790a468f62c39beb7388e541d8405d1ade69d1778c5fe3e7f6b600e");
  assert.equal(scalarMultVfy(s, hex("2b3c6b8c4f3800e7aef6864025b4ed79bd599117e427c41bd47d93d654b4a51c")), null);
  assert.equal(scalarMultVfy(s, new Uint8Array(32)), null);
});

test("sampled scalars stay below 2^252", () => {
  assert.equal(scalarFromBytes(new Uint8Array(32).fill(0xff)), (1n << 252n) - 1n);
});

// A responder written from the draft, to check the initiator's messages
// end to end. The real responder is the Go library on the TV; the browser
// test in docs/browser-pairing.md pairs against it.
test("initiator against a draft responder", () => {
  const ad = utf8("browser");
  const initiator = new Initiator({ prs: PRS, ci: CI, sid: SID, ad }, ya);
  const start = initiator.start();
  assert.equal(start[0], 1);
  const g = calculateGenerator(PRS, CI, SID);
  const Yb = scalarMult(yb, g);
  const k = scalarMultVfy(yb, initiator.ya);
  const key = isk(SID, k, initiator.ya, ad, Yb, ADb);
  const mk = sha512(concat(utf8("CPaceMac"), SID, key));
  const tb = hmac(sha512, mk, lvCat(Yb, ADb));
  const reply = concat(Uint8Array.of(2), lvCat(Yb, ADb, tb));
  const result = initiator.finish(reply);
  assert.equal(toHex(result.isk), toHex(key));
  assert.equal(toHex(result.peerAD), toHex(ADb));
  assert.equal(toHex(result.confirm), toHex(concat(Uint8Array.of(3), lvCat(hmac(sha512, mk, lvCat(initiator.ya, ad))))));

  const wrong = new Initiator({ prs: utf8("Passw0rd"), ci: CI, sid: SID, ad }, ya);
  wrong.start();
  assert.throws(() => wrong.finish(reply), /same password/);
});


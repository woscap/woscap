// Checks the page's handling of the TV's signed certificate records
// (web/tvlink.js) against records the Go side made. Run by
// TestBrowserVerifiesTransportRecords in transport_page_test.go:
//
//   node tvlink_records.mjs records.json
//
// records.json holds { tv, now, records }: the TV's identity, the time to
// check at (seconds), and the records the TV sends in its "ready" event.

import { readFileSync } from "node:fs";
import { verifiedCertificates, readyCertificates, savedPins, fromB64u, b64u, LinkError } from "../../../player/web/tvlink.js";

const fixture = JSON.parse(readFileSync(process.argv[2], "utf8"));
const tv = fromB64u(fixture.tv);
const { now, records } = fixture;
const failures = [];
const check = (ok, what) => { if (!ok) failures.push(what); };
const flip = (text) => {
  const bytes = fromB64u(text);
  bytes[0] ^= 1;
  return b64u(bytes);
};

// Every record the TV signed verifies, with its hash and times intact.
const verified = verifiedCertificates(tv, records, now);
check(verified.length === records.length, `verified ${verified.length} of ${records.length} records`);
for (const [i, record] of records.entries()) {
  const got = verified[i];
  check(got && b64u(got.hash) === record.hash && got.notBefore === record.notBefore && got.notAfter === record.notAfter,
    `record ${i} came back changed`);
}

// The pins a later sign-in uses are the saved records still valid.
const pins = savedPins({ certificates: verified }, now).map(b64u);
check(pins.length === records.length, `${pins.length} pins from ${records.length} records`);
const last = Math.max(...records.map((r) => r.notAfter));
check(savedPins({ certificates: verified }, last).length === 0, "pins kept past every record's end");

// Any change to a record, or another TV's identity, is refused.
const changed = {
  hash: { ...records[0], hash: flip(records[0].hash) },
  notBefore: { ...records[0], notBefore: records[0].notBefore - 1 },
  notAfter: { ...records[0], notAfter: records[0].notAfter + 1 },
  signature: { ...records[0], signature: flip(records[0].signature) },
};
for (const [field, record] of Object.entries(changed)) {
  check(verifiedCertificates(tv, [record], now).length === 0, `a record with a changed ${field} verified`);
}
check(verifiedCertificates(fromB64u(flip(fixture.tv)), records, now).length === 0, "records verified under another identity");
check(verifiedCertificates(tv, records, last).length === 0, "expired records verified");

// A "ready" event whose records all fail is an error, not an empty pairing.
check(readyCertificates(tv, [], now) === null, "no records should give null");
try {
  check(readyCertificates(tv, records, now).length === records.length, "readyCertificates dropped records");
} catch (error) {
  check(false, `readyCertificates refused the TV's records: ${error.message}`);
}
let threw = null;
try {
  readyCertificates(tv, Object.values(changed), now);
} catch (error) {
  threw = error;
}
check(threw instanceof LinkError, "records that all fail did not raise a LinkError");

if (failures.length) {
  for (const failure of failures) console.error(`FAIL: ${failure}`);
  process.exit(1);
}
console.log(`ok: ${records.length} records`);

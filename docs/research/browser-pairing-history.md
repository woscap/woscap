# Browser pairing design decisions

Historical record from the 2026-12-13 review. Deployment and support statements refer to that period.

## Decisions

Rejected alternatives, so later sessions need not reopen them:

- **Serve the player from the TV.** A plain-HTTP page is not a secure
  context (no WebCodecs, no Web Crypto keys), and HTTPS with a self-signed
  certificate shows the browser's warning.
- **A link with a secret, or certificates embedded in the site.** The link
  travels over plain HTTP, and shared certificates have no binding to the
  TV, so the page would need its own encryption layer. CPace over words on
  the TV's screen gives the binding without one.
- **QR code and an approval code on both screens** (the earlier proposal).
  Needed a camera or a typed link, and a second confirmation step on the TV.
- **WebRTC.** Needs signalling, SCTP with its own congestion control, and
  pion on the TV. WebTransport carries the existing framing unchanged.
- **Port 80 or 443, and mDNS names.** Privileged ports, a TLS warning on
  443, and mDNS support varies by router and client.

## Open decisions

1. **Release origin and hosting.** The release origin is `https://woscap.github.io`. The page needs COOP and COEP for
   `SharedArrayBuffer`, and a strict CSP. GitHub Pages cannot set headers,
   but a service worker can (the coi-serviceworker approach), with a
   `<meta>` CSP. Limits: no service workers in Firefox private windows, and
   a hard reload bypasses the worker until the next reload; the page must
   then reload once or explain, not loop. A host with real headers avoids
   both. A `USER.github.io` origin is shared by every Pages project of that
   account, so use a custom domain or a dedicated account. Changing the
   origin later means pairing every browser again.
2. **Chrome's local network access permission.** Chrome 142 and later may
   ask before a public origin connects to a private address. Test it with
   WebTransport from the release origin and word the help text for it. The
   same permission would let an HTTPS page `fetch` the plain-HTTP redirect
   directly, a possible later shortcut for Chrome only.
3. **TV name.** "woscap" plus the identity's fingerprint prefix, as now,
   or the webOS device name.

## Security review checklist

- Each signature has its own label, so none can be reused in another
  context.
- The CPace channel identifier covers the origin and the pinned hashes, and
  the sign-in transcript covers the origin, the TV identity, the pins, the
  browser key and fresh nonces from both sides.
- The words never leave the TV's screen and are never logged; the redirect
  carries no secret.
- Pairing needs the remote on the TV, is limited in time and attempts, and
  closes after the first success.
- No op other than `pair`, `hello`, `auth` and `media` runs before sign-in.
- Every pinned hash is checked against the TV's own schedule. A certificate
  never lasts more than 14 days.
- The media ticket is single use and bound to the paired origin.
- Native pairing and its guarantees are unchanged.

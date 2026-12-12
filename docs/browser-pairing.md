# Browser pairing and direct connection: specification

Status: proposed, not implemented. It needs a security review before the TV
accepts controls from a browser. This file is the brief for the implementing
session. [browser-client.md](browser-client.md) has the product proposal and
the results from the PC-bridge prototype.

## Goal

A browser pairs with the TV once and then streams from it directly. It needs
no helper on the PC, no account and no certificate installation. After
pairing, the browser has the same rights as a natively paired computer:
playback, the remote, the pointer, inputs and the panel. Pairing needs
someone at the TV with the remote. The TV owner can revoke a browser at any
time.

The PC bridge (`tv-stream-connect browser`) stays as the development path.
Its link token keeps working for that mode only.

## Why it differs from native pairing

Native pairing (`apps/paired/server.go`, `pair`) runs CPace over a mutually
authenticated TLS connection. It binds the exchange to the TLS exporter and
the user types three words on the computer. Page scripts have neither a TLS
exporter nor client certificates in WebTransport. Instead, the browser:

- authenticates the TV's transport by pinning its certificate hash through
  `serverCertificateHashes`, with the hash taken from the TV's own screen
  (QR code or pasted link);
- authenticates itself with a non-exportable Web Crypto key, approved once
  on the TV and proven with a signature on every connection.

Once the server certificate is pinned, the connection is encrypted and
authenticated to the TV. Another host on the LAN cannot read the invitation
or impersonate the TV. A password-authenticated exchange (PAKE) would add
nothing over a secret sent inside that channel, so this design uses none.
The risk that remains is a leaked invitation: the QR code photographed, or a
link copied. Approval on the TV with a matching code on both screens covers
that.

## Threat model

| Attacker | Must not be able to |
| --- | --- |
| Another host on the LAN, passive or active | Pair, authenticate, read or inject media or controls, or replay an old exchange. |
| Someone who saw or copied an invitation | Pair without the person at the TV approving a code that differs from the real browser's. |
| Another website in the same browser | Use the paired key (storage is scoped to an origin) or connect at all (the TV checks the origin). |
| A former browser after revocation | Authenticate again. |
| A stolen IndexedDB copy | Sign: the private key is non-exportable. A fully compromised browser profile is out of scope. |

Trusted: the TV, its screen as a display channel, and the origin that serves
the player. The player's origin can change the code that holds the key, so
use a dedicated origin with a strict CSP and no third-party scripts.

## Parts and keys

| Item | Where | Notes |
| --- | --- | --- |
| TV identity | `identity.json` (existing) | Ed25519, long-term, the same key native pairing pins. |
| Transport certificate | new `transport.json` in the state directory | ECDSA P-256, self-signed, valid 13 days (browsers accept at most 14). A new certificate is made after 6 days, so two always overlap. Only the transport key rotates, never the identity. |
| Certificate record | sent to browsers | `{hash, notBefore, notAfter, signature}`. The signature is the TV identity's Ed25519 signature over `tv-stream/transport-cert/1` + hash + notBefore + notAfter (encoding below). |
| Browser key | the browser's IndexedDB | ECDSA P-256 from `crypto.subtle.generateKey(..., extractable=false)`. The `CryptoKey` object is stored directly; IndexedDB can clone it. |
| Approved browsers | new `browsers.json` on the TV | Keyed by `hex(SHA-256(SPKI))`: `{name, origin, key (SPKI), added, lastSeen}`. Kept apart from `peers.json`, so native pairing is unchanged. |
| Invitation | controller memory only | 32 random bytes, single use, valid 2 minutes. The TV stores only SHA-256 of it. A new invitation replaces the old one. |

Browser support to check before building:
- `serverCertificateHashes` works in Chrome and Firefox. The bridge already
  uses it.
- Ed25519 verification in Web Crypto is in Firefox 129+, Safari 17+ and
  recent Chrome. If a target lacks it, vendor a reviewed verifier such as
  noble-ed25519 (MIT) rather than weakening the design.
- ECDSA P-256 signing works everywhere. Web Crypto returns signatures as
  IEEE P1363 (`r‖s`, 64 bytes). Go must split it into `r` and `s` and call
  `ecdsa.Verify` on `SHA-256(message)`. `ecdsa.VerifyASN1` would reject it.

## Endpoints on the TV

- **Control:** the controller (`tvcontrol`) gets an HTTP/3 WebTransport
  listener on UDP 45821, path `/tv`, served with the current transport
  certificate.
  - `CheckOrigin` accepts only an approved player origin (list below). For
    an authenticated session, it also requires the origin stored with that
    browser.
  - Unauthenticated sessions reuse the native limits: a 3 s deadline to
    finish authentication, and per-address slots.
- **Media:** the worker serves WebTransport on its own UDP port, path
  `/media`, using the same transport certificate. The controller passes
  the certificate and key to the worker the way it passes other start
  parameters. Use a file in the private state directory, never the command
  line.
  - The controller issues a single-use 32-byte media ticket in the `start`
    reply. The worker accepts the first session with that ticket from the
    same origin, then refuses all others.
  - This avoids relaying media through the controller, which would double
    per-packet crypto on the B5's CPU.
  - Measure worker CPU against the native QUIC path, as in
    [transport.md](research/transport.md).
- **Datagrams:** WebTransport datagrams carry the existing media framing
  unchanged: tracks 0–3, the outer fragment header and the inner video
  header, including `gpuSlices`.
  - Size fragments to the session's maximum datagram size, which is
    smaller than the raw QUIC limit (quarter-stream-ID prefix).
  - Loss feedback comes back as `[2, seq BE32]`, as now.
- **Build:** WebTransport enters the TV binaries. Keep the patched quic-go
  (`third_party/quic-go`, `DisableCongestionControl`). Check binary size,
  and give the worker the same `quicConfig()`.

Approved player origins:
- the release origin (to be chosen; see Open decisions);
- for development, `http://127.0.0.1:PORT` and `http://localhost:PORT`,
  which browsers treat as secure contexts.

Store the list in the state directory and set it through `manage.sh`. Show
it on the TV's browser screen.

## Encoding

Both sides must produce identical bytes. Put these test vectors in Go tests
and a small JS test.

- `b64u` is unpadded base64url.
- `field(x)` is a 4-byte big-endian length followed by the bytes of `x`.
- Strings are UTF-8. Times are Unix seconds as 8-byte big-endian integers.
- `H` is SHA-256.
- `certHash` is `H(DER of the transport certificate)`, as in
  `serverCertificateHashes`.
- `browserKey` is the browser's public key as SPKI DER
  (`exportKey("spki")`).
- `browserId` is `hex(H(browserKey))`.

## Invitation (TV to browser, out of band)

The TV shows a QR code of a link to the player:

```text
https://PLAYER_ORIGIN/#v=1&a=192.168.1.166:45821&c=<b64u certHash>&e=<notAfter>&k=<b64u TV identity>&s=<b64u 32-byte secret>
```

- `a` is the TV's address and port. Use the address on the interface the
  user is on; `localAddresses()` already lists them.
- `c` and `e` are the current certificate hash and its expiry. `k` is the
  TV's Ed25519 identity.
- The page reads the fragment, removes it at once with
  `history.replaceState`, and keeps the secret in memory only. It never
  writes the secret to storage, logs or the event log.
- If the page already has this TV (same `k`), the link only refreshes the
  address and pin, and the secret is not used. The same QR code then serves
  both "pair" and "refresh connection".
- Camera-free desktops: the TV also shows the link as text, to type or
  paste from a phone that scanned it. For the lab, a natively paired
  computer can ask for an invitation with a new control op,
  `browser-invitation`, and print it. That still needs approval on the TV.

## Pairing exchange

The page opens WebTransport to `https://a/tv` with
`serverCertificateHashes: [c]` and `requireUnreliable: true`. All messages
are JSON lines on the first bidirectional stream, the same framing the
bridge uses now.

1. **Browser → TV**
   ```json
   {"op":"pair","invitation":"<b64u secret>","key":"<b64u SPKI>","name":"Firefox on Linux","nonce":"<b64u 32 bytes>"}
   ```
   - The TV checks `H(secret)` against the invitation, with expiry and a
     limit of 5 attempts. It consumes the invitation now, so a second use
     fails even if this pairing is rejected.
   - It checks the name: at most 40 characters, printable, and shown on the
     TV escaped.
   - The key must be P-256 SPKI.
2. **TV → Browser**
   ```json
   {"state":"pair-check","tv":"<b64u identity>","certificate":"<b64u certHash>","nonce":"<b64u 32 bytes>","signature":"<b64u Ed25519 over T>"}
   ```
   - The pairing transcript `T` is `H(field("tv-stream/browser-pair/1") ‖
     field(origin) ‖ field(tvIdentity) ‖ field(certHash) ‖
     field(H(secret)) ‖ field(browserKey) ‖ field(name) ‖
     field(browserNonce) ‖ field(tvNonce))`.
   - The TV signs `"tv-stream/browser-pair/1/tv" ‖ T`.
   - The browser checks that `tv` equals `k` from the invitation and
     `certificate` equals `c`, then verifies the signature.
3. **Browser → TV**
   ```json
   {"op":"pair-proof","signature":"<b64u ECDSA P1363 over \"tv-stream/browser-pair/1/browser\" ‖ T>"}
   ```
   - The TV verifies this with the offered key. This proves the key holder
     is on this connection.
4. **Both screens show the code.**
   - The code is `uint32_be(H("tv-stream/browser-code/1" ‖ T)[0:4]) mod
     1000000`, shown as six digits in two groups: `482 913`.
   - The TV shows: "Allow **Firefox on Linux** (from `ORIGIN`) to control
     this TV? Code **482 913**", with **Allow** and **Deny**, and Deny
     focused first.
   - The page shows: "Check that the TV shows **482 913**, then choose
     Allow on the TV."
   - Only one approval can be pending at a time. It times out after 60 s.
5. **TV → Browser**
   - On approval, the TV writes `browsers.json` (written atomically, like
     `writeState`) and sends `{"state":"paired"}`. The session is then
     authenticated.
   - Otherwise it sends `{"error":"Pairing was denied on the TV."}` or
     `{"error":"Pairing timed out."}` and closes.

The browser stores this record in IndexedDB:
- `tvIdentity` and a display name for the TV;
- `address`;
- the certificate records: `[{hash, notAfter}]`;
- `origin` and `pairedAt`;
- the `CryptoKey` pair.

## Reconnect authentication

1. The page connects with `serverCertificateHashes` set to every stored
   record that hasn't expired: current and next.
2. **Browser → TV**
   ```json
   {"op":"hello","browser":"<browserId>","nonce":"<b64u 32 bytes>"}
   ```
3. **TV → Browser**
   ```json
   {"state":"challenge","tv":"<b64u identity>","certificate":"<b64u certHash served>","nonce":"<b64u 32 bytes>","signature":"<b64u Ed25519 over \"tv-stream/browser-auth/1/tv\" ‖ R>","certificates":[{"hash":"…","notBefore":0,"notAfter":0,"signature":"…"}]}
   ```
   - The auth transcript `R` is `H(field("tv-stream/browser-auth/1") ‖
     field(origin) ‖ field(tvIdentity) ‖ field(certHash) ‖
     field(browserKey) ‖ field(browserNonce) ‖ field(tvNonce))`.
   - The TV states which certificate it served, because the page cannot
     see it. The browser checks that `tv` equals the stored identity, that
     `certificate` is one of its pins, and both signatures.
   - The browser then replaces its stored certificate records with the
     signed list, keeping at most two.
   - If the TV doesn't know the browser, it answers
     `{"error":"This browser is not paired with the TV.","unpaired":true}`
     instead. The page then offers to pair again.
4. **Browser → TV**
   ```json
   {"op":"auth","signature":"<b64u ECDSA P1363 over \"tv-stream/browser-auth/1/browser\" ‖ R>"}
   ```
   - The TV verifies with the stored key, checks that the origin equals the
     stored origin, and updates `lastSeen`.
   - It answers `{"state":"ready"}`, or an error and closes.

After `ready`, the session takes the ops the bridge has now: `start`,
`stop`, `button`, `pointer`, `hdmi-status`, `set-hdmi` and `panel`, with the
same events. The `start` reply adds `{"media":{"port":N,"ticket":"<b64u>"}}`.
The page opens a second WebTransport session to `https://host:N/media`
with the same certificate hashes, then sends `{"op":"media","ticket":…}`
on its first stream.

Move the op handling, the pointer queue and the event types out of
`browser_bridge.go` into a file that both the bridge and the TV endpoint
build. Then one tested implementation serves both.

## Certificate rotation and changes

| Situation | Behaviour |
| --- | --- |
| Normal use | Every authenticated session refreshes the signed certificate list. The TV makes the next certificate 6 days into a 13-day validity. |
| Browser away less than 13 days | One of its pins still matches. It connects and receives new records. |
| Browser away longer, or the TV's address changed | The connection fails. The page shows **Refresh connection** and asks for the TV's QR code or link. The page checks that the link's `k` equals the stored identity, then updates the address and pins without pairing again. |
| TV identity changed (reinstall) | The link's `k` differs. The page treats it as a new TV and requires pairing. It never silently replaces a trusted identity. |
| Browser site data cleared | The key is gone. Pair again. Forget the old entry on the TV. |

## Revocation

- **On the TV:** the browser screen lists approved browsers with name,
  origin, added and last seen, each with **Forget**.
  - Forget removes the entry and closes that browser's sessions at once.
  - It also stops a stream that browser owns, as native `forget` does with
    `workerOwner`.
- **In the page:** **Forget this TV** sends `{"op":"unpair"}` while
  authenticated, then deletes the IndexedDB record.
- **Ownership:** use `browser:<browserId>` as the owner string. Then
  `stopRunningStream` and the one-stream rule treat browsers and computers
  the same way.

## TV app changes

`apps/tv/webos-app/index.html` and `manage.sh`, through the existing
PalmServiceBridge → `manage.sh` → `tvcontrol local` path:

- **Pair a browser:** `manage.sh browser-invite` runs `local
  browser-invite`, which returns `{link, svg}`.
  - Render the QR code in Go and return SVG. `rsc.io/qr` (BSD-3) is small.
  - The screen shows the QR code, the link as text, and a 2-minute
    countdown.
- **Approval:** while the screen is open, poll `local browser-pending`
  every second. Show the prompt with the code; `local browser-approve` or
  `browser-deny` answers it.
  - The person scanning is at the TV, so the app is in front. If the user
    leaves the app, any pending approval is denied.
- **Browsers list:** `local browsers` and `local browser-forget ID`, next
  to the existing list of computers.
- **Origins:** `local browser-origins` shows the approved player origins.
  Edit them by `manage.sh` only, for now.

## Page changes (`apps/paired/web/`)

- **Startup:** read the invitation fragment (pair or refresh), or load the
  saved TVs from IndexedDB. Keep the bridge's `#h=…&t=…` mode for
  development.
- **Pairing screen:** show "Connecting", then the code and "Choose Allow on
  the TV", then the result. Errors use the TV's wording.
- **TV menu:** the saved TV appears in the header. Add **Refresh
  connection** and **Forget this TV**.
- **Media:** a second WebTransport session per stream. The worker,
  reassembly and renderer stay as they are.
- **Event log:** add pairing and authentication steps, but never secrets,
  nonces or signatures.

## Tests

- **Go unit tests:**
  - transcripts and the code against fixed vectors shared with a JS test;
  - P1363 verification, and rejection of malformed SPKI and signatures;
  - invitation expiry, single use and the attempt limit;
  - approval timeout, and denial;
  - replay of an old `auth` signature with a new TV nonce (must fail);
  - a wrong origin;
  - a revoked key, and forget closing live sessions;
  - certificate records signed by another identity.
- **Fuzz:** the JSON parsers for each op. `fuzz_security_test.go` has the
  pattern.
- **Browsers:** pair, reconnect, rotation (fake clock or short validity in
  a test build), refresh connection, and forget, in Firefox and Chrome.
  The headless Chrome harness from the prototype works with
  `--enable-gpu`. Add Firefox.
- **On the TV, through `tools/dev/tv.sh`:**
  - streaming with WebTransport media in the worker, against native QUIC,
    with motion: worker CPU, capture-to-sent, losses;
  - install, reboot and revoke.

## Open decisions

1. **Player origin and hosting.** The page needs COOP and COEP headers for
   `SharedArrayBuffer`, and a strict CSP.
   - GitHub Pages cannot set headers, but a service worker can add them
     (the coi-serviceworker approach): the first visit registers it and
     reloads once, and from then on the worker adds
     `Cross-Origin-Opener-Policy: same-origin` and
     `Cross-Origin-Embedder-Policy: require-corp` to every response. The
     page loads nothing cross-origin, so `require-corp` is enough and also
     works in Safari. The service worker must also cover the worker script,
     the AudioWorklet module and the `fsr/` files. The CSP goes in a
     `<meta http-equiv>` tag. Limits: there are no service workers in
     Firefox private windows, and a hard reload (Shift+F5) bypasses the
     worker until the next reload. The page must then reload once, or say
     why it cannot play; it must not loop. A host with real headers
     (Cloudflare Pages, Netlify) avoids both limits.
   - A `USER.github.io` origin is shared by every Pages project of that
     account, so all of them could use the paired key. Use a custom domain,
     or a dedicated account.
   - The domain becomes the approved release origin. Changing it later
     means pairing every browser again.
   - Until then, use the localhost origins.
2. **Chrome's local network access prompt.** A public origin connecting to
   a private address may make Chrome ask the user for permission. Test it
   with WebTransport, and word the page's help text for it.
3. **TV name.** Choose between the webOS device name (luna) and "TV Stream"
   plus the fingerprint prefix, as native discovery uses.
4. **Whether a natively paired computer may pre-approve a browser.** The
   default is no: the TV always asks. That keeps a single rule for the
   review.

## Security review checklist

Ask a reviewer to confirm:

- Each signature has its own label, so no signature can be reused in
  another context.
- Both transcripts include the origin, the TV identity, the served
  certificate hash, the browser key and fresh nonces from both sides.
- The invitation is consumed before approval and is never logged.
- Approval needs the remote on the TV, and Deny is the default.
- No op other than `pair`, `hello`, `auth` and `media` runs before
  authentication.
- The certificate never lasts longer than 14 days, and its key never leaves
  the state directory.
- The media ticket is single use and bound to the same origin.
- Native pairing and its guarantees are unchanged.

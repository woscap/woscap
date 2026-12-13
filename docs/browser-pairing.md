# Browser pairing and direct connection

Status: built and tested locally and in Beanjar (2026-12-12), not yet on the
B5. It needs a security review before a release. The design replaced an
earlier proposal that used a QR code and a six-digit approval code; the
reasons are under [Decisions](#decisions).
[browser-client.md](browser-client.md) has the product proposal and the
results from the PC-bridge prototype.

## Goal

A browser pairs with the TV once and then streams from it directly. It needs
no helper on the PC, no account and no certificate installation. After
pairing, the browser has the same rights as a natively paired computer:
playback, the remote, the pointer, inputs and the panel. Pairing needs
someone at the TV with the remote. The TV owner can revoke a browser at any
time.

The PC bridge (`woscap browser`) stays as the development path.
Its link token keeps working for that mode only.

## What the user does

1. Open the player page (the release site, or its installed PWA). If this
   browser has paired before, the page signs in to the saved TV and stops
   here. A sign-in also downloads the TV's certificate schedule for the next
   three months.
2. Otherwise the page says: open woscap on the TV and choose
   **Pair a device**.
3. The TV shows three words and a table of where to open it: per network,
   its own name (`http://tv-eth0.local`), its IP address and the network
   ("Built-in Ethernet (eth0)"). The user may open that address before
   choosing **Pair a device**: it waits, and continues by itself.
4. That address answers with a redirect to the player page. The redirect
   carries the TV's address and the hashes of the certificates the TV serves
   now. It carries no secret.
5. The page asks for the three words, pairs, and signs in.

Native and browser pairing share the same words and the same pairing window.
The first successful pairing of either kind closes the window.

## Why certificate pinning needs pairing

WebTransport accepts a self-signed server certificate only when the page
pins its SHA-256 hash (`serverCertificateHashes`), and only for certificates
valid at most 14 days. The redirect gives the page those hashes, but it
travels over plain HTTP, so another host on the LAN could substitute its own
address and hashes. Pairing closes that gap:

- CPace over the three words, with a channel identifier that covers the
  page's origin and the pinned hashes. A man in the middle that served other
  certificates computes a different CPace session and the words fail. The
  words never leave the TV's screen; an attacker gets one online guess per
  attempt, and the attempt limits cap that.
- During pairing, the TV gives the browser its long-term Ed25519 identity,
  authenticated by CPace, and the browser gives the TV a non-extractable
  Web Crypto key.
- Every later sign-in is a signature exchange over a transcript that covers
  the pinned hashes, so a connection that reached anything but the TV fails.

## Threat model

| Attacker | Must not be able to |
| --- | --- |
| Another host on the LAN, passive or active | Pair, sign in, read or inject media or controls, or replay an old exchange. Rewriting the plain-HTTP redirect gets at most one guess at the words per attempt. |
| Someone who saw the words | Pair after the window closes (two minutes, or the first pairing). |
| Another website in the same browser | Use the paired key (storage is scoped to an origin) or connect at all (the TV checks the origin). |
| A former browser after revocation | Sign in again. |
| A stolen IndexedDB copy | Sign: the private key is non-extractable. A fully compromised browser profile is out of scope. |

Trusted: the TV, its screen as a display channel, and the origin that serves
the player. The player's origin can change the code that holds the key, so
use a dedicated origin with a strict CSP and no third-party scripts.

## Ports

| Port | Protocol | Open | Purpose |
| --- | --- | --- | --- |
| 45820 | TCP | always | Native control (existing). |
| 45821 | UDP | always | Browser control: WebTransport, path `/tv`. |
| 80 | TCP | always | Plain-HTTP redirect to the player page; a waiting page while pairing is closed. |
| 45822 | TCP | when 80 cannot be bound | The same, for a controller that is not root (development). |
| 5353 | UDP | always | mDNS: the `_woscap._tcp` advert, and the host name `tv.local` and `tv-IFACE.local` (`mdnshost.go`). |
| 45823 | UDP | during a browser stream | Media: WebTransport in the worker, path `/media`. |
| 45830 | TCP | development only, on the PC | The bridge and `woscap player`. |

IANA lists 45679–45823 as unassigned. 45824 (dai-shell) and 45825
(qdb2service) are assigned, so stay below them. Nothing else on the B5
image in Beanjar listens near these ports, nor on TCP 80. The controller
runs as root, so it binds 80 and the address needs no port. The TV never
listens on 443, so a browser that tries HTTPS first falls back quickly.

### Host name

The controller answers mDNS host queries for `tv.local` and for one name per
Ethernet or Wi-Fi interface, `tv-eth0.local` and `tv-wlan0.local`. The
interface names always answer with that interface's IPv4 address. `tv.local`
answers with the Ethernet address when the asker is on Ethernet's subnet,
otherwise with the address of the interface the query arrived on. The B5 has
Ethernet and Wi-Fi up on one subnet (2026-12-12): it hears each query on
both, and without the preference answered with both addresses, so a browser
could pick Wi-Fi. Addresses are looked up per query, so a change needs
nothing. Interface names are claimed at start for interfaces that exist
then, with or without an address; an interface without one does not
answer. It shares UDP 5353 with webOS's avahi (which publishes
`LGwebOSTV-XXXX-1.local`, not ours) and with the service advert. At start it
probes each name and takes `tv-2.local`, `tv-3.local` (or `tv-eth0-2.local`)
... when another device answers for it, so two TVs on one network differ; the TV app
shows the name it got. It answers A and, with an NSEC record, says there is
no AAAA, so resolvers asking for both do not wait. Tested on 2026-12-12:
`avahi-resolve` and `getent hosts` (nss-mdns) on the Fedora PC against the
responder there, and one-shot queries inside Beanjar. Beanjar's NAT stops
multicast, so a PC resolving the TV's name is still to be tested on the B5.

## Keys and files

| Item | Where | Notes |
| --- | --- | --- |
| TV identity | `identity.json` (existing) | Ed25519, long-term, the same key native pairing pins. |
| Transport certificates | `transport.json` in the state directory | ECDSA P-256, self-signed, made ahead (schedule below). The keys never leave the state directory. |
| Certificate record | sent to browsers | `{hash, notBefore, notAfter, signature}`. The TV identity signs `"woscap/transport-cert/1" ‖ hash ‖ u64be(notBefore) ‖ u64be(notAfter)`. |
| Browser key | the browser's IndexedDB (`woscap` database) | ECDSA P-256 from `generateKey(..., extractable=false)`. IndexedDB stores the `CryptoKey` directly. |
| Paired browsers | `browsers.json` | Keyed by `hex(SHA-256(SPKI))`: `{name, origin, key, added, lastSeen}`. Kept apart from `peers.json`, so native pairing is unchanged. |
| Player origins | `browser-origins.json` | The origins allowed to connect. The default is `https://woscap.github.io`, then the development player `http://localhost:45830` and `http://127.0.0.1:45830`. The TV app's gear → **Advanced settings** → **Streaming client URL** puts either first (`manage.sh client-url site|local`); `woscap-control local STATE browser-origins '[...]'` sets any list. Only https, or http on localhost or 127.0.0.1, is accepted. |

### Certificate schedule

`transport.go` keeps certificates for the next 92 days:

- each is valid 13 days, and a new one starts every 12 days, so they
  overlap by a day;
- the TV serves the newest certificate that has been valid for at least an
  hour, so a browser whose clock runs a little behind still accepts it;
- an expired certificate is kept for one more day, then dropped;
- the schedule is only extended at its end, so records a browser already
  holds stay valid;
- the TV refuses to make certificates while its clock reads before 2026, and
  retries every minute after boot until the clock is set, then every six
  hours.

Every sign-in sends the browser the full signed list. A browser that signs
in at least once every three months never needs the redirect again. The
page pins every saved certificate that has not expired.

## Encoding

- `b64u` is unpadded base64url.
- `field(x)` is a 4-byte big-endian length followed by the bytes of `x`.
- `pinList` is the pinned hashes sorted and concatenated.
- `browserKey` is the browser's public key as SPKI DER, and `browserId` is
  `hex(SHA-256(browserKey))`.
- All messages are JSON lines on the session's first bidirectional stream.

## Redirect

The controller serves plain HTTP on TCP 80 (45822 when 80 cannot be bound).
While pairing is open, `GET /` answers `303` to:

```text
ORIGIN/#v=1&a=HOST:45821&c=HASH,HASH
```

- `ORIGIN` is the first allowed player origin. `?to=ORIGIN` picks another
  one from the allowed list, and nothing else.
- `HOST` is the host the browser used to reach the redirect, so forwarding
  and multi-homed TVs work. It must be an IP address or a plain host name.
  When it is a name such as `tv.local`, `HOST` is the TV address the
  connection reached instead, so WebTransport does not depend on the
  browser resolving `.local` names a second time.
- `c` lists the hashes of the certificates the TV may serve now.
- Responses have `Cache-Control: no-store`, `Referrer-Policy: no-referrer`
  and `Content-Security-Policy: default-src 'none'`.
- While pairing is closed, `GET /` answers `200` with a page that says to
  choose **Pair a device** on the TV, links the player for browsers that
  already paired, and reloads every two seconds (`<meta http-equiv=refresh>`;
  its CSP allows inline styles only). It carries no address or hash.

The page reads the fragment and removes it with `history.replaceState`.

## Pairing

The page opens WebTransport to `https://HOST:45821/tv`, pinning the
redirect's hashes. The TV checks the origin against the allowed list.

1. **Browser → TV**: `{"op":"pair","start":…,"sid":…,"pins":[…]}`
   - CPace, CPACE-RISTRETTO255-SHA512 from draft-irtf-cfrg-cpace. The browser
     is the initiator (`web/cpace.js`) and the TV the responder
     (`mendsec/cpace`, as in native pairing).
   - `PRS` is the three words, lower case, separated by single spaces.
   - `CI` is `"woscap/browser-pair/1\0" ‖ field(origin) ‖
     field(pinList)`. Native pairing binds to the TLS exporter instead.
   - `ADa` is `{"name":"Chrome on Linux","key":"<b64u SPKI>"}`, and `ADb` is
     the TV's identity. CPace authenticates both.
   - The TV checks that every pin is in its schedule, that the window is
     open, and the attempt limits: shared with native pairing, and per
     address.
2. **TV → Browser**: `{"state":"pair-reply","reply":…}`
3. **Browser → TV**: `{"op":"pair-confirm","confirm":…}`. Wrong words fail
   here on the TV, with "The words did not match", or earlier in the browser.
4. The TV stores the browser, closes the pairing window and the redirect,
   and continues as after a sign-in with `ready`.

The browser checks that `ready` names the identity CPace gave it, keeps the
certificate records that identity signed, and saves the TV.

## Sign-in

1. The page pins its saved hashes and connects.
2. **Browser → TV**: `{"op":"hello","browser":ID,"nonce":…,"pins":[…]}`
3. **TV → Browser**: `{"state":"challenge","tv":…,"nonce":…,"signature":…}`
   - `R = SHA-256(field("woscap/browser-auth/1") ‖ field(origin) ‖
     field(tvIdentity) ‖ field(pinList) ‖ field(browserKey) ‖
     field(browserNonce) ‖ field(tvNonce))`.
   - The TV signs `"woscap/browser-auth/1/tv" ‖ R` with Ed25519. The
     browser checks the identity and the signature before it signs
     anything.
   - An unknown browser gets `{"error":…,"unpaired":true}`; a browser paired
     from another origin is refused.
4. **Browser → TV**: `{"op":"auth","signature":…}`, ECDSA P-256 over
   `"woscap/browser-auth/1/browser" ‖ R`. Web Crypto returns IEEE P1363
   (`r‖s`); Go splits it and verifies.
5. **TV → Browser**: `{"state":"ready","tv":…,"tvName":…,"certificates":[…]}`

The page asks for the words again when the TV doesn't know it, or when the
saved TV's identity changed (reinstall). It shows the first-time steps when
it cannot reach the TV, for example after an address change.

## Controls and media

After `ready`, the session takes the bridge's ops (`start`, `stop`,
`button`, `pointer`, `hdmi-status`, `set-hdmi`, `panel`) and `unpair`, with
the bridge's events. They share `browser_shared.go`. The owner string is
`browser:ID`, so the one-stream rule and `stopRunningStream` treat browsers
like computers. Leaving the page stops a stream it owns.

`start` runs a worker with a single-use 32-byte media ticket, and the reply
names the media port. The worker serves WebTransport on UDP 45823 with the
current certificate, accepts the first session from the paired origin that
sends `{"op":"media","ticket":…}`, and refuses all others. Datagrams carry
the existing media framing. QUIC congestion control is off, as for native
media. If the stream fails, the worker writes `{"error":…}` on the stream
and waits up to a second for the page to close the session, because Chrome
reports a session closed by the server only as "Connection lost".

Session limits on UDP 45821: 32 sessions in all, 4 per address that have not
signed in yet, 3 s to start pairing or sign-in.

## Revocation

- **On the TV:** the app lists **Paired browsers** with **Forget**
  (`manage.sh browsers`, `manage.sh browser-forget ID`). Forget closes that
  browser's sessions at once and stops a stream it owns.
- **In the page:** **Forget TV** sends `unpair`, then deletes the saved TV.

## Files

- `apps/paired/transport.go`: certificate schedule and store.
- `apps/paired/browser_tv.go`: redirect, control endpoint, pairing, sign-in
  and controls. `browser_media.go`: the worker's media endpoint.
- `apps/paired/web/tvlink.js`: the browser side of pairing and sign-in, and
  the saved TV. `web/cpace.js`: the CPace initiator. `web/worker.js`: the
  "tv" mode next to the bridge mode.
- `apps/paired/web/vendor/noble.js`: noble-curves 2.5.0 and noble-hashes
  2.5.0 (MIT), bundled with esbuild 0.28.2. To rebuild it, install exactly
  those versions from npm, check the tarballs' SHA-256 against
  `42afa067…079` (curves) and `6987ee3d…55e` (hashes), and bundle an entry
  that re-exports only `ristretto255`, `ristretto255_hasher` and `ed25519`
  from `@noble/curves/ed25519.js`, `sha512` and `sha256` from
  `@noble/hashes/sha2.js`, and `hmac` from `@noble/hashes/hmac.js`, as an
  ES module. Keep the header comment.

## Tests

- `go test ./...` in `apps/paired`: `TestTransportSchedule`,
  `TestBrowserPairSignInAndForget`, `TestBrowserRefusals`,
  `TestBrowserCallback`, `TestVerifyP1363` and `TestBrowserMediaSession`.
  The test client pins hashes the way a browser does.
- `node --test apps/paired/webtest/`: CPace against the draft's test
  vectors.
- Headless Chrome (2026-12-12), against a local controller and against
  Beanjar: redirect, wrong words, pairing, silent sign-in after reload, a
  second TV replacing the saved one, Forget on the TV and in the page, and
  an MJPEG stream from the VM's UI capture. Beanjar forwards only TCP, so
  `tools/dev/beanjar.sh` gives the host's loopback the VM's address,
  10.0.2.15, until reboot, and relays TCP 45822 (to the VM's port 80) and
  UDP 45821 and 45823 from it with `tools/dev/beanjar-relay.py`. Open
  `http://10.0.2.15:45822` on the host; the VM shows the address without a
  port.
- Still to do:
  - on the B5, through `tools/dev/tv.sh`: H.264 with WebTransport media in
    the worker against native QUIC, with motion: worker CPU,
    capture-to-sent, losses. Check the size of the TV binaries.
  - Firefox; certificate rollover with a fake clock in a real browser;
    fuzzing the browser ops' JSON (`fuzz_security_test.go` has the pattern).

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

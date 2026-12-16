# Browser media pipeline

The static player in `apps/player/web/` connects directly to the controller
over WebTransport and uses a separate media connection to the stream worker.
For local protocol development, `woscap browser TV_IP` relays native QUIC
media through a loopback WebTransport endpoint. See [pairing and media
authentication](browser-pairing.md) and the [user guide](guide.md).

The main thread owns controls and the player state. A module worker owns
reassembly, loss feedback, decoding, the OffscreenCanvas and audio input.
It reassembles the QUIC fragments, then the 12-byte-header picture chunks.
GPU H.264 can send six separately reassembled slices that the worker joins
in index order. WebCodecs handles H.264. Following decoder trouble the worker
can switch to software decoding and request a new stream.

Adaptive JPEG tiles and fixed MJPEG use `tiles.wasm` to decode I420.
Tile updates apply in sequence and can depend on the previous picture.
WebGL2 handles color conversion, deblocking and scaling. Without WebGL2 the
JPEG fallback handles whole JPEG pictures through `createImageBitmap`.
Audio travels through a SharedArrayBuffer ring to an AudioWorklet, which
requires a cross-origin isolated page.

The compiled decoder is checked in. See [browser asset rebuilding](development.md#browser-player-assets)
and [host tests](testing.md). Prototype comparisons and the 2026-12-12
native/WASM replay measurements are in the [browser research archive](research/browser-client-history.md).

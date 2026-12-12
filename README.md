# TV Stream

Watch and control a rooted LG webOS TV from a Linux desktop on the same LAN.
The TV captures HDMI video or its own interface. Control uses TLS over TCP.
Video and optional audio travel over QUIC.

**Developer preview.** The tested TV is a 2025 LG B5 OLED48B5PUA with Homebrew
Channel. The package includes model-specific native code. Compatibility with
other TVs is unknown. There is no standalone desktop release yet.

## Get started

[Install, pair and troubleshoot](docs/guide.md). Pair only computers you
trust. A paired computer can view the TV interface, control the TV and
replace another stream.

## Project guides

- **Development** — [Build and update](docs/development.md), [tests](docs/testing.md),
  [architecture](docs/architecture.md) and [protocol](docs/protocol.md)
- **Distribution** — [Release checklist](docs/release-review.md) and [credits](docs/credits.md)
- **Research** — [Hardware and codec results](docs/research/README.md) and [GPU build history](docs/handoff.md)
- **Proposals** — [Browser playback](docs/browser-client.md) and [other proposals](docs/future-ideas.md)

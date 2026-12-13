# woscap

woscap is a WebOS Virtual Capture Card for LG TVs.

woscap lets you capture your TV picture and stream it to your device. You can
record that stream, or use a wireless controller to play your devices.

On an LG OLED B5, woscap can reach a 1080p 60 fps H.264 stream at playable
latency by encoding on the GPU.

## Build from source

On x86-64 Linux with Bash, Podman and `flock`, run this from the repository root.

```sh
tools/dev/tv.sh build-ipk
```

The first build downloads the toolchain and codecs. It writes a verified TV
package and checksum under `build/tv/paired/`. No TV connection is needed.
See [TV build details](docs/development.md#build-a-tv-package) and the
[Linux desktop build](docs/development.md#desktop-build).

## Project guides

- **Development** — [Build and update](docs/development.md), [tests](docs/testing.md),
  [architecture](docs/architecture.md) and [protocol](docs/protocol.md)
- **Distribution** — [Release checklist](docs/release-review.md) and [credits](docs/credits.md)
- **Research** — [Hardware and codec results](docs/research/README.md) and [GPU build history](docs/handoff.md)
- **Proposals** — [Browser playback](docs/browser-client.md) and [other proposals](docs/future-ideas.md)

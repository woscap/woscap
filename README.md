<p align="center"><img src="apps/tv/assets/mark.svg" width="96" height="96" alt="woscap logo"></p>

# woscap

*woscap* turns a rooted LG webOS TV into a virtual capture card. This high quality (1080p60fps h264), low-latency (<30ms glass-to-glass) stream can be used for recording, or even for gaming.

This is an *alpha* quality program for people comfortable testing it on their own TVs 
It is only tested on the LG B5. Better support for other devices requires community input, and further investigation, since the implementation is specific to the TV.

But it works!

The browser player is at [woscap.github.io](https://woscap.github.io/), and is the primary client for this stream. Since TV's are pretty anemic encoding servers, we use quite a few tricks/noncompliant encoding to get a reasonable, low latency stream.

## TV compatibility
**The TV must be rooted and have Homebrew Channel installed.** 

The package's native capture and GPU components currently target the tested
B5 platform. Shared or similar GPU hardware is a reason to investigate a
model, not evidence that this build is safe or fully working on it. Firmware,
capture libraries, CPU ABI and Vulkan support also matter.

| TV | Evidence | Current expectation |
| --- | --- | --- |
| **2025 LG B5 (OLED48B5PUA)** | Tested on a rooted unit | HDMI capture and Linux playback tested; 1080p60 GPU H.264 demonstrated. Direct browser playback still needs a live hardware test. |
| **2024 LG B4** | Suspected: K24 is close to the B5's K24N platform | Promising candidate for capture and GPU encoding; no end-to-end test. |
| **2025 QNED85/86/87 on K24N** | Suspected: platform shared with B5 | Promising hardware candidate; no end-to-end test. Check the exact model and firmware first. |
| **2024 G4 / 2025 G5 and related O24/O24N OLEDs** | Reported Mali-G510 GPU, but different SoC | Potential future support; current package and GPU encoder have not been verified. |
| **2022–2025 C2–C5 OLEDs** | Mali-G52 family in research reports | May need a different GPU path and ABI checks. No claim of current GPU H.264 support. |
| **Other webOS TVs** | No project test evidence | Unknown. |

See the [hardware research](docs/research/lg-tv-gpus.md) and
[TV capability plan](docs/tv-capabilities.md). If you test another rooted TV,
please share its model, firmware and the [diagnostic report](docs/tv-capabilities.md#tv-report-community-data-collection).

## Build from source

On x86-64 Linux with Bash, Podman and `flock`, run this from the repository root:

```sh
tools/dev/tv.sh build-ipk
```

The first build downloads the toolchain and codecs. It writes a verified TV
package and checksum under `build/tv/paired/`. No TV connection is needed.
Install the IPK through Homebrew Channel. See [Building woscap](docs/build.md) for the requirements,
installing from the PC and the client, the [TV build details](docs/development.md#build-a-tv-package),
[legacy desktop client](docs/development.md#legacy-native-desktop-client) and [usage guide](docs/guide.md).

## Project guides

- **Development** — [Build](docs/build.md), [development and updates](docs/development.md), [tests](docs/testing.md),
  [architecture](docs/architecture.md) and [protocol](docs/protocol.md)
- **Distribution** — [Initial release plan](docs/initial-release.md), [release review](docs/release-review.md) and [credits](docs/credits.md)
- **Research** — [Hardware and codec results](docs/research/README.md) and [GPU build history](docs/handoff.md)
- **Browser** — [Player design and test status](docs/browser-client.md) and [pairing design](docs/browser-pairing.md)

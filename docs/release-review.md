# Release review · 2026-12-11

Scope covers the paired app, desktop, transport and packaging in the working
tree. The Go suite passed with `tools/dev/tv.sh test`. This review did not
exercise an installed IPK or desktop playback. Treat the B5 as the only
hardware with test evidence. The following work is still open.

## 1. Reject incompatible requests before changing playback

[The controller](../apps/paired/server.go) calls `stopRunningStream` before
`startWorker` validates the session, input and sender arguments. Even a
rejected start can interrupt another viewer. Move validation ahead of
replacement and reuse it in the worker. Test with a running stream and an
invalid second request. The original session must keep receiving frames.

The [IPK](../tools/dev/tv-package.sh) says `Architecture: all` but contains
ARM64 programs and ARM32 capture and GPU binaries. [Capture](../tools/dev/tv-capture.sh)
targets Cortex-A73 with NEON. [Setup](../apps/tv/webos-app/manage.sh)
checks the capture role and executable. That check cannot establish CPU,
firmware or GPU support.

- Check compatibility in the shell before launching native code, including
  boot and upgrades. Start with tested hardware and firmware combinations.
  Record the exact firmware and ABI for each release test.
- Build a baseline for each supported ABI. Check required libraries, capture
  interfaces and GPU features before selecting optimized binaries. A failed
  GPU probe can fall back to MJPEG only if capture and that encoder work.
  Otherwise explain the missing capability and leave streaming disabled.
- Have the TV return supported profiles and sources over authenticated control.
  Intersect these with local decoder support in Settings. Enforce the same
  rules on the TV for CLI requests and saved selections. Test missing probes,
  older peers, unavailable decoders and devices without Vulkan.

## 2. Make the TV release reproducible

- Build from a clean checkout. Several required app, shader and script files
  are currently untracked. `tv.sh build` omits senders and packaging depends
  on local build directories. Pin inputs and build every sender in CI.
  Verify the IPK contents, service ID, icons, version and binary architectures.
- Generate a public manifest alongside the IPK. Include the matching app ID,
  version, download URL, SHA-256 of the final IPK and root requirement.
  Compare with the [webOS Brew example](https://github.com/webosbrew/docs/blob/main/test/repo.json).
  The current script emits an IPK and icon only.
- Test first install, pairing, reboot, upgrade while streaming, revocation,
  launcher removal and reinstall through Homebrew Channel without SSH.
  Check the running controller, boot symlink and saved identities after
  removal. A controller may survive uninstall until reboot.
- Choose a project license and inventory redistribution terms for bundled
  code, codecs, shaders and model weights. The capture notices cover only
  part of the package. Follow the [central repository submission rules](https://github.com/webosbrew/apps-repo#submit-your-application)
  for package YAML, human testing and review, AI disclosure and content
  restrictions. Document what happens with protected inputs.

## 3. Package one Linux installation layout

[The launcher](../tools/dev/desktop.sh) supplies the helper path and environment.
[CMake](../apps/desktop/CMakeLists.txt) has no install target. Install the GUI,
Go helper, runtime assets, licenses, icon and desktop entry together. Resolve
resources relative to the installation. Move working-directory logs to private
user state and let users choose a writable recordings directory.

| Target | Acceptance test |
| --- | --- |
| [Flatpak](https://docs.flatpak.org/en/latest/sandbox-permissions.html) | Build offline from declared sources. Test LAN discovery and manual IP, display, audio, GPU and recording export with minimal permissions. |
| [AppImage](https://docs.appimage.org/reference/appdir.html) | Launch the AppDir through AppRun from a read-only working directory on the oldest supported distribution and a newer one. Verify GStreamer plugins and model loading without the development container. |
| Both | Pair, reconnect after upgrade, play MJPEG and H.264, disable unavailable GPU options and stop the helper on exit. |

Before another OS port, isolate [process launch and descriptor passing](../apps/desktop/sender.cpp)
(`posix_spawn`, `pipe2`, inherited sockets) and Linux compiler/linker flags.
Separate the Go client build from TV code using Linux-only `Pdeathsig`.
In [main.cpp](../apps/desktop/main.cpp), remove unreachable unpaired branches
and preserve existing codec IDs when consolidating the profile tables.

## 4. Browser feasibility

A browser can play this stream with an adapter. The native helper uses
custom TLS control and QUIC media protocols. [Pairing](../apps/paired/client.go)
also binds CPace to TLS exporter material. Browser JavaScript cannot open
those connections or reproduce that binding through
[WebTransport](https://developer.mozilla.org/en-US/docs/Web/API/WebTransport/WebTransport).

The [browser proposal](browser-client.md) tests a direct WebTransport
connection to the TV. It covers first use, certificate rotation, reconnects
and the latency comparison required before adopting a shared protocol.

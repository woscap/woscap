# Testing

Run the suites from the repository root. `tools/dev/tv.sh help` works without
the SDK, containers or a TV. Use a writable Go cache and allow local TCP,
UDP and Unix sockets for Go integration tests.

| Command | Coverage and prerequisites |
| --- | --- |
| `tools/dev/tv.sh test` | Default host suite. Go tests for the CLI and TV services, browser JS and native ASan/UBSan fixtures. Go 1.26+, Git, Node 24+, Clang with libFuzzer and libjpeg headers/library. |
| `tools/dev/tv.sh test go` | Go unit tests, fuzz seeds, loopback protocol, security regressions and stream lifecycle. |
| `tools/dev/tv.sh test browser` | Node CPace vectors and fragment reassembly. |
| `tools/dev/tv.sh test native` | Replays native decoder seeds and minimized failures with ASan and UBSan. Compares acceptance, dimensions and picture bytes via checksums against the checked-in WASM decoder in Node. |
| `tools/dev/tv.sh test race` | Go race detector across the module. Requires cgo and a supported host compiler/architecture. |
| `tools/dev/tv.sh test roles` | Cross-builds Linux ARM64 controller and worker without SDK or TV. |
| `tools/dev/tv.sh test fuzz` | Bounded native and Go fuzzing. See budgets below. |
| `tools/dev/tv.sh test package IPK` | Checks metadata, layout, permissions and mixed ARM ABIs with Python 3 and ar. Verify the adjacent checksum separately. |
| `tools/dev/tv.sh test container` | Go suite in Podman. Run `tools/dev/tv.sh bootstrap` once. |

Pull requests, pushes to main and release builds run the host, race and role
checks. Scheduled and manual runs of Host checks add fuzz campaigns. The
release workflow also handles clean IPK builds and package verification.

## Fuzzing

Maintain portable native seed inputs under `tools/fuzz/seeds/` and minimized
decoder failures under `tools/fuzz/regressions/`. Each record in a native input
is a big-endian length followed by a decoder update. Keep Go failures under
`testdata/fuzz/<target>/` in the package that owns the fuzz test. Confirm the
test fails before the fix. Go discovers fuzz targets by name.

The smoke campaign defaults to five seconds for the native target
(`WOSCAP_FUZZ_SECONDS`) and five seconds per Go target (`WOSCAP_GO_FUZZ_TIME`).
Native limits are 64 KiB inputs, five seconds per input and 1 GiB RSS. Go
uses two fuzz workers. The native writable corpus and failure files go in
`build/fuzz/`. CI retains failure artifacts for 30 days.

For recorded-stream GPU deblocking and decode comparisons, run
`node apps/player/webtest/tiles-test.mjs RECORDING.tiles` with Chromium
(`CHROME` can override the launcher). See `webtest/capture-tiles.py` for recording.

## VM integration

Use a Beanjar ARM guest with the Homebrew Channel layer and a matching firmware
EPK. Install the candidate IPK, open woscap in the guest viewer, pair a client,
reboot and verify that pairing persists. Verify setup failure without Homebrew
Channel. Browser pairing needs the redirect plus both WebTransport UDP ports.
The [Beanjar trial](research/beanjar-history.md) records the Bazzite setup,
commands, relay and loopback modification. Beanjar can cover the launcher,
capture registration, browser pairing and UI playback. HDMI and Mali timing
require physical hardware.

## Hardware acceptance

For codec changes, see [encoder development](encoder-development.md#verify-on-the-actual-playback-path)
for the replay and live comparison workflow.

Check `tools/dev/tv.sh status` before a hardware test, and save the
sender log before another stream replaces it. Record the model and firmware,
source revision, package SHA-256 and tested component hashes. Play adaptive
JPEG tiles, fixed MJPEG and GPU H.264 with audio, remote control and scaling.
Check Auto switching between HDMI and UI, signal loss and recovery, pointer
focus and long playback. See the [release checklist](release-review.md) for
install, upgrade, revocation and removal cases and [hardware constraints](../CLAUDE.md)
before testing capture or GPU changes.

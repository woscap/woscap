# Testing

Run the suites from the repository root. They need only Podman: every suite
runs in the [pinned build image](production-dependencies.md#where-versions-are-pinned)
with no network, after a first step that downloads the Go modules.

| Command | Coverage and prerequisites |
| --- | --- |
| `tools/dev/tv.sh test` | Default host suite. Go tests for the CLI and TV services, browser JS and native ASan/UBSan fixtures. Starts with `go vet`. |
| `tools/dev/tv.sh test go` | Go unit tests, fuzz seeds, loopback protocol, security regressions and stream lifecycle. |
| `tools/dev/tv.sh test browser` | Node CPace vectors and fragment reassembly. |
| `tools/dev/tv.sh test native` | Replays native decoder seeds and minimized failures with ASan and UBSan. Compares acceptance, dimensions and picture bytes via checksums against the checked-in WASM decoder in Node. |
| `tools/dev/tv.sh test race` | Go race detector across the module. |
| `tools/dev/tv.sh test roles` | Cross-builds Linux ARM64 and 32-bit ARM controller and worker without SDK or TV. |
| `tools/dev/tv.sh test app [VERSION...]` | Runs the TV app's page in Chromium 38, 53, 68, 79 and 87, the versions inside webOS 3 to 22. Walks through pairing and settings with real key presses, checks the layout, and saves screenshots to `build/tv-app/`. The first run downloads about 550 MB. These are PC builds of the same versions, not LG's. |
| `tools/dev/tv.sh test fuzz` | Bounded native and Go fuzzing. See budgets below. |
| `tools/dev/tv.sh test package IPK` | Checks metadata, layout, permissions and mixed ARM ABIs with Python 3 and ar. Verify the adjacent checksum separately. |
| `tools/dev/tv.sh test wasm` | Rebuilds both browser decoders and fails if the committed files differ. |
| `tools/dev/tv.sh test vuln` | Checks the Go code against the current vulnerability database. Needs the network. |

Pull requests, pushes to main and release builds run the host, race, role,
TV app and WASM checks. Scheduled and manual runs of Host checks add the vulnerability
check and fuzz campaigns. The release workflow also handles clean IPK builds
and package verification.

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
The [capability matrix and test guide](research/beanjar-capability-matrix.md)
cover pinned firmware downloads, guest checks and the Chromium client container.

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

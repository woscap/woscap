# woscap firmware capability matrix in Beanjar

**Read this first.** Beanjar runs LG's firmware files on its own 64-bit Linux
kernel, with every CPU instruction emulated and no TV GPU. It is good for
installer, launcher, app page and library-loading problems. It says nothing about:

- **The CPU.** `uname -m` is `aarch64` in every guest, so ARM64 programs run
  in all of them. The 2016 B6 and the B7 really have 32-bit kernels, which cannot run
  them ([kernels](lg-tv-gpus.md#kernels-and-firmware-libraries-2026-12-17)).
- **Speed.** Frame rates are those of an emulated CPU. The one frame per second
  below is not a TV result: one capture call took 1.7 s on the B5 guest, and the B9
  guest used screenshots.
- **The GPU.** The guest's OpenGL runs on the PC. There is no Mali driver.
- **LG's `libhalgal` on the CX and B5 guests.** Beanjar replaces it with a small
  stand-in of its own, so results there are about the stand-in.

"B6" here is the 2016 OLED B6 (webOS 3), not the 2026 model of the same name.

This lab pairs the stock woscap browser player with LG firmware running in
Beanjar. It checks package installation, CPU executable and userspace
compatibility, selected firmware-library exports, and software JPEG
playback. The [firmware manifest](../../tools/diagnostics/beanjar/firmware.tsv)
pins five official LG download URLs and the observed ZIP SHA-256 values.
ZIPs, EPKs, guest disks and raw logs stay under ignored `build/` directories.

The first run uses Beanjar 0.9.0 with the `normal,gl,devmode,hbchannel` layers
and direct NAT, Homebrew Channel 0.8.0, and woscap 0.2.18 from `d332e4b2`.
The packaged runtime comes from that revision. The test harness is independent
of the experimental legacy-capture branch.

- Default IPK SHA-256
  `b508fdb92aaf6f13c28ec36af1c8650edbafb9141a03f8059c429a192bcd0cfa`.
- `--ares` IPK SHA-256
  `a32db1fd761ca5adbd3b37e0bcd412e6a15bee0dc17e6764ded0b5f8f7397d43`.
- Browser container uses Debian Chromium `156.0.8078.129-1` and Node from the
  repository's pinned tools image, with SwiftShader for the browser canvas.

## What a pass means

- **Package and launch** exercise appInstallService and the webOS app launcher.
  `manage.sh setup` returning an empty JSON object verifies the Luna role the
  current woscap launcher expects. A launcher response alone cannot establish
  that the HTML rendered or that firmware capture can start.
- **CPU and ABI** record the Beanjar kernel and emulated CPU, run an ARMv7
  soft-float firmware-library probe, and run the packaged ARM64 controller.
  These guests use Beanjar's AArch64 kernel, so a passing controller test
  cannot establish compatibility with the original TV's kernel or CPU.
- **Firmware capture and audio** distinguish a file on disk, an ARM32 library
  that loads and exports the expected symbols, and frames delivered by a live
  backend. The worker's UI check exercises framebuffer capture only. Browser
  Auto mode can also try Luna screenshots. ALSA devices are inventoried from
  procfs. A VirtIO sound card with playback-only endpoints supplies no evidence
  for HDMI audio capture.
- **Software encoders** use the worker's generated-frame check for fixed MJPEG
  and adaptive JPEG tiles. Treat its frame rate as a VM result. **Browser
  playback** requires the selected codec, normal browser pairing and
  WebTransport, and two browser samples with positive presented frame counts.
  The first run had browser audio off; the second has it on.
- Physical HDMI input, the TV's audio tap, the physical GPU encoder and TV
  performance need hardware tests. Beanjar's virtual display and Chromium's
  software WebGL are sufficient for the browser smoke test.

## Reproduce the run

Start from the repository root and an installed or containerized Beanjar
0.9.0. Use a fresh Beanjar library. On a rootless Podman host, Beanjar direct
NAT needs access to `/dev/net/tun`. Pass a render node for the virtual
display if your Beanjar setup requires one. Mount the cache at `/work` and the
checkout at `/matrix` inside the Beanjar container. Use the same ares CLI release
and checksum as the [woscap build image](../../tools/tv-build/Containerfile).
The first run used the previously built Beanjar lab image
`8f9cf8c64cf80a5090aeefe0f7da388905f26b151bfbf52902fd8b67eb7c6c4b`.
[Beanjar setup](https://github.com/webosbrew/beanjar/blob/v0.9.0/docs/user/getting-started.md)

```sh
mkdir -p build/beanjar/firmware build/beanjar/matrix-results
tools/dev/tv.sh build-ipk
tools/dev/tv.sh build-ipk --ares
tools/diagnostics/beanjar/build-probe.sh

# Set to the running Beanjar container and the mounted ares CLI directory.
container=woscap-beanjar-matrix
export WOSCAP_BEANJAR_ARES_DIR=/work/ares-cli-rs-v0.7.3-linux-x86_64
export WOSCAP_BEANJAR_PROBE=/matrix/build/beanjar/library-probe-armv7

guest=b9
epk=$(tools/diagnostics/beanjar/firmware.sh "$guest" build/beanjar/firmware)
podman exec "$container" beanjar create "$guest" \
  --firmware "/work/firmware/${epk##*/}" --layers normal,gl,devmode,hbchannel --mode direct
podman exec "$container" beanjar start "$guest"
# Allow webOS to finish booting before installation.
tools/diagnostics/beanjar/run.sh "$container" "$guest" \
  /matrix/build/tv/paired/org.webosbrew.woscap_0.2.18_all.ipk \
  "build/beanjar/matrix-results/$guest"
# On an extraction failure, repeat with _arm.ipk and a separate result directory.
```

Read `stages.tsv` with its per-stage logs. The capture and encoder checks print
their own verdicts in `result:` lines. An exit status of zero means the check
returned a result, which can include a failure or missing backend. Pass
`-` for the IPK argument to run the firmware probes only.
`WOSCAP_BEANJAR_INSTALL_METHOD=luna` tests installation through the guest's root
shell when Developer Mode SSH is unavailable. If an IPK was installed
separately through appInstallService, set
`WOSCAP_BEANJAR_INSTALLED=1` to inventory the installed guest and run the
checks. Compare its installed controller hash with the candidate package
before using those results.

Build and use the client container on a Linux host. Its host networking
allows the isolated browser to reach the localhost player and UDP relay.
The runner selects one VM explicitly, so a different running VM cannot
receive the playback traffic.

```sh
base=$(tools/tv-build/run.sh --tools --image)
podman build --pull=never --build-arg TOOLS_IMAGE="$base" \
  -f tools/diagnostics/beanjar/Browser.Containerfile \
  -t localhost/woscap-beanjar-browser:chromium tools/diagnostics/beanjar
tools/diagnostics/beanjar/browser-run.sh "$container" "$guest" \
  "$PWD/build/paired/woscap" localhost/woscap-beanjar-browser:chromium \
  mjpeg-tiles-adaptive | tee "build/beanjar/matrix-results/$guest/browser-tiles.json"
# Repeat with mjpeg for the fixed-quality mode.
podman exec "$container" beanjar stop "$guest"
```

The browser run uses local TCP 45831 and UDP 45821/45823, opens a temporary
pairing window, and runs Chromium with a fresh profile. Give it a guest
dedicated to the matrix. Keep the foreground on a stable TV UI screen so
Auto has a picture to capture. Pairing words travel on stdin and are kept
out of the report. See the [earlier Beanjar run](beanjar-history.md) for the
container layout and viewer setup.

## First run · 2026-12-17

This run used 0.2.18. The [second run](#second-run-2026-12-18) has the results after the fixes.

All five firmware archives passed checksum verification after their initial
downloads and imported into Beanjar. The release names below refer to the
firmware source and target profile. Beanjar can present a different
model string for a shared firmware family. The guests reported Beanjar's
`6.18.53 aarch64` kernel.

| LG source / webOS | Firmware and Beanjar target | Package and launcher | Firmware capture | Browser |
| --- | --- | --- | --- | --- |
| B6 (2016) / 3.0 | 05.70.55, `k2l-dreadlocks` | `_all` extraction error, `_arm` install and launch pass, Luna role check fails | Capture fails at dynamic load, missing `CXXABI_1.3.9` and `GLIBCXX_3.4.21` | Blocked at setup |
| B7 / 3.5 | 06.10.65, `m16p-dreadlocks2` | `_all` extraction error, `_arm` install and launch pass, Luna role check fails | Same missing C++ ABI symbols | Blocked at setup |
| B9 / 4.5 | 05.50.00, `m16p3-goldilocks2` | `_all` extraction error. `_arm` install, launch and Luna role pass | Framebuffer check fails on missing `libhalgal.so.1`. Browser Auto uses Luna screenshots. | JPEG tiles and fixed MJPEG presented |
| CX / 5 | 04.64.00, `o20-jhericurl` | Not a result about the TV; the cause was not found. Developer Mode SSH connection refused. Luna system information responded, but root Luna installation returned no verdict with either IPK. | `libvtcapture.so.1` and `libhalgal.so.0` load and export the tested symbols. | Blocked at install |
| B5 / 25 | 33.31.75, `k24n-ponytail` | `_all` installs through root appInstallService. Luna role passes. | Browser Auto uses HAL_GAL framebuffer. | JPEG tiles and fixed MJPEG presented |

The extraction error was appInstallService error `-5`. Follow-up tests
isolated the outer `ar` member mode field. The deterministic GNU `ar` build
wrote `644`, while ares wrote `100644` with the regular-file type bits.
Changing only the ares member modes to `644` reproduced the B6 failure.
Changing only the default package's modes to `100644` made it install on
both B6 and B7.
The ares package still installed with zero archive timestamps or with
trailing slashes in its member names. The inner archives stayed byte-for-byte
identical in the member mode tests.

B6 and B7 have firmware libstdc++ 6.0.19. Their generic ARMv7 probe and
the ARM64 controller both ran in Beanjar (a false pass for the controller: the real
TVs have 32-bit kernels), while the 0.2.18 capture
executable could not start. A temporary ARMv7 build using the pinned SDK
and `-static-libstdc++` reached the usage screen on both guests. It kept
its dynamic dependency on firmware glibc, with `GLIBC_2.4` as its highest
glibc symbol version. Both guests generated Luna records for the web app
and no records for the native capture service.

B9 has libstdc++ 6.0.22 and gets as far as
opening the capture library. Both fixed JPEG and JPEG tiles encoded generated
frames on B6, B7 and B9 in the VM, below the 60 fps diagnostic target.

On B6, B7 and B9, `libgm.so.1` loaded and exported both tested symbols.
`libdile_vt.so.0` was present, but its stand-alone load failed on
`_PmLogMsgKV`. On B6 and B7, `libdile_audio_pcm.so.1` failed on the same symbol.
It loaded and exported all three tested functions on B9, CX and B5. The
probe runs in a fresh process with a different dependency scope from a
vendor service.

On B9, `libhalgal.so.0` loaded with `HAL_GAL_CreateSurface` and lacked
`HAL_GAL_CaptureFrameBuffer`. On all five guests the visible ALSA card was
VirtIO with playback endpoints only. The browser's one-frame-per-second
samples on B5 and B9 establish playback in this lab. Physical TV throughput
requires a live test.

The evidence to carry into implementation is the older installer format,
the old-firmware native service registration, the C++ runtime symbols for the capture
executable, and the HAL_GAL soname. Those can be addressed and checked
independently before comparing CPU tuning on hardware.

The statically linked test build with the experimental `libgm` fallback
could load the library on B6 and B7, then failed at `GM_CreateSurface`.
Both guests returned 6,220,800 bytes of RGB from
`com.webos.service.tv.capture/executeOneShot`, with varying bytes in the
frame. That establishes a source for a UI-only test once the setup and
capture-loader changes are in place. Browser playback on these two guests
remains unverified.

## Second run, 2026-12-18

0.2.19 with the fixes, `_all` package, installed through LG's appInstallService. The B5
guest was not repeated: the [real B5](../handoff.md) was tested instead.

| Guest | Install, setup | App page in LG's browser | Interface capture | Pair and play in Chromium | Encoders offered |
| --- | --- | --- | --- | --- | --- |
| B6 (2016), webOS 3 | Pass | Pairing screen correct, opened with the remote | Screenshots | JPEG tiles, MJPEG | JPEG only |
| B7, webOS 3.5 | Pass | Same | Screenshots | JPEG tiles | JPEG only |
| B9, webOS 4.5 | Pass | Same | Screenshots | JPEG tiles, MJPEG | JPEG only |
| CX, webOS 5 | Pass | Not looked at | Beanjar's `libhalgal`, 1 of 30 fps | JPEG tiles | JPEG only |

- The first run's CX "install failure" was the test script's. `luna-send -w` prints nothing
  on webOS 5, so a working installation looked like none. `run.sh` now polls a file.
- `libgm` loads on the B6, B7 and B9 guests, then fails in `GM_CreateSurface` because the
  guest has no TV graphics hardware. The fallback to screenshots works. Whether `libgm`
  works on a real TV is open.
- The 32-bit worker and JPEG sender were started by hand on the B6 and B9 guests, and their
  pictures decoded. The launcher does not choose them there, because the guest kernel is 64-bit.
- The guests have no audio capture device. Playback with sound on stays silent and is
  otherwise unaffected.

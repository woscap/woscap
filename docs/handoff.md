# TV Stream engineering handoff

Last updated 2026-12-10. The main effort is the
[TV GPU H.264 encoder](#current-work-tv-gpu-h264) (format 9), run through the
[paired server](#paired-homebrew-preview). Shifted-copy JPEG and CPU affinity for
software x264 are separate, unfinished experiments. Nearly all of this work is
uncommitted and several sessions share the workspace, so check `git status --short`
and recent file times before editing.

## Start here

**State.** The B5 runs package 0.2.6, with the GPU quality settings, flicker fix,
and synchronized capture from [the latest update](#quality-and-capture-update-2026-12-09).
The existing desktop pairing survived the upgrade. Run `tools/dev/desktop.sh run-paired`
for the regular paired client. The user said the direct GPU path appeared to work
well at 40 Mbps on HDMI 2. On 2026-12-09 they still reported blocky wall textures and
drops to about 50 fps during rapid pans. 0.2.7 addresses both but is untested live.

**Next: install 0.2.7 and test it live.** The user has not yet approved installing
`build/paired/org.webosbrew.tvstream4k_0.2.7_all.ipk`; ask first. Installing restarts the
controller, and the 0.2.6 IPK remains for rollback. Then ask the user to pan quickly along a
textured wall, then slowly, once with `direct=1` and once without (commands below). Save the
TV log between the runs. Compare skipped captures, client fps and blocks at each pan speed.

- **Fast pans:** the coarse search reached only 48 pixels, which a fast pan in a
  30 fps game exceeds. QP then jumped from about 17 to 24, as in the live log. A new 1/16-size search
  restores 4-6 dB on simulated fast pans. Recorded gameplay changed by -0.16 to +0.25 dB, so
  blocks in slow scenes probably remain; deblocking is the next candidate.
- **Drop to 50 fps:** the user's last session ran `direct=1` and lost 1,145 of 28,149
  captures, all to busy input slots. Its capture log showed a steady 60 fps, no late
  pictures and no changes during copies. The encoder held each of two slots until the CPU
  had coded the picture, so any picture over about 32 ms cost a capture. 0.2.7 has three slots.
  In a B5 simulation in direct mode, lost captures fell from 46-108 to 0-8 of 933.
- [Measurements](../tools/diagnostics/gpu-mpeg2/README.md#fast-pans)

The sender is
`build/gpu-motion/gpu-shared`. Direct mode needs the capture program and sender from the same
version: `build/paired/tv-stream-capture-arm32` is now the new one, so do not
package it with `build/gpu-direct/gpu-shared`. On 0.2.6, prefer the shared ring to
`direct=1`, which lost 1,145 of 28,149 captures in the user's last session.

**Direct GPU test.** Use the first launch command for direct GPU input and the
second for the original copy path, both on the same installed package. Select
GPU H.264 and use the same HDMI scene, 40 Mbps setting, and audio options.

```sh
H264_GPU_PARAMS=half=0:qp=14:direct=1 tools/dev/desktop.sh run-paired
H264_GPU_PARAMS=half=0:qp=14 tools/dev/desktop.sh run-paired
```

The copy-only benchmark saved about 1 ms per frame. The live direct run
confirmed the path but did not measure a matched playback improvement. Save
each sender log before launching the next stream. Compare capture and encoded
fps, skipped or busy slots, capture-to-sent median and p95, relay drops, and
visible tearing. [Direct input evidence](#direct-gpu-input)

**In progress: GPU against software x264.** The user asked for the output to be saved to
video files for analysis. The client now has **Settings > Record to recordings folder**.
It compiles but has never been used, and `recordings/` did not exist at the last check.

1. Check `recordings/` for user samples and confirm any remaining picture issues.
   The comparison described to the user uses 30 s each of software 60 fps and GPU
   at 40 Mbps, facing a textured wall, panning slowly, then running.
2. Check that a first recording decodes with FFmpeg. From both files, measure arrival rate and
   gaps (the `.txt` files), lost pictures, flicker while still and block edges.
3. Two live recordings never hold the same pictures, so they cannot show how much detail
   each encoder loses. For that, save 60 raw captures on the TV with `ring-record`
   (187 MB in `/tmp`, which is RAM), then feed them to `x264-shared` and `gpu-shared`
   on the TV with `ring-replay`. x264 drops pictures at 60 fps, so match decoded
   pictures to the source before scoring. The user must keep the camera moving
   during the raw capture; tell them when. No script for this exists yet.
4. Then continue with [next steps](#next-steps).

**Working with the TV.** Run `tools/dev/tv.sh 192.168.1.166 status` first and never interrupt the
user's stream. The user approved the 0.2.5 file swap and capture test.
Back up any file you replace.

**Possible next project: direct V4L2 capture.** A plain root `open("/dev/video60")` worked
on the idle B5. The library's driver calls are decoded in
[the capture notes](../tools/diagnostics/native-capture/README.md#how-lg-opens-and-drives-the-device-2026-12-09).
Calling the driver directly would wake on each picture and keep the buffer during the
copy. Expect a small latency gain, not a frame-rate one. It skips LG's Resource Manager
reservation, so it could clash with LG's `captureservice`. A proposed 10 s standalone
capture test has not been approved yet.

## Goal and principle

Stream HDMI from a rooted 2025 LG B5 (webOS, 4x Cortex-A73, Mali-G57,
100 Mbps Ethernet) to a PC like a capture card. The TV CPU is weak: it
should only capture, encode and send. Everything else (reassembly,
decode, deblocking, audio jitter buffering, upscaling) belongs on the PC
client. TV SSH target: `root@192.168.1.166` (key auth).

The user's priority is the best picture and sound off the TV with the least
delay. Codec and FFmpeg compatibility matter only where they help. The target
is sustained 1080p60 with picture quality better than MJPEG and ideally near
x264. The original limit was 50 Mbps; the user has agreed to raise it later. They
want every chip (GPU, CPU and hardware H.264) used where it helps. Measure
capture, delivery, and presentation separately. A 60 Hz capture request alone
says nothing about encoded or displayed fps.

## Build and run (containers only, no host libraries)

```sh
tools/dev/desktop.sh image          # Fedora 45 image from .devcontainer/Dockerfile
tools/dev/desktop.sh build          # client -> build/desktop-container/tv-stream-desktop
tools/dev/desktop.sh run-paired              # installed Homebrew preview
tools/dev/desktop.sh run 192.168.1.166       # legacy SSH prototype
tools/dev/desktop.sh exec CMD...    # one-off commands in the image (host network)
JPEG_BUILD=turbo-clang23 JPEG_WORKERS=3 tools/diagnostics/jpeg-shared/build.sh   # TV: jpeg-shared + pcm-sender
tools/diagnostics/x264-shared/build-arm64.sh                                      # TV: x264-shared
```

`run` uses a distrobox from the same image (display, PipeWire, GPU, SSH
pass through). Do not use `build/desktop-deblock` (old host/Homebrew
build). TV binaries build in the existing podman cross images; outputs go
to `build/4k30-test/build/`. The launcher stages them onto the TV.

## Paired Homebrew preview

The B5 is running `org.webosbrew.tvstream4k` 0.2.6 from
`build/paired/org.webosbrew.tvstream4k_0.2.6_all.ipk`. The upgrades from 0.2.3
to 0.2.5 and then 0.2.6 preserved the TV identity and peer records. The
existing paired desktop authenticated after the controller restarted and
received all four input labels. [Setup and protocol](development.md#paired-homebrew-preview)

```sh
tools/dev/tv.sh build
tools/dev/tv.sh test
H264_GPU_BINARY="$PWD/build/gpu-motion/gpu-shared" tools/dev/tv.sh package
tools/dev/desktop.sh build
tools/dev/desktop.sh run-paired
tools/dev/tv.sh 192.168.1.166 status
tools/dev/tv.sh 192.168.1.166 --hdmi-status
```

- The TV pairing screen shows IPv4 addresses by interface. The B5 calls its
  built-in Ethernet `eth0` and its Wi-Fi `wlan0`. The desktop discovers TV
  Stream controllers over mDNS, decodes escaped names, and offers manual
  address entry on the setup screen. The three-word field shows the text
  as typed. Saved pairings open directly to playback and trigger a read-only
  authenticated status check. Connection errors show a reason and **Retry
  connection**.
- **Start** uses the current HDMI input. When the TV is on Home, has no
  signal, or capture setup fails, the recovery dialog shows the foreground
  input and refreshes TV-assigned input labels every 500 ms while open.
  Picking an input sends an authenticated switch command. **Continue**
  retries playback. **Remote Control** uses the same selector with an
  initial load and manual refresh. Labels are displayed as **Switch2 Game
  Console (HDMI 2)** with the current input shown separately. Format changes
  keep the loading screen visible until the desktop has steady video.
- Paired video and audio travel over QUIC with TLS 1.3 and mutual identity
  pinning. Control also uses TLS 1.3. The desktop's local media relay binds
  to loopback. The legacy SSH-based path retains the HDMI picker and sends
  media unencrypted. Developers upload binaries over SSH.
- The IPK ships TV Stream's own native capture service
  `org.webosbrew.tvstream4k.service`. The webOS installer binds its Luna role
  to the executable under `/media/developer/apps/usr/palm/services/`.
  The stock B5 role authorizes the temporary `com.webos.rm.client.*` name
  and its traffic with `com.webos.media`. Root launches from `/tmp` failed
  with `LSRegisterPubPriv FAILED`. The worker starts the installed
  binary for each stream and releases it on exit.

Two B5 checks with the stock Luna role each submitted 121 frames and exited
cleanly. A previous paired test received video in two encrypted sessions and
verified stop after disconnect. The 0.2.5 desktop fixture verified input
switch before **Continue**, a playback retry on **Continue**, and one query
per manual **Refresh**. Go tests cover the new operations over paired TLS,
including switch rejection after revocation. After installing 0.2.5, the
authenticated B5 snapshot showed all four labels. Physical input switching,
live format changes on 0.2.6, launcher uninstall, and other firmware still
need verification.

If an older controller reports `HDMI capture exited: exit status 1`, check the
TV's sender log for `Could not configure HDMI capture (LG status 1)` and check
the foreground input and signal separately. The B5 hit that failure with the
TV Stream launcher in the foreground and no HDMI signal. The 0.2.5 worker
checks those conditions before opening the capture device.

On the B5 running 0.2.3, the resident controller used about 7.3 MiB PSS and
zero CPU ticks over a three-second sample. During GPU H.264 playback, the
controller, worker, capture process, encoder and PCM sender used about
43 MiB PSS combined and about 0.7 CPU core over three seconds. These figures
cover process memory and CPU for one stream profile. Separate GPU allocations
are excluded.

### Direct GPU input

Preview 0.2.6 adds opt-in direct GPU input (three slots from 0.2.7). The sender passes two pairs
of DMA-BUF planes to the ARM32 capture process. Capture writes LG's NV12
planes into them, and Vulkan reads the same allocations. The ring carries
timestamps and slot ownership in this mode. A desktop-side fixture verified
descriptor passing between processes, copy of padded source rows, and that
busy slots and ring pixel storage stayed untouched. After installing 0.2.6,
the B5 logged `Capture: writing directly to GPU input buffers.` during a
live 40 Mbps session on HDMI 2. A short sample showed about 54–57 encoded
fps, with capture reporting about 60 fps and no detected changes during
copies in its latest 10-second window. This confirms the hardware path.
A matched baseline is still needed to assess performance.
[Opt-in and baseline commands](development.md#experimental-direct-gpu-input)

A copy-only B5 benchmark used synthetic 1080p NV12 frames and real DMA-BUF
input allocations, with DMA write synchronization in both paths. A stream
was already running in the background, and the benchmark ran at low priority.
Across 40 alternated pairs per stride, median copy time was 2.24 ms for two
copies versus 1.16 ms direct at a 1920-byte stride, and 2.25 ms versus 1.11 ms
at a 2048-byte stride. The median savings within each pair were 0.95 ms and
1.07 ms. Tail timings varied under background load. This measures the copy
stage only. It excludes capture timing, slot waits, GPU execution, encoding,
network delivery, and display. Local build artifacts include
`build/gpu-direct/bench-copy.c`, `bench-copy-arm32`, and `check-direct.py`.

### Capture and platform coverage

The B5 kernel and CPU support ARM64. The native capture executable and GPU
sender run as ARM32 because the TV ships 32-bit `libvtcapture.so.1` and
`libmali.so`. Both ELF headers were checked on the B5. The Go controller and
stream worker, software x264 and MJPEG, and PCM sender use ARM64. The paired
package adapts the upstream `libvtcapture` sequence. That library is a thin
wrapper around V4L2 on `/dev/video60`, which root can open while no capture runs. The legacy prototype
also built the upstream `libdile_vt` backend, which is a starting point for
testing older models. [Capture investigation](../tools/diagnostics/native-capture/README.md) · [Credits](credits.md)

The paired capture checks for 1920×1080 NV12. The Switch 2 can send the B5 a
4K60 HDMI signal, but the paired stream captures 1080p. The 1440p raw capture
test showed a stale region beyond x=1920 with both capture points. Verify
raw dimensions, stride, and image on the TV before expanding the ring or
encoders. [1440p capture findings](b5-media-inventory.md#raw-1440p-hdmi-capture-check)

## Client formats (apps/desktop, codec IDs)

The proposed paired release menu is adaptive tiled MJPEG (5), software
H.264 at 1080p30 (6), and GPU H.264 at 1080p60 (9) when supported. The current
menu still has the formats below. Broader Homebrew support needs tests of
capture and sustained encoding on other rooted LG OLEDs. GPU availability
depends on the TV's Vulkan driver and encoder throughput.

| ID | Format | TV side | Status |
| --- | --- | --- | --- |
| 0 | 720p60 H.264 (TV hardware) | legacy `../tv-stream/tv-stream.sh`, Realtek encoder, `--video-only` + `pcm-sender` | works; audio now separate PCM (untested live by user since change) |
| 1-3 | 1080p60 MJPEG fixed / adaptive / optimized Huffman | `jpeg-shared` modes 0/2/1 | works |
| 4 | 1080p60 MJPEG tiles | `jpeg-shared` mode 3 (`tile-sender.c`) | works |
| 5 | 1080p60 MJPEG tiles, adaptive (recommended JPEG) | mode 4 | works; default for new profiles |
| 6 | 1080p30 H.264 (TV software x264) | `x264-shared/run.sh`, `h264-software` | live capture verified; RIFE is optional; matched glass-to-glass transport A/B remains pending |
| 7 | 1080p60 target - HTJ2K (experimental) | `jpeg-shared/run.sh` with `htj2k-shared` | B5 replay delivered 16.2 fps with four workers at a 50 Mbps wire budget; live capture verification pending |
| 8 | 1080p60 target - H.264 (TV software x264) | `x264-shared/run.sh`, `h264-software-60` | HDMI capture reached about 59.5 fps; user saw about 35 fps in the default slice-threaded mode |
| 9 | 1080p60 H.264 (TV GPU, experimental) | paired worker, or `x264-shared/run.sh`, with `gpu-shared`, `h264-gpu-60` | `qp=14` accepted by the user, later fixes not judged yet; about 60 fps at 40 Mbps and 55-58 at 60 Mbps in motion; [current work](#current-work-tv-gpu-h264) |

`is_jpeg_codec()` handles IDs 1–5. The TV-encoded 1080p H.264 modes (6, 8 and 9)
share the H.264 receiver. `sender.cpp` maps IDs to `--codec` names for
the direct desktop launcher. HTJ2K and the earlier custom codec have
separate benchmark notes. [HTJ2K](../tools/diagnostics/htj2k/README.md#experimental-desktop-mode) ·
[Temporal tiles](../tools/diagnostics/temporal-tiles/README.md)

## Current work: TV GPU H.264

The Mali GPU does motion search, prediction, transforms and reconstruction.
Three CPU threads write the CAVLC bitstream while the GPU works on the next
picture, and raw pictures go out as framed UDP with no container.
[Design, measurements and history](../tools/diagnostics/gpu-mpeg2/README.md)

| | First live version | Improved version |
| --- | --- | --- |
| Luma PSNR against x264 ultrafast at equal bitrate, two game clips | 3-6 dB behind | 0.9-1.5 dB behind |
| Live frame rate | 59.6 fps | 59.7 fps |
| GPU per picture during motion | about 9 ms | about 15 ms, peaks of 16-18 ms |
| Capture to sent during motion | about 25 ms | 30-34 ms |
| Refresh sweep | constant | only after a reported loss |

Live rows are 40 Mbps, whole-pixel motion, without audio. Each stage must
average under 16.7 ms; the GPU is the limit.

The TV reports the Switch 2 input as 3840x2160 at 60 Hz with high frame rate
off. Query it with `luna://com.webos.service.videooutput/getStatus`.

The legacy SSH path does not synchronize capture to that signal. With
`PICCAP_VSYNC=off` (its default) a thread sleeps 1/60 s, then copies whichever buffer
`libvtcapture` calls current. `PICCAP_VSYNC=on` polls about every 1 ms for a new
buffer address instead and is unmeasured. The paired server's own capture program is synced.

The version accepted before the paired server builds on the improved version with a lower QP limit
(`qp=14`) and an automatic `saving` level that trims the motion search while the
GPU averages above 15.3 ms. The user accepted it on 2026-12-09 after playing Fire
Emblem with the slider at 60 Mbps. Over 160 moving seconds the client received
58.0 pictures per second and showed 57.4, of which 29.8 were new, so the game runs
at 30 fps there. The sender averaged 58.3 fps and skipped 281 captures in 212 s.
Capture to sent was often 50-60 ms in busy seconds. At 40 Mbps the sender held
about 60 fps with almost no skips, at about 40 ms.
[Details](../tools/diagnostics/gpu-mpeg2/README.md#30-fps-games)

### Quality and capture update, 2026-12-09

The user reported blocky wall textures and flicker in GPU mode after the move to the
paired server. These changes were first tested on the B5 as three replaced files on
0.2.5. Package 0.2.6, installed by another session, includes all of them. The 0.2.5
originals are still on the TV in `/media/developer/tvstream-backup-0.2.5`.

- **Encoder settings.** The worker passed `half=0`, so QP never went below 24. It now
  passes the accepted `half=0:qp=14` and three threads.
- **Encoder flicker.** `s2.bits=6` (was 1) stops vectors following coding noise on still
  texture. [Measurements](../tools/diagnostics/gpu-mpeg2/README.md#texture-flicker)
- **Relay.** The worker asks for a 4 MB receive buffer and logs its drops when a stream
  ends. Three live runs (34-44 s, 60 Mbps setting, with audio) had no relay drops and no
  incomplete pictures. The B5 had counted 1,239 UDP receive-buffer drops before the
  update; which socket lost them is unknown. The saved live streams decoded without
  errors. `tv-stream-client.log` now has
  `incomplete` and `missing` pictures per second.
- **Capture.** `tv-stream-capture` waits for LG to switch buffers, and falls back to the
  timer if that never happens. A third argument `timer` forces the timer. It logs fps,
  late pictures, copy time and `changed_during_copy` (possible tearing) every 10 s.

| B5 capture | Timer | Synced |
| --- | ---: | ---: |
| Capture fps | 59.6 | 59.9-60.0 |
| Frames changed during the copy | 3 in 40 s | 0 in 70 s |
| Buffers missed, modelled on a 15 s trace of switches | 28-31 | 0 |
| Average wait for the timer, same model | 8.3-8.6 ms | under 1 ms expected |

LG switches its three buffers in order every 16.1 ms and pauses one interval about
twice a second, so 32 ms gaps are normal. In the trace every Fire Emblem picture
appeared in exactly two buffers. Copying a frame takes about 1.3 ms.

Update 2026-12-10: the skips that followed were in the encoder, not in capture; see
[Start here](#start-here). Earlier note: in busy Fire Emblem scenes at the 60 Mbps setting the sender averaged about
55 fps, skipped about 4 captures per second and took about 54 ms from capture to sent
(timer run; the synced run had too little motion to compare).

### GPU optimization pass, 2026-12-10

- **B5 GPU (read from sysfs):** Mali-G57 **MC1**, one shader core, r0p1, kbase `r51p0`.
  No devfreq or OPP table, so the clock is fixed; LG bootcode sets 796.5 MHz, which
  matches the probe's 25 G FMA/s. GPU time is real single-core work.
- **Source changes**, in `tools/diagnostics/gpu-mpeg2` (originals in
  `build/gpu-opt/src-orig/`):
  - **Slices:** 4 → 6, to balance CAVLC on 3 threads. One constant in `gpu-encoder.h`,
    `smooth.comp` and `h264.glsl`.
  - **Barriers:** compute→compute between stages instead of ALL_COMMANDS, one
    compute→host barrier at the end.
  - **Timestamps:** stage timestamps are optional. They are off in `gpu-shared` unless
    `stamps=1`, so the log's motion, luma and chroma columns read 0. They stay on in
    `gpu-h264` unless `GPU_STAGE_TIMES=0`.
  - **Motion shaders** (`wide`, `coarse`, `search`, `smooth`):
    - `mediump` samplers (Arm: full-rate 64-bit returns)
    - two costs per word in `subgroupAdd` (half the quarter-rate CLPER steps)
    - FP16 sums in pairs

  `h264.glsl` keeps full-precision samplers because it reconstructs pixels.
- **PC checks:**
  - The barrier and timestamp change alone (4 slices) gave byte-identical streams and
    reconstructions on four clips.
  - With all changes, reconstruction PSNR moved -0.15 to +0.25 dB and bitrate +0.0 to
    +0.9% at QP 14 (`build/gpu-opt/score.py`).
  - Speed must be measured on the TV.
- **PC exact-decode check is broken:** with Mesa 26.2.7 in the dev image,
  `verify-h264.sh` fails for every build, including the accepted `build/gpu-mpeg2`.
  FFmpeg 9.0.2 and OpenH264 agree with each other, not with the GPU reconstruction. So
  the PC GPU's reconstruction is off; the stream itself decodes consistently. Verify
  exactness on the B5 until this is understood.
- **On the B5 (2026-12-10):** both builds decoded exactly with FFmpeg, 30 pictures
  each of game1, game2, pan and cuts (`build/gpu-opt/tv-exact.sh`). Offline throughput
  (`--recon` on, QP 14) for base → new:
  - game1: 46.8 → 51.5 fps
  - game2: 43.3 → 47.2 fps
  - pan: 62.0 → 61.4 fps
  - cuts: 63.1 → 65.8 fps

  Live timing is not measured yet.
- **Mali Offline Compiler** (Performance Studio 2026.5, r51p0 backend as on the TV, live
  specialization constants; results in `build/gpu-opt/malioc/`):
  - `search`: work registers 59 → 32 (full occupancy), arithmetic cycles -25 to -29%.
  - `smooth`: 64 → 55 registers, arithmetic cycles -17 to -21%.
  - Unchanged and still spilling to the stack at 64 registers: `h264-luma` (128 bytes),
    `h264-chroma` (80), `h264-intra` (64), `coarse` (20). These are the next targets.
  - `wide` and `coarse` are texture-bound; the rest are arithmetic-bound, except
    `pyramid` and `intra`, which are load/store-bound.
- **Spill removal (later the same day, from the Codex agent's `build/gpu-opt/codex-regs.diff`,
  now applied to `h264.glsl` and `coarse.comp`):**
  - malioc: stack 0 in luma, chroma, intra and coarse (was 128/80/64/20 bytes); coarse 64 → 32
    registers; luma arithmetic cycles -41%.
  - PC: byte-identical output to the previous build on four clips.
  - B5: FFmpeg decodes exactly on four clips.
  - B5 live-like timing (`build/gpu-motion/tv.sh`, 300 pictures, 40 Mbps, two passes each)
    against the previous build, per-stage p50 ms:
    - luma 2.30 → 1.96, chroma 1.83 → 1.40, intra 3.4 → 2.6
    - GPU total p50/p95: game1 14.5/15.5 → 13.5/13.9; game2 14.9/15.8 → 14.1/14.4
  - The faster build stays below the `saving` threshold, so it also keeps the full
    `smooth2` pass (3.6 ms) that the slower builds cut to about 3.0. That pass shows as
    slower but gives better motion (mean QP 22.6 against 22.8).
  - Alternative from the Claude agent, also clean but costlier per malioc:
    `build/gpu-opt/claude-regs.diff`.
- **No Mali emulator exists.** QEMU can run the ARM CPU code but not the GPU; use
  malioc for per-shader cost and the B5 for exactness and timing.
- **Dropped after reading Arm, Mesa and LG sources:** second queue, indirect dispatch,
  memory-type changes, single-dispatch intra wavefront. Notes in
  `build/agent-reports/SUMMARY.md` and `build/agent-reports/docs-*`.

### Builds

| File | Contents |
| --- | --- |
| `build/gpu-opt/all/gpu-shared` | Sources now in the repo, not on the TV: 0.2.7 plus six slices, compute-only barriers, optional stage timestamps (`stamps=1`), 16-bit motion samplers, packed subgroup sums. See [GPU optimization pass](#gpu-optimization-pass-2026-12-10) |
| `build/gpu-motion/gpu-shared` | In the 0.2.7 package, not installed: wide motion search and three slots |
| `build/gpu-direct/gpu-shared` | Installed on the B5 in 0.2.6: flicker fix and optional direct input |
| `build/gpu-dev/gpu-shared` | Flicker fix without direct input |
| `build/gpu-mpeg2/gpu-shared` | Older accepted sender, with neither. The legacy `desktop.sh run` uses it |
| `build/gpu-mpeg2/gpu-shared-previous`, `before-quality/` | Before `qp=14` (needs `H264_GPU_PARAMS=half=0`), and the first live version |

- **`tools/dev/tv.sh package` takes `build/gpu-mpeg2/gpu-shared` by default**, which would
  undo the flicker fix. Set `H264_GPU_BINARY=$PWD/build/gpu-motion/gpu-shared` until the
  user accepts the new picture, then copy that file to `build/gpu-mpeg2/`.
- Build candidates with `GPU_BUILD_DIR=$PWD/build/NAME tools/diagnostics/gpu-mpeg2/build-gpu.sh`.
  Without `GPU_BUILD_DIR` the script overwrites `build/gpu-mpeg2`.
- `H264_GPU_PARAMS` sets encoder options in both launchers. `H264_GPU_BINARY` selects a
  sender for `desktop.sh run` and for packaging; `run-paired` always uses the one on the TV.

Test helpers, all run from the repository root and kept in the ignored `build/gpu-dev`:

- `tex.py`, `flick.py` and `flick2.py` score low-contrast texture, block edges and flicker on
  PC replays. They need Python with numpy, which neither the host nor the dev image has;
  use a virtual environment. `rd.py` compares bitrate and PSNR with x264.
- `live2/paired.sh NAME SECONDS --codec h264-gpu-60 --bitrate 60` saves a paired stream and
  the TV's log without the desktop client. The client must be closed, since both use
  UDP 5600.
- `build/gpu-motion` (fast pans and the third slot): `fastpan.py` makes sliding-pan clips,
  `pan.py` and `real.py` score builds on them and on recorded clips, and `tv.sh` times GPU stages on the idle TV.
  `replay.sh` feeds a clip through the live sender, and `direct.sh` runs direct mode through
  the real capture program with a fake LG library (`fakevt.c`, `pairrun.c`). `log.py` summarizes
  a sender log. `orig/` holds the sources before the change, and `baseline-live-2241.log` is the
  user's 50 fps session.
- `captest/` runs the capture program against a fake LG library on the PC
  (`fake.c`, `ring.c`), and holds the buffer-switch tracer (`probe.cpp`, `run-probe.sh`).
  `probe.cpp` is a copy of an older capture program.
- The TV keeps the log of the latest stream only: `tools/dev/tv.sh 192.168.1.166 logs`.

### Next steps

1. Finish the comparison with software x264 in [Start here](#start-here).
2. Install and live-test 0.2.7 as described in [Start here](#start-here). Then compare
   [direct GPU input](development.md#experimental-direct-gpu-input) with the normal path on
   the same moving scene. It saved about 1 ms of copying in a benchmark. Check skips and the
   age of each picture as well as fps.
3. If captures are still skipped at 60 Mbps, check the sender log for slow sends. Large pictures
   from 30 fps games carry about two pictures' worth of data. The third slot hides
   short bursts only. The `saving` control rarely helps because easy repeated pictures lower
   the GPU average; making it ignore them is untried. Wrapping clip replays show that
   the first picture after a cut at `qp=14` can take up to 50 ms to send.
4. Send each of the four slices as soon as it is coded. The sender now waits for
   all four. This needs per-slice reassembly in the client and in
   `x264-shared/frames-recv.py`. The estimated gain is 2-4 ms. The paired relay
   forwards packets unchanged.
5. Reduce block edges in fast 60 fps motion at 40 Mbps, where they are still stronger than
   x264's (edge ratio 1.4-1.5 against 1.3 on recorded clips). This is the likely remaining cause of blocky walls. In-loop deblocking is the likely fix but the GPU has
   little time left. **Preview deblocking** in the client is an option to compare now.
6. Raise the bitrate to 70-80 Mbps. The paired worker paces video at 82 Mbps, the legacy
   path at 92. Confirm the link leaves room for audio and encryption.
7. Try the hardware encoder on part of the picture. It ran synthetic 960x1088 at
   71 fps alone. Compare its quality on the game clips first. Never send it
   input wider than 1280; that has coincided with TV reboots.
8. Later: replace CAVLC and other H.264 parts with a custom format and decoder.
   The PC must still reconstruct exactly the TV's reference picture.

## Next JPEG trial

Shifted-copy JPEG is available as an opt-in tiled sender and receiver
mode. The offline equivalent is `jpeg-bench --mode tiles --motion`.
It estimates one even-pixel translation within ±32 pixels per picture.
A tile can copy a shifted region of the prior reconstruction when
both a raw reference check and a sampled decoded-pixel check pass.
Ordinary JPEG atlases carry replacements for the other changed tiles.

At Q44 the desktop pan replay went from **57.41 to 23.45 Mbps** at a
projected 60 fps, with VMAF **97.53 to 97.59**. P95 update size fell
from 119,906 to 111,432 bytes. The pan with a stationary overlay went
from **56.03 to 24.42 Mbps**. The Bunny excerpt selected zero shifted
copies. The estimate for planning plus the slowest atlas rose from
**2.63 to 5.00 ms** on the pan. These offline results exclude transport,
presentation and the cost to maintain a decoded reference on the TV.

The two-tier JPEG quality experiment scored 97.10 VMAF at 57.43 Mbps
on the pan. Tiled WebP method 2 reached 97.62 at 56.01 Mbps, with a
16.18 ms desktop estimate for planning plus the slowest atlas.
Tiled JPEG XL effort 2 scored 95.54 at 55.17 Mbps with a 16.22 ms
estimate. Whole-frame SpeedHQ scored 90.89 at 54.81 Mbps. Earlier
JPEG XS atlases scored 84.17 at 47.45 Mbps against tiled libjpeg's
94.73 at the same rate. Use the existing adaptive tiled JPEG mode as
the control for the live trial.

The desktop receiver and ARM64 sender build passed. The live sender
reconstructs the same reference as the desktop and wraps each update with
its prior sequence. The desktop loopback decoded 179 of 179 transmitted
motion updates. When update 4 was omitted, the decoder held the previous
picture until refresh 61 and resumed. A full refresh also re-established the
reference after a sender sequence restart at the protocol layer.

The optimized B5 ring replay delivered **33.9 fps** with shifted
copies versus **57.6 fps** with the adaptive control. Shifted copies
held Q44 and averaged **20.33 Mbps**. The control dropped to Q35 and
averaged **49.77 Mbps** under the same 50 Mbps target. The shifted
sender spent **9.87 ms** per update reconstructing its reference.
Desktop decoding succeeded for every received update in both runs.
Keep shifted copies opt-in. The replay covers the B5 sender,
network and desktop decode. Live HDMI capture, display cadence and
glass-to-glass latency remain separate measurements.
[B5 replay measurements](../tools/diagnostics/jpeg-tiles/README.md#b5-shared-ring-replay) · [Experimental launch](development.md#run-the-shifted-copy-jpeg-experiment)

[Replay commands](development.md#reproduce-the-shifted-copy-jpeg-replay) · [JPEG benchmark results](../tools/diagnostics/jpeg-tiles/README.md#offline-motion-quality-allocation-and-atlas-codec-experiments) · [JPEG XS comparison](../tools/diagnostics/jpeg-xs/README.md) · [Local comparison crops](../artifacts/jpeg-tile-experiments.png)

## Software x264 at 1080p60

From the repo root, launch with the rebuilt sender and select
**1080p60 target - H.264 (TV software x264)**.

```sh
X264_DIRECT=1 X264_TRANSPORT=frames tools/dev/desktop.sh run 192.168.1.166
```

`X264_DIRECT=1` bypasses FFmpeg's x264 wrapper. Both backends send the same
raw Annex B H.264 in the project's framed UDP transport. The sender uses
a separate paced UDP thread with one access unit in flight and one pending.
When that queue fills, capture can discard older raw frames before encoding.
`X264_DIRECT=0` selects the wrapper, which resets the requested x264 VBV
override from its codec context. Use matched effective VBV sizes for timing
comparisons. On the B5, matched direct and wrapper replays showed no speedup
from bypassing the wrapper. In the client, compare **Complete H.264
pictures** (received) with **Preview** (displayed).

| B5 replay result | Throughput and latency |
| --- | --- |
| 40 Mbps target, four slice workers, synthetic pan | 35.7–36.7 fps and about 42 ms capture to UDP |
| 40 Mbps target, three slice workers, synthetic pan | 35.3 fps and about 42 ms |
| 20 Mbps target, six frame workers, 600-picture pan | 59.4 fps over the steady receive interval, 590/600 decoded, 106 ms mean capture to UDP |
| 12 Mbps target, six frame workers, 600-picture pan | 59.7 fps over the steady receive interval, 598/600 decoded, 98 ms mean capture to UDP |
| 20 Mbps target, eight frame workers, 600-picture pan | 58.3 fps over the steady receive interval, 582/600 decoded, 142 ms mean capture to UDP |

Six frame workers are the throughput option to test live if about 100 ms
of sender latency is acceptable. The 20 Mbps pan still had a 27 ms p95
interframe receive gap. The replay replaces live capture with a paced
shared-memory producer and excludes the renderer. The standard desktop
preset still uses four slice workers. [Desktop launch settings for six frame workers](../tools/diagnostics/x264-shared/README.md#b5-frame-threading-with-more-frames-in-flight)

### Next experiment on the B5

The 40 Mbps pan spends about 26–27 ms per encode call. Slice dispatch to
completion takes about 18.7 ms. The rest is largely input copy (1.8 ms),
low-resolution preparation (2.1 ms), and lookahead (3.9 ms). The last
slice spends roughly 11.2 ms on CPU and 6.4 ms off CPU. A separate trace
counted about 22 involuntary switches on the last slice and almost no
voluntary switches. The counters do not identify the tasks that ran in
those gaps. Nice `0` versus `-5` and changing to fixed unequal row bands
showed no material pan speedup. [Slice and scheduling measurements](../tools/diagnostics/x264-shared/README.md#b5-scheduling-and-slice-timing)

Compare four unpinned slice workers, three unpinned slice workers, and
three slice workers restricted to CPUs 0–2, with the replay producer and
UDP worker assigned to CPU 3. Confirm thread affinity and priority on the
TV. If the kernel exposes scheduler tracing, identify which tasks replace
runnable slice workers. Record decoded frame count, capture-to-UDP latency,
and receive gaps on the same 40 Mbps pan and `testsrc2` replays. Record
median and p95 where available. CPU affinity alone leaves the TV's other
processes free to use those cores.

On December 9, the read-only SSH preflight timed out. The diagnostic
sender built at `build/x264-affinity/x264-affinity` names the UDP worker and
can pin that worker to CPU 3. The comparison has yet to run. When the TV
is reachable, check the capture lock before starting. Existing diagnostic
sources and replay logs live in the ignored `build/x264-scheduling`,
`build/x264-workers`, and `build/x264-depth` directories.

## Earlier low-latency 1080p30 H.264 work

User feedback: x264 1080p30 looks clearly better than MJPEG, but latency
rose. MPEG-TS can hold a video PES until the next begins. The earlier
125 ms VBV setting and 1 s IDR interval also allowed larger bursts.

Initial implementation and headless verification:

- `x264-shared/encoder.c`: destination `frames://IP:PORT` skips MPEG-TS
  and sends each access unit in the JPEG-style fragments (12-byte header:
  big-endian seq, total size, offset; 1,200-byte payloads), paced at
  92 Mbps (`jpeg-tiles/pacer.h`). Optional 9th arg = `x264-params`.
- `x264-shared/run.sh`: `X264_TRANSPORT=frames` rewrites the runner's
  `udp://...` destination to `frames://IP:PORT`; `X264_PARAMS` passes through.
- `desktop-sender.sh` (`h264-software`): `X264_TRANSPORT=frames`,
  requests `deblock=1:cabac=1:intra-refresh=1:keyint=30:vbv-bufsize=<2 frames>`,
  4 threads, ultrafast, zerolatency, bitrate from the client slider.
- Client `Receiver::start`: for ID 6, reuses the JPEG fragment reassembler
  and pushes complete AUs into `appsrc ! h264parse ! avdec_h264`. Both ID 6
  transports use four slice-decoding threads to avoid frame-thread buffering.
  `X264_TRANSPORT=mpegts` now selects MPEG-TS in both the sender and receiver.

Headless result (15 s, 20 Mbps, HDMI 2 with motion): 445/445 frames
complete, decodes cleanly (H.264 Main 1920x1080), 29.64 fps,
send_failures=0, mean 73 KB / p95 86 KB / max 129 KB per frame, first to
last fragment 6-11 ms at the PC. TV `callback_to_udp` was 37 ms (submit
26 ms) versus 18 ms for an earlier MPEG-TS run, but that run was a nearly
static scene (1.4 MB total vs 32.5 MB) and the new figure includes paced
wire time, so the two are not comparable yet. Measure both transports on
the same content before concluding.

Desktop replay of `build/x264-sweep/framed.264` fed one Annex B AU at a
time through GStreamer. Median/p95 push-to-decoded-frame time was
5.34/6.40 ms with one decode thread and 1.98/2.43 ms with four slice
threads. Both produced 445 frames and emitted the first picture on the
first AU. SPS/PPS appeared at AU 0 and every 30 AUs after that. Starting
replay at zero-based AU 20 produced its first decoded picture at AU 30.
This test measured client decoding on a saved file, before SDL upload,
upscaling or presentation. It did not establish when a late-joining
picture became artifact-free.

An isolated container loopback test exercised the desktop receiver over
UDP. It decoded 30 of 30 framed H.264 pictures, 28 of 30 MPEG-TS H.264
pictures before stream shutdown, and 30 of 30 standalone JPEG pictures.

Remuxing the same AUs into MPEG-TS for replay produced its first
decoded picture when the third PES was submitted. With
`omit_video_pes_length=0`, the first appeared on the second PES,
and only 50 of 445 PES packets carried a nonzero length. Most AUs were
too large for the 16-bit PES length. Keep framed UDP as the default.

Remaining 30 fps transport comparisons:
1. Repeat capture with a looping HDMI motion clip (TV must be idle; check
   `/var/lib/webosbrew/tv-stream/.capture-test.lock`):
   ```sh
   python3 tools/diagnostics/x264-shared/frames-recv.py 15800 build/x264-sweep/framed.264 40 &
   STREAM_PORT=15800 DIRECT_PREVIEW_SECONDS=15 tools/diagnostics/direct-mjpeg/desktop-sender.sh \
     192.168.1.166 --send-only --codec h264-software --resolution 1080p --bitrate 20 --input 2 --video-only
   ```
   Expect `Shared x264: ... live_fps≈29.9 ... transport=frames send_failures=0`
   and the file to decode with ffprobe.
2. Compare the default desktop launch with
   `X264_TRANSPORT=mpegts tools/dev/desktop.sh run TV_IP` on ID 6. Use the
   same clip, bitrate, input, picture size and scaling filter. Record both
   screens in one high-speed camera shot using a visible frame counter.
   Compare median and p95 glass-to-glass delay, skipped frames and audio
   sync. Include hardware H.264 at the same preview size as a latency baseline.
3. If encode and send regularly exceed the 33.3 ms capture period, sweep
   bitrate and `cabac=0/1` while recording TV submit time, wire span and
   frame skips. Compare the same content so a faster encode can be weighed
   against the extra wire time it may take to match quality.

## Upscaling and frame generation

- **MJPEG**: Start with **Bicubic (anti-ringing)** in Settings. This
  clamps Catmull–Rom overshoot to the range of the four neighboring
  source texels. It limits halos introduced by scaling. For visible
  JPEG block boundaries, compare the existing quantizer-based deblock
  before scaling, and measure the CPU cost at 60 fps. Tearing should
  be investigated in capture by comparing `PICCAP_VSYNC=on/off`.
- **H.264**: A/B a small Anime4K `Restore` plus one `Upscale_CNN_x2`
  chain against FSR 1 and anti-ringing bicubic at the same output size.
  Use animation, moving game HUD/text and natural footage. Try the
  upstream shaders in mpv `gpu-next` on a capture before integration.
  Their multi-pass hook format needs a compatible shader runner such as
  libplacebo or a port to the SDL GPU passes.
  [Anime4K shader guidance](https://github.com/bloc97/Anime4K/blob/master/md/GLSL_Instructions_Advanced.md),
  [libplacebo shader hooks](https://libplacebo.org/custom-shaders/).
- **Frame generation**: The desktop has an opt-in **RIFE frame generation
  (2×)** switch for 1080p30 H.264. RIFE v4.6 runs on the PC's Vulkan GPU
  at source resolution before upscaling. The scheduler delays original
  pictures by 33.3 ms and gives inference about 16.7 ms at a steady 30 Hz
  input. It skips late midpoints, long gaps, and likely scene cuts.
  **Stream diagnostics** reports how many generated frames make it to the
  preview. Test the mode with moving HUDs, scene cuts and fast pans, then
  compare delay and A/V sync with interpolation off. PCM uses its existing
  audio buffer, so the new picture delay can shift sync.
  [RIFE ncnn Vulkan](https://github.com/nihui/rife-ncnn-vulkan).

  On 2026-12-07, a live HDMI 2 test streamed framed H.264 at 1080p30
  and 20 Mbps to the desktop receiver and RIFE scheduler on a Radeon
  RX 6750 XT. Across two 4-second RIFE-on intervals, the scheduler
  delivered 223 original frames and skipped all 218 scheduled midpoints.
  RIFE-off intervals delivered 230 originals in eight seconds. The
  sender averaged 28.60 fps and reported seven send failures over the
  22-second capture. A saved-pair timing test on the same GPU measured
  median/p95 RIFE processing with color conversion of 66.2/71.6 ms at
  1080p, 39.5/47.4 ms at 720p, and 31.4/34.1 ms at 540p. These tests
  ran headless and excluded upscaling and presentation.

## Key components added this session

- **Cached Huffman JPEG** (`jpeg-tiles/jpeg-encoder.h`): optimal tables
  from a periodic two-pass encode, completed for all symbols, reused at
  default speed. -29% bytes at +0.5 ms on simple frames, -8.6% on detailed.
  Default for fixed/adaptive JPEG; `TVSTREAM_STANDARD_HUFFMAN=1` disables.
- **Tile codec** (`tile-codec.h`, `tile-decoder.h`, `tile-sender.c`):
  64x64 tiles, change detection vs last-sent pixels, refine still tiles to
  Q90, rotating refresh, atlas JPEGs in a `TVT1` container. Adaptive mode 4
  steers quality on rate (EMA) and bursts (>12 ms wire time). Skips capture
  frames while the link is busy (freshest-frame scheduling).
- **Pacing** (`pacer.h`): TV NIC driver has no BQL; video bursts filled
  the TX ring and delayed audio. All video senders pace at 92 Mbps.
- **Audio**: TV `pcm.h` uses SO_PRIORITY 6/DSCP EF, SCHED_FIFO, 100 ms ALSA
  buffer; `pcm-sender.c` is the standalone sender for H.264 modes. Client
  `pcm-player.cpp` (SDL3 audio stream) prebuffers 30 ms and steers the
  buffer low point to 6 ms with +/-0.2% rate change (drift + jitter).
- **Deblocking** (`deblock.h`): H.264-style, strength from each JPEG's
  quantizer (per 16x16 for tiles). Barely activates at Q75+, so user saw
  little difference; the visible artifacts were mostly capture tearing and
  softness, not blocking.
- **Launcher robustness**: `x264-shared/runner_lock.py` (used by both
  `jpeg-shared/run.sh` and `x264-shared/run.sh`) waits up to 10 s for the
  capture lock and clears it when the owner PID is dead; also lifts the
  runner's 999 s session cap (desktop now asks for 24 h; it used to stop
  1080p streams after 300 s). `desktop-sender.sh` kills the other mode's
  capture service (`tvstream` vs `tvstream4k`) before each session because
  a finished session keeps HDMI capture and starves the other service.
- **Client fixes**: sequence restart detection (large backwards jump =
  new stream; fixed frozen picture after quality/codec change), libjpeg
  via pkg-config, tile decode path, PCM player, H.264 framed path.

## Hardware findings (see tools/diagnostics/hw-encoder-probe/README.md)

- The live B5 device tree reports Realtek `rtd2885p`. All four CPU MIDRs
  are `0x411fd090`, corresponding to Cortex-A73 r1p0. The CPU frequency
  policy tops out at 1.8 GHz. Userspace exposes NEON, crypto, and CRC32.
  The feature registers expose no dot product, I8MM, or SVE.
  [Live CPU inventory](b5-media-inventory.md#cpu-features-and-private-device-nodes)
- Only one hardware encoder: Realtek H.264 on `/dev/video24`. One shared
  engine (~300k macroblocks/s); two sessions split it.
- A direct 1920x1080 encode stalled and the TV rebooted. The 1920x368
  test was interrupted by a reboot with inconclusive attribution.
  960x1088 works (71 fps; two concurrent
  sessions 44+37 fps), so a 2-tile hardware 1080p30 is possible but was
  shelved in favour of software x264.
- Mali-G57 Vulkan exposes graphics, compute, and transfer queues with no
  Vulkan Video extensions. FFmpeg `h264_vulkan` requires Vulkan Video;
  the [GPU encoder](#current-work-tv-gpu-h264) uses compute shaders. PyroWave
  ran at roughly 19 fps at 1080p. The best tested shader variant took
  37 ms of GPU encode time, above the 16.7 ms budget.
  [Vulkan probe](../tools/diagnostics/hw-encoder-probe/README.md#vulkan-video) ·
  [PyroWave timing](pyrowave-benchmark.md#quantization-shader-experiments)
- yah264 is 6-10x slower than x264 on the A73 (`tools/diagnostics/yah264/README.md`).
- TV kernel has `r8152` built in: an RTL8153 USB gigabit adapter could lift
  the 100 Mbps cap. Untested.

## Known issues and open questions

- **Direct capture compatibility**: since 0.2.7 the GPU input handoff carries three slots
  (version 2). A 0.2.6 capture program paired with a 0.2.7 sender, or the reverse,
  fails cleanly in direct mode. Package both together.
- **Capture tearing**: the paired server's synced capture showed no changes during
  copies on the B5. The legacy SSH path still runs with VSync off and can tear
  on motion. There, `PICCAP_VSYNC=on` is now configurable in `jpeg-shared/run.sh`
  and `x264-shared/run.sh`; cost (fps, latency) not yet measured.
- Desktop deblock costs 3-6 ms/frame on one PC core (receive thread).
- `tools/diagnostics/x264-shared/sweep.sh` receivers now use
  `timeout -s KILL` (FFmpeg ignores TERM while blocked on UDP).
- Anime4K is pending a GPU quality trial. The current RIFE path misses
  the live midpoint deadline on the Radeon RX 6750 XT.

## Operational gotchas

- The TV may show an OLED "screen restoration" prompt and reboot; that
  needs the physical remote. Distinguish from crashes via
  `/var/spool/faultmanager/crash/`.
- Only one capture session at a time; check the lock and whether the
  user is streaming before live tests. Ask before interrupting.
- BusyBox on the TV: no `date +%N` (use `/proc/uptime`), no `ethtool`.
- `pkill -f PATTERN` from a shell whose own command line contains the
  pattern kills that shell; kill by PID.
- `tools/dev/desktop.sh exec` consumes stdin; redirect `< /dev/null`
  inside `while read` loops.
- TV `/tmp` is RAM (~700 MB); raw 1080p frames are 3.1 MB each.
- Auto-off on the TV is currently disabled for testing. Restore it with
  `tools/dev/tv-awake.sh off`.
- Check GPU shader changes on the TV as well as the PC, using gameplay clips.
  One version was correct only on the PC, and easy clips hid slow searches.

## Reference docs

- `tools/diagnostics/jpeg-tiles/README.md` - Huffman, tiles, adaptive, deblock, replay tools
- `tools/diagnostics/jpeg-shared/README.md` - JPEG sender, audio jitter, capture services
- [Shared x264 sender](../tools/diagnostics/x264-shared/README.md) - desktop modes, scheduling traces, and buffered replay results
- `tools/diagnostics/gpu-mpeg2/README.md` - TV GPU H.264 encoder
- `tools/diagnostics/hw-encoder-probe/README.md`, `docs/b5-media-inventory.md`
- `docs/development.md` - container build workflow

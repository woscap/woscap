# Format diagnostic: what each TV can stream

## Implemented

The browser uses a fixed list with adaptive JPEG tiles as the default. Setup
checks capture registration. The player's **Diagnostic tool** collects the
read-only inventory described below and tries each encoder
([what it runs](#built-so-far)).

## Format checks

Proposed. [Supporting more TVs and more versions](compatibility.md) describes how
the results choose an encoder and reach the player. This section describes the
checks themselves.

1. **When it runs:** after install, from the TV app ("Checking what this TV
   can do…", aim for 10–30 s), and again after an app or firmware update.
   **Check again** reruns it. Results go to the state directory, tagged with
   the app and firmware versions.
2. **What it checks**, each encoder in its own process with a timeout:
   - capture: HDMI capture registered (today's `manage.sh setup` check), the
     UI capture fallback, the 4K-to-1440p path;
   - **starts:** binaries present; for GPU H.264, a Mali Vulkan driver,
     `/dev/mali0`, a subgroup size of at least 16 and the required features
     ([GPU portability](research/gpu.md#portability-to-other-mali-gpus-2026-12-12));
   - **correct:** encode fixed test pictures and have the CPU recompute a
     sample of macroblocks from the coded levels, compared with the GPU's
     reconstruction. A mismatch turns the format off;
   - **fast enough:** time per picture, mapped to 60 fps, 30 fps or not
     offered, for GPU H.264, software x264 and MJPEG.

## TV report: community data collection

The inventory and a first version of the checks are implemented
([built so far](#built-so-far)). The exactness tests and benchmarks are proposals.

We have one TV, a B5. This is an open-source project, so other TVs are
covered by their owners: the client runs a probe, diagnostics and benchmarks
on the TV and saves one text file, which the owner attaches to an issue. The
same code later feeds the format list above, so nothing is written twice.

### Rules

- **Never crash a TV.** No step may do anything that has coincided with a
  reboot or hang on the B5, or that changes kernel or driver state. On
  unknown hardware, a step that is not known to be safe does not run.
- **Keep the B5 as fast as it is.** The report runs only on request, never in
  the background or during a stream. Code the GPU sender shares with it runs
  once, before the first picture. B5 builds must keep byte-identical
  SPIR-V and streams, and the same stage times (`build/gpu-opt/tv-exact.sh`,
  `build/gpu-motion/tv.sh`) after any change made for other TVs.
- **Each step in its own process with a timeout.** The probe writes and
  syncs the report section by section to the state directory. If the TV
  hangs or reboots, the next run finds the unfinished report, includes it,
  names the step that did not finish and skips that step until the app
  version changes.
- **No personal data.** No serial numbers, device IDs, MAC or IP
  addresses, network names, paired computer or browser names, or keys.
  The report is plain text, and the client asks the user to read it before
  sharing it.

### Levels

The client's context menu (the desktop's `stream-actions` popup and the
browser's stage menu) gets **TV report…** with these choices:

| Level | Takes | Stops a stream | What it runs |
| --- | --- | --- | --- |
| Probe | seconds | no | Read-only: files, sysfs, library symbols, driver queries that submit no work |
| Checks | under 30 s | yes (capture lock) | Starts each format's components briefly: Vulkan device and shader creation, a few captured pictures, an exactness test |
| Benchmarks | 1–2 min | yes | The timings below on a fixed, generated test clip |
| Hardware encoder capabilities | seconds | no | Opt-in, read-only queries (below) |

The controller gets a `report` operation that starts the run and returns a job
ID, and `report-status` that returns progress and, at the end, the file. The
existing `logs` operation is the model. The probe ships in the IPK as
`woscap-probe` (shell plus small static helpers).

### What it collects, and where each item came from

**Identity and environment** (all levels)

| Item | Why (B5 source) |
| --- | --- |
| Model name, firmware and webOS version (`systemproperty/getSystemInfo`: `modelName`, `firmwareVersion`, `sdkVersion`), device tree `compatible`, machine and OTA prefix, `uname -r -m` | Maps the report to [lg-tv-gpus.md](research/lg-tv-gpus.md). The B5 is `rtk,rtd2885p`, k24n, W25H |
| App, controller and sender versions | Matches results to builds |
| Kernel bitness, ELF class and float ABI of `libmali.so`, `libvtcapture.so.1`, `libdile_vt`, `libhalgal.so.1`, and which dynamic loaders exist | Decides ARM64 or ARMv7 builds and softfp or hard-float ([capture](research/capture.md#hdmi-capture-and-platform-coverage)) |
| Running as root, Homebrew Channel and boot hook present, capture Luna role installed (`manage.sh setup`) | Install problems |

**CPU and memory** (Probe): `/proc/cpuinfo` features, `MIDR` of each core,
`AT_HWCAP`, cpufreq policies and frequencies, `MemTotal` and `MemAvailable`
(`build/media-inventory/cpu-probe`, [media inventory](b5-media-inventory.md#cpu-features-and-private-device-nodes)).

**GPU** (Probe, no GPU work submitted)

- sysfs: GPU ID and revision, core mask, kbase version, devfreq and its
  frequencies (the B5 has none: fixed 796.5 MHz).
- `/dev/mali*`, `/dev/dri/*`, Vulkan ICD files, and whether `libmali`
  exports `vk_icdGetInstanceProcAddr` (`probe-tv-vulkan.sh`). For the
  C series this is the open question.
- Vulkan (`gpu-caps.c`, `vulkan-video-probe.c`): API and driver version,
  queue families, extensions, `shaderFloat16`, `shaderInt16`, 8- and 16-bit
  storage, dot product, **subgroup size and supported operations**, subgroup
  size control, shared memory and workgroup limits, DMA-BUF and DRM-modifier
  support, AFBC layouts, video queues.
- EGL and OpenGL ES vendor, renderer, version and extensions, for a possible
  GLES compute backend on GPUs without Vulkan.

**Capture** (Probe lists, Checks run)

- Probe: which capture libraries exist and their checksums,
  `/sys/class/video4linux/*/name` (sysfs only, no device opened), the HDMI
  input mode (`videooutput/getStatus`).
- Checks: two seconds each of HDMI at 1080p (if an input has signal), the UI
  framebuffer and Luna screenshots. Reports fps, copy time, late pictures,
  `changed_during_copy` and all-black pictures (HDCP or DRM). A 1440p check
  looks for pixels written beyond x=1920, the B5's direct-1440p bug
  ([1440p output](b5-media-inventory.md#driver-diagnosis-and-working-1440p-output)).

**Audio** (Probe lists, Checks run): `/proc/asound/cards` and PCM devices; a
two-second PCM capture.

**GPU encoder** (Checks): the GPU sender's startup gate (device creation,
required features, subgroup size) and which shader set it would choose
(`vk-sg16`, `vk-sg8`, `vk-sg4` or none), with the reason for any refusal. The
full test is the [GPU encoder verdict](#gpu-encoder-verdict) below.

**Benchmarks** (fixed generated clip: same pictures on every TV; run on the
B5 too, as the reference)

| Benchmark | From |
| --- | --- |
| GPU throughput: FP32 and FP16 FMA, bilinear samples, image stores (`gpu-bench --probe`) | B5: 25 G, 32 G, 3.2 G and 0.5 G/s |
| GPU H.264 at 1080p and 720p: the [verdict](#gpu-encoder-verdict) runs, per-stage times (`stamps=1`) and CPU CAVLC time | [GPU README](../tools/diagnostics/gpu-mpeg2/README.md) |
| MJPEG per-worker encode time and size at fixed quality, 1080p and 1440p | [jpeg-shared](../tools/diagnostics/jpeg-shared/README.md) |
| Software x264 1080p30 and 60 | `x264-shared` |
| 4K-to-1440p downscale (B5: 8.8 ms) and NV12 copy bandwidth | [1440p study](research/1440p.md) |
| Network interface link speeds | 82 Mbps pacing on the B5's 100 Mbps link |

A generated clip is less realistic than gameplay, but it is the same
everywhere, so each TV's times can be compared with the B5's.

**Hardware encoder** (opt-in; queries only)

- GStreamer encoder elements and their caps (`gst-inspect-1.0`), OpenMAX
  components and roles (`omx-components.c`, which opens no handles).
- V4L2 queries on nodes whose sysfs name is a memory-to-memory codec, never a
  capture node: `QUERYCAP`, `ENUM_FMT`, `ENUM_FRAMESIZES`,
  `ENUM_FRAMEINTERVALS`, `G_FMT`, `QUERYCTRL` and `QUERYMENU` (the read-only
  part of `v4l2-enum.c`). No `S_FMT`, `REQBUFS`, `STREAMON` or `TRY_*`.
- **No encoding.** The B5's encoder advertised widths up to 1920, but every
  input wider than 1280 hung it or coincided with a reboot
  ([probe results](../tools/diagnostics/hw-encoder-probe/README.md)). The
  report labels these values "advertised, not verified", and the app never
  enables an encoder from them.

### GPU encoder verdict

The report ends with one line per mode: **1080p60, 1080p30, 720p60 and
720p30**, each `viable`, `not viable: reason` or `not tested: reason`. A mode
is viable only if its pictures are correct *and* fast enough. Speed without
correctness is worthless: on the B5 one shader version was correct on the PC
but coded 97.8% of blocks on the TV, and the PC GPU's reconstruction does not
match FFmpeg at all.

**Sizes.** The picture size is fixed when the encoder is built. 1280x720
meets its limits (width a multiple of 64, height of 8), so 720p is a
separate build with its own shaders, and the B5's 1080p binary does not
change. Live 720p also needs 720p capture. The Checks level asks LG's
capture for 1280x720 directly and checks that the whole picture is written,
the same test as the 1440p one. Otherwise a CPU downscale is used, and the
report times it.

**Test clip.** It is generated on the TV from a fixed seed, at each size, so
every TV encodes the same pictures, with no copyrighted footage. The report
includes a hash of the generated pictures to prove it. Its content covers what
went wrong on the B5:
- textures, sharp edges, flat areas and gradients (texture flicker, intra
  prediction);
- pans at 0, 15, 60 and 105 pixels per picture ([fast
  pans](../tools/diagnostics/gpu-mpeg2/README.md#fast-pans));
- repeated pictures, as from a 30 fps game;
- scene cuts (large pictures, intra macroblocks).

It runs with the live settings (`half=0:qp=14`, slices on, `refresh=2`) at
`saving` levels 0 and 2, and also at `qp=24`.

**Correctness, all required, for every picture:**
1. **The stream decodes without errors.** A small static FFmpeg H.264
   decoder in the package, run as `-xerror -err_detect explode`, as in
   `verify-h264.sh`.
2. **The decoded picture equals the encoder's own reconstruction, bit for
   bit** (`--recon`). This catches what the B5 history warns about: broken
   subgroup reductions, a transform that differs from the standard, driver
   sampling differences. Any mismatch grows from picture to picture, so
   the first mismatching picture and macroblock are reported.
3. **The reconstruction is close to the source.** Luma PSNR per picture
   must stay above a floor for the QP, set from the B5's results on the same
   clip. This catches an encoder that is consistent but wrong: a stream that
   decodes exactly to garbage.
4. **The bitrate is plausible.** It must be within a band around the B5's on
   the same clip. Broken motion search still decodes correctly but costs far
   more bits.

Byte-identical output to the B5 is not required, because other GPUs may
round FP16 differently and make other valid decisions. The report includes
the stream hash: a match with the B5's is a strong pass.

**Speed,** from the same runs, paced at the mode's frame rate, with at least
10 s at each rate so sustained clock limits show up:
- throughput: at least 99% of pictures coded on time;
- GPU time per picture: p95 under 85% of the picture interval, because the
  GPU is the limit on the B5. The encoder's automatic `saving` level reacts
  above 15.3 ms at 60 fps. The report records the level reached: a TV that
  only passes at level 2 is viable with lower quality, and says so;
- CPU CAVLC p95 with three threads, and arrival-to-coded latency, compared
  with the B5's 22 ms at 1080p60.

Each mode's GPU time per stage goes into the report, so a slow stage can be
traced to a specific shader.

### Report format

Plain text that reads well in an issue and parses line by line: a header
line `woscap-report 1`, then `[section]` headings and `key: value`
lines, with each step's status (`ok`, `failed: reason`, `skipped: reason`,
`timeout`) and duration. The client saves it as
`tv-report-MODEL-DATE.txt`, and the TV keeps the last three.

### Built so far

Updated 2026-12-15. Not yet run on a TV.

- `apps/tv/probe/woscap-probe.sh` (installed as `bin/woscap-probe`) and its
  helper `apps/tv/probe/tv-probe.c` (`bin/tv-probe`, generic ARMv7, built by
  `tools/dev/tv-capture.sh`). The helper reads ELF headers, queries Vulkan
  without creating a device, and, for the hardware encoder option, makes the
  read-only V4L2 and OpenMAX queries. It opens only V4L2 nodes with a codec name
  that no process holds open.
- The controller runs it on `report` (`apps/tv/stream/report.go`, [protocol](protocol.md)).
- **More → Diagnostic tool…** in the browser player runs it with the checks, shows the
  results, saves the report and opens a GitHub issue to attach it to.
  `woscap TV_IP --report DIR` does the same from the PC helper, without the issue.
- **Checks** (`woscap-probe --checks`). Each is its own report section and process, holds
  the capture lock and has a time limit. `woscap-worker check`
  (`apps/tv/stream/encoder_check.go`) does the work:
  - HDMI capture, if an input with a signal is in front, and TV interface capture: pictures
    per second, and whether the picture is all one color.
  - JPEG tiles, MJPEG, H.264 on the CPU and H.264 on the GPU at 1080p60. Each installed
    sender runs with its live arguments on a generated moving picture for about four
    seconds. Pacing is raised so the network limit does not hide the encoder's speed.
  - The GPU sender runs last, and only if the driver meets its requirements (subgroup
    size, operations and features).
- A `[summary]` section ends the report with one line per check: `works` (at least 75% of
  the frame rate), `too slow`, `failed`, `unsupported`, `unclear` or `not checked`, with the
  measured rate or the reason.
- **`works` means the encoder kept up, not that the picture is right.** Only MJPEG output is
  decoded. The [verdict](#gpu-encoder-verdict) below is still needed for GPU H.264.
- No stream can start while the diagnostic runs. The wavelet senders are not checked.

On the PC, the helper reports lavapipe's subgroup size as 8, or 4 with
`LP_NATIVE_VECTOR_WIDTH=128`, so lavapipe can test the small-subgroup shaders.

### Order

1. Probe level, the `report` operations and the client menu entry. This
   answers the first questions (Vulkan on the C series, subgroup sizes, ABIs)
   without any risk.
2. Checks: the GPU sender's startup gate (shared with the sender), capture
   and the exactness test.
3. Benchmarks, with B5 reference numbers in this document.
4. An issue template that asks for the file.

## First step

The "starts" checks alone stop the worst case, offering a format that cannot
run. They are cheap and safe and show up in Beanjar at once: there the GPU
sender finds Beanjar's `libmali.so` stub (OpenGL ES only, through virgl), no
`/dev/mali0`, and no Vulkan.

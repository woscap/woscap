# Direct MJPEG 1080p60 budget on LG B5

At 60 fps one frame arrives every 16.67 ms. That is the cadence
budget for serial work and the average output interval for parallel
work. Two independent encoding workers can sustain 60 fps in theory
at less than 33.33 ms of average worker occupancy per frame. Real
headroom is lower because of timing variation, contention and the
drop-on-busy policy. Per-frame latency is separate from throughput.

One packed 1920x1080 NV12 frame is 3,110,400 bytes, or 186.6 MB/s at
60 fps before any copies. A 100 Mbps link has a theoretical payload
ceiling of 208,333 bytes per frame at 60 fps before protocol and
Ethernet overhead. An illustrative UDP payload budget of 80 Mbps
allows 166,667 bytes per frame including the application headers.
Compare the largest frames as well as the mean.

## 1080p60, Q50, HDMI 2, video only, capture VSync off

The ordinary run measured 59.11 complete frames/s at 35.87 Mbps UDP
payload and 75,014 bytes per complete JPEG on a nearly static scene.
The PC measured 6.48 ms mean and 6.42 ms p95 from first to last
fragment receipt. This is a local receive span, without the initial
TV-to-PC transit, and excludes decode and presentation.

The repeat with the existing capture debug context enabled measured
59.03 complete frames/s and had the following TV timings. Capture
stats are medians over 17 samples, one frame logged per 60 frames.
Sender stats are cumulative means near the end of the same run.

| Interval | Time | Scope |
| --- | ---: | --- |
| Wait for capture tick | 14.28 ms | Timer/cadence wait after previous work. It cannot estimate frame age at acquisition. |
| Acquire available frame | 0.119 ms | Sample range 0.101–0.158 ms. This brackets buffer retrieval, not HDMI ingestion or the vendor capture worker. |
| Format selection and processing | About 0.002 ms | The video-only path borrows NV12 planes. |
| NV12 callback execution | 2.292 ms | Includes the worker-buffer copy and UV split when a slot is available. |
| Callback entry to worker start | 2.54 ms | Overlaps the preceding callback metric. |
| JPEG compression | 20.81 ms | About 62% of the ideal aggregate capacity of two workers at 60 fps, before other costs. |
| Encode completion to UDP enqueue completion | 0.49 ms | Includes sender lock and enqueue work for successful sends. |
| Callback entry to UDP enqueue completion | 23.84 ms | Independent mean for sent frames, not glass-to-glass latency. |

The debug logger was restored to its previous info level. The two
runs used the same capture stack and encoder settings. HDMI-to-driver
latency, driver buffer age, and the split between luma copy and chroma
split remain unmeasured. The headless receiver counts complete JPEGs
without decoding them.

Run `profile.sh` against the installed direct MJPEG test package.
Use `MJPEG_QUALITY` to choose a quality. To repeat capture-side timing,
temporarily set the `hyperion-webos` PmLog context to debug and restore
its prior level when done. Logs for the Q50 runs are under
`build/4k30-test/direct-profile.vTxFo9` and
`build/4k30-test/direct-profile.JYC0V8`.

## Q65 on the same scene

| Quality | Complete JPEGs/s | JPEG encode | Callback to UDP enqueue | UDP payload | Mean JPEG | Receive fragment span |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Q50, normal logging | 59.11 | 20.84 ms | 23.88 ms | 35.87 Mbps | 75,014 bytes | 6.48 ms |
| Q65, normal logging | 58.71 | 21.37 ms | 24.43 ms | 42.12 Mbps | 88,542 bytes | 7.78 ms |

At the 1,200-callback samples, both runs had two busy drops. TV UDP
send errors rose from nine to sixteen. The Q65 log is under
`build/4k30-test/direct-profile.i303YK`. These are short runs on a
nearly static HDMI scene. Prior Q50 runs reported substantially larger
frames and sender backpressure. Quality and throughput during motion
need a longer workload with more varied frame sizes.

## Motion-heavy quality sweep

Use the same repeatable HDMI sequence for each quality. For example,
play the same motion-heavy clip from the same starting point for
60 seconds per run. Keep input format, resolution, frame rate,
worker count, network and audio settings fixed. Run each quality
separately. Repeat in reverse order to check for source or thermal
drift.

```sh
DIRECT_PREVIEW_SECONDS=60 MJPEG_QUALITY=50 ./tools/diagnostics/direct-mjpeg/profile.sh
DIRECT_PREVIEW_SECONDS=60 MJPEG_QUALITY=60 ./tools/diagnostics/direct-mjpeg/profile.sh
DIRECT_PREVIEW_SECONDS=60 MJPEG_QUALITY=65 ./tools/diagnostics/direct-mjpeg/profile.sh
```

Compare complete receiver fps, p95 and peak JPEG size, sender UDP
failures and encoder-busy drops. Fixed quality establishes the
reference. An adaptive mode would choose the quality of each new
frame from recent compressed sizes and send pressure, with a user
quality ceiling, fast reductions and slower recovery. It can keep
the same packet and JPEG formats if each frame carries its tables.

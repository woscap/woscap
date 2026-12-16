# Credits and distribution

## Packaged capture code

The paired app builds [its own capture executable](../apps/tv/capture/main.cpp)
and loads `libvtcapture` from the TV firmware. The IPK includes these notices
in the application's `licenses/` directory.

| Source | Contribution | Notice |
| --- | --- | --- |
| [webOS Brew and hyperion-webos contributors](https://github.com/webosbrew/hyperion-webos/tree/00c932f092084b234b3f619b060a98fa134c12bd) | Adapted capture call sequence | [MIT](../apps/tv/capture/LICENSE.hyperion-webos) |
| [tv-native-apis](https://github.com/webosbrew/tv-native-apis/tree/4a4876569f9408cb404398f896e21c2ecda0af81) | webOS API declarations | [Upstream notice](../apps/tv/capture/LICENSE.tv-native-apis) |

The browser player embeds AMD's [FidelityFX Super Resolution 1](https://github.com/GPUOpen-Effects/FidelityFX-FSR/tree/a21ffb8f6c13233ba336352bdff293894c706575)
headers in `apps/paired/web/fsr/`, under the [MIT license](../apps/paired/web/fsr/LICENSE.txt)
(Copyright 2021 Advanced Micro Devices). The bridge serves them to the
browser, so they ship inside `woscap`.

## Release notice inventory

The static site and embedded player include [noble](../apps/paired/web/vendor/LICENSE-noble.txt)
and [icon](../apps/paired/web/icons/LICENSE.txt) notices alongside the FSR notice.
The TV package currently copies the two capture notices above.

The candidate still needs a redistribution inventory for the Go modules
(including patched quic-go and WebTransport), FFmpeg configured with GPL and
libx264, libjpeg-turbo in the JPEG and HTJ2K senders and browser WASM,
OpenHTJ2K, and any linked SDK runtime objects. Record versions and include
required notices and corresponding source where applicable. Inventory shader
and model inputs using the [production dependency map](production-dependencies.md)
and track approval in the [release checklist](release-review.md).

## Research sources

- **TBSniller and the PicCap contributors** provided the app we used for
  the initial capture tests and status checks on the B5. **The Hyperion
  Project** provided Hyperion.NG, our initial receiver and preview for
  verifying that PicCap could capture the HDMI picture.
  [PicCap](https://github.com/TBSniller/piccap) ·
  [Hyperion.NG](https://github.com/hyperion-project/hyperion.ng)
- **ishiishikou** documented the `libvtcapture` path to `/dev/video60`
  on another LG TV. That gave us a device node to look for on the B5.
  We independently observed the working B5 capture process opening
  `/dev/video60`.
  [LG webOS TV research](https://github.com/ishiishikou/lg-webos-tv)
- **josippapez and the DTS Restore Plus contributors** documented the
  webOS 25 reference firmware and its Realtek platform. We used that
  work to identify the relevant firmware family and media components to
  inspect. We obtained the exact B5 firmware version and SoC from the
  running TV.
  [Firmware compatibility notes](https://github.com/josippapez/dts_restore_plus/blob/main/webos25/docs/FIRMWARE-COMPATIBILITY.md)
- **LG's open-source portal, throwaway96's webOS kernel driver notes,
  and the Linux V4L2 documentation** are references for locating kernel
  sources and interpreting queue formats, DMA-BUF flags, and encoder
  capability queries.
  [LG Open Source](https://opensource.lge.com/product/list?ctgr=005&subCtgr=006) ·
  [webOS kernel driver notes](https://github.com/throwaway96/webos-kernel-drivers) ·
  [V4L2 encoder interface](https://cdn.kernel.org/doc/html/latest/userspace-api/media/v4l/dev-encoder.html)

The `rtk-vea` binding on `/dev/video24`, working 720p60 encode, and
failed 1080p encode attempts came from probes and tests on our B5.
The collected LG and Realtek binaries were diagnostic inputs. Keep those
TV extracts and raw diagnostic logs out of the public repo.

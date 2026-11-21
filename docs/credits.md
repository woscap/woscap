# Research provenance and credits

- **webOS Brew and the hyperion-webos contributors** provided the capture
  implementation we build on. The standalone TV app builds a locally
  modified checkout of `hyperion-webos` at
  `00c932f092084b234b3f619b060a98fa134c12bd`, including its
  `libvtcapture` and `libdile_vt` backends. It also uses the upstream
  `tv-native-apis` checkout at `4a4876569f9408cb404398f896e21c2ecda0af81`
  for webOS interfaces. Keep the upstream copyright and license files
  with the modified source when publishing.
  [hyperion-webos](https://github.com/webosbrew/hyperion-webos) ·
  [tv-native-apis](https://github.com/webosbrew/tv-native-apis)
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

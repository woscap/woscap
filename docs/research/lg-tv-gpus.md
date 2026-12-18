# GPUs in LG webOS TVs (OLED focus, 2019-2026)

Researched 2026-12-12 from public sources, to decide which Mali GPUs the GPU H.264
encoder must support ([portability](gpu.md#portability-to-other-mali-gpus-2026-12-12)).
Most "CONFIRMED" GPU rows rest on sysfs dumps from rooted TVs published on the
Glasshouse community site; only the B5 row is our own measurement.

Evidence levels:
- **CONFIRMED**: primary source. Sysfs or kbase dump from a rooted TV, a device tree, or
  Arm's own statement naming the LG SoC.
- **INFERRED**: same machine or SoC family as a confirmed model, or a hobbyist table
  that cites published specifications.
- **UNKNOWN**: no source found.

## How models map to SoCs (machine names)

webosbrew/caniroot (`tools/mappings.js`, `src/models.gen.js`) maps every model to its
webOS "machine" (SoC platform) name and OTA ID. The letter after the year in the OTA ID
identifies the SoC (`HE_DTV_W25H` = 2025, SoC letter H). This mapping is reliable, because
it comes from LG firmware metadata. The GPU column is the hard part.

| Series | Machine (caniroot) | OTA ID prefix |
|---|---|---|
| BX (2020) | k6hp | W20H |
| CX / GX / WX / RX | o20 | W20O |
| ZX (8K) | o208k | W20K |
| A1 / B1 (2021) | lm21u | W21U |
| C1 / G1 / R1 | o20n | W21O |
| Z1 (8K) | e60n | W21K |
| A2 / B2 (2022) | k8hp | W22H |
| C2 / G2 / LX1Q / LX3Q | o22 | W22O |
| Z2 (8K) | o228k | W22K |
| A3 / B3 (2023) | k8hpp | W23H |
| C3 / G3 / M3 | o22n | W23O |
| Z3 (8K) | o22n8k | W23K |
| B4 (2024) | k24 | W24H |
| C4 / LX1T | o22n2 | W24G |
| G4 / M4 / T4 | o24 | W24O |
| B5 (2025) | k24n | W25H |
| C5 | o22n3 | W25G |
| G5 / M5 | o24n | W25O |
| B6 (2026) | k26 | W26H |
| C6 / G6 / W6 / T6 | o26 | W26O |

Notable non-OLED lines from the same tables: QNED80/81/82/85/86 used k8hp (2022) and
k8hpp (2023). QNED85/86/87 use k24 (2024) and k24n (2025), the same platform as the
B4/B5. QNED82-86 (2026) use k26, the same as the B6. Low-end QNED/NANO/UA lines use
k8lp, k8lpn, k8lpn2, k25lp and k25lpn. k25lp and k25lpn have PowerVR GPUs (below).

## Main table

| Year | Series | Marketing processor | Machine / SoC (vendor) | CPU | GPU (arch) | webOS | GPU evidence |
|---|---|---|---|---|---|---|---|
| 2019 | C9 / E9 / W9 | alpha 9 Gen 2 | o18 (LG in-house) | 4x Cortex-A73 | **Mali-G71 MP2** (Bifrost gen 1), r0p0, ID 0x60A0 | 4.x | CONFIRMED: sysfs from a rooted OLED65C97LA (Glasshouse). 32-bit userland. |
| 2020 | BX | alpha 7 Gen 3 | k6hp (Realtek "RTD288-series", per a community issue) | unknown | Mali, model unknown (`libmali.so.1`) | 5.x | INFERRED: a K6HP issue report (an LCD hospitality set) says only "Mali". |
| 2020 | CX / GX / WX / RX | alpha 9 Gen 3 | o20, LG1212, chip O20B0 (LG in-house) | 4x Cortex-A55 | **Mali-G51 MP3** (Bifrost gen 1), r1p1, ID 0x7090, core mask 0x7 | 5.x | CONFIRMED: sysfs from a rooted OLED48CXPUB. kbase **r9p0-01rel0**. Vivante `galcore` also present (2D). 32-bit userland, aarch64 kernel 4.4.84. |
| 2021 | C1 / G1 / R1 | alpha 9 Gen 4 | o20n (O20 refresh) | 4x Cortex-A55 | **Mali-G51** (core count unknown) | 6.x | INFERRED to CONFIRMED: Glasshouse cites a rooted C1 in an external repo (webos-browser-lab). Same O20 family. Glasshouse's "K7LP" label for C1 looks wrong: caniroot says o20n, and K7LP is the 2021 LCD Realtek platform. |
| 2021 | A1 / B1 | alpha 7 Gen 4 | lm21u (LG "LM" platform; vendor unknown) | unknown | UNKNOWN | 6.x | none found |
| 2022 | A2 / B2 | alpha 7 Gen 5 | k8hp (probably Realtek, by the K-family naming) | 4x Cortex-A55 (OLED48A2PJA report) | UNKNOWN ("GLES2/EGL" only) | 7.x to 10.x | Partial: an A2 report gives the CPU and a 32-bit armv7 soft-float userland. |
| 2022 | C2 / G2 | alpha 9 Gen 5 | o22, LG1213, chip O22A2 (LG in-house) | 4x Cortex-A76 | **Mali-G52 MP3** (Bifrost gen 2), r1p0, ID 0x07040002, core mask 0x7 | 7.x to 9.x | CONFIRMED: sysfs from a rooted OLED42C24LA, kernel 5.4.268. |
| 2023 | A3 / B3 | alpha 7 Gen 6 | k8hpp (K8HP refresh) | unknown | UNKNOWN (probably the same as B2) | 8.x | none |
| 2023 | C3 / G3 / M3 | alpha 9 Gen 6 | o22n (O22 refresh) | 4x Cortex-A76 | Mali-G52 MP3 | 8.x | INFERRED: same O22 silicon. Published specs only. |
| 2024 | B4 | alpha 8 | k24 (Realtek; Glasshouse says RTD2885P) | 4x Cortex-A73 (Glasshouse, unverified) | Mali-G57 MC1 probably (Valhall gen 1) | 9.x | INFERRED: K24 is the same family as the B5's K24N. The B5 GPL bootcode has `rbus_header/k24/gpu_*` headers. |
| 2024 | C4 / LX1T | alpha 9 Gen 7 | o22n2 (O22 refresh, chip O22-series) | 4x Cortex-A76 | Mali-G52 MP3 | 9.x | INFERRED: same O22 family as the C5, which is confirmed. |
| 2024 | G4 / M4 / T4 | alpha 11 | **O24** (LG in-house) | **4x Cortex-A78** | **Mali-G510** (Valhall gen 3; core count unknown) | 9.x | CONFIRMED (vendor): Arm's newsroom says the "LG O24" has quad Cortex-A78 and Mali-G510, with "1.8x (Mali-G510) GPU" over O22. |
| 2025 | B5 | alpha 8 (Gen 2) | k24n = **Realtek RTD2885P** (`rtk,rtd2885p`) | 4x Cortex-A73 | **Mali-G57 MC1** (Valhall gen 1), r0p1, fixed 796.5 MHz | 10.x | CONFIRMED: our own sysfs and device tree. kbase **r51p0**, 32-bit stock Vulkan `libmali.so`. |
| 2025 | C5 | alpha 9 Gen 8 | o22n3, LG1213, chip O22A3 | 4x Cortex-A76 | **Mali-G52 MP3** (Bifrost gen 2), r1p0, ID 0x07040002 | 10.x | CONFIRMED: sysfs from a rooted OLED48C5PUA. kbase **r46p0-01eac1**. 32-bit userland, kernel 5.4.268. |
| 2025 | G5 / M5 | alpha 11 Gen 2 | o24n (O24 refresh) | Cortex-A78 probably | Mali-G510 probably | 10.x | INFERRED: Arm's LG success-story page names Cortex-A78 plus Mali-G510 for "the 2025 OLED evo family". Glasshouse's "Mali-G57 / Immortalis" entry is a guess. |
| 2026 | B6 | alpha 8 Gen 3 | k26 (probably Realtek; successor to K24) | unknown | UNKNOWN | 11.x (webOS 26) | none. LG says the alpha 11 Gen 3 GPU is "70% stronger" than the B6's chip. |
| 2026 | C6 / G6 / W6 | alpha 11 Gen 3 | o26 (LG in-house) | unknown (LG: CPU +50%) | UNKNOWN (probably a Valhall/5th-gen Mali successor to G510) | 11.x (webOS 26) | none; marketing figures only |

### Non-OLED and non-Mali data points (CONFIRMED by Glasshouse sysfs)

- **UA73 (2025 LCD), machine k25lp, Realtek `rtd2875q`:** 4x Cortex-A73, **PowerVR Rogue**
  (`rgx_merlin9`, `pvrsrvkm`, Rogue DDK 24.1).
- **NU80 (2026 LCD), machine k25lpn:** 4x Cortex-A73, **PowerVR C-Series CXM-2-64**.
  This means k25lp and k25lpn cover many 2025-26 QNED65-84, NANO and UA models. These
  have **no Mali GPU**, so a Mali-only Vulkan encoder will not run on them.
- **Older (Glasshouse):** B8 (2018, alpha 7 Gen 1, LG1313) has a Mali-T820 MP2 (Midgard,
  confirmed). C8 (alpha 9 Gen 1) has a Mali-G51 MP4 (published specs only).
- **Userland is 32-bit ARM** on every model that reports it (C9, CX, C5, A2, B5), with a
  64-bit kernel. Expect 32-bit `libmali` everywhere.

## Architecture and subgroup notes

| GPU | Architecture | Expected Vulkan subgroupSize | Notes |
|---|---|---|---|
| Mali-T820 | Midgard | n/a (no useful Vulkan compute) | 2018 only |
| Mali-G71 / G51 | Bifrost gen 1 | 4 (quad-based warps) | expected value, not measured on an LG TV |
| Mali-G52 | Bifrost gen 2 | 8 (8-wide warps) | expected value, not measured on an LG TV. G52 MP3 is in **C2, C3, C4, C5** |
| Mali-G57 | Valhall gen 1 | **16** | B5: measured, kbase r51p0. B4 probably the same |
| Mali-G510 | Valhall gen 3 | **16** | G4/M4 (O24) and probably G5/M5 |

No vulkan.gpuinfo.org, Geekbench or GFXBench report from an LG webOS TV was found, so
no subgroupSize or Vulkan version was found for any model other than the B5. It is
also **unknown whether the stock libmali on O20 or O22 (kbase r9p0 / r46p0) exposes
Vulkan at all**. Check `libvulkan`/`libmali` symbols on a C-series TV before planning
Bifrost support.

## Recommended Mali Offline Compiler targets (ranked by recent OLED coverage)

1. **Mali-G52** (Bifrost, `malioc -c Mali-G52`): C2, C3, C4, C5, the volume C series
   for 2022-2025, confirmed on C2 and C5. Subgroup 8, not 16. The shaders need a
   subgroup-size-agnostic path, or this target is out of scope.
2. **Mali-G57** (Valhall, `-c Mali-G57`): B5 (confirmed), probably B4 and the QNED85/86/87
   on k24/k24n. This is the current target.
3. **Mali-G510** (Valhall, `-c Mali-G510`): G4/M4 (confirmed by Arm), probably G5/M5. This
   GPU has a much larger budget than the G57 MC1.
4. **Mali-G51** (Bifrost gen 1, `-c Mali-G51`): CX/GX (confirmed) and C1/G1. These are
   old (webOS 5/6) and have kbase r9p0, so they are low priority.
5. Not Mali, so not malioc targets: PowerVR Rogue and CXM in k25lp and k25lpn LCD/QNED
   sets. For C6/G6/B6 (2026) the GPU is unknown; target Valhall-class hardware and
   verify on a device.

## What this means for the GPU encoder

Per-core estimates are from `malioc-targets.sh` (1080p, scaled from the B5's measured
13.5 ms). Clocks other than the B5's are unknown, so the per-TV figures assume 796.5 MHz.

| TVs | GPU | Per-core estimate | Estimate for the part | Works today? |
| --- | --- | ---: | ---: | --- |
| B5, probably B4 and QNED85-87 (2024-25) | G57 MC1 | 13.5 ms | 13.5 ms (measured) | Yes |
| C2, C3, C4, C5 | G52 MP3 | 14.9 ms | about 5 ms | **No**: subgroup size 8. Needs the small-subgroup path, and Vulkan in LG's `libmali` on these chips is unconfirmed. |
| G4/M4, probably G5/M5 | G510, cores unknown | 12.0 ms | 12 ms or less | Probably: subgroup 16. Unverified. |
| CX, C1 | G51 MP3 | 25.2 ms | about 8.4 ms | No: subgroup 4, kbase r9p0. Low priority. |
| k25lp / k25lpn LCD and QNED sets | PowerVR | — | — | No: not Mali. MJPEG only. |
| B6, C6, G6 (2026) | unknown | — | — | Unknown |

The C series is LG's volume OLED line, so supporting the G52 matters most. Its three
cores would have time to spare even with a slower shared-memory reduction, if its
driver exposes Vulkan. The first thing to check on a C-series TV is whether `libmali`
exports `vk_icdGetInstanceProcAddr` and what `gpu-caps` reports.

## Kernels and firmware libraries (2026-12-17)

Read from LG's firmware files, not from running TVs. "B6" is the **2016** OLED B6; the
2026 model of the same name is a different platform.

| TV, firmware | webOS | Kernel | GPU driver | Capture libraries | App browser |
|---|---|---|---|---|---|
| B6 (2016), 05.70.55.01 | 3.0 | 3.10.19, **32-bit ARM** | PowerVR Rogue G6110, no Vulkan | `libdile_vt`, `libgm` | Chromium 38 |
| B7, 06.10.65.01 | 3.5 | 4.4.3, **32-bit ARM** | Mali, OpenGL ES only | `libdile_vt`, `libgm` | Chromium 38 |
| B9, 05.50.00.01 | 4.5 | 4.4.84, AArch64 | Mali, OpenGL ES only | `libdile_vt`, `libgm` | Chromium 53 |
| CX, 04.64.00.01 | 5 | 4.4.84, AArch64 | Mali, OpenGL ES only | `libvtcapture`, `libdile_vt`, `libhalgal` with framebuffer capture | 68 (LG's list, not read) |
| QNED81 `QNED816RE` (2023), 03.31.82.01 | 23 | 5.4.96, AArch64 | **PowerVR BXE-4-32** with Vulkan (`libVK_IMG.so`) | `libvtcapture`, `libdile_vt`, `libgm`, `libhalgal` with framebuffer capture | Chromium 87 |
| B5, 33.31.75.01 | 25 | 5.4.268, AArch64 | Mali with Vulkan | `libvtcapture`, `libdile_vt`, `libhalgal` with framebuffer capture | not read |

All have a 32-bit ARM userland. The QNED's platform is `k8hpp`, which caniroot also
gives for the A3 and B3, so those probably have the same PowerVR GPU; their own firmware
was not read. `libdile_vt` on the first three uses the system log
without declaring it, so `libPmLogLib.so.3` has to be loaded first. The CX answers the
open question above: its `libmali` exports no Vulkan entry points.

## Homebrew root note (brief)

caniroot (cani.rootmy.tv) is the authoritative lookup by OTA ID. The chronomaly kernel
exploit (CVE-2025-38352, kernel 5.4.268) is reported to work on OLED65C2PUA,
OLED65C4PUA, OLED77G4WUA, OLED77C5PUA and 86QNED70AUA. The webOS 5 root project is
certified on the CX. No per-model check was done here.

## Sources

- Glasshouse TV hardware table and per-TV sysfs profiles:
  https://rorygallagher2024.github.io/glasshouse/development/tv-specs/ ,
  .../tv-specs/cx/ , .../tv-specs/c2/ , .../tv-specs/c5/ , .../tv-specs/c9/ ,
  .../tv-specs/ua73/ , .../tv-specs/nu80/
- webosbrew caniroot (model to machine and OTA ID mapping; `tools/mappings.js`,
  `src/models.gen.js`): https://github.com/webosbrew/caniroot
- Arm newsroom, "Powering the Evolution of DTVs" (LG O24 = Cortex-A78 + Mali-G510):
  https://newsroom.arm.com/blog/dtv-evolution
- Arm success library, LG OLED TV (2025 OLED evo family, Cortex-A78, Mali-G510):
  https://www.arm.com/company/success-library/arm-designs/lg-oled-tv
- K6HP / K7LP Realtek and Mali report:
  https://github.com/RF1705/youtube-webos-cobalt-adfree/issues/92
- OLED48A2PJA (K8HP) CPU and userland report:
  https://github.com/MikanseiLaboratory/lg-webos-tv-omt-monitor
- OTA ID format and SoC letters (throwaway96 crashd gist):
  https://gist.github.com/throwaway96/e811b0f7cc2a705a5a476a8dfa45e09f
- chronomaly-webos verified models and OTA IDs: https://github.com/AnalyticETH/chronomaly-webos
- K24 example (W24H = K24 board): https://github.com/webosbrew/caniroot/issues/132
- 2026 alpha 11 Gen 3 vs alpha 8 Gen 3 claims: https://www.techradar.com/televisions/lg-c6-review ,
  https://www.lg.com/ae/tvs-soundbars/oled-evo/oled65c66la/
- Local: B5 sysfs and device tree (`docs/research/gpu.md`, `docs/b5-media-inventory.md`).
  The B5 GPL kernel and bootcode listing is at `build/agent-reports/docs-lg-gpl/`
  (`pl_K24N.html`, with k24/k25 GPU rbus headers). The kbase driver is not in the GPL
  kernel tree, and its Realtek DTS files use generic `arm,mali-midgard` placeholders.

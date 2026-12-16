# Engineering evidence

## Start here

Use the [development guide](development.md) and check the live installation
with `tools/dev/tv.sh check`. The entries below describe dated trials.
Revision and digest gaps limit which artifacts those trials validate.

| Date | Revision and artifact | Hardware and firmware | Observed result and open validation |
| --- | --- | --- | --- |
| 2026-12-16 | 0.2.16 local IPK from `a881c1f` plus uncommitted changes, SHA-256 `9071a59b0f03779244151a61cfc4417c1c1483495617e486988c9ff3c65a3864`. GPU H.264 sender `44263a3a799233d34880bb99b6738775a1dac6b6d93e479b346e8d0fb3393931`. | Rooted LG B5 (OLED48B5PUA), firmware 33.31.75 | Installed over 0.2.15 with `tv.sh build-install`. The controller runs the installed binary and every component matches the local build. Playback of GPU H.264 1080p60 and Wavelet 1440p30 and 1440p60 is open. |
| 2026-12-14 | `tv.sh wavelet-dev` over 0.2.15, from 438f245 plus uncommitted changes. SHA-256 pyro-1440p `394a8a8def4c74a7793c0fcddd5288926bdc112ec090daebbd73bb3a50271c82`. Backup `backup.JSdMNs`. | Rooted LG B5 (OLED48B5PUA), firmware 33.31.75 | Live HDMI capture reached 59.92 fps with a 60 fps request, and the sender encoded 712 pictures in 15 s (47.5 fps). GPU p50/p95 was 21.0/21.4 ms. The first level accounted for about three quarters of GPU time. Paired browser playback at 1440p60 remains open. [Profile and GPU compiler report](../tools/diagnostics/pyrowave-hybrid/README.md#live-b5-profile-2026-12-14) |
| 2026-12-14 | Fourth `tv.sh deploy --wavelet`, uncommitted changes. Only the senders differ from the third. SHA-256 pyro-shared `adc04271b1d6620f3a31dac01464b38a3692849876344f9e3529fc504847bebd`, pyro-1440p `5fd40e583d12ab7501abe2ce922cfa84075be093aabe2eacb4974a69deb09e4d`. Backup `backup.s8wyGp`. | Rooted LG B5 (OLED48B5PUA), firmware 33.31.75 | The third build still lost pictures. Loopback packets overtook each other when the sending thread changed CPU. It now stays on one. Replayed 1440p30 through the worker to the player code in Firefox, three 80 s runs: no incomplete pictures, against 2, 6 and 8 before. Live HDMI retest is open. |
| 2026-12-14 | Third `tv.sh deploy --wavelet`, uncommitted changes. SHA-256 controller `9f6bef16bcf4f0154486134c79398182d96159a427ee54b17efc6ca4d6d5174f`, worker `8c84e4db811f746da477734e5e6628524b5464404be16f1816ba7986042e2d44`, pyro-shared `dc06ef89053c76e138d25084beb2c5fd85ca586abae67aef5d6fb6bb05e5d7c8`, pyro-1440p `0bb08e39d6d8b866257ba0c8037367331a333ebb54ae97ad0301de6e4f92943b`. Backup `backup.DcDLEz`. | Rooted LG B5 (OLED48B5PUA), firmware 33.31.75 | The second build played 1440p30 in the browser with lost packets and 29 to 30 fps in motion. This one raises the capture process's priority, recovers in half the pictures at 30 fps and asks Firefox for a larger datagram queue. Browser retest is open. |
| 2026-12-14 | Second `tv.sh deploy --wavelet`, uncommitted changes. SHA-256 controller `8a55d93f807a9bf237bedc1203ff057b10bc78eff5431d6423df71c101ef62e4`, worker `914384a1a7247e319c54b36d15af416672c4f1181384d620f589eb65e9b5ddff`, pyro-shared `23193d8565627349b7ece166bedf34d4f68a03b558402b024b35075150471583`, pyro-1440p `d30b8ab644fe8d4662f51f7a0b450ed92378c82af4e46d971e41d0c0694e9327`. Backup `backup.DUhDrd`. | Rooted LG B5 (OLED48B5PUA), firmware 33.31.75 | The first wavelet build streamed live HDMI to the browser. This one sends slices while packing, uses real-time priority and adds 1440p30. Its senders ran with real HDMI capture straight to the PC. The browser path is open. |
| 2026-12-14 | `tv.sh deploy --wavelet` over 0.2.15, from 438f245 plus uncommitted changes. SHA-256 controller `ea4be19f8db8832e5f2cab687a7a114956f8007391a90c1cf86f31408a833099`, worker `364647434e2c13b9fc53770c13308ea6c85bbc83b365c4b3fa785850bed06709`, pyro-shared `042534fab9cc37e4ca6a6b84c05e8f369bcf158404c8772c02d46097500e151e`. Backup `backup.nFoocg`. Capture and other senders unchanged. | Rooted LG B5 (OLED48B5PUA), firmware 33.31.75 | Experimental wavelet format. Replayed gameplay over the LAN held 60 fps at 40 and 60 Mbps with no loss. Live HDMI through the browser is open. |
| 2026-12-12 | 0.2.15 local IPK, SHA-256 `63697d189292c2472fe6b31c4a15ffd196bf2443475aa952ebfa92944d09b82e` for the local copy. The installation log did not record the IPK SHA-256 or source revision. | Rooted LG B5, firmware unrecorded in this entry | Fresh install after old-app removal. The old controller and boot hook required cleanup. Source-built sender still needs exact decode and timing. |
| 2026-12-12 | 0.2.14, source revision and IPK digest unrecorded | Rooted LG B5, firmware unrecorded in this entry | Browser pairing and per-interface mDNS checked. Direct browser playback acceptance remains open. |
| 2026-12-12 | 0.2.13 browser development build, source revision and digest unrecorded | Beanjar ARM guest, B5 33.31.75 firmware | Pairing and control tested. HDMI and Mali validation require physical hardware. |

## Builds

The B5-accepted baseline was `build/gpu-live/gpu-shared`, SHA-256
`4938692dca0c43891cb3fc1eb800b49a9a3f87b86947e20267ae1a461c91e987`.
The 20 ms latency-cap candidate passed replay and was rejected in live testing
for visible artifacts. The [deployment archive](research/handoff-history.md)
preserves experimental build names and earlier install failures. See the
[release checklist](release-review.md) for CI candidates and validation gates.

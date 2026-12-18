# Using woscap

This preview has been tested on a rooted 2025 LG B5 OLED48B5PUA with
Homebrew Channel, watched in Chrome on a Linux PC on the same LAN. Other
models are unverified: 0.2.19 adds support meant for 2016 and later TVs, tested only
with emulated firmware. [What to expect per TV](compatibility.md#what-0219-does). If you
have one, please send a report with **More → Diagnostic tool…** in the player. The package includes both ARM32 and ARM64
binaries. The browser player is still under test: see
[browser status](browser-client.md) and [pairing design](browser-pairing.md).

## Install and pair

1. On the TV, open Homebrew Channel's settings and add the repository
   `https://woscap.github.io/repo.json`. You can also download the IPK from the
   [releases page](https://github.com/woscap/woscap/releases) or
   [build it yourself](build.md).
2. Install **woscap** from Homebrew Channel and open it on the TV.
3. Choose the client. By default the TV sends browsers to the published
   player at [woscap.github.io](https://woscap.github.io/). To use the player
   from your own build, run it on the PC, then on the TV select the gear in the
   top-right corner, **Advanced settings**, and under **Streaming client URL** choose
   **Use local development client (localhost:45830)**:

   ```sh
   tools/dev/tv.sh player
   ```

4. On the TV, choose **Pair a device**. The TV shows three words and the
   addresses it can be reached at, such as `http://tv-eth0.local`. Type one
   into your browser's address bar. If the name does not open, type the IP
   address shown next to it: some browsers accept only the IP address. The
   page sends you on to the player.
5. Type the three words and choose **Pair** within two minutes. Keep the
   words private. A paired browser can view the TV interface, wake the
   display, send remote commands and replace an active stream.

The browser remembers the TV and signs in by itself next time. A browser
paired with one streaming client URL must pair again to use the other. To revoke
access, open **Paired browsers** on the TV and choose **Forget**, or choose
**More → Forget this TV…** in the player.

## Watch and control

Choose a format and press **Start**. Starting playback can wake the display.
Only one device can stream at a time.

| Format | Use it for |
| --- | --- |
| **JPEG tiles 1080p60** (default) | Menus, desktops and most games. Lowest delay; quality falls automatically under heavy motion. |
| **H.264 1080p60** | Fast camera movement. Encoded on the TV's GPU; set the bitrate in Mb/s. About 15 ms more delay. |
| **MJPEG 1080p60** | Fixed quality. Uses far more bandwidth: about 17 Mb/s at quality 50 on a still menu. |
| **Wavelet 1080p60** | Encoded on the TV's GPU. Still pictures sharpen over time. |
| **Wavelet 1440p30** | Higher resolution at 30 fps. |
| **Wavelet 1440p60** (experimental) | Higher resolution at up to 60 fps. It may not hold 60 fps on live video. |

**Scaling**, **Deblock** and the sound toggle change how the picture plays on
the PC. Changing any setting restarts a playing stream.

Playback follows the active HDMI input. On Home, in an app or when HDMI
loses signal, the stream can show the TV interface. Keep that in mind
before opening a screen with personal information.

- **Remote:** the arrow keys, Enter and Backspace work as the remote. **Back**
  and **Home** are in the top bar, and right-clicking the picture opens more TV
  actions.
- **Pointer:** the mouse controls the webOS pointer only while the TV's own
  screens are shown.
- **Input:** the input menu in the top bar switches the TV immediately.
- **More:** **Stats for nerds** shows the actual frame rate and delay.
  **TV panel off** turns off the panel while you stream. **Save event log**
  saves a log to attach to bug reports. **Diagnostic tool** tries each encoder
  on your TV, shows which ones work and helps you file a report. The menu ends with the player's and the
  TV's versions, and says when they differ.

## Troubleshooting

| Symptom | What to try |
| --- | --- |
| The `.local` address does not open | Use the IP address shown next to it on the TV. Check that the PC and TV are on the same LAN. |
| Pairing expired | Choose **Pair a device** on the TV again for fresh words. |
| Connection failed | Turn on the TV and reload the page. Wake-on-LAN depends on the TV and a saved Ethernet address. |
| Paired but no video | Check the HDMI signal, close competing capture apps and check the LAN firewall. The TV uses TCP 80 and UDP 45821 and 45823. |
| Missing capture role | Reinstall the complete IPK through Homebrew Channel. Copying the executable alone cannot register the service. |
| Slow TV menus | The fallback screenshot path ran at about 6 fps on the B5. [Capture measurements](research/capture.md) |

Remove the app through the TV launcher. A running controller may remain
until reboot. [Removal and verification limits](development.md#remove-the-app)

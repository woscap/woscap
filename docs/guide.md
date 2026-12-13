# Using woscap

This preview has been tested on a rooted 2025 LG B5 OLED48B5PUA with
Homebrew Channel and a Linux PC on the same LAN. Other models and firmware
are unverified. The package includes both ARM32 and ARM64 binaries.
The browser client is under active test. See [browser status](browser-client.md) and [pairing design](browser-pairing.md).

## Install and pair

1. Get a matching TV IPK, desktop application and helper from the same
   [development build](development.md). There is no standalone installer yet.
   The TV app uses the earlier 4K Test package ID, so installing it can
   replace that preview.
2. Install the IPK through Homebrew Channel. Open **woscap** and choose
   **Pair a device**. Pairing enables the controller at boot.
3. From the repository root on the PC, run `tools/dev/desktop.sh run-paired`.
   Select the TV and enter its three words within two minutes. Keep the
   words private. A paired computer can view the TV interface, wake the
   display, send remote commands and replace an active stream.

The desktop remembers the TV. Use **Change TV** to select another one.
To revoke access, open **Paired computers** on the TV and choose **Forget**.

## Watch and control

Try **1080p60 - MJPEG (fixed quality)** at Q50. Choose **Audio** if wanted
and press **Start**. Starting playback can wake the display. Only one
computer can stream at a time.

Playback follows the active HDMI input. On Home, in an app or when HDMI
loses signal, the stream can show the TV interface. Keep that in mind
before opening a screen with personal information.

Right-click for **Remote Control**. Selecting an input switches the TV
immediately. The mouse controls the webOS pointer only while the TV
interface is visible. Format names give targets. Check **Stream diagnostics**
for the actual preview rate.

## Troubleshooting

| Symptom | What to try |
| --- | --- |
| TV missing | Choose **Enter address manually** and enter the IPv4 address shown on the TV. Check that both devices can reach each other on the LAN. |
| Pairing expired | Start **Pair a device** again for fresh words. |
| Connection failed | Turn on the TV and select **Retry connection**. Wake-on-LAN depends on the TV and a saved Ethernet address. |
| Paired but no video | Check HDMI signal, close competing capture apps and check the LAN firewall. Control uses TCP 45820 and media uses a dynamically assigned UDP port. |
| Missing capture role | Reinstall the complete IPK through Homebrew Channel. Copying the executable alone cannot register the service. |
| Slow TV menus | The fallback screenshot path ran at about 6 fps on the B5. [Capture measurements](research/capture.md) |

Remove the app through the TV launcher. A running controller may remain
until reboot. [Removal and verification limits](development.md#remove-the-app)

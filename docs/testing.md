# Testing

Run `tools/dev/tv.sh test` after pulling the [Go image](development.md#paired-homebrew-preview).
For hardware tests, check `tools/dev/tv.sh "$TV_IP" status` first. A new
stream interrupts the current viewer. Save the sender log before starting
another stream.

## Testing TV Stream in Beanjar

LG provides firmware as a USB update ZIP under **Manuals & Software** on
the support page for the TV's full model number and region. The U.S.
OLED55B5PUA archive for 33.31.75 contains a W25H firmware `.epk` for
Beanjar's `k24n-ponytail` target.
Keep the archive and the extracted EPK in the ignored `build/beanjar/firmware/`
directory. [LG B5 firmware downloads](https://www.lg.com/us/support/product/lg-OLED55B5PUA.AUS?tab=1)

On a Beanjar 0.9.0 host with `epk2extract` and the webOS CLI installed,
create a VM with Homebrew Channel so the app can run its setup and pairing
commands. Keep an ARM guest kernel for the package's ARM64 controller and
ARM32 capture service. Replace the placeholders with your EPK and built IPK.
[Beanjar setup](https://github.com/webosbrew/beanjar/blob/v0.9.0/docs/user/getting-started.md)
[Beanjar app installation](https://github.com/webosbrew/beanjar/blob/v0.9.0/docs/user/apps.md)

```sh
beanjar create b5 --firmware /path/to/firmware.epk --layers normal,gl,devmode,hbchannel --mode direct
beanjar config set b5 forward=45820
beanjar start b5
beanjar ares-install -d b5 /path/to/tv-stream.ipk
beanjar ares-launch -d b5 org.webosbrew.tvstream4k
beanjar viewer open b5 --remote
```

The Bazzite trial runs Beanjar in a rootless Debian 13 Podman container named
`tv-stream-beanjar-lab`. Run `tools/dev/beanjar.sh` from the repo to open the
browser viewer. Select **b5** and use the viewer's remote to open **TV Stream**
and choose **Pair a device**. Enter the displayed words when prompted.

```sh
tools/dev/tv.sh pair 127.0.1.1
tools/dev/tv.sh 127.0.1.1 status
tools/dev/tv.sh 127.0.1.1 --hdmi-status
tools/dev/desktop.sh run-paired 127.0.1.1
```

The launcher forwards the viewer and TCP control ports over host loopback.
Use the explicit address for the VM. This setup covers pairing and control
requests. Video playback also needs the media UDP path and a working capture source.

For the browser player, the launcher gives the host's loopback the VM's NAT
address, 10.0.2.15, until the next reboot (`nmcli device modify`, no sudo; the
saved `lo` profile is unchanged). It relays UDP 45821 and 45823, and TCP 45822
to the VM's port 80, from there into the VM (`tools/dev/beanjar-relay.py`);
a rootless host cannot bind port 80. Allow the player's origin on the VM's
controller, then open `http://10.0.2.15:45822`. It waits until the app shows
its pairing words. `tv.local` does not cross the VM's NAT; test the
name on the B5. Native tools still use 127.0.1.1 for TCP 45820.

```sh
tv-stream-connect player --port 45831
podman exec tv-stream-beanjar-lab beanjar shell b5 -- sh -c \
  'A=/media/developer/apps/usr/palm/applications/org.webosbrew.tvstream4k;
   $A/bin/tv-stream-control local $A/.tv-stream-state browser-origins "[\"http://localhost:45831\"]"'
```

Beanjar has no SSH port on the host. To run `tools/dev/tv.sh install` or
`check` against it, put an `ssh` wrapper first in `PATH` that runs the
command for `root@127.0.1.1` with
`podman exec -i tv-stream-beanjar-lab beanjar shell b5 -- sh -c "$cmd"`.
The 2026-12-12 trial installed 0.2.13 with browser pairing that way.

On the Bazzite host, use
`podman exec tv-stream-beanjar-lab beanjar list --local` to check the VM.
The local image recipe and VM files are under `build/beanjar/`. Inside that
container, start the private display with `beanjar vnc start b5` before
sending keys with `beanjar remote press b5 HOME`. Run
`beanjar screenshot b5 /work/b5-screen.png` to save the screen to
`build/beanjar/b5-screen.png` on the host.

The trial installed TV Stream 0.2.9, passed its capture registration check,
paired a disposable desktop client, and reconnected that client after a
VM reboot. The guest reported all four HDMI ports with no signal.

## Switching between HDMI and TV UI

Paired playback always uses Auto; there is no capture source setting. Auto
uses HDMI when a foreground input has signal and switches to TV UI when it leaves HDMI,
loses signal, or the HDMI capture process fails. The encoder and paired
media session stay up during the handoff. For diagnostics, the CLI supports
`--source auto`, `--source ui`, and `--source hdmi`.

The worker tries framebuffer capture first. If that process exits, it
switches to Luna screenshots for the rest of the stream. Auto and UI
require a shared-ring encoder. The Beanjar trial decoded 1080p MJPEG from the UI source
over the paired UDP media path inside the guest with the Beanjar VNC viewer
running. The host launcher still forwards only the TCP control port.
On the B5, a direct 30-frame 1080p one-shot benchmark averaged 6.16 unique
frames per second (160 ms median, 180 ms p95) including Luna process launch
and file read, before stream encoding or network transfer. This path does not
meet a 30 fps target on the B5. That measurement covers only the fallback.

Use the remote to check initial focus, pairing and retry navigation. Press
Home during pairing and reopen TV Stream to check what the user sees on
return. After pairing a test client, reboot the VM and verify the existing
pairing still works. Try a VM without the Homebrew layer or run a firmware
with different capture capabilities to check setup failure and recovery.
Use the physical B5 for HDMI cable and mode changes, native encoder behavior,
and capture latency.

## Recording H.264 for analysis

In **Settings**, enable **Record to recordings folder** for the TV GPU or
framed software H.264 modes. Enabling it during playback restarts the stream.
The desktop writes the received video to a `.h264` file in `recordings/`
without re-encoding, along with a `.txt` file containing arrival time in
microseconds, sequence number, and size for each picture. The recording
contains video only and uses about 5 MB per second at 40 Mbps. The desktop
build passed. Live recording from this control still needs verification.

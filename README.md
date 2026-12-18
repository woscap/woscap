<p align="center"><img src="assets/mushroom-icon-circle.svg" width="192" height="192" alt="woscap logo"></p>

# 🍄‍🟫 woscap 🍄

*woscap* turns a rooted LG webOS TV into a virtual capture card. Watch your HDMI input or
the TV's own screen in a browser at up to 1080p60, with sound. The stream is low-latency
enough for recording, or even for gaming. Your browser is the remote, too.

This is an *alphaslop* quality program for people comfortable testing it on their own TVs.
It is only tested on the LG B5. Better support for other devices requires community input.
[See what to expect on your TV](docs/compatibility.md#what-0219-does).

But it works!

The web client at [woscap.github.io](https://woscap.github.io/) is required for the stream
due to the noncompliant tricks we use to get a quality stream. It connects directly to the
TV on your LAN, so the site does not carry your video or remote commands.

**This project is nearly completely vibe-coded.** UI/UX decisions and security tradeoffs are
mostly made/iterated by me, but this project still needs thorough review.

## Install

**The TV must be rooted and have [Homebrew Channel](https://github.com/webosbrew/webos-homebrew-channel)
installed.** You also need Chrome on a PC on the same network.

1. In Homebrew Channel's settings on the TV, add this repository:

   ```text
   https://woscap.github.io/repo.json
   ```

2. Install **woscap** and open it.
3. Choose **Pair a device**. Open the address the TV shows in your PC's browser, type
   the three words and choose **Pair**.
4. Pick a format and press **Start**.

If something does not work, see [troubleshooting](docs/guide.md#troubleshooting).

## Documentation

The [docs](docs/README.md) have the user guide, build instructions, architecture
and hardware research.

## License

[GNU GPL, version 3 or later](LICENSE). Third-party components keep their own licenses;
see [credits](docs/credits.md).

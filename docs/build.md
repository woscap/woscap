# Building woscap

Everything builds in containers, so the PC needs very little.

## Requirements

**PC:** x86-64 Linux with Bash, Podman, Python 3 and `flock` (util-linux,
usually preinstalled). The first build downloads its toolchain, so it needs
internet access.

**TV:** a rooted LG webOS TV with Homebrew Channel. Tested on the 2025 LG B5.
To install from the PC, you also need SSH access as root.

**Viewing:** Chrome or Chromium on the same LAN as the TV.

Run every command from the repository root.

## Build

```sh
tools/dev/tv.sh build-ipk
```

This builds every part from the same source: the TV package
(`build/tv/paired/*.ipk`, printed at the end), the PC helper
(`build/paired/woscap`) and the browser player site (`build/site/`).

Without SSH access, install the printed IPK through Homebrew Channel.

## Build and install on the TV

With SSH access as root, one command rebuilds everything and installs it,
including the first time. Set `TV_IP` to the TV's IPv4 address:

```sh
tools/dev/tv.sh build-install "$TV_IP"
```

This stops any active stream. The TV then runs only the new version: the
controller restarts into it, and the worker, capture and encoders start fresh
from the installed files on every stream. An update through Homebrew Channel
does the same once no stream is playing.

To see whether the TV and PC are up to date, run
`tools/dev/tv.sh check "$TV_IP"`.

## Watch

On the TV, open woscap and choose **Pair a device**. Type the address it shows
into Chrome and enter the three words. The TV sends the browser to the
published client at [woscap.github.io](https://woscap.github.io/). Details are
in the [user guide](guide.md#install-and-pair).

To test the client from your own build instead, run it on the PC:

```sh
build/paired/woscap player
```

Then on the TV select the gear in the top-right corner, and under
**Streaming client URL** choose **Use local development client (localhost:45830)**.

The TV app shows its version next to its title. The client shows its own
version and the TV's at the bottom of the **More** menu, and says when they
differ.

---

For faster development loops, encoder builds, the install internals and
troubleshooting, see [development](development.md).

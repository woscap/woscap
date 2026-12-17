# Building woscap

The full TV package builds in Podman and includes the launch app, controller, capture and senders, including both Wavelet modes.

## Requirements

**PC:** x86-64 Linux with Bash, Podman, Git and `flock` (util-linux, usually
preinstalled). Every compiler, SDK and library comes from a pinned container
image, never from the PC. The first build downloads it, so it needs internet
access.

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
(`build/paired/woscap`) and the browser player site (`build/site/`). The
IPK has a `.sha256` checksum and a `.build.json` record with the source
revision, working tree status, component digests and package validation result.
An IPK layout pass leaves hardware validation pending.

Run [local checks](testing.md) before installing. For PC-only iteration, run
`tools/dev/tv.sh client`.

Without SSH access, install the printed IPK through Homebrew Channel.

## Build and install on the TV

With SSH access as root, set the TV's address once:

```sh
cp .env.example .env    # then edit TV_IP
```

After that, use this one command for the first install and after every change:

```sh
tools/dev/tv.sh build-install
```

It builds everything, installs it on the TV, and serves the matching player at
<http://localhost:45830> until you press Ctrl+C. It replaces a player that is
still running from an earlier build. Add `--no-player` to stop after the
install. To use that player, choose **Use local development client** on the
TV once, under **Advanced settings**.

This stops any active stream. The TV then runs only the new version: the
controller restarts into it, and the worker, capture and encoders start fresh
from the installed files on every stream. An update through Homebrew Channel
does the same once no stream is playing.

To see whether the TV and PC are up to date, run
`tools/dev/tv.sh check`.

Follow the [user guide](guide.md) for pairing and playback, and the
[development guide](development.md) for local browser hosting, faster
iteration and recovery.

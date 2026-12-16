# Early release candidate evidence

Historical record from the 2026-12-13 review. Deployment and support statements refer to that period.

## Website verification

The player and empty Homebrew catalog are live at `https://woscap.github.io/`
and `https://woscap.github.io/repo.json`. The [Chromium smoke run](https://github.com/woscap/woscap.github.io/actions/runs/49063788863) loaded the public page with `crossOriginIsolated: true` and an active service worker. Live TV pairing and playback from this origin remain untested.

## First CI candidate

The clean build from source commit `b809193` passed in [Actions run 49062848649](https://github.com/woscap/woscap/actions/runs/49062848649). The IPK SHA-256 is `2d4bb8403072fff6045d2e7c1c9f4becfae109b45474de6f2af55ae80d602950`. Its embedded GPU sender SHA-256 is `c6e0299cce3178b6625135a9e8e7c01046b203f3e39e5ec5d059fba49ebf447f`; the local B5-accepted `gpu-live` sender is `4938692dca0c43891cb3fc1eb800b49a9a3f87b86947e20267ae1a461c91e987`. The binary mismatch blocks publishing this candidate. A second [candidate run 49063502766](https://github.com/woscap/woscap/actions/runs/49063502766) also passed and uploaded the IPK, checksum and Homebrew manifest. Its manifest hash matches the IPK and declares `rootRequired: true`; its embedded sender has the same unverified hash.

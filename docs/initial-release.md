# Initial release plan

Status: in preparation. The B5 is the only TV with end-to-end test evidence.

## Publishing path

1. Deploy the browser build to `https://woscap.github.io/` and verify a real Chrome or Edge window reports `crossOriginIsolated`. Test pairing and live playback from that exact URL on the B5. The URL's origin is part of browser pairing, so changing it requires pairing again.
2. The TV defaults to `https://woscap.github.io` and still lets its owner configure a self-hosted origin.
3. Run the TV package candidate workflow from a clean checkout. Record its source commit, package SHA-256 and GPU sender SHA-256.
4. Compare the GPU sender with the B5-tested baseline. Resolve the current mismatch between the default package build and the accepted `build/gpu-live/gpu-shared` sender before allowing a release tag to publish the IPK.
5. Choose a license for project code; inventory redistribution notices for bundled codecs, shaders and model assets. Add complete notices to the package and source archive.
6. Test IPK first install, pairing, browser and desktop playback, reboot, upgrade, revocation and uninstall on the B5. Record exact model and firmware. Do not claim support for other models until their owners test them.
7. Create a version tag matching `apps/tv/webos-app/appinfo.json`. Run **Prepare TV release draft** with the successful package candidate run ID and tag. Its gates require a license, matching source commit, checksum, manifest and B5-tested GPU sender hash.
8. Publish the release after reviewing those assets. The static `https://woscap.github.io/repo.json` catalog remains empty until a public release with both the manifest and IPK exists. A portable Linux desktop package remains separate work; the source build is available now.

The [release review](release-review.md) contains other code and packaging risks,
including request validation before stream replacement and TV capability
negotiation. Close those before calling the release stable.

## Website verification

The player and empty Homebrew catalog are live at `https://woscap.github.io/`
and `https://woscap.github.io/repo.json`. The [Chromium smoke run](https://github.com/woscap/woscap.github.io/actions/runs/49063788863) loaded the public page with `crossOriginIsolated: true` and an active service worker. Live TV pairing and playback from this origin remain untested.

## First CI candidate

The clean build from source commit `b809193` passed in [Actions run 49062848649](https://github.com/woscap/woscap/actions/runs/49062848649). The IPK SHA-256 is `2d4bb8403072fff6045d2e7c1c9f4becfae109b45474de6f2af55ae80d602950`. Its embedded GPU sender SHA-256 is `c6e0299cce3178b6625135a9e8e7c01046b203f3e39e5ec5d059fba49ebf447f`; the local B5-accepted `gpu-live` sender is `4938692dca0c43891cb3fc1eb800b49a9a3f87b86947e20267ae1a461c91e987`. The binary mismatch blocks publishing this candidate. A second [candidate run 49063502766](https://github.com/woscap/woscap/actions/runs/49063502766) also passed and uploaded the IPK, checksum and Homebrew manifest. Its manifest hash matches the IPK and declares `rootRequired: true`; its embedded sender has the same unverified hash.

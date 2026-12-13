# Initial release plan

Status: in preparation. The B5 is the only TV with end-to-end test evidence.

## Publishing path

1. Deploy the browser build to `https://woscap.github.io/` and verify a real Chrome or Edge window reports `crossOriginIsolated`. Test pairing and live playback from that exact URL on the B5. The URL's origin is part of browser pairing, so changing it requires pairing again.
2. The TV defaults to `https://woscap.github.io` and still lets its owner configure a self-hosted origin.
3. Run the TV package candidate workflow from a clean checkout. Record its source commit, package SHA-256 and GPU sender SHA-256.
4. Compare the GPU sender with the B5-tested baseline. Resolve the current mismatch between the default package build and the accepted `build/gpu-live/gpu-shared` sender before allowing a release tag to publish the IPK.
5. Choose a license for project code; inventory redistribution notices for bundled codecs, shaders and model assets. Add complete notices to the package and source archive.
6. Test IPK first install, pairing, browser and desktop playback, reboot, upgrade, revocation and uninstall on the B5. Record exact model and firmware. Do not claim support for other models until their owners test them.
7. Create a version tag matching `apps/tv/webos-app/appinfo.json`, attach the verified IPK and checksum to a draft GitHub release, then publish the release after review. A portable Linux desktop package remains separate work; the source build is available now.

The [release review](release-review.md) contains other code and packaging risks,
including request validation before stream replacement and TV capability
negotiation. Close those before calling the release stable.

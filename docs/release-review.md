# Release checklist

- Manually run **Build and release woscap** on the intended source commit to
  build a candidate for testing. Record the
  run ID, version, IPK and component SHA-256 hashes. Inspect the build evidence
  JSON, verify the adjacent checksum and run `tools/dev/tv.sh test package IPK`.
  Confirm the Homebrew manifest identifies the same package and requires root.
- Verify the hosted browser origin in Chromium with cross-origin isolation
  and a working service worker. Pair and play from that origin on the B5.
- On the B5, record model, firmware, source revision and component hashes for
  first install, reboot, idle and streaming upgrade, active revocation,
  uninstall, boot-hook removal, old-controller termination and reinstall.
  Verify preserved credentials on upgrade and fresh pairing after reinstall.
- Prove exact decode and frame timing on the physical B5 for the candidate GPU
  sender. Record its reproducible source provenance and approved SHA-256.
  Follow the GPU constraints in [CLAUDE.md](../CLAUDE.md).
- Close release-blocking items in the [security review](security-review.md).
  Settle project licensing and include redistribution notices for each shipped
  component. See [credits](credits.md) and the [dependency map](production-dependencies.md).
- Push the version tag after candidate signoff. Use `v` plus the version in
  `appinfo.json`, for example `v0.2.15`. The tag triggers a clean build and an
  early-access GitHub prerelease with the verified IPK, checksum, manifest and
  browser site archive. The workflow requires the host checks and a project
  license. Verify the candidate's GPU sender hash during B5 signoff.
- After the release is public, the source workflow dispatches Pages with the
  release tag and waits for the deployment result. Pages stages the browser
  client from that tag and publishes the Homebrew catalog with a link to that
  release's manifest. The dispatch requires
  the GitHub App configuration in the [Pages repository](https://github.com/woscap/woscap.github.io#readme).

## Outstanding evidence

The clean candidate at source `b809193` from Actions run 49062848649 had IPK
SHA-256 `2d4bb8403072fff6045d2e7c1c9f4becfae109b45474de6f2af55ae80d602950`.
It embedded sender `c6e0299cce3178b6625135a9e8e7c01046b203f3e39e5ec5d059fba49ebf447f`,
which differs from the B5-tested baseline in the [evidence ledger](handoff.md).
The 0.2.16 sender passed exact decode and replay timing on the B5, and the
project is GPL-3.0. Live HDMI playback from the hosted browser and the installed
lifecycle checks are still open. [Historical CI and website evidence](research/initial-release-history.md)

# woscap agent guidance

Use [development.md](docs/development.md) for commands, [architecture.md](docs/architecture.md)
for system layout, and [handoff.md](docs/handoff.md) for dated test evidence.
[encoder-development.md](docs/encoder-development.md) covers encoder validation.
Before GPU or TV work, follow the [GPU prerequisites](CLAUDE.md#read-the-gpu-documentation-before-any-gpu-work)
and [TV procedures](CLAUDE.md#updating-the-tv) as applicable.

## Working principles

- **Use the documented development loop.** Build, install, and serve the matching
  TV app and browser player with `tools/dev/tv.sh build-install`. Use the local
  `TV_IP` setting and the script's status and check commands to identify what's
  running. Improve the shared script and docs when the routine loop falls short.
- **Verify the user-facing path.** Run the closest available real test yourself.
  For playback, use the actual browser player and its matching TV build. For
  gameplay performance, test live HDMI with motion. Report the revision or artifact
  tested and whether the evidence is from a build, replay, or live test.
- **Measure the bottleneck first.** Distinguish sustained FPS from per-frame
  latency. Check tail latency, actual bitrate and bursts, and visual quality where
  relevant. Label timing buckets by what they measure, including clock uncertainty
  and where capture-to-display measurement ends. Verify CPU SIMD and check the
  shipped GPU shader with the Mali Offline Compiler, then time it on the target TV.
- **Answer questions before changing the system.** Explain the current behavior
  and tradeoffs when the user is still deciding. Once asked to proceed, carry the
  work through verification. Give the user the exact step when pairing, access,
  or credential entry requires their involvement. Keep credentials in the intended
  secret store.
- **Give experiments their own success criteria.** Evaluate low-latency play and
  predictable streamer delay against their respective goals. Check visual quality
  as well as frame rate before promoting an experimental mode. Record results
  and remove prototypes once their work is complete.
- **Make choices legible.** Explain encoder options by quality, latency, bandwidth,
  loss handling, and known TV support. For untested TVs, state what is known,
  identify the expected fallback, and point users to diagnostics. Name components
  by their roles and explain the build or runtime dependencies that shape the layout.
- **Build only with the pinned toolchain.** Never use the PC's compilers,
  interpreters or libraries. Run builds and tests through `tools/dev/tv.sh` or
  `tools/tv-build/run.sh`, pin every tool and dependency, aim for the latest
  stable compilers, and keep builds byte-for-byte reproducible. Follow the
  [toolchain rules](CLAUDE.md#toolchain-and-dependencies).
- **Make results reproducible.** A release tag should produce a matching TV package,
  browser client, and Homebrew catalog. Document the inputs and steps for generated
  assets. If asked to extract artwork with filters, derive the boundary from the
  source image and disclose any hand-authored inputs.

## Worktrees and integration

Prefer a new worktree and a named branch for each independent implementation,
refactor, or experiment. Continue in an existing worktree when it already contains
the task or the user directs you there. Check the checkout and choose the base
explicitly, especially if the shared checkout has uncommitted work. Create the
worktree with `git worktree add -b <branch> <path> <base>`.

When reviewing open work, start with:

```sh
git worktree list --porcelain
git -C "$worktree" status --short --branch
git -C "$worktree" diff --stat
git -C "$worktree" diff --cached --stat
git log --left-right --oneline "$target...$branch"
git diff --stat "$target...$branch"
```

Set `worktree`, `target`, and `branch` to the checkout path, intended integration
branch, and worktree branch. Status shows untracked files as well as edits. The
three-dot diff shows the branch's committed changes since its common base with
the target. Read the relevant full diffs and inspect the branch's test evidence
before integrating.

When asked to push completed work from a worktree, merge the worktree branch
into the intended target branch first, then push the target branch. Use `main`
unless the user or repository specifies a different target. Push a worktree
branch separately when the user asks for that branch or a pull request.

Coordinate with any active session whose uncommitted work is needed. Use a clean
checkout for integration. If the target checkout is dirty, prepare and test the
merge on an integration branch in a separate worktree, then land it when the
target can be updated without disturbing local changes. Resolve conflicts against
both sides' intended behavior and run the relevant checks on the combined result.
Report the branches merged or still pending and the checks run. Remove completed
worktrees only after confirming their changes are integrated and their checkouts
are clean.

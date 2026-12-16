# Design review and agent handoffs — 2026-12-13

Repository inspection, not a completed security audit or hardware validation. No builds,
tests, deployment or external release-status verification were performed. Existing
untracked work was left untouched. Recheck the working tree before taking a task.

The process split (controller, stream worker, native capture and browser playback)
is understandable. The largest maintainability problems are contradictory state in
documents, production code mixed with experiments, and incomplete discoverability of
build and validation paths. Prefer small changes with explicit acceptance criteria;
do not begin with a wholesale rewrite.

## Findings supported by this checkout

- `README.md` has an empty heading and “Install guide TBD” despite `docs/guide.md`.
  Its latency claims lack a nearby measurement context. Keep a short introduction,
  tested scope, install/build entry points and links.
- `docs/handoff.md` says both 0.2.15 and 0.2.14 are running in its current-state
  section. It mixes accepted local binaries, superseded deployments and future work.
- `docs/release-review.md` still describes browser support as a feasibility proposal
  and says the build emits no manifest. Browser implementation and manifest workflows
  now exist. `docs/initial-release.md` already documents these workflows.
- `docs/testing.md` mixes reusable instructions with a particular Bazzite/Beanjar
  trial and says the launcher forwards only TCP after describing UDP forwarding.
- Browser design/history spans 668 lines across `browser-client.md` and
  `browser-pairing.md`. Preserve trust and wire-format details, but separate them
  from prototype history and duplicate onboarding instructions.
- `server.go` stops the existing stream before `startWorker` checks session length,
  input and sender arguments. The browser path also stops before calling
  `startWorker`; audit its earlier validation separately. This is a concrete
  lifecycle design issue, not merely stale release prose.
- Production encoders and shared headers live under `tools/diagnostics/`.
  Directory names cannot establish that code is unused or safe to delete.
- `tv.sh test` runs `go test -mod=readonly ./...` only. Five Go fuzz targets,
  security regression tests, JS tests and a native libFuzzer harness already exist.
  The two checked-in Actions workflows are manually triggered release workflows;
  they do not provide a pull-request test/fuzz gate.
- `tv.sh` has useful help, but groups build/test/capture as needing WEBOS_SDK even
  though test uses a Go container. Its container path uses `--pull=never`, so fresh
  developers must discover the image bootstrap requirement.

## Documentation disposition

| Document | Action |
| --- | --- |
| README | Cut to purpose, tested scope, quick entry points and limitations. Remove placeholder and editorial self-assessment; qualify performance claims with evidence. |
| guide | Keep as the sole user onboarding and troubleshooting guide. |
| build | Keep as the shortest reproducible fresh-checkout build/install path. |
| development | Keep command reference and iteration/recovery workflows; remove duplicated full onboarding. |
| testing | Rewrite around executable test tiers; move machine-specific VM trial history to research. |
| architecture | Keep process diagram, ownership, lifetime and trust boundaries; link installation details and codec reference rather than repeating them. |
| protocol + browser-pairing | Keep precise native/browser protocol references. Cut repeated UX, file tours and historical decisions; retain encoding, binding, rotation and revocation semantics. |
| browser-client | Reduce to current media pipeline and supported behavior; archive useful prototype measurements in research. |
| handoff | Replace with a short dated evidence ledger: revision, artifact digest, hardware/firmware, result, outstanding validation. Archive history. |
| initial-release + release-review | Merge into one actionable release checklist; remove retired desktop work and completed proposals. |
| tv-capabilities | Separate implemented behavior from proposed probing; retain hazardous-probe constraints. |
| future-ideas | Keep optional ideas out of required onboarding; remove duplicates of active tasks. |
| research, inventories, benchmark notes | Preserve measurements, failures and constraints. Add status/provenance and repair links; prose polish is low priority. |
| credits | Preserve; reconcile against the actual shipped dependency inventory. |

Target roughly half the current narrative in top-level docs, as an editorial goal,
not a quota. Never cut unique operational constraints or protocol details to meet it.
Avoid creating another permanent parallel source of truth: retire this review after
its tasks are tracked and completed.

## Assignable next actions

Each item can be handed to an agent with its scope and completion criteria below.
P0 is release-blocking review/correctness work; P1 is the next maintainability pass.

### S1 — P0: independent security review

Scope: `apps/paired/`, browser JS/WASM, native decoders/capture, TV launcher and
management scripts, build/download/release scripts, `third_party/quic-go.patch`.
Map unauthenticated LAN, paired-client, browser-origin, local-process and supply-chain
boundaries. Inspect CPace transcripts and identity binding, certificate rotation,
origin/redirect handling, ticket replay/expiry, revocation of live sessions, resource
limits, local socket/state permissions, subprocess arguments and cleanup. Assess the
privileges each process actually needs and the custom congestion-control behavior.
Review existing `security_poc_test.go` assertions before treating old FINDING comments
as open vulnerabilities. Include report/log redaction and shipped dependency notices.

Done: a threat model and findings with exact source locations, attacker prerequisites,
impact, reproducible evidence, remediation and regression-test plans. Distinguish
confirmed flaws from hypotheses and accepted risks. Test locally first; hardware
experiments must follow repository constraints. This task is not satisfied by a
scanner report or passing existing tests.

### D1 — P0: validate stream replacement before disruption

Scope: shared request validation in `server.go`, `browser_tv.go` and worker startup.
Validate before stopping playback, share validation between transports, and define
serialization for simultaneous starts. Document whether a valid request whose worker
fails to launch can restore the previous session; do not promise atomic replacement
without implementing it.

Done: rejected requests leave the active stream intact, with native/browser regression
coverage; concurrent starts and worker startup failures have explicit tested outcomes.

### E1 — P1: developer entry point and discoverability

Scope: `tools/dev/tv.sh`, `docs/build.md`, `docs/development.md`, README links.
Keep `tv.sh` as the public entry point. Publish a concise command table with purpose,
prerequisites, inputs, outputs, whether TV access is needed, and interruption effects.
Cover full build, client-only iteration, deploy/install/check/logs/rollback, tests and
browser asset rebuilding. Explain container bootstrap, caches and clean rebuilds.
Start with accurate `help`; consider `list` and a read-only `doctor` command if these
reduce duplication. A new task runner or interactive UI is optional, not a prerequisite.
Provide artifact discoverability: source revision, package and component digests,
paths, version and validation status. Extend existing `check` where practical.

Done: a developer can follow the docs from a clean supported Linux checkout to build
without a TV, run local tests, then deploy/check/recover on their TV. Validate commands
in a disposable checkout, record prerequisites and failures, and ensure help works
without SDK/container/TV access. Do not silently install host tools or alter networks.

### T1 — P1: unified testing and continuous checks

Scope: test entry points, `.github/workflows/`, `docs/testing.md`.
Expose documented suites for Go, browser/JS, native sanitizer regressions, fuzzing,
package verification, VM integration and hardware acceptance. State which are included
in the default command and which need extra dependencies. Add PR checks for fast host
suites and role builds; reserve longer fuzzing and package builds for suitable jobs.
Include race testing where supported and meaningful session lifecycle assertions.

Done: one discoverable interface runs host checks without TV access; a failing suite
fails the command/CI; logs identify the suite and reproduce its invocation. Existing
JS/security/native regressions are actually run. Hardware tests remain explicit and
record firmware, revision and artifact hashes. Coordinate interface changes with E1.

### F1 — P1: extend existing fuzzing

Scope: `fuzz_security_test.go`, `tools/fuzz/`, browser framing/reassembly and WASM.
First reproduce existing seeds and regression artifacts under ASan/UBSan. Supply a
repeatable harness build/run command and bounded smoke runs. Add stateful coverage
for browser records, tickets and media fragmentation: truncation, duplicates, reorder,
sequence wrap, oversized dimensions, key/delta transitions and invalid JPEG tables.
Compare native and WASM decode behavior using shared valid/malformed fixtures.
Check harness assumptions against current browser limits, rather than removed desktop
code. Preserve minimized failures as deterministic regression tests.

Done: documented corpus ownership, sanitizer runs, time/memory budgets, failure artifact
retention and longer scheduled/manual campaigns. Assert bounded resource use and valid
state transitions as well as absence of crashes. Coordinate CI wiring with T1.

### C1 — P1: documentation reduction

Scope: documentation disposition table above, plus links from README and CLAUDE.md.
Verify each retained behavioral claim against source or dated test evidence. Keep one
canonical home per subject. Separate implemented, proposed and measured statements.
Do not infer current installed TV state from old logs or silently turn research into
support guarantees. Preserve GPU constraints and accepted/rejected experiment evidence.

Done: the short user/developer paths work, duplicated instructions and stale proposals
are removed, local links resolve, and no required instruction depends solely on ignored
`build/` artifacts. Coordinate build/test sections with E1/T1 and security details with S1.

### R1 — P1: release evidence and package lifecycle

Scope: release checklist, packaging/workflows, self-update and launcher lifecycle.
Resolve accepted GPU binary versus source-build mismatch with reproducible provenance
and physical B5 decoding/timing evidence. Audit candidate workflow provenance and
artifact checks. Verify first install, reboot, upgrade idle/streaming, revocation,
uninstall/reinstall, boot-hook removal and old-controller termination. Inventory licenses.

Done: one checklist backed by artifact-specific results; unresolved compatibility,
license and GPU validation gates stay visible. No release publication is part of this task.

### A1 — P2: production/experiment boundary

Scope: dependency inventory for package inputs, encoders, capture and shared headers.
Trace includes and build/package references before proposing deletion or relocation.
Identify stable interfaces: ring layout/version, process ownership, wire codec IDs and
capability negotiation. Propose small moves separating shipped runtime code from probes.

Done: an explicit production dependency map and incremental cleanup patches verified by
clean package builds. Never delete a diagnostic directory merely because of its name.
Preserve hardware constraints and coordinate any GPU work with the required GPU docs.

## Sequencing and ownership

Start S1 and D1 first. E1, C1 and fuzz inventory can proceed independently with explicit
file ownership. T1 consumes E1's command interface and F1's harnesses. R1 consumes
security findings, lifecycle fixes and hardware evidence. A1 follows the inventory and
should not block documentation cuts. Avoid concurrent edits to shared docs and scripts;
each handoff should report changed files, checks run, remaining uncertainty and follow-ups.

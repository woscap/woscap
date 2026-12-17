# Instructions for Claude sessions

@AGENTS.md

Use `docs/development.md` for commands and `docs/handoff.md` for dated test evidence.
`docs/encoder-development.md` covers the SIMD, shader and playback checks for encoder work.
`docs/architecture.md` describes the parts of the system and how they connect. Several sessions share this workspace and most work
is uncommitted, so check `git status --short` before editing.

## Read the GPU documentation before any GPU work

Before you design, write, change or estimate anything that runs on the TV's GPU, read
these files: shaders, Vulkan code, GPU codec plans, or GPU timing estimates. Then apply
them stage by stage to the plan. A summary of them is not enough, so do not skip this:
plans that ignored them repeated mistakes the docs already record.

1. `tools/diagnostics/gpu-mpeg2/README.md`, all of it. It has the B5 stage timings, the
   register pressure findings, and why 8x8 transforms were slow. It also covers image
   stores at 0.5 G/s, AFBC and fragment against compute, and what the driver supports.
2. `docs/research/gpu.md` and `docs/research/1440p.md`.
3. `docs/pyrowave-benchmark.md`. It is an example of a desktop-GPU design that is limited
   by load/store traffic on this GPU.
4. Local only, in `build/` (git-ignored); read them if present:
   - `build/agent-reports/SUMMARY.md`, the "GPU H.264" and "GPU documentation pass" sections.
   - Arm Best Practices, `build/agent-reports/docs-arm/bp4/bp.txt`.
   - The Mali Offline Compiler guide, `build/agent-reports/docs-arm/malioc/m.txt`.

The facts that decide most designs:

- **GPU:** Mali-G57 **MC1**, one shader core at a fixed 796.5 MHz with no DVFS, driver
  kbase r51p0, 32-bit stock Vulkan driver. It does about 25 G FP32 FMA/s, 32 G FP16 FMA/s
  and 3.2 G bilinear samples/s.
- **Occupancy:** more than 32 work registers halves the thread count, and at 64 the
  shader spills to the stack. Check every shader with the Mali Offline Compiler:
  `build/tools/arm-ps/Arm_Performance_Studio_2026.5/mali_offline_compiler/malioc -c Mali-G57 --compute --vulkan FILE.spv`.
- **Shared memory** is ordinary RAM behind the load/store cache. It is not fast local
  memory. Subgroup operations (CLPER) run at quarter rate, so pack two values into each
  reduction.
- **Image stores** run at about 0.5 G/s, about 4 ms for a 1080p luma plane. Write
  reconstructions to linear buffers instead.
- **Samplers:** use `mediump` samplers for 64-bit full-rate returns. highp gathers run at
  half rate.
- **AFBC** is unavailable for storage or aliased images. It made scattered
  motion-search reads slower.
- **Image layouts** affect only transaction elimination, which needs render-pass color
  attachments. GENERAL costs nothing for compute-only use.
- **Queues and dispatch:** a second queue adds no parallelism on this JM GPU, and
  indirect dispatch adds a helper job. Avoid ALL_COMMANDS barriers.
- **Exactness:** the PC GPU's reconstruction does not match FFmpeg, but the B5's does.
  Verify exact decoding on the TV after every shader change.
- **Budget:** at 1080p60 the GPU H.264 encoder uses about 13.5 ms of the 16.7 ms budget,
  and at 1440p30 about 22 ms of 33 ms. There is no emulator, so time on the B5.

## Toolchain and dependencies

- **Never build or test with the PC's own tools.** Compilers, interpreters, SDKs and
  libraries come only from the pinned image in `tools/tv-build/Containerfile`. Use
  `tools/dev/tv.sh`, or `tools/tv-build/run.sh CMD` for anything it does not cover. The PC
  supplies only Bash, coreutils, Git, Podman, `flock` and SSH. Do not install a missing tool
  with Homebrew, pip, npm or cargo: add it to the Containerfile.
- **Pin everything.** Use an image digest, a dated Debian snapshot, an archive checksum, a
  `go.sum` entry or an Action commit SHA. No `latest` tags, live package repos or
  unverified downloads.
- **Use the latest stable compilers.** When you update the toolchain, move the snapshot and
  every archive together, following
  [Updating the toolchain](docs/production-dependencies.md#updating-the-toolchain).
  Document any deliberate hold-back beside its pin.
- **Builds are reproducible.** Two clean builds of a revision must give the same IPK
  SHA-256. Check that after changing the image, Makefile or packaging. Keep timestamps,
  host paths and unsorted file lists out of outputs.
- **Warnings are errors.** C and C++ builds use `tools/tv-build/warnings.flags`. Fix the
  code; do not drop a flag to get a build through.
- Start a new build script with the `WOSCAP_BUILDER` line described in `run.sh`, so running
  it directly also uses the image.

## Updating the TV

Use `tools/dev/tv.sh` for every update. Do not hand-run `scp`, `luna-send`, `kill` or
`manage.sh boot` on the TV: past sessions lost much time that way. The table and details
are in `docs/build.md` and `docs/development.md`.

- **One command:** after any change, and whenever you tell the user how to test one, use
  `tools/dev/tv.sh build-install`. It builds the TV package, PC helper and browser site
  from one source tree, installs the package and serves the matching player at
  localhost:45830, replacing an older player. Do not give the user other build, install
  or player commands for this, and do not add new ones. In a session, use `--no-player`
  unless you need the player. Raise the version in `apps/tv/webos-app/appinfo.json`
  first when releasing.
- The TV's address comes from `TV_IP` in the git-ignored `.env` (see `.env.example`). Do
  not ask for it or put it in commands.
- Run `tools/dev/tv.sh check` before and after. It is read-only and exits 1
  when the installed version, the running controller, a TV binary or a PC build is out of
  date, and it names the build of the TV's `gpu-shared`.
- Only to measure or replace single binaries:
  `tools/dev/tv.sh deploy --keep-gpu`, `--gpu build/NAME/gpu-shared` or `--wavelet DIR`.
  Finish with `build-install`.
- `build-ipk` compiles its own GPU sender from source. Before shipping a GPU change,
  verify exact decoding and timing on the B5. The accepted sender is listed under
  "Builds" in `docs/handoff.md`. Never package `build/gpu-mpeg2/gpu-shared` with
  `tv.sh package` without checking it: 0.2.11 and 0.2.12 shipped that old sender by mistake.
- The PC helper (`build/paired/woscap`) must match the TV's controller and worker;
  `build-ipk` refreshes it. The browser is the playback client; the native desktop client has been removed.
- If an install fails, quote the installer lines the script prints and keep the log from
  `build/paired/tv-logs/`. Do not retry blindly.
- Record a new installed version, or a change to the accepted GPU sender, in
  `docs/handoff.md`, with the source revision, artifact hash, model and firmware.

## Working with the TV

Run `tools/dev/tv.sh status` before you run any test on the TV. If a
stream is active, stop it without asking: the user has approved that for development
updates and tests (`tv.sh deploy`, `install` and `restart` stop it themselves). Say so
afterwards. A sudden reboot may be the OLED pixel refresh, not a
crash. Never give the hardware H.264 encoder input wider than 1280 pixels; that has
coincided with reboots.

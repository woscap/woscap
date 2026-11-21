# Development

## Proposed repository layout

| Path | Contents |
| --- | --- |
| `apps/desktop/` | SDL3, ImGui and GStreamer desktop client. Linux first, with Windows support in the same app. |
| `apps/webos/` | Installable TV UI, TV-side service and native capture and encoder helpers. |
| `docs/` | Setup, compatibility, benchmark summaries, protocol and upstream credits. |
| `tools/diagnostics/` | Maintained hardware probes, benchmarks and recovery tools. |
| `tools/legacy-ssh/` | Temporary SSH launcher and deployment tools used by the prototype. |
| `third_party/` | Dependency references, patches and license notices for modified upstream code. |
| `artifacts/` | Local captures, logs and raw benchmark output, ignored by Git. |
| `.devcontainer/` | Shared Linux compiler and development dependencies. |

## Prototype migration

1. Import the TV service, package sources and the working Motion JPEG and
   hardware H.264 paths. Audit path assumptions in the SSH launcher before
   moving it, and leave a working SSH entry point for hardware testing.
2. Capture the exact upstream revisions and local changes for the capture
   dependency. Carry the original license notices and the prototype's
   research credits, including hyperion-webos, tv-native-apis and PicCap.
3. Keep the useful, repeatable probes and summarize the benchmark evidence in
   Markdown. Keep raw logs, firmware artifacts, captures, private keys and
   machine-specific configuration out of the repository.
4. Once the relocated SSH path works, bundle helpers with the TV package and
   implement the paired LAN controller. Keep the existing media paths during
   that change so that control and streaming can be tested independently.

## VS Code and Codex

Open this repository in VS Code and use **Dev Containers: Reopen in Container**.
The configuration requests the Codex IDE extension alongside the C++ tools.
Sign into Codex through the extension. A standalone Codex CLI is optional.
Use **Developer: Show Running Extensions** to verify where VS Code put the
extension. When a Codex terminal session needs the container toolchain and
the IDE extension is running locally, run the CLI from the integrated
container terminal.

The workspace is shared with the host. Keep native Bazzite playback,
Gamescope, and real TV tests on the host for now. The container is for editing,
building and headless checks. It has no TV credentials or host networking
configuration baked into it.

Build the desktop client inside the container with:

```sh
cmake -S apps/desktop -B build/desktop-container -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build/desktop-container
```

To run the newly built desktop client on Bazzite, use a separate native build
directory and pass the prototype launcher to the binary. The usual prototype
launcher still builds and starts the known-good version from the old workspace.

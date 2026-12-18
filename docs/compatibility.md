# Supporting more TVs and more versions

Status: design, 2026-12-15, partly built in 0.2.19. [What 0.2.19 does](#what-0219-does)
describes the built part; the rest is still a plan.
[architecture.md](architecture.md) and [protocol.md](protocol.md) describe the
code as it is.

This covers two problems:

1. **Different TVs.** TVs differ in GPU, CPU speed and capture libraries, so
   they need different encoders. Only the LG B5 is tested.
2. **Different versions.** The player page updates when we publish the site. The
   TV updates when its owner installs a package. The two will often differ.

## Decisions

- **The TV says what it can stream, and the player picks from that list.** The
  player never names an encoder. A new encoder for a new TV that produces a format
  the player already knows needs no player change.
- **One whole number, the protocol number, says whether a player and a TV
  understand each other.** They must match exactly. The app version (0.2.15) is for
  people and bug reports, and code never compares it.
- **The site keeps old players.** If the TV is older than the newest player, the
  page switches to the player that matches the TV. We can then break the protocol
  in any release without writing compatibility code.
- **Pairing and sign-in stay stable,** because the player must sign in before it can
  learn the TV's protocol number.
- **One TV package for all models.** It carries every encoder, and the TV chooses
  among them when it runs.

Not covered: TVs that are not LG webOS, several saved TVs in one browser (the
player saves one), and updating the TV from the player.

## What 0.2.19 does

One package serves every model, and nothing is chosen by model name.

| Part | How it is chosen |
| --- | --- |
| Programs | ARM64, or the copies in `bin/arm32` when the TV's kernel is 32-bit (`manage.sh`, `installed` in `modes.go`). Those are the controller, worker, JPEG sender and audio sender |
| HDMI capture | `libvtcapture`. Firmware without it uses `libdile_vt`, at 1080p |
| Interface capture | `libhalgal`, then `libgm`, then slow Luna screenshots |
| Encoders | `modes.go` has one row per codec. An encoder is offered when it is installed, the CPU can run it and, for the GPU ones, `tv-probe vulkan` finds the features its shaders need |
| Player menu | The TV sends `modes` and `unavailable` with `ready`. The player turns the others off and shows the TV's reason. TVs from before 0.2.19 send neither, and everything is offered |
| TV app | Runs in Chromium 38 and later; `tv.sh test app` checks the versions TVs have |

The GPU check reads the driver's properties and does no GPU work. It runs when a browser
first signs in, and once per controller start. If the TV restarts during it, it is not
tried again and the GPU encoders stay off.

| TVs | Install, app, pairing | HDMI capture | Encoders offered |
| --- | --- | --- | --- |
| B5 (2025) | Works | Works | All |
| CX (2020) | Emulator only | Untested: has `libvtcapture` | JPEG tiles, MJPEG |
| QNED81 (`QNED816RE`), probably A3 and B3 (2023) | Not tested | Untested: has `libvtcapture` | JPEG tiles, MJPEG. PowerVR GPU |
| B9, C9 (2019) | Emulator only | Untested: `libdile_vt` | JPEG tiles, MJPEG |
| B7 (2017), B6 (2016) | Emulator only | Untested: `libdile_vt` | JPEG tiles, MJPEG, with the 32-bit programs |

The GPU check only looks for a Mali driver. The QNED81 has a PowerVR driver with Vulkan;
the shaders have never run on one, and a wrong picture gives no error, so they stay off.

**Sound** comes from `arecord` on ALSA device `hw:0,10`, the one place that is still
specific to the B5. LG's firmware does not say which device is the TV's sound output on
other models: its configuration names playback devices only. Without that device, the
picture plays and there is no sound. woscap does not try other capture devices, because
one of them can be a microphone (card 1 `FARFIELD` on the B5). The TV report lists
the devices, so a report from a model is enough to add it.

Speed is unknown on everything but the B5. **Only a report from a real TV can move a row
to "works"**: the [emulator](research/beanjar-capability-matrix.md) has no HDMI input, no
TV GPU and no realistic speed. Firmware facts per TV are in the
[GPU research](research/lg-tv-gpus.md#kernels-and-firmware-libraries-2026-12-17).

## What assumed a B5

As of 0.2.18. 0.2.19 fixes the second to fifth rows; the third by turning the encoder off.

| Assumption | Where | On other TVs |
| --- | --- | --- |
| The codec name fixes the encoder, format, size and frame rate (`h264-gpu-60`) | `browserCodecs`, `modes.go`; `index.html`, `worker.js` | Another H.264 encoder would need a new name in the player too |
| Every format in the menu works | `index.html` | The player offers formats the TV cannot run |
| The GPU runs 16 shader invocations per subgroup | `gpu-mpeg2` shaders; nothing checks it | On the C2–C5 (expected size 8) the picture would be wrong, with no error ([details](research/gpu.md#portability-to-other-mali-gpus-2026-12-12)) |
| HDMI capture uses `libvtcapture.so.1` | `apps/tv/capture/main.cpp` | Older models may need `libdile_vt` ([capture](research/capture.md#hdmi-capture-and-platform-coverage)) |
| Interface capture uses `libhalgal.so.1` | `apps/tv/capture/main.cpp` | Falls back to slow screenshots |
| The network link carries 82 Mb/s | `WOSCAP_PACE_MBPS` in `media.go` | A different link speed needs a different limit |
| Pointer steps match the B5's acceleration | `pointer.go` | The pointer may land in the wrong place |

## Part 1: different TVs

### Three names instead of one

| Name | Example | Who uses it |
| --- | --- | --- |
| **Stream format**: the bytes the player decodes, with a revision | `h264/1`, `jpeg/1`, `jpeg-tiles/1`, `wavelet/1` | TV and player |
| **Mode**: a stream format at a size and frame rate | `h264-1080p60` | TV and player |
| **Encoder**: the program that produces it | `gpu-mali-sg16`, `x264`, `jpeg` | TV only |

Several encoders can provide the same mode. On a B5, `h264-1080p60` comes from
the GPU sender. On another TV it could come from a different shader set or from
x264, and the player would see no difference.

### The encoder table

One Go table replaces the switches in `media.go` and the `browserCodecs` map:

```go
type encoder struct {
    ID     string          // "gpu-mali-sg16"; appears in logs and reports only
    Binary string          // "gpu-shared"
    Modes  []mode          // what it can produce
    Check  bool            // the binary supports --check
    Args   func(mode, settings, ring string, port int) (args, env []string, err error)
}

type mode struct {
    ID, Stream         string  // "h264-1080p60", "h264/1"
    Width, Height, FPS int
    Bitrate, Quality   *limits // min, max, default; nil hides the control
    Experimental       bool
}
```

The table's order is the order of preference. For each mode, the TV uses the first
encoder that passes its checks. The rest of the contract stays as it is: an encoder
reads the shared ring and sends framed UDP to the worker.

Capture gets the same treatment when a second method exists. Every capture
method writes the same ring, so encoders do not depend on it.

### How the TV decides

```mermaid
flowchart LR
  F["Facts<br/>model, SoC, GPU,<br/>webOS, libraries"] --> Q["Known problems<br/>can only turn off<br/>or limit"]
  T["Encoder table"] --> C["Checks<br/>each encoder with --check"]
  Q --> C
  C --> O["Offers<br/>saved until the app or<br/>firmware changes"]
  O --> P["Player keeps what<br/>this browser decodes"]
```

1. **Facts** come from the read-only probe that already exists
   (`woscap-probe`). It gets a short machine-readable output.
2. **Known problems** are a small table in the package, keyed by SoC, GPU and
   webOS version. An entry can turn an encoder off or limit it, never turn one on.
   The first entry: never give the hardware H.264 encoder input wider than 1280
   pixels, which has coincided with reboots. Because this step comes first, a
   dangerous check never runs.
3. **Checks.** Each encoder runs as `BINARY --check` in its own process with a
   timeout. It prints one line, `{"ok":true}` or `{"ok":false,"reason":"…"}`.
   The first version only asks whether the encoder can start. For the GPU sender
   that means a Vulkan driver, the required features and a subgroup size of at least 16.
   Correctness and speed checks come later
   ([what they test](tv-capabilities.md#format-checks)).
4. **Offers** are the result. If a check hangs or restarts the TV, the next run
   skips it, as the TV report already does.

The checks need the TV, so they run after an install or a firmware update and never
during a stream. **Check again** in the TV app reruns them.

### What the player gets

The TV's `ready` message gains `modes` and `unavailable`:

```json
{
  "modes": [
    {"id": "jpeg-tiles-1080p60", "stream": "jpeg-tiles/1", "width": 1920, "height": 1080, "fps": 60,
     "quality": {"min": 1, "max": 100, "default": 80}, "support": "expected", "recommended": true},
    {"id": "h264-1080p60", "stream": "h264/1", "width": 1920, "height": 1080, "fps": 60,
     "bitrate": {"min": 1, "max": 80, "default": 40}, "support": "unsupported"}
  ],
  "unavailable": [{"id": "wavelet-1080p60", "reason": "The encoder is not installed."}],
  "model": "OLED55C3"
}
```

The player starts a stream with
`{"op":"start","mode":"h264-1080p60","bitrate":40,"audio":true}`. The TV
accepts only modes it offered, within their limits.

In the player:

- The format menu is built from `modes`. The player writes the labels and help
  text itself, per stream format, so the TV sends no display text except reasons.
- A table maps each stream format to its decoder. It replaces the `isJpeg` and
  `isWavelet` tests in `worker.js`. The player disables modes it has no decoder
  for, or that this browser cannot decode, and says why.
- Unavailable modes are shown disabled with the TV's reason.
- The choice is the saved mode if it is still offered, then the recommended one,
  then the first that works.
- `support` decides how a mode is shown on a TV we have no data for (next section).

### TVs we have no data for

"Never tested" and "does not work" are different answers. The checks find the
second. Only a person watching a stream can give the first. Each mode gets one state:

| State | Meaning | In the player |
| --- | --- | --- |
| `tested` | Someone has watched this mode on this TV platform | Normal |
| `expected` | JPEG on an untested platform, when its check passes | Normal, and the default |
| `unsupported` | The check passed, but nobody has tried it on this platform | Off, with **Try anyway** |
| In `unavailable` | The check failed, or it is a known problem | Off, with the reason |

If no mode is `tested`, the player shows this once, with a **Run diagnostic** button:

> We don't have data about which video encoders your TV (OLED55C3) supports. Please
> use the diagnostic tool in the menu to create a bug report. It records what your TV
> does and doesn't support.
>
> The JPEG encoder should work with your TV. GPU-based encoders may need more work.

After it is dismissed, the menu keeps an "Untested TV" label beside the diagnostic
tool. If the JPEG check failed, the second paragraph gives the reason instead. If HDMI
capture failed, it says that woscap cannot capture HDMI on this model yet, because no
other format would help.

**The diagnostic tool** is the
[TV report](tv-capabilities.md#built-so-far), under **More → Diagnostic tool…**. It tries
each encoder and capture method, shows the results, saves the report as a file and opens
a new GitHub issue to attach it to. It asks the user to read the report first. Nothing
is sent automatically.

**The list of tested modes** ships in the TV package. It is keyed by LG's platform name
(`k24n` for the B5), not the model name, so one test covers every screen size. Related
platforms, such as the B4's `k24`, still count as untested. During alpha, one person's
report is enough to mark a mode tested, if they watched it for about 10 minutes with
sound.

### What to expect per TV

These are predictions from [GPU research](research/lg-tv-gpus.md), not test results.

| TVs | JPEG tiles and MJPEG (CPU) | GPU H.264 |
| --- | --- | --- |
| B5 | Works | Works |
| B4, 2024–25 QNED85–87 | Probably | Probably: same GPU family |
| G4, G5 | Probably | Possibly: subgroup size 16 expected |
| C2–C5 | Probably | No: needs shaders for small subgroups, and Vulkan support is unconfirmed |
| CX, C1 | Unknown: slower CPU cores | No: the CX driver has no Vulkan |
| 2016–2019 (B6 of 2016, B7, B9) | Unknown: much slower CPU cores | No: no Vulkan |
| 2025–26 LCD sets with PowerVR | Unknown | No: not a Mali GPU |

All of them first need HDMI capture to work, which only the B5 has shown. JPEG tiles
are the recommended mode everywhere because they need no GPU on the TV.

### Adding a TV or an encoder

**A TV:** its owner sends a TV report. We save it in
`apps/tv/stream/testdata/tvs/` with the modes we expect, as a test. If a step fails, we
add a known-problem entry, an encoder or a capture method. Once someone has watched a
mode on that TV, we add its platform and the mode to the tested list.

**An encoder:** build a binary that follows the ring and UDP contract and supports
`--check`, then add a table row. The player changes only if the stream format is
new. GPU work must follow the rules in [CLAUDE.md](../CLAUDE.md).

## Part 2: different versions

### What has a version

| Layer | Contains | Version | How it changes |
| --- | --- | --- | --- |
| **Entry** | Redirect link, pairing, sign-in, the saved TV in the browser, and these `ready` fields: `tv`, `tvName`, `tvVersion`, `certificates`, `protocol` | `v=1` and the `/1` in the signed labels | Add only. A replacement runs beside the old one |
| **Protocol** | Everything after sign-in: control messages, mode list, media ticket, packet headers, audio, loss feedback, timing | One number, `protocol` | Any breaking change raises it |
| **Stream format** | The bytes inside a picture | Revision in the name, `wavelet/2` | A breaking change raises only that revision |
| **App version** | The release | `0.2.15` | Every release. Display only |

Stream formats have their own revision so that work on one codec does not affect the
others. If the TV sends `wavelet/2` and the player knows only `wavelet/1`, that mode
is disabled and everything else still works.

### Which changes raise the protocol number

| Change | Raise it? |
| --- | --- |
| Add an optional field the other side can ignore | No |
| Add a control message | No. The TV lists it in `ready.features`, and the player uses it only if listed |
| Add a mode, an encoder or a media track | No |
| Change a picture's contents | No. Raise the stream format's revision |
| Remove, rename or change the meaning of a field or message | **Yes** |
| Make an optional field required | **Yes** |
| Change the packet headers, audio format, loss feedback or timing trailer | **Yes** |

Both sides ignore unknown fields and media tracks. The TV answers an unknown
message with `{"unsupported":"NAME"}`. Today it drops it silently.

The number rises at most once per release, with the first breaking change since the
last release. Development builds in between share a number, so use matching builds
from `tv.sh build-install`, and `tv.sh check` to confirm them.

### What happens at sign-in

The player sends its number in `hello` and `pair`, and the TV sends its own in
`ready`. The player compares them before it does anything else:

| Case | The player does | The user sees |
| --- | --- | --- |
| Same | Continues | Nothing |
| TV is older, its player is kept | Opens `/p/N/` | The older player, with a note that a TV update is available |
| TV is older, its player is gone | Stops | "woscap on your TV is too old for this player. Update it in Homebrew Channel." |
| TV is newer, page is an old player (`/p/N/`) | Opens `/` | The newest player |
| TV is newer, page is the newest player | Stops | "Your TV is newer than this player. Reload the page. If that doesn't help, the new player is not published yet." |
| TV sends no number | Stops | "Update woscap on your TV." |
| Page is served from your own computer | Stops on any difference | "The player and the TV come from different builds. Run `tv.sh build-install`." |

Two rules prevent redirect loops: `/` only opens older players, and an old
player only opens `/`.

As a safety net, the TV refuses `start` from a page with another number or none and
says to reload the player. Such a page may be too old to check for itself.

### Keeping old players on the site

```text
woscap.github.io/
├── index.html …    the newest player
├── players.json    {"latest":{"protocol":5,"version":"0.4.0"},"players":[3,4]}
└── p/
    ├── 4/          last player for protocol 4
    └── 3/
```

- Browser storage belongs to the site, not the path, so an old player uses the
  same pairing. The TV also checks only the site, so it needs no change.
- `site/players.json` in this repository lists each kept protocol and its release
  tag. `build-site.py` builds each old player from that tag's source. The
  WebAssembly files are checked in, so this needs no compiler.
- `coi.js` registers its service worker by relative path, so each copy should work
  in its own folder. Test this before relying on it.
- Old and new players share saved settings and the saved TV. Those may only gain
  fields, and the IndexedDB version must stay at 1, or old players cannot open it.
- **Keep the last three published protocols.** Old players can use the pairing key,
  so remove one at once if it has a security bug. Its users then get the "update"
  message.
- **Publish the site first, then the TV release.** Existing TVs move to `/p/N/`
  and nothing breaks in between. The release checklist should enforce this order.

### Changing pairing or sign-in

This is the only part that needs real backward compatibility. Add the new exchange
under a new message name (`hello2`) and keep the old one on the TV until every kept
player uses the new one. If a security problem forces the old exchange out sooner,
users must open the TV's address again and may have to pair again.

### The PC helper

`woscap` is a development tool built with the TV package. It does not negotiate: it
reads the number from the TV's `status` reply and stops with a clear message if it
differs.

## Keeping the protocol honest

- The number lives in one Go constant and one JavaScript constant. A test fails if
  they differ.
- `apps/internal/protocol/testdata/protocol/` holds example messages and packets. The Go and
  JavaScript tests both read them.
- CI compares the examples with those in the last release tag. It fails if an
  existing example changed and the number did not. New examples are always allowed.
- `protocol.md` becomes the specification for the current number, including the
  browser messages after sign-in, which are documented only by the code today.

## Order of work

No TV release is public yet, so no old TVs exist that cannot report a number.
**Step 1 must be in the first public release.** Doing steps 2 and 3 before it as well
lets the first release be protocol 1 with the final message shapes. Steps 4 and 5
should come before we invite owners of other models to try it.

| Step | Work | Done when |
| --- | --- | --- |
| 1 | Protocol number on both sides, the sign-in table above, `/p/N/`, example tests | A test TV one number behind opens the old player, and one ahead shows the message |
| 2 | Encoder table in Go, with no change in behavior | Every mode gets the same arguments as before on the B5 |
| 3 | `modes` in `ready`, `start` by mode, menu built by the player | A TV that offers only JPEG shows only JPEG |
| 4 | `--check` in each sender, saved offers, known problems | The GPU sender refuses a GPU with the wrong subgroup size |
| 5 | The untested-TV message, reports as tests. The diagnostic tool itself is built | An owner of another model sees the message and can file a report from the browser |
| 6 | Correctness and speed checks | A mode that is too slow is limited or not offered |
| 7 | New capture methods, shaders and encoders | Reports show which TVs need them |

Steps 1–3 need no other TV. Beanjar can test sign-in and mode lists, but the
B5 must confirm steps 2 and 4.

## Open questions

- Does our HDMI capture work on any model other than the B5? Without it, a TV can
  stream at most its own interface.
- Do the C-series TVs provide Vulkan? A probe report from one answers this.
- Are three kept protocols enough? Decide from how quickly people update.

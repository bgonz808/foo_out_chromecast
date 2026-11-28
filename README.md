# foo_out_chromecast

A foobar2000 output component that plays to Google Cast devices on the local
network: Chromecast, Chromecast Audio, Nest speakers and displays, Cast-enabled TVs
and speakers, and speaker groups.

Version 0.0.34 ([Semantic Versioning](https://semver.org)). Compiled C++ only; no
script runtime in the component.

## Status

| Area | State |
|---|---|
| Builds for x86, x64 and ARM64EC | Done |
| Unit tests (protocol codec, JSON, audio buffer, HTTP server, discovery parsing) | Passing on x86 and x64 (ARM64EC binaries cannot run on an x64 build machine) |
| Reproducible build | Verified: a rebuild in a different directory is byte-identical |
| Device discovery on a real network | Verified |
| Component loads and registers its services | Verified in-process for x64 |
| Playback to a real device | **Not yet verified** - see [Testing against a device](#testing-against-a-device) |
| Running inside foobar2000 | **Not yet verified** |

## Install

Open `dist/foo_out_chromecast-0.0.34.fb2k-component` with foobar2000 (or drag it onto
*Preferences > Components*) and restart. Requires foobar2000 2.0 or newer on
Windows 10 or newer.

Then pick a device under *Preferences > Playback > Output*; devices are listed as
`Chromecast : <name>`.

The device downloads the audio from this computer, so Windows Firewall must let it
in. Accept the prompt for foobar2000 on **private** networks the first time you
play.

### If nothing plays

Metadata appears on the device but the cover art spins and no audio starts: the
device cannot reach this computer. Windows Firewall usually allows foobar2000 on
**Private** networks only, so a home network that Windows has classified as
**Public** silently drops the device's requests. Set the network to Private
(*Settings > Network & Internet > your network > Network profile type*) or allow
foobar2000 on Public networks. The component reports this itself after ten seconds.

## Settings

*Preferences > Advanced > Playback > Chromecast output*

| Setting | Default | Meaning |
|---|---|---|
| Extra devices | empty | Devices discovery cannot see: `[Name=]host[:port]; ...` |
| HTTP port | 0 | Port the device fetches audio from; 0 picks one. Fix it if you write firewall rules by hand. |
| Device buffer lead (ms) | 20000 | How much audio the device may hold ahead of what it is playing, up to 60000. A deep buffer is what carries playback through Wi-Fi dropouts and through restarting foobar2000; it does not delay the start, because the device begins as soon as it has its minimum. While the volume slider attenuates the stream ("Volume slider sets device volume" off) the lead is limited to 3000, since everything already sent plays at the old volume. |
| Deepen the device buffer when the network stalls | on | The plugin measures how long delivery to the device is ever held up (from the audio connection itself; no extra traffic) and keeps the lead at twice the longest hold-up of the last 20 to 30 minutes, plus a second: never below "Device buffer lead", at most 60 s (5 s while the volume slider attenuates the stream, which a deep buffer would delay). Deepening needs no new stream. |
| Keep the device playing when foobar2000 closes, and resume on restart | on | Closing foobar2000 mid-playback leaves the device playing what it holds. If foobar2000 starts again while it is still playing, playback resumes by itself at the point the device reached; within ten minutes, pressing play resumes there. This also covers restarts for installing components. Off: closing foobar2000 stops the device. |
| Send FLAC instead of WAV | off | Encodes the stream as FLAC on its way to the device: the same audio, bit for bit, in roughly a third fewer bytes (more on some music), for about 0.15% of a processor core. Takes effect at the next stream start. |
| Send interval (ms) | 250 | Playing time per network send, 10-1000. Longer means fewer wakeups. Limited to a quarter of the device buffer lead and half of foobar2000's Buffer length. |
| Position check interval (s) | 30 | How often the device is asked for its position during steady playback. It is asked every second for a few seconds after a start, seek, pause or any state change; in between the position is extrapolated from the clock. Read when the output connects to the device. |
| Force sample rate (Hz) | 0 | 0 keeps each track's rate. Set 48000 if a device rejects high-resolution audio. |
| Volume slider sets device volume | off | Off: the slider attenuates the stream (heard after the device's buffer has played out); the device's volume is untouched. On: foobar2000's volume control shows and steps the device's own volume, 0-100, with mute. The plugin never sets a volume by itself: the device's level is read when a session starts, and changes made on the device show up in foobar2000. |
| Device volume limit (step) | 100 | Highest volume step (1 step = 1% of the device's range) the plugin will ever send. Lower it if the device feeds an amplifier. |
| Stream attenuation (dB) | 0 | Fixed attenuation of the audio itself, in either volume mode: headroom that no volume control can exceed. Use it when even the device's lowest volume step is too loud. With 16-bit output each 6 dB costs one bit of resolution; use 24-bit output with it. |
| Close receiver app when playback stops | on | Off leaves the idle player on screen. |
| Screen title / artist / album | `%title%` / `%artist%` / `%album%` | Title-formatting patterns for devices with a screen. |
| Show cover art | on | Sends the track's front cover. |
| Update screen on track change | off | Off: one continuous stream; gapless, screen stays on the first track. On: one stream per track, queued on the device, so title, artwork and progress bar follow the track, with ~0.5 s of silence between tracks (measured on one device). Same session either way. |
| Receiver app ID | `CC1AD845` | The app the device runs. Default is Google's Default Media Receiver; enter your own registered receiver's ID to replace it and the name shown. |
| Log protocol details to console | off | Diagnostics in *View > Console*. |

**When a changed setting takes effect.** Most are read when a stream starts, which
is at playback start and at every seek. A few are fixed when foobar2000 creates the
output, so they need a full Stop and Play: foobar2000's Buffer length and bit depth
(Preferences > Playback > Output), "Close receiver app when playback stops",
"Receiver app ID" and "Position check interval". "Device volume limit" applies at
once. The console prints the values in use at each change.

Bit depth (16 or 24) is the standard setting on the Output page.

## How it works

A Cast device cannot be pushed audio; it pulls a URL. The component therefore has
four parts:

1. **Discovery** - browses mDNS for `_googlecast._tcp` through the Windows DNS-SD API.
2. **Control** - one TLS connection per device speaking CASTV2 (length-prefixed
   protobuf carrying JSON). It launches Google's Default Media Receiver and sends
   load / pause / stop / volume.
3. **Audio** - a small HTTP/1.1 server inside foobar2000 serves a live, lossless WAV
   stream from a ring buffer. Stream URLs contain a 128-bit random token.
4. **foobar2000 glue** - an `output` service. It reports latency as "samples handed
   over minus the device's reported position", so the seekbar follows what is heard.

`src/core` holds parts 1-3 and has no foobar2000 dependency; `src/component` is
part 4.

Notes on design choices:

- **HTTP/1.1 only.** The component is the server and the device is the client.
  HTTP/2 and HTTP/3 need TLS with a certificate the device trusts, which cannot
  exist for a LAN address, so a Cast device will only fetch plain `http://`.
- **No certificate validation on the control channel.** Cast devices present a
  per-device certificate chained to a Google root that is in no system trust store
  and names no host. As with every Cast sender, the trust boundary is the LAN.
- **Lossless WAV.** No encoder dependency and no generation loss; about 1.4 Mbit/s
  for CD audio.

## Known limitations

- Google's stock receiver takes metadata and cover art only when a stream is loaded
  or queued; it accepts but ignores an in-place update (tested). So there is a
  choice, made by the "Update the screen on every track change" setting: gapless
  audio with a screen that stays on the first track, or a screen that follows the
  track with a short silence between tracks.
- Seeking and manual track changes reload the stream on the device, which takes a
  second or two.
- A device paused for many minutes may drop the stream connection.
- Stereo only: foobar2000 down-mixes wider layouts.
- Cast's optional device-authentication challenge is not implemented.

## Build

Prerequisites (the versions this was developed and verified with):

| Tool | Version |
|---|---|
| LLVM (clang-cl, lld-link, clang-tidy) | 23.1.6 |
| Visual Studio Build Tools 2026, MSVC toolset | 14.52 (with the ARM64/ARM64EC components) |
| Windows SDK | 10.0.28000 |
| CMake | 4.4 |
| Ninja | 1.13 |
| foobar2000 SDK | 2026-10-01 |

```sh
cmake -P cmake/FetchFb2kSdk.cmake      # once: downloads the SDK, verified by SHA-256
cmake -P cmake/BuildRelease.cmake      # builds x86 + x64 + ARM64EC, tests, packages into dist/
cmake -P cmake/CheckReproducible.cmake # rebuilds elsewhere and compares digests
```

Day-to-day, per architecture:

```sh
cmake --preset x64
cmake --build --preset x64-debug
ctest --preset x64-debug
```

`x64-notidy` skips clang-tidy for a faster edit-compile loop.

### Compilers

| Architecture | Compiler | Linker, archiver, resources |
|---|---|---|
| x86, x64 | clang-cl | lld-link, llvm-lib, llvm-rc |
| ARM64EC | MSVC `cl.exe` | lld-link, llvm-lib, llvm-rc |

ARM64EC is compiled with MSVC because the foobar2000 SDK uses x86 SIMD intrinsics
on any target defining `_M_X64`, which ARM64EC does. MSVC emulates them there;
clang 23 deliberately does not, so it cannot compile the SDK for this target. The
same sources get the full clang policy in the x86 and x64 builds; on ARM64EC they
are compiled at `/W4 /WX`.

Everything after the compiler is LLVM tooling on all three, which is what makes the
output reproducible: the Microsoft linker writes absolute paths and randomly named
temporary files into its PDBs.

`cmake/toolchain.cmake` resolves the newest installed LLVM, MSVC toolset and Windows
SDK itself, so no "Developer Command Prompt" is needed.

### Strictness

First-party code (`src`, `tests`, `tools`) is built with warnings as errors under:

- `-Weverything`, minus a short list of exclusions each justified in
  `cmake/Strict.cmake`;
- clang-format (`.clang-format`);
- Clang Thread Safety Analysis (`-Wthread-safety`) over annotated locks
  (`src/core/sync.h`) and lifetime analysis (`-Wlifetime-safety`);
- clang-tidy with the bugprone, cert, concurrency, cppcoreguidelines, misc,
  modernize, performance, portability and readability modules and the Clang Static
  Analyzer, findings as errors (`.clang-tidy`);
- the MSVC STL's hardened mode (bounds-checked containers) in every configuration.

The foobar2000 SDK is third-party code: compiled with warnings off and not linted.

### Reproducible builds

The same sources and toolchain produce byte-identical DLLs, PDBs and archives,
regardless of where the source tree lives:

- `/Brepro` on compile and link (no timestamps; PE timestamp and PDB identity derive
  from content);
- source and build paths remapped, and compiler command lines kept out of debug
  information, so no absolute path reaches `__FILE__` or a PDB;
- the image records only the PDB's file name;
- the release archives are written by the project's own `foc_zip`, which records only
  member names and bytes in a fixed order (general-purpose archivers embed
  file-system timestamps);
- the SDK archive is pinned by SHA-256.

PDBs for every architecture ship in `dist/foo_out_chromecast-<version>-symbols.zip`.

## Testing against a device

`cast_probe` exercises the core without foobar2000:

```sh
build/x64/tools/Release/cast_probe discover            # passive: lists devices
build/x64/tools/Release/cast_probe connect <host>      # connects and starts the receiver app
build/x64/tools/Release/cast_probe tone <host> 8009 5  # plays a quiet 440 Hz tone for 5 s
```

`connect` and `tone` change what the device is doing (a TV may power on or switch
input); `discover` only listens.

## Roadmap

- Per-track queueing so metadata and art follow gapless track changes.
- Optional FLAC streaming to cut bandwidth.
- Video: casting a foobar2000 visualization with the audio (window capture and
  hardware H.264 through Media Foundation), with a preferences page to choose it.
- A custom receiver application, for live metadata updates and on-device
  visualizers.

## Layout

```
cmake/           toolchain, strict/reproducible flags, SDK build, release scripts
src/core/        discovery, Cast control channel, HTTP audio server (no fb2k dependency)
src/component/   foobar2000 services: output, settings, device directory, cover art
tests/           unit tests (self-contained harness)
tools/           cast_probe (device diagnostics), foc_zip (reproducible archives)
third_party/     foobar2000 SDK (fetched, not committed)
```

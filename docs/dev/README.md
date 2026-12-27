# Developer notes

How it works, how to build and test it, and where things are. For using it, see the
[listener's guide](../guide/README.md).

## How it works

A Cast device cannot be sent sound; it fetches a URL. So the component is an output that runs a small
web server, tells the device to play from it, and feeds that stream as foobar2000 plays.

**Sound**

1. **Discovery** finds devices over mDNS (`_googlecast._tcp`) through Windows' DNS-SD API.
2. **Control** is one TLS connection to the device, speaking CASTV2: length-prefixed protobuf carrying
   JSON. It starts Google's Default Media Receiver and sends load, play, pause, stop and volume.
3. **The stream** is served by an HTTP/1.1 server inside foobar2000, from a ring of sound ready to send:
   FLAC from the project's own encoder, or WAV. Stream URLs carry a 128-bit random token.

   **Rate shedding** (opt-in, `src/core/sound/adaptive_shed.h`) runs before the encoder, per 512-frame
   block: short and long spectra (real FFTs four windows to a vector, `src/core/dsp`, `src/core/simd`)
   give how many low bits the music hides; those are rounded away with noise shaped by a 32-tap filter,
   and FLAC stores the zero bits for free. The analysis top follows the music down under a master's cut.
   Method credits are in the README.
4. **The output** reports its latency as the sound handed over less the position the device reports, so
   foobar2000's seekbar shows what is heard.

**Picture**

5. **Hosting:** the visualizer runs as a private second copy of its DLL, in a hidden window on a thread of
   its own. The component stands in for foobar2000 towards it, so it can be asked to draw any moment of the
   sound already buffered. The user's own panel is never touched.

   Each visualizer keeps time its own way: a fixed schedule at its own frame-rate limit, a thread-pool
   timer, a window timer, or a drawing thread. So the component takes over the copy's sense of time
   (import-table hooking). It rewrites the copy's import table, and the method tables of the swap chains
   and render targets the copy creates. The copy's clocks then read the time of the frame being made, its
   timers fire and its short waits end when a frame is wanted, and it never thinks it is covered. Only the
   copy's own calls are redirected: no code is patched, and the file on disk, the original component and
   every other module are left alone. The redirect covers x86 and x64 code.
6. **Capture:** the finished picture is taken where the visualizer presents it (Direct3D, Direct2D,
   OpenGL or GDI), on the graphics card wherever it can stay there.
7. **Composition** draws the layout around it (the cover, text and progress, or the Timeline) on the
   encoder's card. The Chromecast preview uses the same composer, so it cannot look different.
8. **Encoding** is Windows' Media Foundation, driven directly: H.264 or HEVC, in hardware where there is
   any.
9. **Packaging** puts sound and picture into one fragmented MP4. Frame *n* belongs at *n* / rate seconds
   of the stream's sound, and that is the only clock: nothing is timed by when it was made.

### Rules the picture keeps

- **The sound never waits for the picture.** A frame that is late is left out; the stream goes on.
- **Expensive work is skipped, not queued.** When drawing or encoding falls behind, the visualizer draws
  smaller or new pictures come at an even 1 in 2, 3, 4... until there is room. Each decision says why, at
  what rate, and what setting would help (the events, and an ETW event).
- **A slow link costs frames, not sound.** What the device acknowledges is weighed against what the
  stream needs; short of it, new frames come at 1 in 2 up to 1 in 30 (`src/core/video/stream/link_steps.h`),
  and a try back up that falls short waits longer before the next, from 30 s to 4 minutes.
- **The route is chosen by cost.** Which card or processor draws, composes, converts and encodes is
  weighed from measured costs (`src/core/video/route`).
- **A change restarts only what it must.** Every setting of the picture has one line in
  `src/component/settings_scope.h` saying what it needs: nothing new, the layout made again, or a new
  stream. A setting without a line does not compile.
- **Nothing is held for ever.** What a skip or a stop leaves is kept for reuse and let go after a wait
  (`src/core/timing/delays.h`); the Resources page shows each part and why it is there.
- **foobar2000's own window never waits for us.** Drawing, encoding and the preview have their own
  threads, below normal priority.

The picture is a finished feature whose encoder settings are still being tuned, against measurements
(`docs/measurements`). 2160p30 is solid. 2160p60 is proven in both formats while the bitrate is held in
check; its exact bounds are still open. The limits used now are in
`src/core/video/encode/level_limits.h` and, per device, in `device_levels.h`. The defaults are in `default_picture_format` (`src/component/settings.cpp`), what encoders take in
`src/core/video/encode`, and what each device is known to play in `src/core/cast/device_levels.h`.

### Design choices

- **HTTP/1.1 only.** The component is the server and the device the client. HTTP/2 and HTTP/3 need a
  certificate the device trusts, which cannot exist for a LAN address.
- **No certificate validation on the control channel.** Cast devices present a certificate that chains to
  a Google root in no system's trust store and names no host. As with every Cast sender, the trust
  boundary is the LAN.
- **Lossless by default.** There is no lossy codec. The one exception is rate shedding, opt-in: still
  FLAC, its low bits rounded away where the music hides them.
- **No third-party libraries** beyond the foobar2000 SDK: TLS, codecs and graphics are Windows' own.

## Build

Prerequisites (the versions this was developed and verified with):

| Tool | Version |
|---|---|
| LLVM (clang-cl, lld-link, clang-tidy) | 23.1.7 |
| Visual Studio Build Tools 2026, MSVC toolset | 14.52 (with the ARM64/ARM64EC components) |
| Windows SDK | 10.0.28000 |
| CMake | 4.4 |
| Ninja | 1.13 |
| foobar2000 SDK | 2026-12-03 |
| Python (tools and CI only) | 3.14 |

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

That has the compiler's strict warnings. The `check` preset is the same build with clang-tidy and the
static analyzer on every file it compiles (Debug only, so that each file is analyzed once):

```sh
cmake --preset check
cmake --build --preset check
```

Or the analysis alone, all files or one part of them, as CI does it:

```sh
cmake --preset check && cmake --build --preset check --target foc_generated
python -I tools/analyze.py build/check              # --part 1/3: the first of three parts
python -I tools/analyze.py build/check --arm64ec    # clang's warnings on what only ARM64EC compiles
```

The formatting, which CI checks too:

```sh
clang-format -i $(git ls-files '*.cpp' '*.h')       # --dry-run -Werror instead of -i: only says what it would change
```

A file that takes long to analyze is usually one function: the analyzer follows every way through a
row of branches together. A list and a loop, or a function of its own, ends that.

### Headers that are not ours

Windows', the C++ library's and the foobar2000 SDK's headers are most of what compiling a file reads, so each
target reads them once (precompiled headers; `foc_precompile` in `cmake/OutsideHeaders.cmake`). Every file of
the target then has them, asked for or not. The `check` preset does without: there a file that lacks an
`#include` does not compile. `-DFOC_PRECOMPILED_HEADERS=OFF` does without anywhere.

Each build first compares the contents of those headers, the compiler and the linker with what the last one
used; when any is another one, everything is compiled again. File dates do not tell: an updated SDK's files
are often older than the last build.

`python -I tools/reused_build.py x64` (or `arm64ec`) proves it: a build folder used again after a header of the
SDK changed has to compile as many files as a new one and give the same DLL, byte for byte.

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

Clang can still read our own files as ARM64EC, which shows its warnings on the code that only that build has:
`tools/analyze.py --arm64ec`. One function that MSVC has and clang lacks is declared for it in
`tools/analysis/arm64ec.h`. That is for reading alone: no build includes it, and clang refuses to compile a
call to it.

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
regardless of where the source tree lives. The toolchain's own places count: debug information names
the headers and the linker used, so the same code from tools installed elsewhere has another debug ID.

- `/Brepro` on compile and link (no timestamps; PE timestamp and PDB identity derive
  from content);
- source and build paths remapped, and compiler command lines kept out of debug
  information, so where the sources are reaches neither `__FILE__` nor a PDB;
- the image records only the PDB's file name;
- the release archives are written by the project's own `foc_zip`, which records only
  member names and bytes in a fixed order (general-purpose archivers embed
  file-system timestamps);
- the SDK archive is pinned by SHA-256.

PDBs for every architecture ship in `dist/foo_out_chromecast-<version>-symbols.zip`.

## Tests and CI

`ctest` runs `foc_tests`, a self-contained harness with no test framework. The Debug build counts what
the standard library allocates for its own checks, so run Debug before pushing: CI does.

The tools in Python have linters and tests of their own. They need [uv](https://docs.astral.sh/uv/), and
[fb2k-trace](https://github.com/bgonz808/fb2k-trace) checked out beside this repository:

```sh
uv run ruff check && uv run ruff format --check && uv run mypy && uv run bandit -q -r tools .github
uv run pytest
```

On GitHub, a push runs the analysis, shared by several machines, and beside it the x64 Debug and x86 Release
builds and their tests, and those of the tools in Python. For a version tag, when the workflow is started by
hand, and once a week, all three architectures' release builds run beside those, the ARM64EC tests run on an
ARM machine, and the package is made once all but the Python tools' have passed: those do not ship. The weekly
run is there because GitHub's machines change under us.

Apart from that (`reused-build.yml`), whenever the build scripts or the pinned toolchain or SDK change, and once
a week: `tools/reused_build.py` for both compilers, where it also changes a header of Windows, one of the C++
library, the compiler and the linker.

A tag has to name the version in `CMakeLists.txt`, and that version needs its section in `CHANGELOG.md`,
which becomes the release page's text.

**Releasing by hand** (what CI would do, from a PC with the toolchain):

```sh
cmake -P cmake/BuildRelease.cmake      # builds, tests and packages into dist/; build/release-notes.md
git tag -s v<version> -m v<version> && git push origin v<version>
gh release create v<version> --verify-tag --title v<version> --notes-file build/release-notes.md \
  dist/foo_out_chromecast-<version>.fb2k-component dist/foo_out_chromecast-<version>-symbols.zip dist/SHA256SUMS.txt
```

The tag starts CI's own package all the same; finding the release there, it compares digests with it
instead of publishing. They are the same only if the PC has GitHub's Visual Studio and Windows SDK, in the
same places; otherwise CI says what differs.

Each job takes only what the build uses out of LLVM's release (`.github/actions/fetch-files`, listed in
`.github/actions/setup`): 0.3 GB of 4.3.

`tests\fuzz\run_fuzz.cmd [seconds]` fuzzes the JSON reader with libFuzzer and AddressSanitizer.

*Playback > Chromecast picture test* makes and packages a cast's picture exactly as for a device, but
needs none: an MP4 in the temporary folder, its figures on the Video page.

## Performance and tracing

Audits use fb2k-trace (a repository beside this one) and its skill; this component's answers to
its contract - sandbox, runner, budgets, events, pitfalls - are in [tracing.md](tracing.md).

## Testing against a device

`cast_probe` exercises the core without foobar2000:

```sh
build/x64/tools/Debug/cast_probe discover            # passive: lists devices
build/x64/tools/Debug/cast_probe connect <host>      # connects and starts the receiver app
build/x64/tools/Debug/cast_probe tone <host> 8009 5  # plays a quiet 440 Hz tone for 5 s
```

`connect` and `tone` change what the device is doing (a TV may power on or switch
input); `discover` only listens.

## Where things are

```
src/core/             no foobar2000 here: unit tested on its own
  cast/, devices/     what devices are told and known to play
  flac/, json/        the project's own encoder, reader and writer
  sound/              rate shedding: the adaptive shed and the fixed one
  dsp/, simd/         transforms; vector types, alignment and instruction-set dispatch
  video/host/         pure rules for hosting a visualizer (sizes, rates, names)
  video/route/        which card or processor does what, by cost
  video/encode/       encoders, levels, keyframes
  video/package/      fragmented MP4
  video/stream/       clock, pace, frames waiting to go
  timing/, memory/    waits, start rules; pools and rings
  diagnostics/        what is held, copied and wasted
src/component/        foobar2000's side: output, settings, devices, cover art
  pages/              the Preferences pages
  video/              the pipeline: hosting, capture, compose, layout, pacing, preview, safety
tests/                unit tests; tests/fuzz
tools/                cast_probe, encoder_probe, foc_capture, gpu_load, foc_flac, foc_zip
tools/soak/           measurement scripts (Python)
cmake/                toolchain, strict and reproducible flags, release scripts
docs/measurements/    what was measured, as it came out
third_party/          the foobar2000 SDK (fetched, not committed)
```

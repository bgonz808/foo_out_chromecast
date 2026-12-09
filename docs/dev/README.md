# Developer notes

> Moved from the old README on 2026-12-07 and not yet brought up to date. What is being built
> next, and what was measured: [the video backlog](../video-backlog.md).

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

## Performance and tracing

Audits use fb2k-trace (a repository beside this one) and its skill; this component's answers to
its contract - sandbox, runner, budgets, events, pitfalls - are in [tracing.md](tracing.md).

## Testing against a device

`cast_probe` exercises the core without foobar2000:

```sh
build/x64/tools/Release/cast_probe discover            # passive: lists devices
build/x64/tools/Release/cast_probe connect <host>      # connects and starts the receiver app
build/x64/tools/Release/cast_probe tone <host> 8009 5  # plays a quiet 440 Hz tone for 5 s
```

`connect` and `tone` change what the device is doing (a TV may power on or switch
input); `discover` only listens.

## Layout

```
cmake/           toolchain, strict/reproducible flags, SDK build, release scripts
src/core/        discovery, Cast control channel, HTTP audio server (no fb2k dependency)
src/component/   foobar2000 services: output, settings, device directory, cover art
tests/           unit tests (self-contained harness)
tools/           cast_probe (device diagnostics), foc_zip (reproducible archives)
third_party/     foobar2000 SDK (fetched, not committed)
```

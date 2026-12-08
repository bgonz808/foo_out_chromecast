"""Verify the project's FLAC encoder against the reference decoder.

For every test signal and every track: encode with foc_flac, have the reference
flac.exe test the stream and decode it, and compare the decoded audio with the
input sample for sample. Source music is only read; everything written goes to the
work directory given as argv[2], which is emptied at the end.

usage: flac_verify.py <foc_flac.exe> <work-dir> <tracks> [music-glob]
"""

import glob
import math
import os
import random
import struct
import subprocess  # nosec B404  # the encoder under test and flac.exe, argument lists, no shell
import sys
import time
import wave
from collections.abc import Sequence

if sys.argv[1:2] in (["-h"], ["--help"]):
    print(__doc__)
    sys.exit(0)

encoder, work, track_count = sys.argv[1], sys.argv[2], int(sys.argv[3])
music_glob = (
    sys.argv[4] if len(sys.argv) > 4 else os.path.expandvars(r"%USERPROFILE%\Music\**\*.flac")
)
flac = os.path.expandvars(
    r"%LOCALAPPDATA%\Microsoft\WinGet\Packages\Xiph.FLAC_Microsoft.Winget.Source_8wekyb3d8bbwe"
    r"\flac-1.5.0-win\Win64\flac.exe"
)
# Optional: pin the encoder's instruction set (baseline, sse41 or avx2).
extra = [os.environ["FOC_FLAC_ISA"]] if os.environ.get("FOC_FLAC_ISA") else []
os.makedirs(work, exist_ok=True)


def write_wav(
    name: str, rate: int, channels: int, bits: int, frames: Sequence[tuple[int, ...]]
) -> str:
    """frames: list of tuples of ints."""
    path = os.path.join(work, name + ".wav")
    with wave.open(path, "wb") as out:
        out.setnchannels(channels)
        out.setsampwidth(bits // 8)
        out.setframerate(rate)
        if bits == 16:
            out.writeframes(b"".join(struct.pack("<h", s) for f in frames for s in f))
        else:
            out.writeframes(b"".join(struct.pack("<i", s)[:3] for f in frames for s in f))
    return path


def pcm(path: str) -> tuple[int, int, int, int, bytes]:
    """(channels, bytes a sample, rate, frames, the samples)."""
    with wave.open(path, "rb") as source:
        return (
            source.getnchannels(),
            source.getsampwidth(),
            source.getframerate(),
            source.getnframes(),
            source.readframes(source.getnframes()),
        )


def synthetic() -> list[str]:
    rng = random.Random(1234)  # nosec B311  # test signals, not security
    made: list[str] = []
    for bits in (16, 24):
        top = (1 << (bits - 1)) - 1
        low = -top - 1
        n = 4096 * 3 + 777
        tag = f"{bits}b"
        made.append(write_wav(f"silence-{tag}", 44100, 2, bits, [(0, 0)] * n))
        made.append(write_wav(f"dc-{tag}", 44100, 2, bits, [(1234, -777)] * n))
        made.append(
            write_wav(
                f"sine-{tag}",
                44100,
                2,
                bits,
                [
                    (int(top * 0.7 * math.sin(i * 0.05)), int(top * 0.5 * math.sin(i * 0.031)))
                    for i in range(n)
                ],
            )
        )
        made.append(
            write_wav(
                f"noise-{tag}",
                48000,
                2,
                bits,
                [(rng.randint(low, top), rng.randint(low, top)) for _ in range(n)],
            )
        )
        made.append(
            write_wav(
                f"quiet-noise-{tag}",
                44100,
                2,
                bits,
                [(rng.randint(-3, 3), rng.randint(-3, 3)) for _ in range(n)],
            )
        )
        made.append(
            write_wav(
                f"square-fullscale-{tag}",
                44100,
                2,
                bits,
                [
                    ((top if (i // 37) % 2 else low), (low if (i // 53) % 2 else top))
                    for i in range(n)
                ],
            )
        )
        made.append(
            write_wav(
                f"alternating-extremes-{tag}",
                44100,
                2,
                bits,
                [((top if i % 2 else low), (low if i % 2 else top)) for i in range(n)],
            )
        )
        made.append(
            write_wav(
                f"impulses-{tag}",
                44100,
                2,
                bits,
                [((top if i % 1000 == 0 else 0), (low if i % 1777 == 0 else 0)) for i in range(n)],
            )
        )
        made.append(
            write_wav(
                f"identical-channels-{tag}",
                44100,
                2,
                bits,
                [(int(top * 0.6 * math.sin(i * 0.02)),) * 2 for i in range(n)],
            )
        )
        made.append(
            write_wav(
                f"inverted-channels-{tag}",
                44100,
                2,
                bits,
                [
                    (int(top * 0.6 * math.sin(i * 0.02)), -int(top * 0.6 * math.sin(i * 0.02)))
                    for i in range(n)
                ],
            )
        )
        made.append(
            write_wav(
                f"mono-sine-{tag}",
                96000,
                1,
                bits,
                [(int(top * 0.9 * math.sin(i * 0.3)),) for i in range(n)],
            )
        )
        made.append(
            write_wav(
                f"ramp-{tag}",
                44100,
                2,
                bits,
                [((i * 7) % top, low + (i * 13) % top) for i in range(n)],
            )
        )
        for length in (1, 2, 5, 17, 4095, 4096, 4097, 8192):
            made.append(
                write_wav(
                    f"length-{length}-{tag}",
                    44100,
                    2,
                    bits,
                    [(rng.randint(-2000, 2000), rng.randint(-2000, 2000)) for _ in range(length)],
                )
            )
    return made


def check(path: str) -> tuple[bool, str, int, int, float, float]:
    """Returns (ok, detail, wav_bytes, our_bytes, seconds_of_audio, encode_seconds)."""
    ours = path[:-4] + ".ours.flac"
    back = path[:-4] + ".back.wav"
    started = time.perf_counter()
    # (B603 below: the encoder named on the command line and flac.exe; argument lists, no shell.)
    run = subprocess.run([encoder, path, ours] + extra, capture_output=True, text=True)  # nosec B603
    elapsed = time.perf_counter() - started
    if run.returncode != 0:
        return False, "encoder failed: " + run.stderr.strip()[:120], 0, 0, 0, elapsed
    test = subprocess.run([flac, "-t", "-s", ours], capture_output=True, text=True)  # nosec B603
    if test.returncode != 0:
        return (
            False,
            "reference decoder rejects the stream: "
            + (test.stderr.strip().splitlines() or ["?"])[-1][:140],
            0,
            0,
            0,
            elapsed,
        )
    decode = subprocess.run(  # nosec B603
        [flac, "-d", "-s", "-f", "-o", back, ours], capture_output=True, text=True
    )
    if decode.returncode != 0:
        return False, "decode failed: " + decode.stderr.strip()[:120], 0, 0, 0, elapsed
    a, b = pcm(path), pcm(back)
    if a[:4] != b[:4]:
        return False, f"format or length differs: {a[:4]} vs {b[:4]}", 0, 0, 0, elapsed
    if a[4] != b[4]:
        first = next(i for i in range(len(a[4])) if a[4][i] != b[4][i])
        return False, f"audio differs from byte {first}", 0, 0, 0, elapsed
    return True, "", len(a[4]), os.path.getsize(ours), a[3] / a[2], elapsed


failures = 0
print("--- synthetic signals")
paths = synthetic()
for path in paths:
    ok, detail, wav_bytes, ours, _, _ = check(path)
    name = os.path.basename(path)[:-4]
    if not ok:
        failures += 1
        print(f"  FAIL {name}: {detail}")
print(
    f"  {len(paths) - failures} of {len(paths)} identical after a round trip"
    " through the reference decoder"
)

print("--- music")
tracks = sorted(glob.glob(music_glob, recursive=True))
random.Random(7).shuffle(tracks)  # nosec B311  # a sample of tracks, not security
tracks = tracks[:track_count]
total_wav = total_ours = total_ref4 = total_ref5 = 0
total_seconds = total_encode = 0.0
music_failures = 0
for index, track in enumerate(tracks):
    wav = os.path.join(work, f"track{index}.wav")
    if (
        subprocess.run(  # nosec B603  # flac.exe, an argument list, no shell
            [flac, "-d", "-s", "-f", "-o", wav, track], capture_output=True
        ).returncode
        != 0
    ):
        print(f"  skipped (cannot decode source): track {index}")
        continue
    with wave.open(wav, "rb") as probe:
        if probe.getsampwidth() not in (2, 3) or probe.getnchannels() not in (1, 2):
            print(f"  skipped (not 16/24-bit mono/stereo): track {index}")
            continue
        described = f"{probe.getframerate()} Hz {probe.getsampwidth() * 8}-bit"
    ok, detail, wav_bytes, ours, seconds, elapsed = check(wav)
    if not ok:
        music_failures += 1
        print(f"  FAIL track {index} ({described}): {detail}")
        continue
    sizes: dict[int, int] = {}
    for level in (4, 5):
        reference = os.path.join(work, f"ref{level}.flac")
        subprocess.run(  # nosec B603  # flac.exe, an argument list, no shell
            [flac, f"-{level}", "-s", "-f", "-o", reference, wav], check=True, capture_output=True
        )
        sizes[level] = os.path.getsize(reference)
    total_wav += wav_bytes
    total_ours += ours
    total_ref4 += sizes[4]
    total_ref5 += sizes[5]
    total_seconds += seconds
    total_encode += elapsed
    print(
        f"  ok track {index:2d} ({described}, {seconds / 60:4.1f} min):"
        f" ours {100 * ours / wav_bytes:5.2f}%"
        f"  reference -4 {100 * sizes[4] / wav_bytes:5.2f}%  -5 {100 * sizes[5] / wav_bytes:5.2f}%"
    )
    for leftover in glob.glob(os.path.join(work, f"track{index}*")):
        os.remove(leftover)
if total_wav:
    print(
        f"  total over {total_seconds / 60:.0f} minutes:"
        f" ours {100 * total_ours / total_wav:.2f}% of WAV,"
        f" reference -4 {100 * total_ref4 / total_wav:.2f}%, -5 {100 * total_ref5 / total_wav:.2f}%"
    )
    print(
        f"  our encoding speed: {total_seconds / total_encode:.0f}x real time"
        f" ({100 * total_encode / total_seconds:.3f}% of a core to encode live;"
        " includes reading and writing files)"
    )
failures += music_failures
for leftover in glob.glob(os.path.join(work, "*")):
    os.remove(leftover)
print("RESULT:", "all identical" if failures == 0 else f"{failures} FAILED")
sys.exit(1 if failures else 0)

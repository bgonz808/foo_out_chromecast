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
from dataclasses import dataclass

FLAC = (
    r"%LOCALAPPDATA%\Microsoft\WinGet\Packages\Xiph.FLAC_Microsoft.Winget.Source_8wekyb3d8bbwe"
    r"\flac-1.5.0-win\Win64\flac.exe"
)


@dataclass(frozen=True, kw_only=True, slots=True)
class Pcm:
    """A WAV file's audio: its layout and its samples. Keyword-only and not a tuple: four counts
    that can never be swapped unseen."""

    channels: int
    sample_bytes: int  # bytes a sample
    rate: int
    frames: int
    samples: bytes

    def layout(self) -> str:
        return (
            f"{self.channels} channels, {self.sample_bytes * 8}-bit, {self.rate} Hz,"
            f" {self.frames} frames"
        )


@dataclass(frozen=True, kw_only=True, slots=True)
class Checked:
    """One file's round trip: identical or why not; its sizes and times when identical."""

    ok: bool
    detail: str
    wav_bytes: int
    our_bytes: int
    audio_seconds: float
    encode_seconds: float

    @classmethod
    def failed(cls, detail: str, encode_seconds: float) -> "Checked":
        return cls(
            ok=False,
            detail=detail,
            wav_bytes=0,
            our_bytes=0,
            audio_seconds=0.0,
            encode_seconds=encode_seconds,
        )


def write_wav(
    work: str, name: str, rate: int, channels: int, bits: int, frames: Sequence[tuple[int, ...]]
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


def pcm(path: str) -> Pcm:
    with wave.open(path, "rb") as source:
        return Pcm(
            channels=source.getnchannels(),
            sample_bytes=source.getsampwidth(),
            rate=source.getframerate(),
            frames=source.getnframes(),
            samples=source.readframes(source.getnframes()),
        )


def difference(source: Pcm, decoded: Pcm) -> str:
    """How what came back differs from the source ("" when it is the same)."""
    if (source.channels, source.sample_bytes, source.rate, source.frames) != (
        decoded.channels,
        decoded.sample_bytes,
        decoded.rate,
        decoded.frames,
    ):
        return f"format or length differs: {source.layout()} vs {decoded.layout()}"
    if source.samples != decoded.samples:
        # (Not strict: the shorter one's end is where they differ if all before it is the same.)
        pairs = zip(source.samples, decoded.samples, strict=False)
        first = next(
            (i for i, (a, b) in enumerate(pairs) if a != b),
            min(len(source.samples), len(decoded.samples)),
        )
        return f"audio differs from byte {first}"
    return ""


def synthetic(work: str) -> list[str]:
    rng = random.Random(1234)  # nosec B311  # test signals, not security
    made: list[str] = []
    for bits in (16, 24):
        top = (1 << (bits - 1)) - 1
        low = -top - 1
        n = 4096 * 3 + 777
        tag = f"{bits}b"
        made.append(write_wav(work, f"silence-{tag}", 44100, 2, bits, [(0, 0)] * n))
        made.append(write_wav(work, f"dc-{tag}", 44100, 2, bits, [(1234, -777)] * n))
        made.append(
            write_wav(
                work,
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
                work,
                f"noise-{tag}",
                48000,
                2,
                bits,
                [(rng.randint(low, top), rng.randint(low, top)) for _ in range(n)],
            )
        )
        made.append(
            write_wav(
                work,
                f"quiet-noise-{tag}",
                44100,
                2,
                bits,
                [(rng.randint(-3, 3), rng.randint(-3, 3)) for _ in range(n)],
            )
        )
        made.append(
            write_wav(
                work,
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
                work,
                f"alternating-extremes-{tag}",
                44100,
                2,
                bits,
                [((top if i % 2 else low), (low if i % 2 else top)) for i in range(n)],
            )
        )
        made.append(
            write_wav(
                work,
                f"impulses-{tag}",
                44100,
                2,
                bits,
                [((top if i % 1000 == 0 else 0), (low if i % 1777 == 0 else 0)) for i in range(n)],
            )
        )
        made.append(
            write_wav(
                work,
                f"identical-channels-{tag}",
                44100,
                2,
                bits,
                [(int(top * 0.6 * math.sin(i * 0.02)),) * 2 for i in range(n)],
            )
        )
        made.append(
            write_wav(
                work,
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
                work,
                f"mono-sine-{tag}",
                96000,
                1,
                bits,
                [(int(top * 0.9 * math.sin(i * 0.3)),) for i in range(n)],
            )
        )
        made.append(
            write_wav(
                work,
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
                    work,
                    f"length-{length}-{tag}",
                    44100,
                    2,
                    bits,
                    [(rng.randint(-2000, 2000), rng.randint(-2000, 2000)) for _ in range(length)],
                )
            )
    return made


def check(path: str, *, encoder: str, flac: str, extra: Sequence[str]) -> Checked:
    """The file through our encoder and back through the reference decoder."""
    ours = path[:-4] + ".ours.flac"
    back = path[:-4] + ".back.wav"
    started = time.perf_counter()
    # (B603 below: the encoder named on the command line and flac.exe; argument lists, no shell.)
    run = subprocess.run([encoder, path, ours, *extra], capture_output=True, text=True)  # nosec B603
    elapsed = time.perf_counter() - started
    if run.returncode != 0:
        return Checked.failed("encoder failed: " + run.stderr.strip()[:120], elapsed)
    test = subprocess.run([flac, "-t", "-s", ours], capture_output=True, text=True)  # nosec B603
    if test.returncode != 0:
        return Checked.failed(
            "reference decoder rejects the stream: "
            + (test.stderr.strip().splitlines() or ["?"])[-1][:140],
            elapsed,
        )
    decode = subprocess.run(  # nosec B603
        [flac, "-d", "-s", "-f", "-o", back, ours], capture_output=True, text=True
    )
    if decode.returncode != 0:
        return Checked.failed("decode failed: " + decode.stderr.strip()[:120], elapsed)
    source, decoded = pcm(path), pcm(back)
    differs = difference(source, decoded)
    if differs:
        return Checked.failed(differs, elapsed)
    return Checked(
        ok=True,
        detail="",
        wav_bytes=len(source.samples),
        our_bytes=os.path.getsize(ours),
        audio_seconds=source.frames / source.rate,
        encode_seconds=elapsed,
    )


def main() -> int:
    if sys.argv[1:2] in (["-h"], ["--help"]):
        print(__doc__)
        return 0
    encoder, work, track_count = sys.argv[1], sys.argv[2], int(sys.argv[3])
    music_glob = (
        sys.argv[4] if len(sys.argv) > 4 else os.path.expandvars(r"%USERPROFILE%\Music\**\*.flac")
    )
    flac = os.path.expandvars(FLAC)
    # Optional: pin the encoder's instruction set (baseline, sse41 or avx2).
    extra = [os.environ["FOC_FLAC_ISA"]] if os.environ.get("FOC_FLAC_ISA") else []
    os.makedirs(work, exist_ok=True)

    failures = 0
    print("--- synthetic signals")
    paths = synthetic(work)
    for path in paths:
        result = check(path, encoder=encoder, flac=flac, extra=extra)
        name = os.path.basename(path)[:-4]
        if not result.ok:
            failures += 1
            print(f"  FAIL {name}: {result.detail}")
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
        result = check(wav, encoder=encoder, flac=flac, extra=extra)
        if not result.ok:
            music_failures += 1
            print(f"  FAIL track {index} ({described}): {result.detail}")
            continue
        sizes: dict[int, int] = {}
        for level in (4, 5):
            reference = os.path.join(work, f"ref{level}.flac")
            subprocess.run(  # nosec B603  # flac.exe, an argument list, no shell
                [flac, f"-{level}", "-s", "-f", "-o", reference, wav],
                check=True,
                capture_output=True,
            )
            sizes[level] = os.path.getsize(reference)
        total_wav += result.wav_bytes
        total_ours += result.our_bytes
        total_ref4 += sizes[4]
        total_ref5 += sizes[5]
        total_seconds += result.audio_seconds
        total_encode += result.encode_seconds
        print(
            f"  ok track {index:2d} ({described}, {result.audio_seconds / 60:4.1f} min):"
            f" ours {100 * result.our_bytes / result.wav_bytes:5.2f}%"
            f"  reference -4 {100 * sizes[4] / result.wav_bytes:5.2f}%"
            f"  -5 {100 * sizes[5] / result.wav_bytes:5.2f}%"
        )
        for leftover in glob.glob(os.path.join(work, f"track{index}*")):
            os.remove(leftover)
    if total_wav:
        print(
            f"  total over {total_seconds / 60:.0f} minutes:"
            f" ours {100 * total_ours / total_wav:.2f}% of WAV,"
            f" reference -4 {100 * total_ref4 / total_wav:.2f}%,"
            f" -5 {100 * total_ref5 / total_wav:.2f}%"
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
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())

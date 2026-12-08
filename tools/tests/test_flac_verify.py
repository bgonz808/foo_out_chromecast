"""flac_verify: its records and the parts that reckon - nothing encoded or decoded (it needs
foc_flac.exe and flac.exe, run by hand)."""

import dataclasses
from collections.abc import Callable
from pathlib import Path

import flac_verify
import pytest


def test_a_wav_is_read_as_a_record(tmp_path: Path) -> None:
    path = flac_verify.write_wav(str(tmp_path), "two", 48000, 2, 16, [(1, -1), (300, -300)])
    assert Path(path).name == "two.wav"
    assert flac_verify.pcm(path) == flac_verify.Pcm(
        channels=2,
        sample_bytes=2,
        rate=48000,
        frames=2,
        samples=b"\x01\x00\xff\xff\x2c\x01\xd4\xfe",
    )
    wide = flac_verify.pcm(flac_verify.write_wav(str(tmp_path), "w", 96000, 1, 24, [(-2,)]))
    assert (wide.sample_bytes, wide.samples) == (3, b"\xfe\xff\xff")


@pytest.mark.parametrize("record", [flac_verify.Pcm, flac_verify.Checked])
def test_records_are_named_never_positional(record: Callable[..., object]) -> None:
    with pytest.raises(TypeError):
        record(1, 2, 3, 4, 5, 6)
    assert dataclasses.is_dataclass(record)
    made = flac_verify.Checked.failed("why", 0.5)
    assert not hasattr(made, "__iter__")  # (cannot be unpacked by position)
    with pytest.raises(dataclasses.FrozenInstanceError):
        made.ok = True  # type: ignore[misc]


def test_a_failure_keeps_its_time_only() -> None:
    assert flac_verify.Checked.failed("decode failed: x", 1.25) == flac_verify.Checked(
        ok=False,
        detail="decode failed: x",
        wav_bytes=0,
        our_bytes=0,
        audio_seconds=0.0,
        encode_seconds=1.25,
    )


def pcm(samples: bytes, rate: int = 44100, frames: int = 2) -> flac_verify.Pcm:
    return flac_verify.Pcm(channels=1, sample_bytes=2, rate=rate, frames=frames, samples=samples)


def test_difference() -> None:
    assert flac_verify.difference(pcm(b"\x00\x01\x02\x03"), pcm(b"\x00\x01\x02\x03")) == ""
    assert flac_verify.difference(pcm(b"\x00\x01\x02\x03"), pcm(b"\x00\x01\x09\x03")) == (
        "audio differs from byte 2"
    )
    assert flac_verify.difference(pcm(b"\x00\x01"), pcm(b"\x00\x01\x02\x03")) == (
        "audio differs from byte 2"
    )
    assert flac_verify.difference(pcm(b"", rate=44100), pcm(b"", rate=48000)) == (
        "format or length differs: 1 channels, 16-bit, 44100 Hz, 2 frames"
        " vs 1 channels, 16-bit, 48000 Hz, 2 frames"
    )

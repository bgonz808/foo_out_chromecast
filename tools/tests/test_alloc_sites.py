"""alloc_sites: a FOC_ALLOC_SITES record by the place that asked. llvm-symbolizer is stood in for:
nothing is run."""

import json
import subprocess  # nosec B404  # its run is stood in for below; nothing is run
import sys
from pathlib import Path

import alloc_sites
import pytest

RECORD = (
    "seconds 12.5\n"
    "40 4000 foo_out_chromecast.dll+0x100 foo_out_chromecast.dll+0x200 ntdll.dll+0x5\n"
    "10 160 foo_out_chromecast.dll+0x110 foo_out_chromecast.dll+0x200 kernel32.dll+0x9\n"
    "7 7000 FOO_OUT_CHROMECAST.DLL+0x300 foo_out_chromecast.dll+0x400"
    " foo_out_chromecast.dll+0x500\n"
    "3 30 other.dll+0x1 other.dll+0x2\n"
    "5 50 foo_out_chromecast.dll+0x100 foo_out_chromecast.dll+0x400\n"
)
NAMES: dict[int, list[tuple[str, str]]] = {
    0x100: [("operator new(unsigned long long)", "new.cpp:10")],
    0x110: [("std::vector<int>::_Emplace_reallocate(int)", "vector:20")],
    0x200: [
        ("foc::video::Picture::grow(int)", "picture.cpp:30"),
        ("foc::video::run()", "run.cpp:5"),
    ],
    0x300: [("void foc::encode::Encoder::feed(Frame const&)", "encoder.cpp:44")],
    0x400: [("foc::cast::Session::send()", "session.cpp:9")],
    0x500: [("?", "?")],
}


def test_short() -> None:
    assert alloc_sites.short("void foc::encode::Encoder::feed(Frame const&)") == (
        "foc::encode::Encoder::feed"
    )
    assert alloc_sites.short("foc::video::run()") == "foc::video::run"
    assert alloc_sites.short("other.dll") == "other.dll"


def test_symbolize(monkeypatch: pytest.MonkeyPatch) -> None:
    asked: list[tuple[list[str], object]] = []

    def run(command: list[str], **options: object) -> subprocess.CompletedProcess[str]:
        asked.append((command, options["input"]))
        answer = [
            {
                "Symbol": [
                    {"FunctionName": "inner()", "FileName": "C:/src/a.h", "Line": 7},
                    {"FunctionName": "outer()", "FileName": "C:/src/b.cpp", "Line": 70},
                ]
            },
            {"Symbol": []},
            {"Address": "0x180000300"},
        ]
        return subprocess.CompletedProcess(command, 0, "\n".join(map(json.dumps, answer)), "")

    monkeypatch.setattr(subprocess, "run", run)
    assert alloc_sites.symbolize("the.dll", [0x100, 0x200, 0x300]) == {
        0x100: [("inner()", "a.h:7"), ("outer()", "b.cpp:70")],
        0x200: [("?", "?")],
        0x300: [("?", "?")],
    }
    assert asked == [
        (
            [
                alloc_sites.SYMBOLIZER,
                "--obj=the.dll",
                "--output-style=JSON",
                "--relativenames",
                "--demangle",
            ],
            "0x180000100\n0x180000200\n0x180000300",
        )
    ]
    # An answer short of a line an address is an error, not a silent shift of the names.
    with pytest.raises(ValueError):
        alloc_sites.symbolize("the.dll", [0x100, 0x200, 0x300, 0x400])


def test_main(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    record = tmp_path / "alloc-sites.txt"
    record.write_text(RECORD, encoding="utf-8")
    asked: list[list[int]] = []

    def symbolize(dll: str, offsets: list[int]) -> dict[int, list[tuple[str, str]]]:
        asked.append(offsets)
        return {offset: NAMES[offset] for offset in offsets}

    monkeypatch.setattr(alloc_sites, "symbolize", symbolize)
    monkeypatch.setattr(sys, "argv", ["alloc_sites.py", str(record), "foo_out_chromecast.dll"])
    alloc_sites.main()
    assert asked == [[0x100, 0x110, 0x200, 0x300, 0x400, 0x500]]
    assert capsys.readouterr().out.splitlines() == [
        "65 allocations in 12.5 s: 5 a second (0.0 MB a second)",
        # operator new and the vector's plumbing are passed over: the first of ours that asked
        "     4.0/s        83 B each  foc::video::Picture::grow  (picture.cpp:30)",
        "                                 4.0/s from foc::video::run",
        "     0.6/s      1000 B each  foc::encode::Encoder::feed  (encoder.cpp:44)",
        "                                 0.6/s from foc::cast::Session::send < ?",
        "     0.4/s        10 B each  foc::cast::Session::send  (session.cpp:9)",
        "     0.2/s        10 B each  other.dll  ()",
    ]


def test_main_top(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    record = tmp_path / "alloc-sites.txt"
    record.write_text(RECORD, encoding="utf-8")
    monkeypatch.setattr(
        alloc_sites, "symbolize", lambda dll, offsets: {offset: NAMES[offset] for offset in offsets}
    )
    monkeypatch.setattr(sys, "argv", ["alloc_sites.py", str(record), "x.dll", "1"])
    alloc_sites.main()
    # Another module named: no frame is ours, none is named; a frame is told by its module as
    # recorded (the upper-case one is a place of its own).
    assert capsys.readouterr().out.splitlines() == [
        "65 allocations in 12.5 s: 5 a second (0.0 MB a second)",
        "     4.4/s        77 B each  foo_out_chromecast.dll  ()",
    ]

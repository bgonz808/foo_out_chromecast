"""foc_perf: the parts that reckon, read or write a profile - never the player. Where a run
would read a process or ask PowerShell, a stand-in answers; nothing is launched."""

import argparse
import datetime
import io
import sqlite3
import types
from pathlib import Path

import foc_perf
import pytest
from fb2k_trace import fault_watch, thread_readout, winreads
from perf_gate import State

DEVICE = "00112233445566778899aabbccddeeff"


def test_picture_of() -> None:
    assert foc_perf.picture_of("") is None
    assert foc_perf.picture_of(None) is None
    assert foc_perf.picture_of("2160x60:hevc") == (2160, 60, True)
    assert foc_perf.picture_of("720x30") == (720, 30, False)
    with pytest.raises(SystemExit, match="HEIGHTxFPS or HEIGHTxFPS:hevc"):
        foc_perf.picture_of("2160p")


def test_when() -> None:
    before = datetime.datetime.now()
    later = foc_perf.when("+90m") - before
    assert datetime.timedelta(minutes=90) <= later < datetime.timedelta(minutes=91)
    later = foc_perf.when("+2h") - before
    assert datetime.timedelta(hours=2) <= later < datetime.timedelta(hours=2, minutes=1)
    at = foc_perf.when("7:30")
    assert (at.hour, at.minute, at.second) == (7, 30, 0)
    assert before < at <= before + datetime.timedelta(days=1)
    assert foc_perf.when("2026-12-31T10:00") == datetime.datetime(2026, 12, 31, 10, 0)


def test_kinds_changed() -> None:
    before = {"File": 3, "Event": 2}
    after = {"File": 4, "Key": 1, "Event": 2}
    assert foc_perf.kinds_changed(before, after) == "File 3->4  Key 0->1"
    assert foc_perf.kinds_changed(before, before) == ""


def test_delivered_at() -> None:
    notes = [
        (10, "fragment 0: sound to 1.0 s (1000 bytes), picture +30 frames to 0.9 s (5000 bytes)"),
        (20, "sent 6100 bytes in 3 ms"),
        (30, "fragment 1: sound to 2.0 s (1000 bytes), picture +30 frames to 2.1 s (5000 bytes)"),
        (900, "sent 6000 bytes in 3 ms"),
    ]
    assert foc_perf.delivered_at(notes, 0) == (0.0, 0)
    # The first fragment's 6000 bytes went (headers allowed for): the lesser of its two ends.
    assert foc_perf.delivered_at(notes, 25) == (0.9, 6100)
    assert foc_perf.delivered_at(notes, 1000) == (2.0, 12100)


def test_line_of() -> None:
    row: foc_perf.RouteRow = {"cell": "a", "total_mcs": 12.345, "in_step": 60, "failed": ""}
    cells = foc_perf.line_of(row).split("\t")
    assert len(cells) == len(foc_perf.ROUTE_COLUMNS)
    assert dict(zip(foc_perf.ROUTE_COLUMNS, cells, strict=True)) == {
        column: {"cell": "a", "total_mcs": "12.3", "in_step": "60"}.get(column, "")
        for column in foc_perf.ROUTE_COLUMNS
    }


@pytest.mark.parametrize(
    ("row", "name", "glitched"),
    [
        ({}, "dgpu-sound", False),  # no picture: nothing to fall behind
        ({"failed": "CRASHED: failure_1.txt"}, "base", False),  # said, not run again
        ({}, "base", True),
        ({"in_step": 60}, "base", True),  # our threads were not seen
        ({"in_step": 60, "feed_mcs": 1.0, "picture_mcs": 2.0}, "base", False),
        ({"in_step": 57, "feed_mcs": 1.0, "picture_mcs": 2.0}, "base", True),
    ],
)
def test_glitched(row: foc_perf.RouteRow, name: str, glitched: bool) -> None:
    assert foc_perf.glitched(row, name) is glitched


def test_fit(tmp_path: Path, capsys: pytest.CaptureFixture[str]) -> None:
    kept = tmp_path / "starts.txt"
    kept.write_text(
        "start 1: playing after 1500 ms, STALLED\n"
        "fit\t1080x60\t8000\t2\t2000\t900\t1500\t1.70\t1800000\t1\n"
        "fit\t1080x60\t8000\t2\t2000\t950\t1400\t2.10\t2200000\t0\n"
        "fit\tsound\t8000\t2\t2000\t500\t700\t1.00\t50000\t0\n"
        "fit\t2160x60:hevc\t20000\t1\t3000\t1500\t2600\t2.60\t4500000\t1\n"
        "fit\ttoo\tshort\n",
        encoding="utf-8",
    )
    assert foc_perf.fit(kept) == 0
    assert capsys.readouterr().out.splitlines() == [
        "format         kbit/s key s wait ms | starts stalled | ready ms | playing ms"
        " | handed over at play: s (least-most), MB",
        "1080x60          8000     2    2000 |      2       1 |      950 |       1500"
        " | 2.10 (1.70-2.10), 2.20",
        "sound            8000     2    2000 |      1       0 |      500 |        700"
        " | 1.00 (1.00-1.00), 0.05",
        "2160x60:hevc    20000     1    3000 |      1       1 |     1500 |       2600"
        " | 2.60 (2.60-2.60), 4.50",
        "",
        "all starts with a picture, by what had been handed over when the device began to play:",
        "  seconds of both:",
        "    1.5-1.8        1 starts,  1 stalled",
        "    2.0-2.2        1 starts,  0 stalled",
        "    2.5-3.0        1 starts,  1 stalled",
        "  megabytes:",
        "    1.5-2.0        1 starts,  1 stalled",
        "    2.0-2.5        1 starts,  0 stalled",
        "    4.0+           1 starts,  1 stalled",
    ]


def test_fit_open_top_bins(tmp_path: Path, capsys: pytest.CaptureFixture[str]) -> None:
    kept = tmp_path / "starts.txt"
    kept.write_text("fit\t1080x60\t8000\t2\t2000\t900\t1500\t3.50\t5000000\t0\n", encoding="utf-8")
    assert foc_perf.fit(kept) == 0
    out = capsys.readouterr().out.splitlines()
    assert out[-4:] == [
        "  seconds of both:",
        "    3.0+           1 starts,  0 stalled",
        "  megabytes:",
        "    4.0+           1 starts,  0 stalled",
    ]


def test_fit_without_starts(tmp_path: Path, capsys: pytest.CaptureFixture[str]) -> None:
    kept = tmp_path / "starts.txt"
    kept.write_text("start 1: nothing kept\n", encoding="utf-8")
    assert foc_perf.fit(kept) == 2
    assert capsys.readouterr().out == "no starts in it\n"


def test_gate_dry_run(capsys: pytest.CaptureFixture[str]) -> None:
    """The verdict's whole way on the kept sample table: the same passes, the worse fails."""
    assert foc_perf.gate_dry_run() == 0
    out = capsys.readouterr().out
    assert "\nno regression against the baseline\n" in out
    assert out.endswith(
        "\nREGRESSIONS:\n"
        "  installed, never played: our switches /s +20.0 against +0.0 (allowed +5.0)\n"
        "  after a cast: handles +157.0 against +97.0 (allowed +12.0)\n"
        "\ndry run: ok (passes what is the same, catches what is worse)\n"
    )


def test_cast_arguments() -> None:
    series = argparse.Namespace(
        dll="x.dll", device=DEVICE, picture=None, kbps=8000, visualizer="sa", attenuate=60
    )
    one = foc_perf.cast_arguments(series, Path("one.txt"), seconds=50, quick=False)
    assert vars(one) == {
        "dll": "x.dll",
        "out": "one.txt",
        "device": DEVICE,
        "seconds": 50,
        "picture": None,
        "kbps": 8000,
        "visualizer": "sa",
        "attenuate": 60,
        "then": None,
        "plan": False,
        "vendor": "",
        "quick": False,
        "start_ms": None,
        "autoplay": False,
        "set": None,
    }


def test_print_plan(capsys: pytest.CaptureFixture[str]) -> None:
    assert foc_perf.print_plan("A run:", 125, ["FOC_TRACK, a long track: not set"], ["one"]) == 2
    out = capsys.readouterr().out.splitlines()
    assert out[:3] == ["A run:", "  one", out[2]]
    assert out[2].startswith("  about 2 min 5 s; started now, done by ")
    assert out[3:] == [
        "It needs:",
        "  MISSING FOC_TRACK, a long track: not set",
        "  (and nothing building or measuring beside it: not checked)",
    ]
    assert foc_perf.print_plan("A run:", 5, []) == 0
    assert "  everything is there\n" in capsys.readouterr().out


@pytest.fixture
def sandbox_folder(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> Path:
    """A portable foobar2000's folder with an empty profile; FOC_SANDBOX and FOC_TRACK set."""
    folder = tmp_path / "fb2k-sandbox"
    (folder / "profile").mkdir(parents=True)
    (folder / "foobar2000.exe").write_bytes(b"MZ")
    track = tmp_path / "track.flac"
    track.write_bytes(b"fLaC")
    config = sqlite3.connect(folder / "profile" / "config.sqlite")
    config.executescript(
        "create table configInts(name text primary key, value);"
        "create table configStrings(name text primary key, value);"
        "create table configReals(name text primary key, value);"
    )
    config.close()
    monkeypatch.setenv("FOC_SANDBOX", str(folder))
    monkeypatch.setenv("FOC_TRACK", str(track))
    return folder


def settings(folder: Path) -> dict[str, object]:
    """Every setting of the profile, ints, strings and reals together."""
    config = sqlite3.connect(folder / "profile" / "config.sqlite")
    rows = {
        name: value
        for query in (
            "select name, value from configInts",
            "select name, value from configStrings",
            "select name, value from configReals",
        )
        for name, value in config.execute(query)
    }
    config.close()
    return rows


def test_sandbox_unset(monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.delenv("FOC_SANDBOX", raising=False)
    monkeypatch.delenv("FOC_TRACK", raising=False)
    sandbox = foc_perf.Sandbox("foc-test")
    assert sandbox.like == "*"
    assert sandbox.missing() == [
        "FOC_SANDBOX, a portable foobar2000: not set",
        "FOC_TRACK, a long track: not set",
    ]
    with pytest.raises(RuntimeError, match="FOC_SANDBOX is not set"):
        _ = sandbox.home


def test_sandbox_found(sandbox_folder: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    asked: list[str] = []

    def find(like: str) -> None:
        asked.append(like)

    monkeypatch.setattr(winreads, "find", find)
    sandbox = foc_perf.Sandbox("foc-test")
    assert sandbox.like == "*fb2k-sandbox*"
    assert sandbox.missing() == []
    assert asked == ["*fb2k-sandbox*"]
    assert sandbox.ours == (
        sandbox_folder
        / "profile"
        / "user-components-x64"
        / "foo_out_chromecast"
        / "foo_out_chromecast.dll"
    )


def test_sandbox_configure_cast_and_back(sandbox_folder: Path) -> None:
    sandbox = foc_perf.Sandbox("foc-test")
    sandbox.set_extra(["delay.picture_after_output_ms=15000", "foo_out_chromecast.x=2"])
    sandbox.configure_cast(
        DEVICE, "GUID-OF-A-VIS", (2160, 60, True), None, 60, "VEN_10DE", 1500, autoplay=True
    )
    assert settings(sandbox_folder) == {
        "core.output.mode": foc_perf.CHROMECAST,
        "core.output.device": "33221100-5544-7766-8899-AABBCCDDEEFF",  # the id as a GUID
        "foo_out_chromecast.video.visualiser": "GUID-OF-A-VIS",
        "foo_out_chromecast.video.encoder_vendor": "VEN_10DE",
        "foo_out_chromecast.picture_height": 2160,
        "foo_out_chromecast.picture_rate": 60,
        "foo_out_chromecast.picture_hevc": 1,
        "foo_out_chromecast.picture_kbps": foc_perf.DEFAULT_KBPS,
        "foo_out_chromecast.video.send_picture": 1,
        "foo_out_chromecast.video.start_file": 1,
        "foo_out_chromecast.attenuation_db": 60,
        "foo_out_chromecast.start_autoplay": 1,
        "foo_out_chromecast.start_ms": 1500,
        "foo_out_chromecast.delay.picture_after_output_ms": 15000,
        "foo_out_chromecast.x": 2,
    }
    sandbox.clear_extra()
    sandbox.back_to_ordinary_output()
    assert settings(sandbox_folder) == {
        "core.output.mode": foc_perf.WASAPI,
        "core.output.device": foc_perf.DEFAULT_DEVICE,
        "foo_out_chromecast.video.visualiser": "GUID-OF-A-VIS",
        "foo_out_chromecast.video.encoder_vendor": "",
        "foo_out_chromecast.picture_height": 1080,
        "foo_out_chromecast.picture_rate": 60,
        "foo_out_chromecast.picture_hevc": 0,
        "foo_out_chromecast.picture_kbps": foc_perf.DEFAULT_KBPS,
        "foo_out_chromecast.video.send_picture": 0,
        "foo_out_chromecast.video.start_file": 1,
        "foo_out_chromecast.attenuation_db": 0,
    }


def test_sandbox_configure(sandbox_folder: Path) -> None:
    sandbox = foc_perf.Sandbox("foc-test")
    sandbox.configure("GUID-OF-A-VIS", 40, stepped=0, gl_readback=1, kbps=4000)
    got = settings(sandbox_folder)
    assert got[f"core.output.{foc_perf.WASAPI}.{foc_perf.DEFAULT_DEVICE}.volume"] == -100.0
    assert got["core.output.mode"] == foc_perf.WASAPI
    assert got["foo_out_chromecast.video.picture_test_seconds"] == 40
    assert got["foo_out_chromecast.video.picture_test_stepped"] == 0
    assert got["foo_out_chromecast.video.picture_test_gl_readback"] == 1
    assert got["foo_out_chromecast.picture_zero_copy"] == 1
    assert got["foo_out_chromecast.picture_kbps"] == 4000
    assert got["foo_out_chromecast.video.send_picture"] == 0


def test_umdh_environment(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    dll = tmp_path / "build" / "foo_out_chromecast.dll"
    monkeypatch.setenv("FOC_MS_SYMBOLS", r"D:\symbols")
    assert foc_perf.umdh_environment(dll)["_NT_SYMBOL_PATH"] == f"{dll.parent};srv*D:\\symbols"
    monkeypatch.delenv("FOC_MS_SYMBOLS")
    assert foc_perf.umdh_environment(dll)["_NT_SYMBOL_PATH"] == str(dll.parent)


READOUT = (
    "  1234   12.5/s   3.20 Mcyc/s user  1.5 kernel  0.5 ms/s pri 8 [foo_out_chromecast: picture]"
    " start foo_out_chromecast.dll+0x1234 | waits in ntdll.dll!NtWait\n"
    "  1300   2.5/s   0.10 Mcyc/s user  0.1 kernel  0.0 ms/s pri 0 [] start ntdll.dll+0x10"
    " | waits in ntdll.dll!NtWait < mfplat.dll+0x20\n"
)


def test_sample(sandbox_folder: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    """One state's line and its table rows, from the readers' answers (stood in for)."""
    counters = iter(["1234 1000 10.0", "1234 1080 10.4"])
    clock = iter([100.0, 108.0])
    asked: list[tuple[int, int, int]] = []

    def readout(pid: int, seconds: int, top: int) -> str:
        asked.append((pid, seconds, top))
        return READOUT

    monkeypatch.setattr(thread_readout, "readout", readout)
    monkeypatch.setattr(winreads, "procfacts_counters", lambda like: next(counters))
    monkeypatch.setattr(winreads, "procfacts", lambda like: "module a.dll\nmodule b.dll")
    monkeypatch.setattr(winreads, "procstat", lambda like: "100.0 300 900 40 50 30 200 10")
    # (foc_perf's own clock only: pytest's is left alone)
    monkeypatch.setattr(foc_perf, "time", types.SimpleNamespace(time=lambda: next(clock)))
    out, table = io.StringIO(), io.StringIO()
    foc_perf.sample(foc_perf.Sandbox("foc-test"), "with:abc", "r1", State.CASTING, out, table)
    assert out.getvalue() == (
        "with:abc | 3 casting | switches 15/s | cycles 3 M/s | cpu 5.0% | page faults 10/s"
        " | private 100.0 MB | working 300 MB | handles 900 | threads 40 | GDI 50 | USER 30"
        " | card 210 MB | modules 2 | ours: 1 threads 12/s 3.2 Mc | most cycles:"
        " foo_out_chromecast 12/s 3.2 Mc, (Media Foundation) 2/s 0.1 Mc\n"
    )
    rows = table.getvalue().splitlines()
    assert rows[:3] == [
        "with:abc\tr1\t3 casting\tswitches_s\t15.000",
        "with:abc\tr1\t3 casting\tcycles_m_s\t3.300",
        "with:abc\tr1\t3 casting\tcpu_pct\t5.000",
    ]
    assert "with:abc\tr1\t3 casting\tcard_shared_mb\t10.000" in rows
    assert rows[-1] == "with:abc\tr1\t3 casting\tby:(Media Foundation):cycles_m_s\t0.100"
    assert len(rows) == 16 + 2 * 2  # the figures, and two for each owner
    assert asked == [(1234, 8, 2000)]


def test_sample_not_running(sandbox_folder: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setattr(winreads, "procfacts_counters", lambda like: "gone")
    out, table = io.StringIO(), io.StringIO()
    foc_perf.sample(foc_perf.Sandbox("foc-test"), "none", "r1", State.PLAYING, out, table)
    assert (out.getvalue(), table.getvalue()) == ("none | 2 playing | not running\n", "")


def test_sample_gone_after_the_counters(
    sandbox_folder: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    """The player exits after its counters were read twice: the sample says so, and the run goes
    on (it was `float("gone")`: an exception that ended the run)."""
    counters = iter(["1234 1000 10.0", "1234 1080 10.4"])
    clock = iter([100.0, 108.0])
    monkeypatch.setattr(thread_readout, "readout", lambda pid, seconds, top: READOUT)
    monkeypatch.setattr(winreads, "procfacts_counters", lambda like: next(counters))
    monkeypatch.setattr(foc_perf, "time", types.SimpleNamespace(time=lambda: next(clock)))
    monkeypatch.setattr(winreads, "procfacts", lambda like: "gone")
    monkeypatch.setattr(winreads, "procstat", lambda like: "gone")
    out, table = io.StringIO(), io.StringIO()
    foc_perf.sample(foc_perf.Sandbox("foc-test"), "none", "r1", State.PLAYING, out, table)
    assert (out.getvalue(), table.getvalue()) == ("none | 2 playing | gone meanwhile\n", "")


def starts_arguments(**more: object) -> argparse.Namespace:
    values: dict[str, object] = {
        "out": "starts.txt",
        "dll": "x.dll",
        "device": DEVICE,
        "picture": "1080x60",
        "kbps": 8000,
        "visualizer": "sa",
        "attenuate": 60,
        "start_ms": None,
        "autoplay": False,
        "set": None,
        "keyframe_s": 4,
        "count": 3,
        "most_stalls": 0,
        "most_playing_ms": 3000,
    }
    values.update(more)
    return argparse.Namespace(**values)


def test_starts_keyframe_without_a_sandbox(
    monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    monkeypatch.delenv("FOC_SANDBOX", raising=False)
    monkeypatch.delenv("FOC_TRACK", raising=False)
    assert foc_perf.starts(starts_arguments()) == 2  # (it was a KeyError)
    assert capsys.readouterr().out.splitlines() == [
        "MISSING FOC_SANDBOX, a portable foobar2000: not set",
        "MISSING FOC_TRACK, a long track: not set",
    ]


def keyframe(folder: Path) -> object:
    return settings(folder).get("foo_out_chromecast.picture_keyframe_seconds")


@pytest.mark.parametrize("failing", ["raises", "returns 2"])
def test_starts_keyframe_put_back_when_a_cast_fails(
    sandbox_folder: Path, monkeypatch: pytest.MonkeyPatch, tmp_path: Path, failing: str
) -> None:
    monkeypatch.setattr(winreads, "find", lambda like: None)
    monkeypatch.setattr("tempfile.mkdtemp", lambda: str(tmp_path))
    seen: list[object] = []

    def cast(arguments: argparse.Namespace) -> int:
        seen.append(keyframe(sandbox_folder))
        if failing == "raises":
            raise RuntimeError("the cast failed partway")
        return 2

    monkeypatch.setattr(foc_perf, "cast", cast)
    if failing == "raises":
        with pytest.raises(RuntimeError, match="partway"):
            foc_perf.starts(starts_arguments())
    else:
        assert foc_perf.starts(starts_arguments()) == 2
    assert seen == [4]  # set for the run
    assert keyframe(sandbox_folder) == 2  # and back


def test_threads_of_a_pid(
    monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    asked: list[tuple[int, int, int]] = []

    def readout(pid: int, seconds: int, top: int) -> str:
        asked.append((pid, seconds, top))
        return READOUT

    monkeypatch.setattr(thread_readout, "readout", readout)
    assert foc_perf.threads(argparse.Namespace(process="4321", seconds=3, each=False)) == 0
    assert asked == [(4321, 3, 2000)]
    assert capsys.readouterr().out.splitlines()[1].startswith("foo_out_chromecast ")


def test_faults_asks_the_watch(
    monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    asked: list[tuple[object, ...]] = []

    def run(like: str, *, delay: int, seconds: int, top: int, symbols: str, every: int) -> str:
        asked.append((like, delay, seconds, top, symbols, every))
        return "watched 16.0 s: ...\n"

    monkeypatch.setattr(fault_watch, "run", run)
    monkeypatch.setenv("FOC_SANDBOX", r"C:\dev\fb2k-probe")
    monkeypatch.setenv("LOCALAPPDATA", r"C:\Users\x\AppData\Local")
    arguments = argparse.Namespace(delay=2, seconds=16, top=25, pdb=r"C:\build", every=5)
    assert foc_perf.faults(arguments) == 0
    assert capsys.readouterr().out == "watched 16.0 s: ...\n"
    assert asked == [
        (
            "fb2k-probe",
            2,
            16,
            25,
            r"C:\build;srv*C:\Users\x\AppData\Local\foc-symbols"
            "*https://msdl.microsoft.com/download/symbols",
            5,
        )
    ]

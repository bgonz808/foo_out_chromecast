"""The one door to the performance tools: what the component costs the player, measured
end to end in a sandbox foobar2000 on a hidden desktop, and whose threads cost what in
any process.

    python foc_perf.py <command> ...

    gate    <dll> <folder> [--rounds N] [--baseline FILE] [--plan | --dry-run]
            The regression test: the audit without the component and with it, in turns,
            and the verdict against a kept baseline (exit code 1: a regression).
    audit   <dll | none> <out.txt> [--visualizer GUID] [--live] [--plan]
            [--picture HEIGHTxFPS[:hevc]] [--kbps N] [--vendor VEN_10DE]
            One run: a line a state - the start, never played, playing, casting (the
            picture test: no device), 5, 30 and 60 s after - and what the process
            gained. "none": the component is parked for the run.
    matrix  <dll> <results.tsv> --deadline WHEN [--casts N] [--cells REGEX] [--picture ...]
            [--kbps N] [--plan]
            The leak matrix: for every visualizer, route and mode, casts in a row, with
            what the process holds after each. Appends as it goes; resumes where a
            stopped run left off; never runs past the deadline (HH:MM, +90m, +2h).
    cast    <dll> <out.txt> --device ID [--seconds N] [--picture HEIGHTxFPS[:hevc]] [--kbps N]
            [--visualizer NAME] [--attenuate DB] [--then COMMAND@SECONDS ...] [--plan]
            The audit with a real cast: the sandbox plays to the Cast device with that
            id (32 hex digits: cast_probe discover) - never played, casting, and 5, 30
            and 60 s after it stopped - with every event the cast wrote (its start's
            times, the picture's decisions, stage times, what was held). The stream is
            sent 60 dB down unless told otherwise (near-silent on the device; its own
            volume is not touched). --then: a foobar2000 command at so many seconds
            into the cast ("Ahead by 30 seconds@20", "Next@30"). --quick: the cast and
            its events only, nothing sampled.
    soak    <dll> <out.txt> --device ID --music FOLDER [--skips N] [--every S] [--picture ...]
            [--kbps N] [--visualizer NAME] [--attenuate DB] [--set NAME=VALUE ...] [--plan]
            The leak test of skipping: one real cast of tracks drawn from a folder of
            music (read only: a playlist of their paths), "Next" every S seconds N times,
            and after each what the sandbox holds - private and working memory, handles,
            threads, GDI and USER objects, the card's memory, our own heap at the stream's
            end - with what each drop threw away. Then the growth per skip (least squares,
            after the first three). The sandbox writes its own TEMP (soak-temp beside the
            output), so a player's own files there are not mixed with the run's.
    starts  <dll> <out.txt> --device ID [--count N] [--picture ...] [--start-ms M]
            [--kbps N] [--keyframe-s N] [--most-stalls 0] [--most-playing-ms 3000]
            The regression test of a cast's start: N short casts in a row; for each
            the time from the LOAD to playing and whether the device stopped to buffer
            right after it. Exit code 1 if more stalled than allowed or the median
            start was slower than allowed.
    fit     <starts.txt>
            What "starts" kept, set against the stalls: for every start what the device
            had been handed when it began to play (seconds of sound and picture, bytes)
            and when it was ready, by format and setting - to find what makes a start
            stall.
    seeks   <dll> <out.txt> --device ID [--picture ...] [--most-early-s 10]
            The regression test of what a seek throws away: one cast with two seeks
            soon after its start and one after a minute of steady playing; for each
            what was dropped with the stream and how long until it played again.
            Exit code 1 if an early seek dropped more than allowed (the buffer is to
            be shallow just after a start or a seek, and deep once playback is steady).
    restart <dll> <out.txt> --device ID [--picture ...] [--wait-s 15] [--gap-s 4]
            [--most-load-ms 300]
            The regression test of a stop and a start again: one cast, stopped and
            started again a few seconds later, with the device's session kept across
            the stop (delay.session_after_output_ms). Exit code 1 if the second start
            did not take the kept session back, if its LOAD came later than allowed
            after its output opened (a launch is 1.6 s and more), or if the kept
            session did not close by itself when its wait was over.
    threads <pid | sandbox | player> [--seconds N] [--each]
            Whose threads: every thread of a process placed with its component and
            summed (read-only; "player": the foobar2000 that is not the sandbox).
    faults  [--delay S] [--seconds N] [--top N] [--pdb FOLDER] [--every S]
            Who makes the sandbox's page faults: by thread, by code (module!function),
            by memory (heap, image, mapped, a stack, other private memory by size),
            and how many land on a page that already faulted (memory given back and
            taken again). Windows' working-set watch - no administrator, but it stays
            on in that process: the sandbox only, never the player. A sample (it
            misses most faults on fresh private memory; see fault_watch.py).
    verdict <table.tsv> [--baseline FILE] [--write-baseline FILE]
            A gate's table against a baseline, or kept as the next one.
    summary <matrix.tsv>
            A line a cell of a leak matrix: what grows from cast to cast.
    routes  <dll> <results.tsv> [--cells REGEX] [--seconds 30] [--prefix NAME-]
            What each stage of the cast picture costs, by condition (the route planner,
            docs/video-backlog.md): the picture test in the sandbox, no device, a cell for
            each condition changed from a base (Spectrogram, H.264 1080p60, a card's
            encoder, on the card, the layout): sizes, HEVC, the software encoder, pictures
            in memory, no layout, the canvas in memory, OpenGL. In each, a 10 s look at
            every thread's cycles in the test's middle - the process's, ours, Media
            Foundation's, the graphics driver's - with the stage timings, whether the
            picture kept up, the route the events say was taken, and the power. A "sound"
            cell (playing, no picture) is the baseline. Cells done are not run again.

    --plan      what would run, how long, done by when, and whether all it needs is
                there. Nothing is run.
    --dry-run   (gate) the verdict's whole way without the player, in seconds: a kept
                table, the same (must pass) and made worse (must fail).

    FOC_SANDBOX  the portable foobar2000 (profile/ with our component installed)
    FOC_TRACK    a track longer than the run (three minutes; a matrix cell: its casts)

Python runs the player and the clock and reckons; it reads Windows directly - no process
started per read: winreads.py (process figures, handles, modules, the start-up, the hidden
desktop, the power source), thread_readout.py (threads), fault_watch.py (page faults) - each
checked against the PowerShell reader it replaced before that went. Nothing may build or measure
beside a run. The sandbox is a minimal player - few components, a small
library - so that what ours adds shows; a player with much configured is read in place
with "threads".
"""

import argparse
import concurrent.futures
import csv
import datetime
import hashlib
import math
import os
import random
import re
import shutil
import sqlite3
import subprocess  # nosec B404  # fixed tools (PowerShell, UMDH), argument lists, no shell
import sys
import tempfile
import time
from collections.abc import Iterable, Mapping, Sequence
from enum import StrEnum
from pathlib import Path
from typing import IO, Literal, TypedDict, TypeGuard

sys.path.insert(
    0, os.path.dirname(os.path.abspath(__file__))
)  # (python -I leaves the script's folder out)
import leak_summary  # noqa: E402
import perf_gate  # noqa: E402
from fb2k_trace import by_component, fault_watch, thread_readout, winreads  # noqa: E402
from perf_gate import State  # noqa: E402

# This component is the one under scrutiny in fb2k-trace's thread attribution: its threads, its
# DLL, and its visualizers' private copies.
by_component.scrutinize(
    "foo_out_chromecast", [(r"^foc-vis-copy-.*\.dll$", "foo_out_chromecast (a visualizer's copy)")]
)

type StrPath = str | os.PathLike[str]
# The picture: (height, pictures a second, HEVC).
type Picture = tuple[int, int, bool]


class Command(StrEnum):
    """The door's commands (argparse is handed their values: plain strings)."""

    GATE = "gate"
    AUDIT = "audit"
    MATRIX = "matrix"
    CAST = "cast"
    SOAK = "soak"
    STARTS = "starts"
    SEEKS = "seeks"
    RESTART = "restart"
    FIT = "fit"
    THREADS = "threads"
    FAULTS = "faults"
    TRACE_START = "trace-start"
    ROUTES = "routes"
    VERDICT = "verdict"
    SUMMARY = "summary"


HERE = Path(__file__).resolve().parent
EVENTS = Path(os.environ.get("TEMP", tempfile.gettempdir())) / "foo_out_chromecast-events.txt"
TEST_STREAM = (
    Path(os.environ.get("TEMP", tempfile.gettempdir())) / "foo_out_chromecast-picture-test.mp4"
)
WASAPI = "D41D2423-FBB0-4635-B233-7054F79814AB"
CHROMECAST = "76F9D752-6C4E-4FDD-993B-65618DE2094C"  # our output
DEFAULT_DEVICE = "00000000-0000-0000-0000-000000000000"
VISUALIZERS = {
    "sa": "3247C894-E585-4025-A866-C7D4933FB2E3",
    "spectrogram": "709234F8-4114-48B6-82EA-1C7AF29592C7",
    "peak": "AABC24D4-5AA2-4BE4-B38A-E93719EA56A8",
    "scope": "5B6DBE39-18FB-4122-B7D1-12A2FE46B26E",
    "spectrum": "A66E6BA8-CA39-441A-8596-331117FC79A7",
    "projectm": "489C7F0E-2073-442B-AF4A-00519912AF70",
    # foo_vis_oscilloscope, "Oscilloscope (Direct2D)": DirectComposition, its device by
    # D3D11CreateDevice
    "osc2d": "3DC976A0-F5DB-4B07-B9ED-01BDE2360249",
}
DEFAULT_PICTURE = (1080, 60, False)  # height, pictures a second, HEVC
DEFAULT_KBPS = 8000
AUDIT_SECONDS = 175  # one audit, with or without the component (measured 2026-11-30)
AUDIT_CAST = 40  # seconds of the audit's cast: long enough to sample its middle
MATRIX_CAST = 12  # seconds of each of the matrix's casts
MATRIX_CYCLE = 24  # from one cast's start to the next, about
MATRIX_SETTLE = 10  # from a cast's end (its "written" event) to the measurement
HELD = [
    "private_mb",
    "working_mb",
    "handles",
    "threads",
    "gdi",
    "user",
    "card_mb",
    "card_shared_mb",
]
STAGE_LINES = re.compile(
    r"Picture (set up|let go|started):|Visualizer element|Locks,|Held at|passed over|"
    r"Resources: |Ours on the heap|"
    r"Picture: (frames on demand|HEVC|H\.264|the picture stopped)|Picture stopped|Dropped with"
)


def power() -> str:
    """What this computer runs on as a run begins - "mains" or "battery (63 %)": a laptop
    on battery is held back by Windows, and a run must say which it was (2026-12-01: a
    start's stalls differed between two days, the laptop had been plugged in between,
    and no run had written it down)."""
    return winreads.power_source()


class Sandbox:
    """The portable foobar2000 the runs use, on a desktop of its own that is never shown."""

    def __init__(self, desktop: str) -> None:
        folder = os.environ.get("FOC_SANDBOX")
        self.folder = Path(folder) if folder else None
        track = os.environ.get("FOC_TRACK")
        self.track = Path(track) if track else None
        self.desktop = desktop
        self.like = f"*{self.folder.name}*" if self.folder else "*"
        self.parked: Path | None = None
        self.extra: dict[str, int] = {}
        self.hidden: winreads.HiddenDesktop | None = None

    @property
    def home(self) -> Path:
        """Its folder. A run asks missing() first, so it is set whenever a run gets here."""
        if self.folder is None:
            raise RuntimeError("FOC_SANDBOX is not set")
        return self.folder

    def set_extra(self, items: Iterable[str] | None) -> None:
        """--set NAME=VALUE: numbers of ours a run wants otherwise (a wait:
        delay.picture_after_output_ms=15000). Set with every configure of this run; taken out
        again when the player is stopped."""
        for item in items or []:
            name, _, value = item.partition("=")
            self.extra[
                name if name.startswith("foo_out_chromecast.") else "foo_out_chromecast." + name
            ] = int(value)

    def write_extra(self, config: sqlite3.Connection) -> None:
        for name, value in self.extra.items():
            config.execute(
                "insert or replace into configInts(name,value) values(?,?)", (name, value)
            )

    def clear_extra(self) -> None:
        if not self.extra:
            return
        config = sqlite3.connect(self.home / "profile" / "config.sqlite")
        with config:
            for name in self.extra:
                config.execute("delete from configInts where name = ?", (name,))
        config.close()

    @property
    def ours(self) -> Path:
        return (
            self.home
            / "profile"
            / "user-components-x64"
            / "foo_out_chromecast"
            / "foo_out_chromecast.dll"
        )

    def missing(self) -> list[str]:
        """What a run needs and has not got."""
        wants = []
        if not self.folder or not (self.folder / "foobar2000.exe").is_file():
            wants.append(f"FOC_SANDBOX, a portable foobar2000: {self.folder or 'not set'}")
        if not self.track or not self.track.is_file():
            wants.append(f"FOC_TRACK, a long track: {self.track or 'not set'}")
        if not wants and self.running():
            wants.append("the sandbox not running (it is)")
        return wants

    def running(self) -> bool:
        return winreads.find(self.like) is not None

    def desk(self) -> winreads.HiddenDesktop:
        """The hidden desktop, opened once and kept while this run lasts (a desktop lives while a
        handle to it is open; the player started on it holds one too)."""
        if self.hidden is None:
            self.hidden = winreads.HiddenDesktop(self.desktop)
        return self.hidden

    def hold(self, seconds: float) -> None:
        """Keeps the desktop open (so that it cannot vanish under the player): for the rest of
        this run, which is at least the `seconds` asked."""
        self.desk()

    def tell(self, arguments: str) -> None:
        """Starts the player, or hands a running one a command line."""
        self.desk().start(self.home / "foobar2000.exe", arguments)

    def play(self) -> None:
        self.tell(f'"{self.track}"')

    def cast(self) -> None:
        self.tell('"/command:Chromecast picture test"')

    def stop(self, most_s: float = 20) -> None:
        """Asks the sandbox to exit and watches it go: a hang at exit (a driver waiting for its
        threads, say) shows here instead of being hidden by the kill. Says how it went."""
        self.tell("/exit")
        started = time.time()
        while time.time() - started < most_s:
            if winreads.find(self.like) is None:
                print(f"sandbox exited in {time.time() - started:.1f} s")
                break
            time.sleep(0.25)
        else:
            print(f"sandbox did not exit in {most_s} s: killed")
        if self.folder is not None:  # (terminate refuses a pattern that names no folder)
            winreads.terminate(self.like)
        self.clear_extra()

    def install(self, dll: StrPath | None) -> None:
        """Our component as `dll`, or parked away for the run (None)."""
        if dll is None:
            self.parked = Path(tempfile.mkdtemp()) / "parked.dll"
            shutil.move(self.ours, self.parked)
        else:
            shutil.copyfile(dll, self.ours)

    def restore(self) -> None:
        if self.parked:
            shutil.move(self.parked, self.ours)
            shutil.rmtree(self.parked.parent, ignore_errors=True)
            self.parked = None

    def set_picture(
        self,
        config: sqlite3.Connection,
        picture: Picture | None,
        kbps: int | None,
        vendor: str,
    ) -> None:
        """The picture's format and the encoders' vendor to try first, set outright: a run
        never inherits the one before it. picture: (height, a second, HEVC) or None."""
        height, rate, hevc = picture or DEFAULT_PICTURE
        for name, value in {
            "foo_out_chromecast.picture_height": height,
            "foo_out_chromecast.picture_rate": rate,
            "foo_out_chromecast.picture_hevc": 1 if hevc else 0,
            "foo_out_chromecast.picture_kbps": kbps or DEFAULT_KBPS,
        }.items():
            config.execute(
                "insert or replace into configInts(name,value) values(?,?)", (name, int(value))
            )
        config.execute(
            "insert or replace into configStrings(name,value) values(?,?)",
            ("foo_out_chromecast.video.encoder_vendor", vendor or ""),
        )

    def configure(
        self,
        visualizer: str,
        seconds: int,
        stepped: int = 1,
        zero_copy: int = 1,
        canvas_in_memory: int = 0,
        gl_readback: int = 0,
        gl_direct: int = 0,
        picture: Picture | None = None,
        kbps: int | None = None,
        vendor: str = "",
    ) -> None:
        """An ordinary output at no volume, and the picture test as this run wants it."""
        config = sqlite3.connect(self.home / "profile" / "config.sqlite")
        with config:
            self.set_picture(config, picture, kbps, vendor)
            for name, text in {
                "core.output.mode": WASAPI,
                "core.output.device": DEFAULT_DEVICE,
                "foo_out_chromecast.video.visualiser": visualizer,
            }.items():
                config.execute(
                    "insert or replace into configStrings(name,value) values(?,?)", (name, text)
                )
            config.execute(
                "insert or replace into configReals(name,value) values(?,?)",
                (f"core.output.{WASAPI}.{DEFAULT_DEVICE}.volume", -100.0),
            )
            for name, value in {
                "foo_out_chromecast.video.send_picture": 0,
                "foo_out_chromecast.video.start_file": 1,
                "foo_out_chromecast.video.picture_test_seconds": seconds,
                "foo_out_chromecast.video.picture_test_idle_seconds": 0,
                "foo_out_chromecast.video.picture_test_burst": 1,
                "foo_out_chromecast.video.picture_test_stepped": stepped,
                "foo_out_chromecast.picture_zero_copy": zero_copy,
                "foo_out_chromecast.video.picture_test_canvas_in_memory": canvas_in_memory,
                "foo_out_chromecast.video.picture_test_gl_readback": gl_readback,
                "foo_out_chromecast.video.picture_test_gl_direct": gl_direct,
            }.items():
                config.execute(
                    "insert or replace into configInts(name,value) values(?,?)", (name, int(value))
                )
            self.write_extra(config)
        config.close()

    def configure_cast(
        self,
        device: str,
        visualizer: str,
        picture: Picture | None,
        kbps: int | None,
        attenuate: int,
        vendor: str = "",
        start_ms: int | None = None,
        autoplay: bool = False,
    ) -> None:
        """Our output to that device; the picture as asked (None: sound alone)."""
        raw = bytes.fromhex(device)
        guid = (
            f"{int.from_bytes(raw[0:4], 'little'):08X}-{int.from_bytes(raw[4:6], 'little'):04X}-"
            f"{int.from_bytes(raw[6:8], 'little'):04X}-{raw[8:10].hex().upper()}-"
            f"{raw[10:16].hex().upper()}"
        )
        config = sqlite3.connect(self.home / "profile" / "config.sqlite")
        with config:
            for name, text in {
                "core.output.mode": CHROMECAST,
                "core.output.device": guid,
                "foo_out_chromecast.video.visualiser": visualizer,
            }.items():
                config.execute(
                    "insert or replace into configStrings(name,value) values(?,?)", (name, text)
                )
            self.set_picture(config, picture, kbps, vendor)
            ints = {
                "foo_out_chromecast.video.send_picture": 1 if picture else 0,
                "foo_out_chromecast.video.start_file": 1,
                "foo_out_chromecast.attenuation_db": attenuate,
            }
            ints["foo_out_chromecast.start_autoplay"] = 1 if autoplay else 0
            if start_ms:
                ints["foo_out_chromecast.start_ms"] = start_ms
            else:
                config.execute("delete from configInts where name = 'foo_out_chromecast.start_ms'")
            for name, value in ints.items():
                config.execute(
                    "insert or replace into configInts(name,value) values(?,?)", (name, int(value))
                )
            self.write_extra(config)
        config.close()

    def back_to_ordinary_output(self) -> None:
        """So that no later run plays to a device by accident."""
        config = sqlite3.connect(self.home / "profile" / "config.sqlite")
        with config:
            self.set_picture(config, None, None, "")
            config.execute("delete from configInts where name = 'foo_out_chromecast.start_ms'")
            config.execute(
                "delete from configInts where name = 'foo_out_chromecast.start_autoplay'"
            )
            config.execute(
                "insert or replace into configStrings(name,value) values(?,?)",
                ("core.output.mode", WASAPI),
            )
            config.execute(
                "insert or replace into configStrings(name,value) values(?,?)",
                ("core.output.device", DEFAULT_DEVICE),
            )
            config.execute(
                "insert or replace into configInts(name,value) values(?,?)",
                ("foo_out_chromecast.video.send_picture", 0),
            )
            config.execute(
                "insert or replace into configInts(name,value) values(?,?)",
                ("foo_out_chromecast.attenuation_db", 0),
            )
        config.close()

    def held(self) -> str:
        """winreads.procstat's line, or "gone"."""
        return winreads.procstat(self.like)

    def kinds(self) -> dict[str, int]:
        """{kind: count} of its handles."""
        return {
            kind: int(count)
            for kind, count in (
                line.split()
                for line in winreads.handles(self.like).splitlines()
                if len(line.split()) == 2
            )
        }

    def facts(self) -> list[str]:
        """Its modules and its threads' names, as lines."""
        return winreads.procfacts(self.like).splitlines()


def kinds_changed(before: Mapping[str, int], after: Mapping[str, int]) -> str:
    return "  ".join(
        f"{kind} {before.get(kind, 0)}->{after.get(kind, 0)}"
        for kind in sorted(set(before) | set(after))
        if before.get(kind, 0) != after.get(kind, 0)
    )


def stage_lines() -> list[str]:
    try:
        return [
            line.rstrip("\n")
            for line in EVENTS.read_text(errors="replace").splitlines()
            if STAGE_LINES.search(line)
        ]
    except OSError:
        return []


def when(text: str) -> datetime.datetime:
    """A deadline: HH:MM (today, or tomorrow if that has passed), +90m, +2h, or a date and time."""
    now = datetime.datetime.now()
    relative = re.fullmatch(r"\+(\d+)([mh])", text)
    if relative:
        return now + datetime.timedelta(
            minutes=int(relative[1]) * (60 if relative[2] == "h" else 1)
        )
    clock = re.fullmatch(r"(\d{1,2}):(\d{2})", text)
    if clock:
        at = now.replace(hour=int(clock[1]), minute=int(clock[2]), second=0, microsecond=0)
        return at if at > now else at + datetime.timedelta(days=1)
    return datetime.datetime.fromisoformat(text)


def print_plan(what: str, seconds: float, needs: Sequence[str], more: Iterable[str] = ()) -> int:
    print(what)
    for line in more:
        print("  " + line)
    done = datetime.datetime.now() + datetime.timedelta(seconds=seconds)
    print(
        f"  about {int(seconds // 60)} min {int(seconds % 60)} s; started now, done by {done:%H:%M}"
    )
    print("It needs:")
    for need in needs:
        print("  MISSING " + need)
    if not needs:
        print("  everything is there")
    print("  (and nothing building or measuring beside it: not checked)")
    return 2 if needs else 0


# ---- audit


def sample(
    sandbox: Sandbox, label: str, run: str, state: str, out: IO[str], table: IO[str]
) -> None:
    """One state's line: the threads' switches and cycles over 8 s (by component), the
    processor and the page faults over the same time, and what the process holds."""
    before = winreads.procfacts_counters(sandbox.like).split()
    if len(before) != 3:
        out.write(f"{label} | {state} | not running\n")
        return
    began = time.time()
    threads = by_component.read(
        thread_readout.readout(int(before[0]), seconds=8, top=2000).splitlines()
    )
    after = winreads.procfacts_counters(sandbox.like).split()
    seconds = time.time() - began
    if len(after) != 3:
        out.write(f"{label} | {state} | gone meanwhile\n")
        return
    owners = by_component.sums(threads)
    ours = [figures for owner, figures in owners.items() if by_component.is_ours(owner)]
    figures = {
        "switches_s": sum(thread["switches"] for thread in threads),
        "cycles_m_s": sum(thread["cycles"] for thread in threads),
        "cpu_pct": (float(after[2]) - float(before[2])) / seconds * 100.0,
        "page_faults_s": (int(after[1]) - int(before[1])) / seconds,
        "modules": float(sum(1 for line in sandbox.facts() if line.startswith("module"))),
        "ours_threads": float(sum(figure["threads"] for figure in ours)),
        "ours_switches_s": sum(figure["switches"] for figure in ours),
        "ours_cycles_m_s": sum(figure["cycles"] for figure in ours),
    }
    held = sandbox.held().split()
    if len(held) != len(HELD):  # ("gone": the player exited after the counters were read)
        out.write(f"{label} | {state} | gone meanwhile\n")
        return
    for name, text in zip(HELD, held, strict=True):
        figures[name] = float(text)
    top = sorted(owners.items(), key=lambda item: -item[1]["cycles"])[:4]
    most = ", ".join(
        f"{owner} {figure['switches']:.0f}/s {figure['cycles']:.1f} Mc" for owner, figure in top
    )
    out.write(
        f"{label} | {state} | switches {figures['switches_s']:.0f}/s"
        f" | cycles {figures['cycles_m_s']:.0f} M/s | "
        f"cpu {figures['cpu_pct']:.1f}% | page faults {figures['page_faults_s']:.0f}/s | "
        f"private {figures.get('private_mb', 0):.1f} MB"
        f" | working {figures.get('working_mb', 0):.0f} MB | "
        f"handles {figures.get('handles', 0):.0f} | threads {figures.get('threads', 0):.0f} | "
        f"GDI {figures.get('gdi', 0):.0f} | USER {figures.get('user', 0):.0f} | "
        f"card {figures.get('card_mb', 0) + figures.get('card_shared_mb', 0):.0f} MB"
        f" | modules {figures['modules']:.0f} | "
        f"ours: {figures['ours_threads']:.0f} threads {figures['ours_switches_s']:.0f}/s "
        f"{figures['ours_cycles_m_s']:.1f} Mc | most cycles: {most}\n"
    )
    out.flush()
    for name, value in figures.items():
        table.write(f"{label}\t{run}\t{state}\t{name}\t{value:.3f}\n")
    for owner, figure in owners.items():
        table.write(f"{label}\t{run}\t{state}\tby:{owner}:switches_s\t{figure['switches']:.3f}\n")
        table.write(f"{label}\t{run}\t{state}\tby:{owner}:cycles_m_s\t{figure['cycles']:.3f}\n")
    table.flush()


def picture_of(text: str | None) -> Picture | None:
    """(height, a second, HEVC) of "2160x60:hevc"; None for nothing; raises on anything else."""
    if not text:
        return None
    found = re.fullmatch(r"(\d+)x(\d+)(:hevc)?", text)
    if not found:
        raise SystemExit("--picture as HEIGHTxFPS or HEIGHTxFPS:hevc (2160x60:hevc)")
    return int(found[1]), int(found[2]), bool(found[3])


def audit(
    dll: str | None,
    out_path: StrPath,
    visualizer: str = VISUALIZERS["sa"],
    stepped: int = 1,
    picture: Picture | None = None,
    kbps: int | None = None,
    vendor: str = "",
    extra: Iterable[str] | None = None,
) -> int:
    """One run of the state audit. 2 if it could not run."""
    sandbox = Sandbox("foc-audit")
    sandbox.set_extra(extra)
    if sandbox.missing():
        print("\n".join("MISSING " + need for need in sandbox.missing()))
        return 2
    out_path = Path(out_path)
    label = (
        "none" if dll is None else "with:" + hashlib.sha256(Path(dll).read_bytes()).hexdigest()[:12]
    )
    run = f"{datetime.datetime.now():%Y%m%d-%H%M%S}"
    sandbox.install(dll)
    try:
        sandbox.configure(
            visualizer, AUDIT_CAST, stepped=stepped, picture=picture, kbps=kbps, vendor=vendor
        )
        EVENTS.unlink(missing_ok=True)
        with (
            open(out_path, "a", encoding="utf-8", newline="\n") as out,
            open(out_path.with_suffix(".tsv"), "a", encoding="utf-8", newline="\n") as table,
        ):
            out.write(
                f"# {datetime.datetime.now():%Y-%m-%d %H:%M:%S} {label}"
                f" visualizer {visualizer} on demand {stepped}\n"
            )
            # The start: watched from before the player is launched until it has settled (a
            # thread of this process: winreads.startup waits for the player to appear).
            with concurrent.futures.ThreadPoolExecutor(max_workers=1) as watcher:
                watching = watcher.submit(winreads.startup, sandbox.like)
                sandbox.hold(AUDIT_SECONDS + 110)
                time.sleep(2)
                sandbox.tell("/hide")
                start = watching.result().split()
            if len(start) == 4:
                out.write(
                    f"{label} | 0 start | settled after {start[0]} s | processor {start[1]} s | "
                    f"page faults {start[2]} | modules {start[3]}\n"
                )
                for name, value in zip(
                    ("startup_s", "startup_cpu_s", "startup_page_faults", "startup_modules"),
                    start,
                    strict=True,
                ):
                    table.write(f"{label}\t{run}\t{State.START}\t{name}\t{float(value):.3f}\n")
            else:
                out.write(f"{label} | 0 start | not settled within a minute\n")
            time.sleep(8)
            sample(sandbox, label, run, State.NEVER_PLAYED, out, table)
            sandbox.play()
            time.sleep(8)
            sample(sandbox, label, run, State.PLAYING, out, table)
            facts_before = sandbox.facts()
            kinds_before = sandbox.kinds()
            # From here by the clock: so many seconds after the cast's start (a sample
            # takes about 15 s), the same with and without the component.
            started = time.time()

            def at(seconds: float) -> None:
                time.sleep(max(0.0, started + seconds - time.time()))

            if dll is not None:
                sandbox.cast()
                at(12)
                sample(sandbox, label, run, State.CASTING, out, table)
                at(AUDIT_CAST + 5)
                sample(sandbox, label, run, State.AFTER_5, out, table)
                at(AUDIT_CAST + 30)
                sample(sandbox, label, run, State.AFTER_30, out, table)
            at(AUDIT_CAST + 60)
            sample(
                sandbox,
                label,
                run,
                State.AFTER if dll is not None else State.AFTER_NONE,
                out,
                table,
            )
            facts_after = sandbox.facts()
            kinds_after = sandbox.kinds()
            out.write(f"{label} | made of, at the end, what it was not when it first played:\n")
            for module in sorted(
                set(line for line in facts_after if line.startswith("module")) - set(facts_before)
            ):
                out.write(f"    + {module}\n")
            threads_before = [line for line in facts_before if line.startswith("thread")]
            threads_after = [line for line in facts_after if line.startswith("thread")]
            out.write(f"    threads then and now: {len(threads_before)} -> {len(threads_after)}\n")
            for name in sorted(set(threads_before) | set(threads_after)):
                if threads_before.count(name) != threads_after.count(name):
                    out.write(
                        f"      {name}: {threads_before.count(name)}"
                        f" -> {threads_after.count(name)}\n"
                    )
            out.write(
                "    handles by kind, then -> now (those that changed):"
                f" {kinds_changed(kinds_before, kinds_after)}\n"
            )
            for line in stage_lines():
                out.write(f"    {line}\n")
    finally:
        sandbox.stop()
        sandbox.restore()
        TEST_STREAM.unlink(missing_ok=True)
    return 0


# ---- cast


def cast(arguments: argparse.Namespace) -> int:
    """One real cast to a device, audited. 2 if it could not run."""
    sandbox = Sandbox("foc-cast")
    sandbox.set_extra(getattr(arguments, "set", None))
    needs = sandbox.missing()
    if not Path(arguments.dll).is_file():
        needs.append(f"the component: {arguments.dll}")
    if not re.fullmatch(r"[0-9a-fA-F]{32}", arguments.device):
        needs.append("the device's id, 32 hex digits (cast_probe discover)")
    picture = picture_of(arguments.picture)
    # (seconds into the cast, a foobar2000 command; None: the cast's end)
    then: list[tuple[float, str | None]] = []
    for item in arguments.then or []:
        command, _, seconds = item.rpartition("@")
        then.append((float(seconds), command))
    total = arguments.seconds + 60 + 50
    if arguments.plan:
        return print_plan(
            "A real cast would run:",
            total,
            needs,
            [
                f"to the device {arguments.device}:"
                f" {'sound alone' if not picture else arguments.picture + ' picture'}, "
                f"{arguments.seconds} s, the stream {arguments.attenuate} dB down",
                "never played; casting; 5, 30 and 60 s after it stopped",
                *[f"at {seconds:.0f} s: {command}" for seconds, command in sorted(then)],
            ],
        )
    if needs:
        print("\n".join("MISSING " + need for need in needs))
        return 2
    out_path = Path(arguments.out)
    label = "cast:" + hashlib.sha256(Path(arguments.dll).read_bytes()).hexdigest()[:12]
    run = f"{datetime.datetime.now():%Y%m%d-%H%M%S}"
    sandbox.install(arguments.dll)
    try:
        sandbox.configure_cast(
            arguments.device,
            VISUALIZERS.get(arguments.visualizer, arguments.visualizer),
            picture,
            arguments.kbps,
            arguments.attenuate,
            arguments.vendor,
            getattr(arguments, "start_ms", None),
            getattr(arguments, "autoplay", False),
        )
        EVENTS.unlink(missing_ok=True)
        with (
            open(out_path, "a", encoding="utf-8", newline="\n") as out,
            open(out_path.with_suffix(".tsv"), "a", encoding="utf-8", newline="\n") as table,
        ):
            out.write(
                f"# {datetime.datetime.now():%Y-%m-%d %H:%M:%S} {label} device {arguments.device} "
                f"{arguments.picture or 'sound alone'} {arguments.seconds} s; power: {power()}\n"
            )
            sandbox.hold(total + 60)
            time.sleep(2)
            sandbox.tell("/hide")
            time.sleep(10)
            sample(sandbox, label, run, State.NEVER_PLAYED, out, table)
            kinds_before = sandbox.kinds()
            sandbox.play()
            started = time.time()

            def at(seconds: float) -> None:
                time.sleep(max(0.0, started + seconds - time.time()))

            sampled = arguments.quick
            for seconds, command in sorted(then) + [(float(arguments.seconds), None)]:
                if not sampled and seconds >= 30:
                    at(15)
                    sample(sandbox, label, run, State.CASTING, out, table)
                    sampled = True
                at(seconds)
                if command:
                    sandbox.tell(f'"/command:{command}"')
                    out.write(f"{label} | at {seconds:.0f} s: {command}\n")
            if not sampled:
                sample(sandbox, label, run, State.CASTING, out, table)
            time.sleep(1)
            sandbox.tell("/stop")
            stopped = time.time()
            time.sleep(2)
            for after in () if arguments.quick else (5, 30, 60):
                time.sleep(max(0.0, stopped + after - time.time()))
                sample(
                    sandbox,
                    label,
                    run,
                    f"{4 + (after > 5) + (after > 30)} stopped, {after} s after the cast",
                    out,
                    table,
                )
            out.write(
                "    handles by kind, before the cast -> 60 s after it:"
                f" {kinds_changed(kinds_before, sandbox.kinds())}\n"
            )
            try:
                for line in EVENTS.read_text(errors="replace").splitlines():
                    out.write(f"    {line}\n")
            except OSError:
                out.write("    (no events were written)\n")
    finally:
        sandbox.stop()
        sandbox.back_to_ordinary_output()
    return 0


# ---- soak: skips in a row

UMDH = (
    Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)"))
    / "Windows Kits"
    / "10"
    / "Debuggers"
    / "x64"
    / "umdh.exe"
)
MUSIC = {".flac", ".mp3", ".m4a", ".ogg", ".opus", ".wav", ".wv", ".ape", ".aac", ".aiff", ".dsf"}
HELD = [
    "private_mb",
    "working_mb",
    "handles",
    "threads",
    "gdi",
    "user",
    "card_mb",
    "card_shared_mb",
]


class Look(TypedDict):
    """The soak's last look at the sandbox: when, and winreads' counters (or None)."""

    at: float
    counters: list[str] | None


def all_taken(snapshots: list[Path | None]) -> TypeGuard[list[Path]]:
    """all(snapshots), told to the type checker: every heap snapshot was taken."""
    return all(snapshots)


def soak(arguments: argparse.Namespace) -> int:
    """Skips in a row on a real cast: what each leaves behind. 2 if it could not run."""
    global EVENTS  # the run's own TEMP (see below)
    sandbox = Sandbox("foc-soak")
    sandbox.set_extra(getattr(arguments, "set", None))
    needs = [need for need in sandbox.missing() if not need.startswith("FOC_TRACK")]
    if not Path(arguments.dll).is_file():
        needs.append(f"the component: {arguments.dll}")
    to_device = (
        arguments.device != "none"
    )  # "none": the sandbox's own output, silent (foobar2000 alone)
    if to_device and not re.fullmatch(r"[0-9a-fA-F]{32}", arguments.device):
        needs.append("the device's id, 32 hex digits (cast_probe discover), or none")
    music = Path(arguments.music)
    tracks = (
        sorted(path for path in music.rglob("*") if path.suffix.lower() in MUSIC)
        if music.is_dir()
        else []
    )
    if len(tracks) < 2:
        needs.append(f"a folder with music: {music}")
    picture = picture_of(arguments.picture)
    afters = sorted({int(item) for item in arguments.after.split(",") if item.strip()}) or [
        5,
        30,
        60,
    ]
    total = (arguments.skips + 1) * arguments.every + 60 + max(afters)
    if arguments.plan:
        return print_plan(
            "A soak of skips would run:",
            total,
            needs,
            [
                f"to the device {arguments.device}: {arguments.picture or 'sound alone'},"
                f" the stream {arguments.attenuate} dB down, {arguments.visualizer}",
                f"{arguments.skips} skips every {arguments.every} s"
                f" through {len(tracks)} tracks found in {music}",
                "after each: what the sandbox holds and our heap; then "
                + ", ".join(map(str, afters))
                + " s after the stop",
            ],
        )
    if needs:
        print("\n".join("MISSING " + need for need in needs))
        return 2
    out_path = Path(arguments.out)
    temp = out_path.parent / "soak-temp"
    temp.mkdir(parents=True, exist_ok=True)
    playlist = temp / "soak.m3u8"
    chosen = random.Random(arguments.seed).sample(  # nosec B311  # a sample of tracks, not security
        tracks, min(len(tracks), arguments.skips + 5)
    )
    playlist.write_text("#EXTM3U\n" + "".join(f"{path}\n" for path in chosen), encoding="utf-8")
    saved = {name: os.environ.get(name) for name in ("TEMP", "TMP")}
    saved_events = EVENTS
    os.environ["TEMP"] = os.environ["TMP"] = str(temp)  # (the sandbox inherits it)
    EVENTS = temp / "foo_out_chromecast-events.txt"
    label = "soak:" + hashlib.sha256(Path(arguments.dll).read_bytes()).hexdigest()[:12]
    sandbox.install(arguments.dll)
    if arguments.park:
        sandbox.install(None)  # (foobar2000 alone: our component away for the run)
    try:
        if to_device:
            sandbox.configure_cast(
                arguments.device,
                VISUALIZERS.get(arguments.visualizer, arguments.visualizer),
                picture,
                arguments.kbps,
                arguments.attenuate,
            )
        else:
            sandbox.configure(VISUALIZERS.get(arguments.visualizer, arguments.visualizer), 10)
        EVENTS.unlink(missing_ok=True)
        rows: list[list[str]] = []
        with open(out_path, "a", encoding="utf-8", newline="\n") as out:
            out.write(
                f"# {datetime.datetime.now():%Y-%m-%d %H:%M:%S} {label} device {arguments.device} "
                f"{arguments.picture or 'sound alone'};"
                f" {arguments.skips} skips every {arguments.every} s; "
                f"{len(chosen)} tracks from {music}; power: {power()}\n"
            )
            out.write(
                "skip\tseconds\t"
                + "\t".join(HELD)
                + "\tours_heap_mb\tours_blocks\tdrops\tfaults_s\tcpu_pct\tours_allocs_s\n"
            )
            last: Look = {"at": time.time(), "counters": None}

            def record(skip: int, began: float) -> None:
                held = sandbox.held().split()
                counters = winreads.procfacts_counters(sandbox.like).split()
                now = time.time()
                faults, cpu = "", ""
                if len(counters) == 3 and last["counters"] and counters[0] == last["counters"][0]:
                    took = max(now - last["at"], 1e-3)
                    faults = f"{(int(counters[1]) - int(last['counters'][1])) / took:.0f}"
                    cpu = f"{(float(counters[2]) - float(last['counters'][2])) / took * 100:.0f}"
                last["at"], last["counters"] = now, counters if len(counters) == 3 else None
                text = EVENTS.read_text(errors="replace") if EVENTS.is_file() else ""
                heaps = re.findall(r"our heap ([\d.]+) MB in (\d+) blocks", text)
                allocs = re.findall(r"our allocations (\d+) a second over the stream", text)
                drops = len(re.findall(r"Dropped with the stream", text))
                heap, blocks = heaps[-1] if heaps else ("", "")
                row = [
                    str(skip),
                    f"{now - began:.0f}",
                    *(held if len(held) == len(HELD) else ["?"] * len(HELD)),
                    heap,
                    blocks,
                    str(drops),
                    faults,
                    cpu,
                    allocs[-1] if allocs else "",
                ]
                out.write("\t".join(row) + "\n")
                out.flush()
                rows.append(row)

            sandbox.hold(total + 60)
            time.sleep(2)
            sandbox.tell("/hide")
            time.sleep(10)
            # Heap snapshots: after these skips; 0 - before the first track; "stop" - after the
            # last look after the stop (what stays).
            wanted = {item.strip() for item in (arguments.umdh or "").split(",") if item.strip()}
            snaps = sorted(int(item) for item in wanted if item.isdigit())
            taken: list[Path | None] = []
            if 0 in snaps:
                taken.append(
                    umdh_snapshot(sandbox, out_path.parent / "umdh-before.txt", arguments.dll)
                )
                out.write(f"# umdh before the first track: {taken[-1]}\n")
            began = time.time()
            record(0, began)
            sandbox.tell(f'"{playlist}"')
            for skip in range(1, arguments.skips + 1):
                time.sleep(max(0.0, began + (skip * arguments.every) - time.time()))
                if not arguments.no_next:
                    sandbox.tell('"/command:Next"')
                time.sleep(arguments.settle)
                record(skip, began)
                if skip in snaps:
                    taken.append(
                        umdh_snapshot(
                            sandbox, out_path.parent / f"umdh-skip{skip}.txt", arguments.dll
                        )
                    )
                    out.write(f"# umdh after skip {skip}: {taken[-1]}\n")
            if "stop" not in wanted and len(taken) >= 2 and all_taken(taken):
                diff = out_path.parent / f"umdh-skip{snaps[0]}-to-{snaps[-1]}.txt"
                umdh_compare(taken[0], taken[-1], diff, arguments.dll)
                out.write(f"# umdh difference: {diff}\n")
            sandbox.tell("/stop")
            stopped = time.time()
            for after in afters:
                time.sleep(max(0.0, stopped + after - time.time()))
                held = sandbox.held()
                out.write(f"# {after} s after the stop: {held}\n")
                out.flush()
            if "stop" in wanted:
                taken.append(
                    umdh_snapshot(sandbox, out_path.parent / "umdh-after-stop.txt", arguments.dll)
                )
                out.write(f"# umdh {afters[-1]} s after the stop: {taken[-1]}\n")
                if len(taken) >= 2 and all_taken(taken):
                    diff = out_path.parent / "umdh-first-to-after-stop.txt"
                    umdh_compare(taken[0], taken[-1], diff, arguments.dll)
                    out.write(f"# umdh difference: {diff}\n")
            steady = [row for row in rows[1:] if row[2] != "?"][3:]
            out.write("# growth per skip after the first three (least squares):")
            for index, name in enumerate([*HELD, "ours_heap_mb", "ours_blocks"]):
                values = [
                    float(row[2 + index]) for row in steady if row[2 + index] not in ("", "?")
                ]
                out.write(f"  {name} {leak_summary.slope(values):+.3f}")
            out.write("\n")
            for line in text_lines(EVENTS):
                if (
                    "Dropped with the stream" in line
                    or "our heap" in line
                    or "its sound kept" in line
                ):
                    out.write(f"    {line}\n")
    finally:
        sandbox.stop()
        sandbox.restore()
        sandbox.back_to_ordinary_output()
        for name, value in saved.items():
            if value is None:
                os.environ.pop(name, None)
            else:
                os.environ[name] = value
        EVENTS = saved_events
    return 0


def umdh_environment(dll: StrPath) -> dict[str, str]:
    """UMDH's symbols: our PDB beside the DLL, and Microsoft's from a local store of them if one is
    named (FOC_MS_SYMBOLS: fetched for Microsoft's modules only - no server is asked from here)."""
    environment = dict(os.environ)
    store = os.environ.get("FOC_MS_SYMBOLS")
    environment["_NT_SYMBOL_PATH"] = str(Path(dll).resolve().parent) + (
        f";srv*{store}" if store else ""
    )
    return environment


def umdh_snapshot(sandbox: Sandbox, path: Path, dll: StrPath) -> Path | None:
    """The sandbox's heap allocations by call stack (it must collect them: dev-setup.cmd).
    The path, or None."""
    facts = winreads.procfacts_counters(sandbox.like).split()
    if len(facts) != 3:
        return None
    done = subprocess.run(  # nosec B603  # UMDH by its full path, an argument list, no shell
        [str(UMDH), f"-p:{facts[0]}", f"-f:{path}"],
        capture_output=True,
        text=True,
        env=umdh_environment(dll),
        check=False,
    )
    return path if done.returncode == 0 and path.is_file() else None


def umdh_compare(before: Path, after: Path, path: Path, dll: StrPath) -> None:
    """What grew between two snapshots, by call stack, largest first (UMDH's own comparison)."""
    with open(path, "w", encoding="utf-8") as out:
        subprocess.run(  # nosec B603  # UMDH by its full path, an argument list, no shell
            [str(UMDH), "-d", str(before), str(after)],
            stdout=out,
            stderr=subprocess.STDOUT,
            text=True,
            env=umdh_environment(dll),
            check=False,
        )


def text_lines(path: Path) -> list[str]:
    try:
        return path.read_text(errors="replace").splitlines()
    except OSError:
        return []


# ---- starts, seeks


def cast_arguments(
    arguments: argparse.Namespace, out: StrPath, **more: object
) -> argparse.Namespace:
    """The arguments of one cast within a series."""
    values: dict[str, object] = {
        "dll": arguments.dll,
        "out": str(out),
        "device": arguments.device,
        "seconds": 10,
        "picture": arguments.picture,
        "kbps": arguments.kbps,
        "visualizer": arguments.visualizer,
        "attenuate": arguments.attenuate,
        "then": None,
        "plan": False,
        "vendor": "",
        "quick": True,
        "start_ms": getattr(arguments, "start_ms", None),
        "autoplay": getattr(arguments, "autoplay", False),
        "set": getattr(arguments, "set", None),
    }
    values.update(more)
    return argparse.Namespace(**values)


NOTE = re.compile(r"start \+(\d+) ms: (.*)$")
FRAGMENT = re.compile(
    r"fragment \d+: sound to ([\d.]+) s \((\d+) bytes\),"
    r" picture \+\d+ frames to ([\d.]+) s \((\d+) bytes"
)
SENT = re.compile(r"sent (\d+) bytes in")


def delivered_at(notes: Iterable[tuple[int, str]], when: int) -> tuple[float, int]:
    """What the device had been handed by `when` ms after the LOAD: (seconds of sound and
    picture both, bytes) - the fragments whose bytes the sends finished by then cover."""
    fragments: list[tuple[int, float]] = []  # (bytes up to and with it, seconds of both up to it)
    total = 0
    sent = 0
    for at, text in notes:
        found = FRAGMENT.search(text)
        if found:
            total += int(found[2]) + int(found[4])
            fragments.append((total, min(float(found[1]), float(found[3]))))
        found = SENT.search(text)
        if found and at <= when:
            sent += int(found[1])
    seconds = 0.0
    for upto, both in fragments:
        if upto <= sent * 1.03:  # (a fragment's own headers are not in its notes)
            seconds = both
    return seconds, sent


def set_keyframe(sandbox: Sandbox, seconds: int) -> None:
    """The picture's keyframe interval in the sandbox's profile."""
    config = sqlite3.connect(sandbox.home / "profile" / "config.sqlite")
    with config:
        config.execute(
            "insert or replace into configInts(name,value) values(?,?)",
            ("foo_out_chromecast.picture_keyframe_seconds", seconds),
        )
    config.close()


def starts(arguments: argparse.Namespace) -> int:
    if not arguments.keyframe_s:
        return starts_in_a_row(arguments)
    sandbox = Sandbox("foc-cast")
    needs = sandbox.missing()
    if needs:
        print("\n".join("MISSING " + need for need in needs))
        return 2
    # --keyframe-s: set for the run, and back to 2 however it ends (a cast failing partway too).
    set_keyframe(sandbox, arguments.keyframe_s)
    try:
        return starts_in_a_row(arguments)
    finally:
        set_keyframe(sandbox, 2)


def starts_in_a_row(arguments: argparse.Namespace) -> int:
    out_path = Path(arguments.out)
    playing: list[int] = []
    stalled = 0
    for number in range(1, arguments.count + 1):
        one = Path(tempfile.mkdtemp()) / "start.txt"
        if cast(cast_arguments(arguments, one)) != 0:
            return 2
        text = one.read_text(encoding="utf-8", errors="replace")
        shutil.rmtree(one.parent, ignore_errors=True)
        start = re.search(r"Start: .*playing (\d+) ms", text)
        stalls = len(re.findall(r"Device stalled", text))
        stalled += 1 if stalls else 0
        if start:
            playing.append(int(start[1]))
        # Every start's notes (a stall's account holds them all; else those up to "playing").
        blocks = text.split("Device stalled")
        source = blocks[-1] if stalls else text
        notes = [
            (int(found[1]), found[2])
            for found in (NOTE.search(line) for line in source.splitlines())
            if found
        ]
        states = [(at, said) for at, said in notes if said.startswith("device: ")]
        ready = next((at for at, said in states if "PAUSED" in said), 0)
        began = next(
            (at for at, said in states if "PLAYING" in said), int(start[1]) if start else 0
        )
        seconds, sent = delivered_at(notes, began)
        again = re.search(r"stalled for (\d+) ms", text)
        line = (
            f"start {number}: playing after {start[1] if start else '-'} ms, "
            f"{'STALLED' + (' for ' + again[1] + ' ms' if again else '') if stalls else 'no stall'}"
            f"; ready (paused) at {ready} ms; handed over by then: {seconds:.2f} s of both,"
            f" {sent / 1e6:.2f} MB"
            f"; {power()}"
        )
        print(line, flush=True)
        with open(out_path, "a", encoding="utf-8", newline="\n") as out:
            out.write(line + "\n")
            out.write(
                f"fit\t{arguments.picture or 'sound'}\t{arguments.kbps}"
                f"\t{arguments.keyframe_s or 2}\t{arguments.start_ms or 2000}\t{ready}\t{began}"
                f"\t{seconds:.2f}\t{sent}\t{1 if stalls else 0}\n"
            )
            out.write("".join(f"    +{at} ms: {said}\n" for at, said in notes))
    median = sorted(playing)[len(playing) // 2] if playing else 0
    verdict = (
        f"{arguments.count} starts ({arguments.picture or 'sound alone'}"
        f"{', start-ms ' + str(arguments.start_ms) if arguments.start_ms else ''}):"
        f" {stalled} stalled; "
        f"playing after {min(playing, default=0)}-{max(playing, default=0)} ms, median {median}"
    )
    bad = (
        stalled > arguments.most_stalls
        or median > arguments.most_playing_ms
        or len(playing) < arguments.count
    )
    print(verdict + (" - REGRESSION" if bad else ""))
    with open(out_path, "a", encoding="utf-8", newline="\n") as out:
        out.write(
            f"# {datetime.datetime.now():%Y-%m-%d %H:%M:%S} {verdict}"
            f"{' - REGRESSION' if bad else ''}\n"
        )
    return 1 if bad else 0


class StartRow(TypedDict):
    """A start "starts" kept (its "fit" line)."""

    picture: str
    kbps: int
    key: int
    start_ms: int
    ready: int
    began: int
    seconds: float
    bytes: int
    stalled: bool


def fit(path: StrPath) -> int:
    """What made a start stall: the starts kept by "starts", by setting, and all of them by
    what had been handed over when the device began to play."""
    rows: list[StartRow] = []
    with open(path, encoding="utf-8") as kept:
        for line in kept:
            parts = line.rstrip("\n").split("\t")
            if parts[0] == "fit" and len(parts) == 10:
                rows.append(
                    {
                        "picture": parts[1],
                        "kbps": int(parts[2]),
                        "key": int(parts[3]),
                        "start_ms": int(parts[4]),
                        "ready": int(parts[5]),
                        "began": int(parts[6]),
                        "seconds": float(parts[7]),
                        "bytes": int(parts[8]),
                        "stalled": parts[9] == "1",
                    }
                )
    if not rows:
        print("no starts in it")
        return 2

    def median(values: Sequence[float]) -> float:
        return sorted(values)[len(values) // 2] if values else 0

    print(
        f"{'format':<14} {'kbit/s':>6} {'key s':>5} {'wait ms':>7}"
        " | starts stalled | ready ms | playing ms | "
        f"handed over at play: s (least-most), MB"
    )
    groups: dict[tuple[str, int, int, int], list[StartRow]] = {}
    for row in rows:
        groups.setdefault((row["picture"], row["kbps"], row["key"], row["start_ms"]), []).append(
            row
        )
    for (picture, kbps, key_s, start_ms), group in groups.items():
        seconds = [row["seconds"] for row in group]
        print(
            f"{picture:<14} {kbps:>6} {key_s:>5} {start_ms:>7} | {len(group):>6}"
            f" {sum(row['stalled'] for row in group):>7} | "
            f"{median([row['ready'] for row in group]):>8}"
            f" | {median([row['began'] for row in group]):>10} | "
            f"{median(seconds):.2f} ({min(seconds):.2f}-{max(seconds):.2f}), "
            f"{median([row['bytes'] for row in group]) / 1e6:.2f}"
        )
    print(
        "\nall starts with a picture, by what had been handed over when the device began to play:"
    )
    pictured = [row for row in rows if row["picture"] != "sound"]
    key: Literal["seconds", "bytes"]
    for name, key, unit, edges in (
        ("seconds of both", "seconds", 1.0, [0, 1.0, 1.5, 1.8, 2.0, 2.2, 2.5, 3.0, math.inf]),
        ("megabytes", "bytes", 1e6, [0, 1.0e6, 1.5e6, 2.0e6, 2.5e6, 3.0e6, 4.0e6, math.inf]),
    ):
        print(f"  {name}:")
        # (Not strict: each edge with the next, so the second is one shorter.)
        for low, high in zip(edges, edges[1:], strict=False):
            inside = [row for row in pictured if low <= row[key] < high]
            if inside:
                # (The top bin is open: "3.0+", "4.0+".)
                shown = f"{low / unit:.1f}" + ("+" if high == math.inf else f"-{high / unit:.1f}")
                print(
                    f"    {shown:<12} {len(inside):>3} starts,"
                    f" {sum(row['stalled'] for row in inside):>2} stalled"
                )
    return 0


def seeks(arguments: argparse.Namespace) -> int:
    one = Path(tempfile.mkdtemp()) / "seeks.txt"
    # Two seeks soon after the start (the second soon after the first), one after a minute's
    # steady playing.
    done = cast(
        cast_arguments(
            arguments,
            one,
            seconds=110,
            then=["Ahead by 30 seconds@10", "Ahead by 30 seconds@20", "Ahead by 30 seconds@85"],
        )
    )
    if done != 0:
        return 2
    text = one.read_text(encoding="utf-8", errors="replace")
    shutil.rmtree(one.parent, ignore_errors=True)
    dropped = [float(value) for value in re.findall(r"Dropped with the stream: ([\d.]+) s", text)]
    again = [int(value) for value in re.findall(r"Start: .*playing (\d+) ms", text)]
    lines = [
        line.strip()
        for line in text.splitlines()
        if re.search(r"Dropped with|Start:|stalled|Buffer on the device| at \d+ s: ", line)
    ]
    early = dropped[:2]
    late = dropped[2:3]
    bad = len(dropped) < 3 or any(value > arguments.most_early_s for value in early)
    verdict = (
        f"seeks: dropped {', '.join(f'{value:.1f}' for value in early)} s at the two early ones "
        f"(allowed {arguments.most_early_s}),"
        f" {', '.join(f'{value:.1f}' for value in late) or '-'} s after a minute; "
        f"playing again after {', '.join(str(value) for value in again[1:]) or '-'} ms"
    )
    print("\n".join(lines))
    print(verdict + (" - REGRESSION" if bad else ""))
    with open(arguments.out, "a", encoding="utf-8", newline="\n") as out:
        out.write(
            "\n".join(lines)
            + (
                f"\n# {datetime.datetime.now():%Y-%m-%d %H:%M:%S} {verdict}"
                f"{' - REGRESSION' if bad else ''}\n"
            )
        )
    return 1 if bad else 0


RECORD = re.compile(r"^\s*(\d+)  (.*)$")


def restart(arguments: argparse.Namespace) -> int:
    """A stop and a start again with the device's session kept: the second start must find
    the receiver there (its LOAD right after the output opened), and the session must
    close by itself when its wait is over."""
    one = Path(tempfile.mkdtemp()) / "restart.txt"
    wait_ms = arguments.wait_s * 1000
    more = [f"delay.session_after_output_ms={wait_ms}"] + (arguments.set or [])
    done = cast(
        cast_arguments(
            arguments,
            one,
            seconds=50,
            quick=False,
            set=more,
            then=["Stop@25", f"Play@{25 + arguments.gap_s}"],
        )
    )
    if done != 0:
        return 2
    text = one.read_text(encoding="utf-8", errors="replace")
    shutil.rmtree(one.parent, ignore_errors=True)
    record = [
        (int(found[1]), found[2])
        for found in (RECORD.match(line) for line in text.splitlines())
        if found
    ]
    opened = [at for at, said in record if "Stream server: none -> in use" in said]
    loads = [at for at, said in record if "Device session: LOAD sent" in said]
    playing = [at for at, said in record if said.startswith("Start: ")]
    taken = [at for at, said in record if "Device session: kept -> in use" in said]
    kept = [at for at, said in record if "Device session: in use -> kept" in said]
    over = [
        at
        for at, said in record
        if "Device session: kept -> none" in said and "its wait is over" in said
    ]

    def after(times: list[int], start: int) -> int | None:
        return next((at - start for at in times if at >= start), None)

    first = (after(loads, opened[0]), after(playing, opened[0])) if opened else (None, None)
    second = (
        (after(loads, opened[1]), after(playing, opened[1])) if len(opened) > 1 else (None, None)
    )
    waited = over[-1] - kept[-1] if over and kept else None
    stalls = len(re.findall(r"Device stalled", text))
    lines = [
        line.strip()
        for line in text.splitlines()
        if re.search(r"Device session|Stream server|Start:|stalled|TV: | at \d+ s: ", line)
    ]
    bad = (
        not taken
        or second[0] is None
        or second[0] > arguments.most_load_ms
        or second[1] is None
        or waited is None
        or abs(waited - wait_ms) > 2000
    )

    def show(value: int | None) -> str:
        return "-" if value is None else str(value)

    verdict = (
        f"restart (session kept {arguments.wait_s} s, a start {arguments.gap_s} s after the stop): "
        f"the first start's LOAD {show(first[0])} ms after its output opened,"
        f" playing {show(first[1])} ms after; "
        f"the second's LOAD {show(second[0])} ms (allowed {arguments.most_load_ms}),"
        f" playing {show(second[1])} ms; "
        f"{'taken back' if taken else 'NOT taken back'}; {stalls} stalled; "
        f"closed by itself {show(waited)} ms after the last stop"
    )
    print("\n".join(lines))
    print(verdict + (" - REGRESSION" if bad else ""))
    with open(arguments.out, "a", encoding="utf-8", newline="\n") as out:
        out.write(
            "\n".join(lines)
            + (
                f"\n# {datetime.datetime.now():%Y-%m-%d %H:%M:%S} {verdict}"
                f"{' - REGRESSION' if bad else ''}\n"
            )
        )
    return 1 if bad else 0


# ---- gate


def gate_dry_run() -> int:
    """The verdict's whole way without the player: the same must pass, the worse must fail."""
    sample_table = HERE / "fixtures" / "perf-gate-sample.tsv"
    work = Path(tempfile.mkdtemp())
    try:
        perf_gate.verdict(sample_table, write=work / "same.tsv", quiet=True)
        print("== the sample against a baseline of itself (must pass) ==")
        same = perf_gate.verdict(sample_table, baseline=work / "same.tsv", tail=22)
        # The same table, worse: 60 handles more after a cast, and a thread of ours awake when idle.
        with (
            open(sample_table, encoding="utf-8") as table,
            open(work / "worse.tsv", "w", encoding="utf-8", newline="\n") as out,
        ):
            for line in table:
                label, run, state, metric, value = line.rstrip("\n").split("\t")
                if label.startswith("with") and state.startswith("6 ") and metric == "handles":
                    value = f"{float(value) + 60:.3f}"
                if (
                    label.startswith("with")
                    and state.startswith("1 ")
                    and metric == "ours_switches_s"
                ):
                    value = f"{float(value) + 20:.3f}"
                out.write("\t".join((label, run, state, metric, value)) + "\n")
        print("\n== the sample made worse against that baseline (must fail, naming both) ==")
        worse = perf_gate.verdict(
            work / "worse.tsv", baseline=work / "same.tsv", only_regressions=True
        )
    finally:
        shutil.rmtree(work, ignore_errors=True)
    if same == 0 and worse == 1:
        print("\ndry run: ok (passes what is the same, catches what is worse)")
        return 0
    print(
        f"\ndry run: FAILED (the same: exit {same}, expected 0;"
        f" the worse: exit {worse}, expected 1)"
    )
    return 3


def gate(arguments: argparse.Namespace) -> int:
    if arguments.dry_run:
        return gate_dry_run()
    needs = Sandbox("foc-audit").missing()
    if not Path(arguments.dll).is_file():
        needs.append(f"the component: {arguments.dll}")
    if arguments.baseline and not Path(arguments.baseline).is_file():
        needs.append(f"the baseline: {arguments.baseline}")
    if arguments.plan:
        return print_plan(
            "The performance gate would run:",
            arguments.rounds * 2 * AUDIT_SECONDS + 5,
            needs,
            [
                f"the state audit {arguments.rounds} times without the component"
                f" and {arguments.rounds} times with it, in turns",
                "  each: the start; never played; playing; (with it) casting, 5 s and 30 s after;"
                f" 60 s after - about {AUDIT_SECONDS} s",
                f"then the verdict against: {arguments.baseline or 'no baseline (figures only)'}",
                f"results in: {arguments.folder}",
            ],
        )
    if needs:
        print("\n".join("MISSING " + need for need in needs))
        return 2
    folder = Path(arguments.folder)
    folder.mkdir(parents=True, exist_ok=True)
    out = folder / f"perf-gate-{datetime.datetime.now():%Y%m%d-%H%M%S}.txt"
    for _ in range(arguments.rounds):
        for dll in (None, arguments.dll):
            if audit(dll, out) != 0:
                return 2
    return perf_gate.verdict(out.with_suffix(".tsv"), baseline=arguments.baseline, also=out)


# ---- matrix

# name: visualizer, on demand, zero copy, GDI canvas in memory, OpenGL by pixel buffers,
# OpenGL direct
CELLS = {
    **{
        f"{name}-demand": (name, 1, 1, 0, 0, 0)
        for name in ("projectm", "sa", "spectrogram", "peak", "scope", "spectrum")
    },
    **{
        f"{name}-live": (name, 0, 1, 0, 0, 0)
        for name in ("projectm", "sa", "spectrogram", "peak", "scope", "spectrum")
    },
    "projectm-demand-pixelbuffers": ("projectm", 1, 1, 0, 1, 0),
    "sa-demand-memory": ("sa", 1, 0, 0, 0, 0),
    "spectrogram-demand-canvasmemory": ("spectrogram", 1, 1, 1, 0, 0),
    "projectm-demand-memory": ("projectm", 1, 0, 0, 0, 0),
    "peak-demand-memory": ("peak", 1, 0, 0, 0, 0),
    "osc2d-demand": ("osc2d", 1, 1, 0, 0, 0),
}


def casts_ended() -> int:
    try:
        return len(
            re.findall(
                r"Picture test: (\d+ KB written|nothing was playing)",
                EVENTS.read_text(errors="replace"),
            )
        )
    except OSError:
        return 0


def matrix(arguments: argparse.Namespace) -> int:
    results = Path(arguments.results)
    stages = results.with_name(results.stem + "-stages.txt")
    deadline = when(arguments.deadline)
    done: set[str] = (
        set(re.findall(r"^# done (\S+)$", results.read_text(encoding="utf-8"), re.M))
        if results.is_file()
        else set()
    )
    cells = [name for name in CELLS if name not in done and re.search(arguments.cells, name)]
    cell_seconds = arguments.casts * MATRIX_CYCLE + 40
    sandbox = Sandbox("foc-leak")
    needs = sandbox.missing()
    if not Path(arguments.dll).is_file():
        needs.append(f"the component: {arguments.dll}")
    if arguments.plan:
        fit = int(max(0.0, (deadline - datetime.datetime.now()).total_seconds()) // cell_seconds)
        return print_plan(
            "The leak matrix would run:",
            min(len(cells), fit) * cell_seconds,
            needs,
            [
                f"{len(cells)} cells of {arguments.casts} casts ({cell_seconds} s a cell):"
                f" {', '.join(cells) or 'none left'}",
                f"already done in {results.name}: {len(done)}",
                f"before the deadline ({deadline:%H:%M}) fit: {min(len(cells), fit)} of them"
                + ("" if fit >= len(cells) else " - the rest would be left for a later run"),
            ],
        )
    if needs:
        print("\n".join("MISSING " + need for need in needs))
        return 2
    shutil.copyfile(arguments.dll, sandbox.ours)
    with (
        open(results, "a", encoding="utf-8", newline="\n") as out,
        open(stages, "a", encoding="utf-8", newline="\n") as staged,
    ):
        if results.stat().st_size == 0:
            out.write(
                "# cell\trun\tcast\tprivate_mb\tworking_mb\thandles\tthreads\tgdi\tuser"
                "\tcard_mb\tcard_shared_mb\n"
            )
        out.write(
            f"# started {datetime.datetime.now():%Y-%m-%d %H:%M:%S} dll "
            f"{hashlib.sha256(Path(arguments.dll).read_bytes()).hexdigest()[:16]}"
            f" casts {arguments.casts} "
            f"deadline {deadline:%H:%M}\n"
        )
        for name in cells:
            if datetime.datetime.now() + datetime.timedelta(seconds=cell_seconds) > deadline:
                out.write(f"# not started {name}: it could not finish by the deadline\n")
                continue
            visualizer, stepped, zero_copy, canvas, pixel_buffers, direct = CELLS[name]
            sandbox.configure(
                VISUALIZERS[visualizer],
                MATRIX_CAST,
                stepped,
                zero_copy,
                canvas,
                pixel_buffers,
                direct,
                picture=picture_of(arguments.picture),
                kbps=arguments.kbps,
            )
            shutil.rmtree(sandbox.home / "profile" / "crash reports", ignore_errors=True)
            EVENTS.unlink(missing_ok=True)
            run = f"{datetime.datetime.now():%H%M%S}"
            sandbox.hold(arguments.casts * (MATRIX_CYCLE + 6) + 40)
            time.sleep(1)
            sandbox.play()
            time.sleep(8)
            out.write(f"{name}\t{run}\t0\t" + "\t".join(sandbox.held().split()) + "\n")
            ended = "done"
            first: dict[str, int] = {}
            for cast in range(1, arguments.casts + 1):
                if (
                    datetime.datetime.now() + datetime.timedelta(seconds=MATRIX_CYCLE + 20)
                    > deadline
                ):
                    ended = f"stopped at the deadline: {name} after {cast - 1} casts"
                    break
                sandbox.cast()
                time.sleep(MATRIX_CAST)
                waited = time.time()
                while casts_ended() < cast and time.time() - waited < 45:
                    time.sleep(0.5)
                if casts_ended() < cast:
                    out.write(f"# late {name}: cast {cast} had not ended 45 s after its time\n")
                time.sleep(MATRIX_SETTLE)
                held = sandbox.held()
                if held == "gone":
                    ended = f"died {name} in cast {cast}"
                    break
                out.write(f"{name}\t{run}\t{cast}\t" + "\t".join(held.split()) + "\n")
                out.flush()
                if cast == 1:
                    first = sandbox.kinds()  # (what a first cast loads once is then in)
            # What each part took to set up and to let go of, cast by cast; and the
            # handles by kind, after the first cast and after the last.
            for line in stage_lines():
                staged.write(f"{name}\t{line}\n")
            staged.write(
                f"{name}\thandles by kind, after cast 1 -> after cast {arguments.casts}: "
                f"{kinds_changed(first, sandbox.kinds())}\n"
            )
            staged.flush()
            sandbox.stop()
            crashes = sorted((sandbox.home / "profile" / "crash reports").glob("*.txt"))
            if crashes:
                head = " ".join(crashes[0].read_text(errors="replace").splitlines()[:3])[:200]
                out.write(f"# crash {name}: {head}\n")
            out.write(f"# {ended if ended != 'done' else 'done ' + name}\n")
            out.flush()
        out.write(f"# finished {datetime.datetime.now():%Y-%m-%d %H:%M:%S}\n")
    sandbox.configure(VISUALIZERS["sa"], 30)
    TEST_STREAM.unlink(missing_ok=True)
    leak_summary.summary(results)
    return 0


# ---- threads


def threads(arguments: argparse.Namespace) -> int:
    target: str = arguments.process
    if not target.isdigit():
        sandbox = os.environ.get("FOC_SANDBOX")
        name = Path(sandbox).name if sandbox else "fb2k-helper"
        found = winreads.matching(f"*{name}*", outside=target != "sandbox")
        if not found:
            print(f"no foobar2000 found ({target})")
            return 2
        target = str(found[0].pid)
    readout = thread_readout.readout(int(target), seconds=arguments.seconds, top=2000)
    print(by_component.table(by_component.read(readout.splitlines()), arguments.each))
    return 0


# ---- routes


class RouteCell(TypedDict):
    """A route cell's conditions (ROUTE_BASE with the cell's changes)."""

    vis: str
    height: int
    rate: int
    hevc: int
    software: int
    zero_copy: int
    layout: int
    canvas_in_memory: int
    gl_readback: int
    picture: bool
    vendor: str


class RouteChanges(TypedDict, total=False):
    """What a route cell changes from ROUTE_BASE (the fields of RouteCell, any of them)."""

    vis: str
    height: int
    rate: int
    hevc: int
    software: int
    zero_copy: int
    layout: int
    canvas_in_memory: int
    gl_readback: int
    picture: bool
    vendor: str


class RouteRow(TypedDict, total=False):
    """What a route cell measured: a results line (ROUTE_COLUMNS), as far as it got."""

    cell: str
    run: str
    power: str
    encoder: str
    route: str
    total_mcs: float
    ours_mcs: float
    vis_mcs: float
    picture_mcs: float
    feed_mcs: float
    packaging_mcs: float
    mf_mcs: float
    driver_mcs: float
    graphics_mcs: float
    other_mcs: float
    switches: float
    in_step: int
    most: int
    take_us: str
    compose_us: str
    convert_us: str
    encode_us: str
    give_us: str
    failed: str


ROUTE_BASE: RouteCell = {
    "vis": "spectrogram",
    "height": 1080,
    "rate": 60,
    "hevc": 0,
    "software": 0,
    "zero_copy": 1,
    "layout": 1,
    "canvas_in_memory": 0,
    "gl_readback": 0,
    "picture": True,
    "vendor": "",
}
ROUTE_CELLS: list[tuple[str, RouteChanges]] = [
    ("sound", {"picture": False}),
    ("base", {}),
    ("h264-720", {"height": 720}),
    ("h264-1440", {"height": 1440}),
    ("h264-2160", {"height": 2160}),
    ("hevc-720", {"hevc": 1, "height": 720}),
    ("hevc-1080", {"hevc": 1}),
    ("hevc-1440", {"hevc": 1, "height": 1440}),
    ("hevc-2160", {"hevc": 1, "height": 2160}),
    ("software-720", {"software": 1, "height": 720}),
    ("software-1080", {"software": 1}),
    ("software-1440", {"software": 1, "height": 1440}),
    ("software-2160", {"software": 1, "height": 2160}),
    ("memory-1080", {"zero_copy": 0}),
    ("memory-2160", {"zero_copy": 0, "height": 2160}),
    ("no-layout", {"layout": 0}),
    ("canvas-memory", {"canvas_in_memory": 1}),
    ("projectm", {"vis": "projectm"}),
    ("projectm-readback", {"vis": "projectm", "gl_readback": 1}),
    ("projectm-software", {"vis": "projectm", "software": 1}),
    # The encoder of one vendor first: on a laptop whose sandbox runs on the discrete card
    # (--prefix), Intel's is the other card's - the cross-card routes.
    ("base-intel", {"vendor": "VEN_8086"}),
    ("projectm-intel", {"vis": "projectm", "vendor": "VEN_8086"}),
    ("h264-2160-intel", {"height": 2160, "vendor": "VEN_8086"}),
    ("base-again", {}),
]
ROUTE_COLUMNS = [
    "cell",
    "run",
    "power",
    "encoder",
    "route",
    "total_mcs",
    "ours_mcs",
    "vis_mcs",
    "picture_mcs",
    "feed_mcs",
    "packaging_mcs",
    "mf_mcs",
    "driver_mcs",
    "graphics_mcs",
    "other_mcs",
    "switches",
    "in_step",
    "most",
    "take_us",
    "compose_us",
    "convert_us",
    "encode_us",
    "give_us",
    "failed",
]
TIMINGS = Path(os.environ.get("TEMP", tempfile.gettempdir())) / "foo_out_chromecast-timings.csv"
SECONDS = Path(os.environ.get("TEMP", tempfile.gettempdir())) / "foo_out_chromecast-seconds.csv"


def route_cell(
    sandbox: Sandbox,
    name: str,
    changes: RouteChanges,
    seconds: int,
    run: str,
    events_folder: Path,
) -> RouteRow:
    """One cell: its conditions set, the picture test run, a look at the threads in its middle."""
    cell: RouteCell = {**ROUTE_BASE, **changes}
    sandbox.extra = {}
    sandbox.set_extra(
        [f"video.encoder_software={cell['software']}", f"picture_layout={cell['layout']}"]
    )
    sandbox.configure(
        VISUALIZERS[cell["vis"]],
        seconds,
        stepped=1,
        zero_copy=cell["zero_copy"],
        canvas_in_memory=cell["canvas_in_memory"],
        gl_readback=cell["gl_readback"],
        picture=(cell["height"], cell["rate"], cell["hevc"] == 1),
        vendor=cell["vendor"],
    )
    for stale in (EVENTS, TIMINGS, SECONDS, TEST_STREAM):
        stale.unlink(missing_ok=True)
    reports = sandbox.home / "profile" / "crash reports"
    reports_before = set(reports.glob("failure_*.txt")) if reports.is_dir() else set()
    row: RouteRow = {"cell": name, "run": run, "power": power()}
    sandbox.hold(seconds + 60)
    time.sleep(1)
    sandbox.play()
    time.sleep(6)
    started = time.time()
    if cell["picture"]:
        sandbox.cast()
    time.sleep(12)
    record = winreads.find(sandbox.like)
    pid = str(record.pid) if record else ""
    threads_seen = (
        by_component.read(thread_readout.readout(int(pid), seconds=10, top=2000).splitlines())
        if pid.isdigit()
        else []
    )
    owners = by_component.sums(threads_seen)
    # Ours by thread: the visualizer's copy (it draws, and its picture is taken), the picture
    # thread (composing, converting), the encoder feed, the test's packaging.
    column: Literal["vis_mcs", "picture_mcs", "feed_mcs", "packaging_mcs"]
    for column, words in (
        ("vis_mcs", "visualizer copy"),
        ("picture_mcs", ": picture"),
        ("feed_mcs", "encoder feed"),
        ("packaging_mcs", "packaging"),
    ):
        row[column] = sum(
            thread["cycles"]
            for thread in threads_seen
            if thread["name"].startswith("foo_out_chromecast") and thread["name"].endswith(words)
        )
    row["total_mcs"] = sum(owner["cycles"] for owner in owners.values())
    row["ours_mcs"] = sum(
        owner["cycles"] for key, owner in owners.items() if key == "foo_out_chromecast"
    )
    copy = sum(
        owner["cycles"] for key, owner in owners.items() if key.startswith("foo_out_chromecast (")
    )

    def cycles_of(owner: str) -> float:
        return owners[owner]["cycles"] if owner in owners else 0.0

    row["mf_mcs"] = cycles_of("(Media Foundation)")
    row["driver_mcs"] = cycles_of("(graphics driver)")
    row["graphics_mcs"] = cycles_of("(Direct3D / graphics)")
    row["other_mcs"] = (
        row["total_mcs"]
        - row["ours_mcs"]
        - copy
        - row["mf_mcs"]
        - row["driver_mcs"]
        - row["graphics_mcs"]
    )
    row["switches"] = sum(owner["switches"] for owner in owners.values())
    time.sleep(max(0.0, started + seconds + 4 - time.time()))
    sandbox.stop()
    sandbox.clear_extra()
    # A crash is never a glitch (one was taken for one, 2026-12-05): said, and the cell's
    # events kept beside the results for each cell, crashed or not.
    crashed = (
        sorted(set(reports.glob("failure_*.txt")) - reports_before) if reports.is_dir() else []
    )
    if crashed:
        row["failed"] = "CRASHED: " + ", ".join(report.name for report in crashed)
    if EVENTS.is_file():
        shutil.copyfile(EVENTS, events_folder / f"{name}.txt")
        try:
            medians = {
                line["timing"]: line["median"]
                for line in csv.DictReader(TIMINGS.open(encoding="utf-8"))
            }
            timed: Literal["take_us", "compose_us", "convert_us", "encode_us", "give_us"]
            for timed, timing in (
                ("take_us", "take"),
                ("compose_us", "compose_take"),
                ("convert_us", "convert"),
                ("encode_us", "encode"),
                ("give_us", "encode_give"),
            ):
                row[timed] = medians.get(timing, "")
            new = [int(line["new"]) for line in csv.DictReader(SECONDS.open(encoding="utf-8"))]
            row["most"] = max(new or [0])
            row["in_step"] = sorted(new[-5:])[len(new[-5:]) // 2] if new else 0
        except (OSError, KeyError, ValueError) as error:
            row["failed"] = f"no figures: {error}"[:60]
        events = EVENTS.read_text(encoding="utf-8", errors="replace") if EVENTS.is_file() else ""
        started_line = re.findall(r"Picture started: [^,]+, ([^\n]+)", events)
        row["encoder"] = started_line[-1].strip()[:40] if started_line else ""
        taken = re.findall(r"Route taken: ([^\n]+)", events)
        row["route"] = taken[-1].strip() if taken else ""
        if "Picture failed" in events:
            row["failed"] = "picture failed"
    return row


def line_of(row: RouteRow) -> str:
    return "\t".join(
        str(round(value, 1))
        if isinstance(value := row.get(column), float)
        else str(row.get(column, ""))
        for column in ROUTE_COLUMNS
    )


def glitched(row: RouteRow, name: str) -> bool:
    """A picture cell that fell behind or whose threads of ours were not all seen."""
    if name.endswith("sound") or row.get("failed"):
        return False  # (a crash is reported, not run again)
    try:
        behind = int(row.get("in_step") or 0) < 58
    except ValueError:
        behind = True
    return behind or not row.get("feed_mcs") or not row.get("picture_mcs")


def routes(arguments: argparse.Namespace) -> int:
    results = Path(arguments.results)
    done: set[str] = set()
    if results.is_file():
        done = {
            line.split("\t")[0]
            for line in results.read_text(encoding="utf-8").splitlines()
            if line and not line.startswith("#")
        }
    cells = [
        (arguments.prefix + name, changes)
        for name, changes in ROUTE_CELLS
        if arguments.prefix + name not in done and re.search(arguments.cells, name)
    ]
    sandbox = Sandbox("foc-routes")
    needs = sandbox.missing() + (
        [] if Path(arguments.dll).is_file() else [f"the component: {arguments.dll}"]
    )
    if needs:
        print("\n".join("MISSING " + need for need in needs))
        return 2
    run = f"{datetime.datetime.now():%Y%m%d-%H%M%S}"
    events_folder = results.with_name(results.stem + "-events")
    events_folder.mkdir(exist_ok=True)
    sandbox.install(arguments.dll)
    try:
        with open(results, "a", encoding="utf-8", newline="\n") as out:
            if results.stat().st_size == 0:
                out.write("# " + "\t".join(ROUTE_COLUMNS) + "\n")
            out.write(
                f"# {run} dll {hashlib.sha256(Path(arguments.dll).read_bytes()).hexdigest()[:16]}\n"
            )
            for name, changes in cells:
                row = route_cell(sandbox, name, changes, arguments.seconds, run, events_folder)
                if glitched(row, name):
                    # Seen in two passes (2026-12-05): a cell behind (42 of 60) or with our
                    # threads unseen, the same cell normal in the other pass. Kept, run again.
                    out.write("# glitch\t" + line_of(row) + "\n")
                    row = route_cell(sandbox, name, changes, arguments.seconds, run, events_folder)
                out.write(line_of(row) + "\n")
                out.flush()
                print(
                    f"{name}: {row.get('total_mcs', 0):.0f} M cycles/s"
                    f" (ours {row.get('ours_mcs', 0):.0f}: visualizer "
                    f"{row.get('vis_mcs', 0):.0f}, picture {row.get('picture_mcs', 0):.0f},"
                    f" feed {row.get('feed_mcs', 0):.0f}; MF {row.get('mf_mcs', 0):.0f},"
                    f" driver {row.get('driver_mcs', 0):.0f}), "
                    f"in step {row.get('in_step', '-')},"
                    f" {row.get('encoder', '')} {row.get('failed', '')}"
                )
    finally:
        sandbox.restore()
        TEST_STREAM.unlink(missing_ok=True)
        # A cell's test switches go with the run (the last cell's "canvas in memory" once
        # stayed on and changed the next check's route, 2026-12-05).
        config = sqlite3.connect(sandbox.home / "profile" / "config.sqlite")
        with config:
            for name in (
                "foo_out_chromecast.video.picture_test_canvas_in_memory",
                "foo_out_chromecast.video.picture_test_gl_readback",
            ):
                config.execute("delete from configInts where name = ?", (name,))
        config.close()
    return 0


# ---- faults


def faults(arguments: argparse.Namespace) -> int:
    """Who makes the sandbox's page faults (fault_watch: the working-set watch - sandbox
    only, it stays on in that process). Microsoft's symbol server for Microsoft's modules
    only; --pdb for ours."""
    symbols = (
        f"srv*{Path(os.environ.get('LOCALAPPDATA', '.')) / 'foc-symbols'}"
        "*https://msdl.microsoft.com/download/symbols"
    )
    if arguments.pdb:
        symbols = f"{arguments.pdb};{symbols}"
    sandbox = Path(os.environ.get("FOC_SANDBOX", "fb2k-helper")).name
    print(
        fault_watch.run(
            sandbox,
            delay=arguments.delay,
            seconds=arguments.seconds,
            top=arguments.top,
            symbols=symbols,
            every=arguments.every,
        ).strip()
    )
    return 0


# ---- trace-start


def trace_paths() -> tuple[Path, Path] | None:
    """fb2k-trace's request file and its task's output folder (from the environment), or None."""
    local, data = os.environ.get("LOCALAPPDATA"), os.environ.get("ProgramData")
    if not local or not data:
        return None
    return (
        Path(local) / "foo_out_chromecast-dev" / "trace-request.txt",
        Path(data) / "foo_out_chromecast-dev" / "trace" / "out",
    )


def trace_start(arguments: argparse.Namespace) -> int:
    """The sandbox's whole start-up inside a cpu trace (fb2k-trace's task): the trace asked for
    first; the player started the moment the recorder runs (the task's recording.txt - a task
    installed before it existed: after 20 s); left to settle; asked to exit. `none` parks our
    component (foobar2000 alone: the baseline); otherwise the sandbox runs as installed. Prints the
    start's figures, the trace's result and the FbTrace command for it."""
    sandbox = Sandbox("foc-trace-start")
    needs = [need for need in sandbox.missing() if not need.startswith("FOC_TRACK")]
    paths = trace_paths()
    if paths is None:
        needs.append("LOCALAPPDATA and ProgramData in the environment")
    if arguments.plan:
        return print_plan(
            "A start-up trace would run once:",
            arguments.seconds + 60,
            needs,
            [
                f"a cpu trace of {arguments.seconds} s; the sandbox started inside it"
                + ("; our component parked" if arguments.dll == "none" else "")
            ],
        )
    if needs or paths is None:
        print("\n".join("MISSING " + need for need in needs))
        return 2
    request, out = paths
    latest, marker = out / "latest.txt", out / "recording.txt"
    before = latest.read_text(encoding="utf-8", errors="replace") if latest.exists() else ""
    if arguments.dll == "none":
        sandbox.install(None)
    try:
        request.write_text(f"profile=cpu\nseconds={arguments.seconds}\n", encoding="ascii")
        asked = time.time()
        subprocess.run(  # nosec B603 B607  # Windows' schtasks, a fixed argument list, no shell
            ["schtasks", "/run", "/tn", "foo_out_chromecast trace"], check=True, capture_output=True
        )
        while time.time() - asked < 20:
            if marker.exists() and marker.stat().st_mtime >= asked:
                print(f"recorder up after {time.time() - asked:.1f} s")
                break
            time.sleep(0.1)
        else:
            print(
                "no recording.txt: the trace task predates it (record\\dev-setup.cmd as"
                " administrator installs the new one); started after 20 s"
            )
        with concurrent.futures.ThreadPoolExecutor(max_workers=1) as watcher:
            watching = watcher.submit(winreads.startup, sandbox.like)
            sandbox.hold(arguments.seconds)
            sandbox.tell("/hide")
            start = watching.result()
        record = winreads.find(sandbox.like)
        print(f"start: {start or 'not settled'} (seconds, processor s, page faults, modules)")
        print(f"pid {record.pid if record else '?'}")
        for _ in range(int(arguments.seconds) + 300):
            now = latest.read_text(encoding="utf-8", errors="replace") if latest.exists() else ""
            if now != before:
                break
            time.sleep(1)
        else:
            now = "(no result: the trace task did not report)"
        print("trace:", now.strip())
        found = re.search(r"(\d{8}-\d{6}-cpu\.etl)", now)
        if found and record:
            print(
                f"then: FbTrace {out / found[1]} {record.pid} [our DLL's folder] --startup"
                "  (and delete the trace once read)"
            )
        return 0 if found else 1
    finally:
        sandbox.stop()
        sandbox.restore()


def main() -> int:
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    commands = parser.add_subparsers(dest="command", required=True)
    one = commands.add_parser(Command.GATE.value)
    one.add_argument("dll", nargs="?", default="")
    one.add_argument("folder", nargs="?", default="")
    one.add_argument("--rounds", type=int, default=2)
    one.add_argument("--baseline")
    one.add_argument("--plan", action="store_true")
    one.add_argument("--dry-run", action="store_true")
    one = commands.add_parser(Command.AUDIT.value)
    one.add_argument("dll")
    one.add_argument("out")
    one.add_argument("--visualizer", default=VISUALIZERS["sa"])
    one.add_argument("--live", action="store_true")
    one.add_argument("--picture")
    one.add_argument("--kbps", type=int)
    one.add_argument("--vendor", default="")
    one.add_argument("--set", action="append", metavar="NAME=VALUE")
    one.add_argument("--plan", action="store_true")
    one = commands.add_parser(Command.MATRIX.value)
    one.add_argument("dll")
    one.add_argument("results")
    one.add_argument("--deadline", required=True)
    one.add_argument("--casts", type=int, default=14)
    one.add_argument("--cells", default=".")
    one.add_argument("--picture")
    one.add_argument("--kbps", type=int)
    one.add_argument("--plan", action="store_true")
    one = commands.add_parser(Command.CAST.value)
    one.add_argument("dll")
    one.add_argument("out")
    one.add_argument("--device", required=True)
    one.add_argument("--seconds", type=int, default=45)
    one.add_argument("--picture")
    one.add_argument("--kbps", type=int, default=8000)
    one.add_argument("--visualizer", default="sa")
    one.add_argument("--attenuate", type=int, default=60)
    one.add_argument("--vendor", default="")
    one.add_argument("--then", action="append")
    one.add_argument("--plan", action="store_true")
    one.add_argument("--quick", action="store_true")
    one.add_argument("--start-ms", type=int)
    one.add_argument("--set", action="append", metavar="NAME=VALUE")
    one = commands.add_parser(Command.SOAK.value)
    one.add_argument("dll")
    one.add_argument("out")
    one.add_argument("--device", required=True)
    one.add_argument("--music", required=True)
    one.add_argument("--skips", type=int, default=40)
    one.add_argument("--every", type=int, default=25)
    one.add_argument(
        "--settle", type=int, default=10, help="seconds after a skip before what is held is read"
    )
    one.add_argument("--seed", type=int, default=7)
    one.add_argument(
        "--park", action="store_true", help="our component away for the run (with --device none)"
    )
    one.add_argument(
        "--no-next", action="store_true", help="sample as often, but never skip (growth by time)"
    )
    one.add_argument(
        "--umdh",
        help="heap snapshots after these skips (2,10; 0: before the first track; "
        "stop: after the last look after the stop) and their difference (dev-setup.cmd)",
    )
    one.add_argument(
        "--after", default="5,30,60", help="looks after the stop, in seconds (5,30,60)"
    )
    one.add_argument("--picture")
    one.add_argument("--kbps", type=int, default=8000)
    one.add_argument("--visualizer", default="spectrogram")
    one.add_argument("--attenuate", type=int, default=60)
    one.add_argument("--set", action="append", metavar="NAME=VALUE")
    one.add_argument("--plan", action="store_true")
    for name in (Command.STARTS, Command.SEEKS, Command.RESTART):
        one = commands.add_parser(name.value)
        one.add_argument("dll")
        one.add_argument("out")
        one.add_argument("--device", required=True)
        one.add_argument("--picture")
        one.add_argument("--kbps", type=int, default=8000)
        one.add_argument("--visualizer", default="sa")
        one.add_argument("--attenuate", type=int, default=60)
        one.add_argument("--start-ms", type=int)
        one.add_argument("--set", action="append", metavar="NAME=VALUE")
        if name is Command.STARTS:
            one.add_argument("--autoplay", action="store_true")
            one.add_argument("--keyframe-s", type=int)
            one.add_argument("--count", type=int, default=8)
            one.add_argument("--most-stalls", type=int, default=0)
            one.add_argument("--most-playing-ms", type=int, default=3000)
        elif name is Command.SEEKS:
            one.add_argument("--most-early-s", type=float, default=10.0)
        else:
            one.add_argument("--wait-s", type=int, default=15)
            one.add_argument("--gap-s", type=int, default=4)
            one.add_argument("--most-load-ms", type=int, default=300)
    one = commands.add_parser(Command.FIT.value)
    one.add_argument("starts")
    one = commands.add_parser(Command.THREADS.value)
    one.add_argument("process")
    one.add_argument("--seconds", type=int, default=10)
    one.add_argument("--each", action="store_true")
    one = commands.add_parser(Command.FAULTS.value)
    one.add_argument("--delay", type=int, default=0)
    one.add_argument("--seconds", type=int, default=16)
    one.add_argument("--top", type=int, default=25)
    one.add_argument("--pdb", help="a folder with the component's PDB")
    one.add_argument(
        "--every", type=int, default=0, help="also the busiest threads' faults every N seconds"
    )
    one = commands.add_parser(Command.TRACE_START.value)
    one.add_argument("dll", nargs="?", default="", help="none: our component parked")
    one.add_argument("--seconds", type=int, default=40, help="the trace's length")
    one.add_argument("--plan", action="store_true")
    one = commands.add_parser(Command.ROUTES.value)
    one.add_argument("dll")
    one.add_argument("results")
    one.add_argument("--cells", default=".")
    one.add_argument("--seconds", type=int, default=30)
    one.add_argument(
        "--prefix", default="", help="before each cell's name: a pass under another condition"
    )
    one = commands.add_parser(Command.VERDICT.value)
    one.add_argument("table")
    one.add_argument("--baseline")
    one.add_argument("--write-baseline")
    one = commands.add_parser(Command.SUMMARY.value)
    one.add_argument("results")
    arguments = parser.parse_args()
    command = Command(arguments.command)
    if command is Command.GATE:
        if not arguments.dry_run and not (arguments.dll and arguments.folder):
            parser.error("gate: the component and a results folder (or --dry-run)")
        return gate(arguments)
    if command is Command.AUDIT:
        dll = None if arguments.dll == "none" else arguments.dll
        if arguments.plan:
            needs = Sandbox("foc-audit").missing() + (
                [] if dll is None or Path(dll).is_file() else [f"the component: {dll}"]
            )
            return print_plan(
                "The state audit would run once:",
                AUDIT_SECONDS,
                needs,
                [
                    "the start; never played; playing; (with the component) casting,"
                    " 5 s and 30 s after; 60 s after"
                ],
            )
        return audit(
            dll,
            arguments.out,
            VISUALIZERS.get(arguments.visualizer, arguments.visualizer),
            0 if arguments.live else 1,
            picture_of(arguments.picture),
            arguments.kbps,
            arguments.vendor,
            arguments.set,
        )
    if command is Command.MATRIX:
        return matrix(arguments)
    if command is Command.CAST:
        return cast(arguments)
    if command is Command.SOAK:
        return soak(arguments)
    if command is Command.STARTS:
        return starts(arguments)
    if command is Command.SEEKS:
        return seeks(arguments)
    if command is Command.RESTART:
        return restart(arguments)
    if command is Command.FIT:
        return fit(arguments.starts)
    if command is Command.THREADS:
        return threads(arguments)
    if command is Command.FAULTS:
        return faults(arguments)
    if command is Command.TRACE_START:
        return trace_start(arguments)
    if command is Command.ROUTES:
        return routes(arguments)
    if command is Command.VERDICT:
        return perf_gate.verdict(
            arguments.table, baseline=arguments.baseline, write=arguments.write_baseline
        )
    leak_summary.summary(arguments.results)
    return 0


if __name__ == "__main__":
    sys.exit(main())

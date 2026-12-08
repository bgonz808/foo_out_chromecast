"""perf_gate: the audit table's figures and the verdict against a kept baseline."""

from pathlib import Path

import perf_gate
import pytest
from perf_gate import Question, State

FIXTURE = Path(__file__).resolve().parent.parent / "soak" / "fixtures" / "perf-gate-sample.tsv"

# Two runs without the component and two with it: handles in each state, and the start.
TABLE = [
    ("none:", "r1", State.START, "startup_s", 1.0),
    ("none:", "r2", State.START, "startup_s", 1.2),
    ("none:", "r1", State.NEVER_PLAYED, "handles", 500),
    ("none:", "r2", State.NEVER_PLAYED, "handles", 504),
    ("none:", "r1", State.PLAYING, "handles", 510),
    ("none:", "r2", State.PLAYING, "handles", 512),
    ("none:", "r1", State.AFTER_NONE, "handles", 511),
    ("none:", "r2", State.AFTER_NONE, "handles", 515),
    ("with:abc", "r3", State.START, "startup_s", 1.5),
    ("with:abc", "r4", State.START, "startup_s", 1.7),
    ("with:abc", "r3", State.NEVER_PLAYED, "handles", 520),
    ("with:abc", "r4", State.NEVER_PLAYED, "handles", 522),
    ("with:abc", "r3", State.PLAYING, "handles", 530),
    ("with:abc", "r4", State.PLAYING, "handles", 530),
    ("with:abc", "r3", State.CASTING, "handles", 600),
    ("with:abc", "r4", State.CASTING, "handles", 610),
    ("with:abc", "r3", State.AFTER, "handles", 540),
    ("with:abc", "r4", State.AFTER, "handles", 544),
]


@pytest.fixture
def table(tmp_path: Path) -> Path:
    path = tmp_path / "audit.tsv"
    lines = [
        f"{label}\t{run}\t{state}\t{metric}\t{value:.3f}"
        for label, run, state, metric, value in TABLE
    ]
    lines.append("with:abc\tr3\t3 casting\tby:foo_out_chromecast:cycles_m_s\t5.000")  # (by owner)
    lines.append("a line of something else")
    path.write_text("\n".join(lines) + "\n", encoding="utf-8")
    return path


def test_read_keeps_states_by_kind_and_run(table: Path) -> None:
    runs = perf_gate.read(table)
    assert sorted(runs) == [("none", "r1"), ("none", "r2"), ("with", "r3"), ("with", "r4")]
    assert runs[("with", "r3")][State.CASTING] == {"handles": 600.0}
    assert runs[("none", "r2")][State.START] == {"startup_s": 1.2}


def test_figures(table: Path) -> None:
    figures = perf_gate.figures(perf_gate.read(table))
    assert figures == {
        (Question.START, "startup_s"): (pytest.approx(0.5), pytest.approx(0.2), 2),
        (Question.NEVER_PLAYED, "handles"): (19.0, 4.0, 2),
        (Question.PLAYING, "handles"): (19.0, 2.0, 2),
        # after a cast: (540-530, 544-530) less what the player did alone (511-510, 515-512)
        (Question.AFTER, "handles"): (10.0, 4.0, 2),
        (Question.CASTING, "handles"): (605.0, 10.0, 2),
    }


def test_spread() -> None:
    assert perf_gate.spread([]) == 0.0
    assert perf_gate.spread([3.0]) == 0.0
    assert perf_gate.spread([3.0, 1.0, 2.5]) == 2.0


def test_states_are_the_audit_tables(tmp_path: Path) -> None:
    states = {line.split("\t")[2] for line in FIXTURE.read_text(encoding="utf-8").splitlines()}
    assert states == set(State)


def test_verdict_against_itself_passes(
    table: Path, tmp_path: Path, capsys: pytest.CaptureFixture[str]
) -> None:
    kept = tmp_path / "baseline.tsv"
    assert perf_gate.verdict(table, write=kept, quiet=True) == 0
    assert capsys.readouterr().out == ""
    written = kept.read_text(encoding="utf-8").splitlines()
    assert written[0].startswith("# question\tmetric\tvalue\tnoise\truns")
    assert "start\tstartup_s\t0.500\t0.200\t2" in written
    assert "casting\thandles\t605.000\t10.000\t2" in written
    assert perf_gate.verdict(table, baseline=kept) == 0
    out = capsys.readouterr().out
    assert out.endswith("\nno regression against the baseline\n")
    assert "\ncasting (2 runs)\n" in out
    assert "REGRESSION" not in out


def test_verdict_names_regressions_and_betters(
    table: Path, tmp_path: Path, capsys: pytest.CaptureFixture[str]
) -> None:
    kept = tmp_path / "baseline.tsv"
    kept.write_text(
        "# question\tmetric\tvalue\tnoise\truns\n"
        "start\tstartup_s\t0.1\t0.0\t2\n"  # +0.4 is within the allowance (0.5)
        "installed, playing\thandles\t60\t0\t2\n"  # 19 against 60: better
        "casting\thandles\t500\t0\t2\n"  # 605 against 500, allowed 3 % of it: 15
        "too\tshort\n",
        encoding="utf-8",
    )
    also = tmp_path / "also.txt"
    assert perf_gate.verdict(table, baseline=kept, also=also) == 1
    out = capsys.readouterr().out
    assert "  handles                   +605.00    10.00    +500.00     15.00  REGRESSION" in out
    assert "  handles                    +19.00     2.00     +60.00     12.00  better" in out
    assert "  seconds to settle           +0.50     0.20      +0.10      0.50\n" in out
    assert out.endswith(
        "\nREGRESSIONS:\n  casting: handles +605.0 against +500.0 (allowed +15.0)\n"
    )
    assert also.read_text(encoding="utf-8") == out


def test_verdict_cut_to_regressions_or_tail(
    table: Path, tmp_path: Path, capsys: pytest.CaptureFixture[str]
) -> None:
    kept = tmp_path / "baseline.tsv"
    kept.write_text("casting\thandles\t500\n", encoding="utf-8")
    assert perf_gate.verdict(table, baseline=kept, only_regressions=True) == 1
    assert capsys.readouterr().out == (
        "\nREGRESSIONS:\n  casting: handles +605.0 against +500.0 (allowed +15.0)\n"
    )
    # The last two lines: the last question's heading of columns, and its one figure.
    assert perf_gate.verdict(table, tail=2) == 0
    assert capsys.readouterr().out == (
        "                                now    noise   baseline   allowed\n"
        "  handles                    +10.00     4.00\n"
    )


def test_read_baseline(tmp_path: Path) -> None:
    kept = tmp_path / "baseline.tsv"
    kept.write_text(
        "# question\tmetric\tvalue\tnoise\truns\n"
        "start\tmodules\t4\n"  # (no noise kept: none)
        "start\tstartup_s\t0.5\t0.2\t3\n",
        encoding="utf-8",
    )
    assert perf_gate.read_baseline(kept) == {
        ("start", "modules"): (4.0, 0.0),
        ("start", "startup_s"): (0.5, 0.2),
    }

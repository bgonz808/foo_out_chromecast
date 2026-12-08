"""leak_summary: the slope a cast, and a leak matrix's line a cell."""

from pathlib import Path

import leak_summary
import pytest

HEADING = (
    "cell                               casts  private MB: before/1st/last  a cast |  handles:"
    " 1st/last  a cast | gdi  user  threads  card MB / shared: last, a cast | verdict"
)


def test_slope() -> None:
    assert leak_summary.slope([]) == 0.0
    assert leak_summary.slope([5.0]) == 0.0
    assert leak_summary.slope([2.0, 2.0, 2.0]) == 0.0
    assert leak_summary.slope([1.0, 3.0, 5.0]) == 2.0
    assert leak_summary.slope([10.0, 9.0, 8.0, 7.0]) == -1.0


def matrix_line(cell: str, run: str, cast: int, grow: float) -> str:
    # private, working, handles, threads, gdi, user, card, card shared
    values = [100 + grow * cast, 300, 900 + 3 * grow * cast, 40, 50, 30, 200, 10 + cast]
    return "\t".join([cell, run, str(cast), *(f"{value:.1f}" for value in values)])


def test_summary(tmp_path: Path, capsys: pytest.CaptureFixture[str]) -> None:
    lines = ["# cell\trun\tcast\tprivate_mb\t..."]
    for cell, grow in (("sa-demand", 0.0), ("projectm-live", 1.0)):
        # An older run of the cell first: only the latest counts.
        lines += [matrix_line(cell, "100000", cast, 5.0) for cast in range(8)]
        lines += [matrix_line(cell, "120000", cast, grow) for cast in range(8)]
    lines += ["# crash projectm-live: a report", "# died projectm-live in cast 3"]
    lines.append("empty-cell\t1\t0\t1\t2\t3\t4\t5\t6\t7\t8")
    lines.append("short\t1\t0\t1")
    results = tmp_path / "matrix.tsv"
    results.write_text("\n".join(lines) + "\n", encoding="utf-8")
    leak_summary.summary(results)
    assert capsys.readouterr().out.splitlines() == [
        HEADING,
        "sa-demand                              7   100.0/ 100.0/ 100.0   +0.00 |    900/  900"
        "   +0.00 | +0.00 +0.00  +0.00   +0.00 /   17  +1.00 | flat",
        "projectm-live                          7   100.0/ 101.0/ 107.0   +1.00 |    903/  921"
        "   +3.00 | +0.00 +0.00  +0.00   +0.00 /   17  +1.00 | GROWS: private_mb, handles"
        " (crash, died)",
        "empty-cell                         no casts measured ",
    ]

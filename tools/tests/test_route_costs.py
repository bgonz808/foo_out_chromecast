"""route_costs: the routes' results as the route planner wants them."""

import math
from pathlib import Path

import pytest
import route_costs

COLUMNS = ["cell", "run", "route", "total_mcs", "ours_mcs", "mf_mcs", "driver_mcs", "in_step"]


def row(cell: str, total: float, step: str = "60", route: str = "") -> dict[str, str]:
    return {
        "cell": cell,
        "run": "r",
        "route": route,
        "total_mcs": f"{total}",
        "ours_mcs": "300",
        "mf_mcs": "100",
        "driver_mcs": "",
        "in_step": step,
    }


def test_number() -> None:
    values = {"a": "1.5", "b": "", "c": "x"}
    assert route_costs.number(values, "a") == 1.5
    assert all(math.isnan(route_costs.number(values, column)) for column in ("b", "c", "d"))


def test_sizes() -> None:
    assert route_costs.per_picture(6.0) == 100.0  # 6 M cycles a second at 60 a second
    assert [route_costs.height_of(cell) for cell in ("h264-720", "base", "hevc-2160")] == [
        720,
        1080,
        2160,
    ]
    assert route_costs.megapixels(1080) == pytest.approx(1920 * 1080 / 1e6)
    assert route_costs.megapixels(720) == pytest.approx(1280 * 720 / 1e6)


def test_rows_of(tmp_path: Path) -> None:
    results = tmp_path / "routes.tsv"
    results.write_text(
        "# cell\trun\ttotal_mcs\n"
        "# 20261201-120000 dll 0123\n"  # a run's start: left out
        "sound\tr\t2000\n"
        "\n"
        "base\tr\n",  # (shorter than the header: what it has)
        encoding="utf-8",
    )
    assert route_costs.rows_of([results]) == [
        {"cell": "sound", "run": "r", "total_mcs": "2000"},
        {"cell": "base", "run": "r"},
    ]


def test_summary_of(capsys: pytest.CaptureFixture[str]) -> None:
    # Encoders on a line: 1000 + 2000 x MP thousands of cycles a picture, above "sound".
    def above(height: int) -> float:
        return 2000 + (1000 + 2000 * route_costs.megapixels(height)) * 60 / 1000

    rows = [
        row("sound", 2000),
        row("base", above(1080), route="x (40; pictures by card)"),
        row("h264-720", above(720)),
        row("h264-1440", above(1440), step="59"),
        row("base-again", above(1080) + 10),
        row("no-layout", above(1080) - 100),
    ]
    assert route_costs.summary_of(rows) == 0
    out = capsys.readouterr().out.splitlines()
    assert out[0] == "baseline (sound, no picture): 2000 M cycles a second"
    assert out[2] == (
        "cell               kept  measured predicted  ratio    ours      MF  driver  route"
    )
    assert (
        out[3]
        == "base                 60      5147        40 128.68    5000    1667     nan  x [card]"
    )
    assert (
        "  first card H.264     1000 +    2000 x MP   (kept up: 60, 60, 59 pictures a second)"
        in out
    )
    assert out[-2:] == [
        "     +1667  the layout",
        "      +167  the same cell again (noise)",
    ]


def test_summary_of_without_sound(capsys: pytest.CaptureFixture[str]) -> None:
    assert route_costs.summary_of([row("base", 2600)]) == 1
    assert capsys.readouterr().out == "no sound cell: no baseline\n"


def test_summary_without_sound_fails(tmp_path: Path, capsys: pytest.CaptureFixture[str]) -> None:
    """No "sound" cell, no baseline: said, and the exit code says it too (it was 0)."""
    results = tmp_path / "routes.tsv"
    lines = ["# " + "\t".join(COLUMNS), "\t".join(row("base", 2600)[column] for column in COLUMNS)]
    results.write_text("\n".join(lines) + "\n", encoding="utf-8")
    assert route_costs.summary([str(results)]) == 1
    assert "no sound cell: no baseline" in capsys.readouterr().out


def test_summary_by_pass(tmp_path: Path, capsys: pytest.CaptureFixture[str]) -> None:
    results = tmp_path / "routes.tsv"
    lines = ["# " + "\t".join(COLUMNS)]
    for cell, total in (("sound", 2000), ("base", 2600), ("dgpu-sound", 1000), ("dgpu-base", 1300)):
        lines.append("\t".join(row(cell, total)[column] for column in COLUMNS))
    results.write_text("\n".join(lines) + "\n", encoding="utf-8")
    assert route_costs.summary([str(results)]) == 0
    out = capsys.readouterr().out.splitlines()
    assert [line for line in out if line.startswith("=====")] == [
        "===== pass (none)",
        "===== pass dgpu",
    ]
    # Each pass against its own "sound": base 600 and 300 M cycles a second above it.
    assert [line.split()[2] for line in out if line.startswith("base ")] == ["10000", "5000"]

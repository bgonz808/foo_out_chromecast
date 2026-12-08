"""What foc_perf.py's "routes" measured, as the route planner wants it (docs/video-backlog.md):
thousands of processor cycles a picture above the "sound" cell (playing, no picture), each
cell's route and what the planner predicted for it, the encoders' cost against the picture's
size (a line: a fixed part and a part per megapixel), and the pairs that tell one stage:
pictures in memory against on the card, the layout against none, the canvas in memory,
OpenGL read back, the base twice (how far two runs of the same cell lie apart).

    python -I route_costs.py <results.tsv> [more results.tsv ...]
"""

import os
import re
import statistics
import sys
from collections.abc import Iterable, Mapping

type StrPath = str | os.PathLike[str]
# A results line: {column: text}, as foc_perf.py routes wrote it.
type Row = dict[str, str]

FRAMES_PER_SECOND = 60
HEIGHT = re.compile(r"-(\d{3,4})$")


def rows_of(paths: Iterable[StrPath]) -> list[Row]:
    rows: list[Row] = []
    for path in paths:
        with open(path, encoding="utf-8") as table:
            lines = [line for line in table if not line.startswith("# 2")]
        header = lines[0].lstrip("# ").rstrip("\n").split("\t")
        for line in lines[1:]:
            if line.strip():
                # (Not strict: a line shorter or longer than the header keeps what pairs up.)
                rows.append(dict(zip(header, line.rstrip("\n").split("\t"), strict=False)))
    return rows


def number(row: Mapping[str, str], column: str) -> float:
    try:
        return float(row.get(column, "") or "nan")
    except ValueError:
        return float("nan")


def per_picture(mcs: float) -> float:
    """M cycles a second as thousands a picture."""
    return mcs * 1000.0 / FRAMES_PER_SECOND


def height_of(cell: str) -> int:
    found = HEIGHT.search(cell)
    return int(found[1]) if found else 1080


def megapixels(height: int) -> float:
    return height * (height * 16 // 9) / 1e6


def summary(paths: Iterable[StrPath]) -> int:
    """A summary for each pass: cells named with a prefix ("dgpu-base") are a pass of their own,
    against their own "sound" cell. 1 if a pass had no "sound" cell (no baseline)."""
    rows = rows_of(paths)
    prefixes = sorted(
        {row["cell"][: -len("sound")] for row in rows if row["cell"].endswith("sound")}
    )
    status = 0
    for prefix in prefixes or [""]:
        mine = [
            dict(row, cell=row["cell"][len(prefix) :])
            for row in rows
            if row["cell"].startswith(prefix)
            and (prefix or not any(row["cell"].startswith(other) for other in prefixes if other))
        ]
        print(f"===== pass {prefix.rstrip('-') or '(none)'}")
        status = max(status, summary_of(mine))
        print()
    return status


def summary_of(rows: list[Row]) -> int:
    sound = [number(row, "total_mcs") for row in rows if row["cell"] == "sound"]
    if not sound:
        print("no sound cell: no baseline")
        return 1
    base_mcs = statistics.median(sound)
    by_cell: dict[str, list[Row]] = {}
    for row in rows:
        by_cell.setdefault(row["cell"], []).append(row)

    def cost(cell: str, column: str = "total_mcs", above: bool = True) -> float:
        values = [number(row, column) for row in by_cell.get(cell, [])]
        values = [value for value in values if value == value]
        if not values:
            return float("nan")
        return per_picture(statistics.median(values) - (base_mcs if above else 0.0))

    print(f"baseline (sound, no picture): {base_mcs:.0f} M cycles a second\n")
    print(
        f"{'cell':18}{'kept':>5}{'measured':>10}{'predicted':>10}{'ratio':>7}"
        f"{'ours':>8}{'MF':>8}{'driver':>8}  route"
    )
    for cell, runs in by_cell.items():
        if cell == "sound":
            continue
        row = runs[-1]
        predicted = re.search(r"\((\d+);", row.get("route", ""))
        measured = cost(cell)
        guess = float(predicted[1]) if predicted else float("nan")
        route = re.sub(r" \(\d+; pictures by ", " [", row.get("route", "")).rstrip(")") + (
            "]" if predicted else ""
        )
        print(
            f"{cell:18}{row.get('in_step', ''):>5}{measured:10.0f}{guess:10.0f}"
            f"{measured / guess if guess else 0:7.2f}"
            f"{cost(cell, 'ours_mcs', False):8.0f}{cost(cell, 'mf_mcs', False):8.0f}"
            f"{cost(cell, 'driver_mcs', False):8.0f}  {route}"
        )

    print("\nencoders against size (thousands of cycles a picture = fixed + per megapixel x MP):")
    for name, cells in (
        ("first card H.264", ["h264-720", "base", "h264-1440", "h264-2160"]),
        ("first card HEVC", ["hevc-720", "hevc-1080", "hevc-1440", "hevc-2160"]),
        ("software H.264", ["software-720", "software-1080", "software-1440", "software-2160"]),
    ):
        points = [(megapixels(height_of(cell)), cost(cell)) for cell in cells if cell in by_cell]
        points = [point for point in points if point[1] == point[1]]
        kept = [by_cell[cell][-1].get("in_step", "") for cell in cells if cell in by_cell]
        if len(points) >= 2:
            slope, fixed = statistics.linear_regression(
                [x for x, _ in points], [y for _, y in points]
            )
            print(
                f"  {name:15} {fixed:8.0f} + {slope:7.0f} x MP"
                f"   (kept up: {', '.join(kept)} pictures a second)"
            )

    print("\npairs (the second less the first, thousands of cycles a picture):")
    for first, second, what in (
        ("base", "memory-1080", "pictures in memory, not on the card (1080p)"),
        ("h264-2160", "memory-2160", "pictures in memory, not on the card (2160p)"),
        ("no-layout", "base", "the layout"),
        ("base", "canvas-memory", "the canvas in memory, not its painted parts uploaded"),
        ("projectm", "projectm-readback", "OpenGL read back, not shared"),
        ("projectm", "projectm-software", "OpenGL with the software encoder"),
        ("base", "base-intel", "the encoder of the other vendor"),
        ("projectm", "projectm-intel", "OpenGL with the encoder of the other vendor"),
        ("h264-2160", "h264-2160-intel", "2160p with the encoder of the other vendor"),
        ("base", "base-again", "the same cell again (noise)"),
    ):
        if first in by_cell and second in by_cell:
            print(f"  {cost(second) - cost(first):+8.0f}  {what}")
    return 0


if __name__ == "__main__":
    if sys.argv[1:2] in (["-h"], ["--help"]):
        print(__doc__)
        sys.exit(0)
    sys.exit(summary(sys.argv[1:]))

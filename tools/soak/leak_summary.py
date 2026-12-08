"""The leak matrix's results, a line a cell: what a cast leaves behind (the slope over the
casts after the second, by least squares) in private memory, handles, GDI and USER
objects, threads and the card's memory. A part of foc_perf.py (its "matrix" and "summary")."""

import os
from collections import defaultdict

type StrPath = str | os.PathLike[str]

LIMITS = {
    "private_mb": 0.5,
    "handles": 1.0,
    "gdi": 0.5,
    "user": 0.5,
    "threads": 0.2,
    "card_mb": 1.0,
    "card_shared_mb": 1.0,
}
NAMES = [
    "private_mb",
    "working_mb",
    "handles",
    "threads",
    "gdi",
    "user",
    "card_mb",
    "card_shared_mb",
]


def slope(values: list[float]) -> float:
    count = len(values)
    if count < 2:
        return 0.0
    mean_x = (count - 1) / 2
    mean_y = sum(values) / count
    below = sum((x - mean_x) ** 2 for x in range(count))
    return sum((x - mean_x) * (y - mean_y) for x, y in enumerate(values)) / below


def summary(path: StrPath) -> None:
    runs: dict[str, dict[str, list[tuple[int, list[float]]]]] = defaultdict(
        lambda: defaultdict(list)
    )
    notes: dict[str, list[str]] = defaultdict(list)
    order: list[str] = []
    with open(path, encoding="utf-8") as results:
        for line in results:
            line = line.rstrip("\n")
            if line.startswith("#"):
                words = line[2:].split()
                if words and words[0] in ("crash", "died", "stopped", "not"):
                    for cell in order:
                        if any(word.rstrip(":") == cell for word in words):
                            notes[cell].append(words[0])
                continue
            parts = line.split("\t")
            if len(parts) < 3 + len(NAMES):
                continue
            if parts[0] not in order:
                order.append(parts[0])
            runs[parts[0]][parts[1]].append(
                (int(parts[2]), [float(x) for x in parts[3 : 3 + len(NAMES)]])
            )
    print(
        f"{'cell':34} casts  private MB: before/1st/last  a cast |  handles: 1st/last  a cast | "
        "gdi  user  threads  card MB / shared: last, a cast | verdict"
    )
    for cell in order:
        rows = sorted(runs[cell][max(runs[cell])])  # the latest run of the cell
        casts = [values for cast, values in rows if cast >= 1]
        if not casts:
            print(f"{cell:34} no casts measured {' '.join(notes[cell])}")
            continue
        before = rows[0][1] if rows[0][0] == 0 else casts[0]
        steady = casts[2:] if len(casts) > 4 else casts
        slopes = {name: slope([values[NAMES.index(name)] for values in steady]) for name in NAMES}
        over = [name for name, limit in LIMITS.items() if slopes[name] > limit]
        verdict = ("GROWS: " + ", ".join(over)) if over else "flat"
        if notes[cell]:
            verdict += " (" + ", ".join(notes[cell]) + ")"
        print(
            f"{cell:34} {len(casts):5}  {before[0]:6.1f}/{casts[0][0]:6.1f}/{casts[-1][0]:6.1f}"
            f"  {slopes['private_mb']:+6.2f} |"
            f"  {casts[0][2]:5.0f}/{casts[-1][2]:5.0f}  {slopes['handles']:+6.2f}"
            f" | {slopes['gdi']:+5.2f} {slopes['user']:+5.2f}"
            f"  {slopes['threads']:+5.2f}  {slopes['card_mb']:+6.2f} / {casts[-1][7]:4.0f}"
            f" {slopes['card_shared_mb']:+6.2f} | {verdict}"
        )

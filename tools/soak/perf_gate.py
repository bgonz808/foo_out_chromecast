"""The performance gate's verdict: what our component costs the player, from the state
audit's table (runs with the component and without it, taken in turns), held against a
kept baseline. A part of foc_perf.py (its "gate" and "verdict").

Three questions, a figure each (the median over the runs; "noise": how far the runs of
one kind were apart - a difference smaller than that says nothing):
  installed   - with the component against without it, never played and playing
                (what merely having it installed costs);
  after       - playing 60 s after a cast against playing before it, same run
                (what a cast leaves behind);
  casting     - while the picture is made (what a cast costs);
  start       - the player's start with the component against without it: seconds
                until it has settled, processor time, page faults, modules.
With a baseline: a figure that is worse than the baseline's by more than its allowance
(and more than the noise of these runs and of the baseline's own) is a regression; any
regression makes the exit code 1.
"""

import os
import statistics
from collections import defaultdict
from collections.abc import Mapping
from enum import StrEnum

type StrPath = str | os.PathLike[str]
type Runs = Mapping[tuple[str, str], Mapping[str, Mapping[str, float]]]
# (median, noise, runs)
type Figure = tuple[float, float, int]

# metric: (what it is, allowance over the baseline - absolute, and as a share of it)
METRICS = {
    "switches_s": ("context switches /s", 15.0, 0.10),
    "cycles_m_s": ("cycles M/s", 4.0, 0.15),
    "cpu_pct": ("processor %", 1.0, 0.15),
    "page_faults_s": ("page faults /s", 25.0, 0.25),
    "private_mb": ("private MB", 3.0, 0.05),
    "working_mb": ("working set MB", 5.0, 0.05),
    "handles": ("handles", 12.0, 0.03),
    "threads": ("threads", 3.0, 0.0),  # (the pool's come and go; "our threads" is the exact one)
    "gdi": ("GDI objects", 2.0, 0.0),
    "user": ("USER objects", 2.0, 0.0),
    "card_shared_mb": ("card MB (shared)", 4.0, 0.05),
    "card_mb": ("card MB (dedicated)", 4.0, 0.05),
    "modules": ("modules loaded", 0.0, 0.0),
    "ours_threads": ("our threads", 0.0, 0.0),
    "ours_switches_s": ("our switches /s", 5.0, 0.10),
    "ours_cycles_m_s": ("our cycles M/s", 2.0, 0.15),
    "startup_s": ("seconds to settle", 0.5, 0.25),
    "startup_cpu_s": ("processor s", 0.06, 0.25),
    "startup_page_faults": ("page faults", 1500.0, 0.10),
    "startup_modules": ("modules loaded", 0.0, 0.0),
}


class Question(StrEnum):
    """What the verdict asks, in the order it is printed."""

    START = "start"
    NEVER_PLAYED = "installed, never played"
    PLAYING = "installed, playing"
    CASTING = "casting"
    AFTER = "after a cast"


class State(StrEnum):
    """The audit's states (foc_perf.py audit), as its table names them."""

    START = "0 start"
    NEVER_PLAYED = "1 never played"
    PLAYING = "2 playing"
    CASTING = "3 casting"
    AFTER_5 = "4 playing, 5 s after the cast"
    AFTER_30 = "5 playing, 30 s after the cast"
    AFTER = "6 playing, 60 s after the cast"
    AFTER_NONE = "6 playing, as long after"


def read(path: StrPath) -> defaultdict[tuple[str, str], defaultdict[str, dict[str, float]]]:
    """{(kind, run): {state: {metric: value}}}; kind is "none" or "with"."""
    runs: defaultdict[tuple[str, str], defaultdict[str, dict[str, float]]] = defaultdict(
        lambda: defaultdict(dict)
    )
    with open(path, encoding="utf-8") as table:
        for line in table:
            parts = line.rstrip("\n").split("\t")
            if len(parts) != 5 or parts[3].startswith("by:"):
                continue
            label, run, state, metric, value = parts
            runs[(label.split(":")[0], run)][state][metric] = float(value)
    return runs


def spread(values: list[float]) -> float:
    return max(values) - min(values) if len(values) > 1 else 0.0


def figures(runs: Runs) -> dict[tuple[Question, str], Figure]:
    """{(question, metric): (median, noise, runs)}."""
    out: dict[tuple[Question, str], Figure] = {}

    def of(kind: str, state: State, metric: str) -> list[float]:
        return [
            states[state][metric]
            for (k, _), states in sorted(runs.items())
            if k == kind and metric in states.get(state, {})
        ]

    for metric in METRICS:
        for question, state in (
            (Question.START, State.START),
            (Question.NEVER_PLAYED, State.NEVER_PLAYED),
            (Question.PLAYING, State.PLAYING),
        ):
            with_it = of("with", state, metric)
            without = of("none", state, metric)
            if with_it and without:
                out[(question, metric)] = (
                    statistics.median(with_it) - statistics.median(without),
                    max(spread(with_it), spread(without)),
                    min(len(with_it), len(without)),
                )
        after = [
            states[State.AFTER][metric] - states[State.PLAYING][metric]
            for (kind, _), states in sorted(runs.items())
            if kind == "with"
            and metric in states.get(State.AFTER, {})
            and metric in states.get(State.PLAYING, {})
        ]
        # What the player does by itself over the same minutes is taken off.
        drift = [
            states[State.AFTER_NONE][metric] - states[State.PLAYING][metric]
            for (kind, _), states in sorted(runs.items())
            if kind == "none"
            and metric in states.get(State.AFTER_NONE, {})
            and metric in states.get(State.PLAYING, {})
        ]
        if after:
            base = statistics.median(drift) if drift else 0.0
            out[(Question.AFTER, metric)] = (
                statistics.median(after) - base,
                max(spread(after), spread(drift)),
                len(after),
            )
        casting = of("with", State.CASTING, metric)
        if casting:
            out[(Question.CASTING, metric)] = (
                statistics.median(casting),
                spread(casting),
                len(casting),
            )
    return out


def read_baseline(path: StrPath) -> dict[tuple[str, str], tuple[float, float]]:
    """{(question, metric): (value, noise)} of a kept baseline."""
    kept: dict[tuple[str, str], tuple[float, float]] = {}
    with open(path, encoding="utf-8") as table:
        for line in table:
            parts = line.rstrip("\n").split("\t")
            if len(parts) >= 3 and not line.startswith("#"):
                kept[(parts[0], parts[1])] = (
                    float(parts[2]),
                    float(parts[3]) if len(parts) > 3 else 0.0,
                )
    return kept


def verdict(
    table: StrPath,
    baseline: StrPath | None = None,
    write: StrPath | None = None,
    quiet: bool = False,
    tail: int | None = None,
    only_regressions: bool = False,
    also: StrPath | None = None,
) -> int:
    """The figures of `table`, held against `baseline` if there is one (1: a regression),
    kept as a baseline in `write` if asked. What is printed can be held back (`quiet`),
    cut to its last lines (`tail`) or to the regressions, and written to `also` as well."""
    now = figures(read(table))
    kept_figures = read_baseline(baseline) if baseline else {}
    lines: list[str] = []
    regressions: list[str] = []
    question_before: Question | None = None
    ordered = [
        ((question, metric), now[(question, metric)])
        for question in Question
        for metric in METRICS
        if (question, metric) in now
    ]
    for (question, metric), (value, noise, count) in ordered:
        if question != question_before:
            lines.append(f"\n{question} ({count} runs)")
            lines.append(f"  {'':<22} {'now':>10} {'noise':>8} {'baseline':>10} {'allowed':>9}")
            question_before = question
        name, absolute, share = METRICS[metric]
        line = f"  {name:<22} {value:>+10.2f} {noise:>8.2f}"
        if (question, metric) in kept_figures:
            kept, kept_noise = kept_figures[(question, metric)]
            # (The baseline's own runs were this far apart too: within that, nothing is said.)
            allowed = max(absolute, abs(kept) * share, noise, kept_noise)
            mark = ""
            if value > kept + allowed:
                mark = "  REGRESSION"
                regressions.append(
                    f"{question}: {name} {value:+.1f} against {kept:+.1f} (allowed +{allowed:.1f})"
                )
            elif value < kept - allowed:
                mark = "  better"
            line += f" {kept:>+10.2f} {allowed:>9.2f}{mark}"
        lines.append(line)
    if tail:
        lines = lines[-tail:]
    if only_regressions:
        lines = []
    if write:
        with open(write, "w", encoding="utf-8", newline="\n") as out:
            out.write(
                "# question\tmetric\tvalue\tnoise\truns  (foc_perf.py verdict --write-baseline)\n"
            )
            for (question, metric), (value, noise, count) in now.items():
                out.write(f"{question}\t{metric}\t{value:.3f}\t{noise:.3f}\t{count}\n")
        lines.append(f"\nbaseline written: {write}")
    if regressions:
        lines.append("\nREGRESSIONS:")
        lines.extend("  " + regression for regression in regressions)
    elif kept_figures:
        lines.append("\nno regression against the baseline")
    text = "\n".join(lines)
    if not quiet:
        print(text)
    if also:
        with open(also, "a", encoding="utf-8", newline="\n") as out:
            out.write(text + "\n")
    return 1 if regressions else 0

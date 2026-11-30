"""One state's line of the state audit, from what state_audit.sh gathered over its window:
the process's counters before and after (procfacts.ps1 -Counters), the threads' readout
(threads.ps1), what it holds (procstat.ps1) and its modules' count. Prints the line, and
appends the figures to a table (tab-separated: label, run, state, metric, value) that
perf_gate.py compares between builds.

    state_line.py <label> <run> <state> <before> <after> <t0> <t1> <threads.txt> <held> <modules> <table.tsv>
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # (python -I leaves the script's folder out)
import by_component  # noqa: E402

HELD = ["private_mb", "working_mb", "handles", "threads", "gdi", "user", "card_mb", "card_shared_mb"]


def main():
    label, run, state, before, after, t0, t1, threads_path, held, modules, table = sys.argv[1:12]
    a = before.split()
    b = after.split()
    seconds = float(t1) - float(t0)
    with open(threads_path, errors="replace") as readout:
        threads = by_component.read(readout)
    owners = by_component.sums(threads)
    ours = [figures for owner, figures in owners.items() if by_component.is_ours(owner)]
    figures = {
        "switches_s": sum(thread["switches"] for thread in threads),
        "cycles_m_s": sum(thread["cycles"] for thread in threads),
        "cpu_pct": (float(b[2]) - float(a[2])) / seconds * 100.0,
        "page_faults_s": (int(b[1]) - int(a[1])) / seconds,
        "modules": float(modules),
        "ours_threads": float(sum(figure["threads"] for figure in ours)),
        "ours_switches_s": sum(figure["switches"] for figure in ours),
        "ours_cycles_m_s": sum(figure["cycles"] for figure in ours),
    }
    for name, value in zip(HELD, held.split()):
        figures[name] = float(value)
    top = sorted(owners.items(), key=lambda item: -item[1]["cycles"])[:4]
    by = ", ".join(f"{owner} {figure['switches']:.0f}/s {figure['cycles']:.1f} Mc" for owner, figure in top)
    print(f"{label} | {state} | switches {figures['switches_s']:.0f}/s | cycles {figures['cycles_m_s']:.0f} M/s | "
          f"cpu {figures['cpu_pct']:.1f}% | page faults {figures['page_faults_s']:.0f}/s | "
          f"private {figures.get('private_mb', 0):.1f} MB | working {figures.get('working_mb', 0):.0f} MB | "
          f"handles {figures.get('handles', 0):.0f} | threads {figures.get('threads', 0):.0f} | "
          f"GDI {figures.get('gdi', 0):.0f} | USER {figures.get('user', 0):.0f} | "
          f"card {figures.get('card_mb', 0) + figures.get('card_shared_mb', 0):.0f} MB | modules {figures['modules']:.0f} | "
          f"ours: {figures['ours_threads']:.0f} threads {figures['ours_switches_s']:.0f}/s {figures['ours_cycles_m_s']:.1f} Mc | "
          f"most cycles: {by}")
    with open(table, "a", encoding="utf-8", newline="\n") as out:
        for name, value in figures.items():
            out.write(f"{label}\t{run}\t{state}\t{name}\t{value:.3f}\n")
        for owner, figure in owners.items():
            out.write(f"{label}\t{run}\t{state}\tby:{owner}:switches_s\t{figure['switches']:.3f}\n")
            out.write(f"{label}\t{run}\t{state}\tby:{owner}:cycles_m_s\t{figure['cycles']:.3f}\n")


if __name__ == "__main__":
    main()

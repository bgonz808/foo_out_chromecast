"""Run clang-tidy and the Clang Static Analyzer over the project's own sources, or over one part of
them, so that several machines can share the work (.github/workflows/build.yml).

The same check as building the `check` preset, without compiling: the same clang-tidy, the same
.clang-tidy, each file's command from the same compile_commands.json. Findings are errors.

usage: analyze.py <build-dir> [--part K/N] [--jobs J] [--arm64ec]

<build-dir>   a configured `check` build (cmake --preset check), its generated headers made
              (cmake --build --preset check --target foc_generated)
--part K/N    the Kth of N parts (1/3, 2/3, 3/3); together they are every file, each once
--jobs J      files at a time (default: one per processor)
--arm64ec     clang's warnings alone, on the sources as the ARM64EC build sees them: MSVC compiles
              that one, and has few of them. Nothing is compiled, here or for a later build.
"""

import argparse
import json
import os
import re
import subprocess  # nosec B404  # clang-tidy, an argument list, no shell
import sys
import time
from collections.abc import Sequence
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
from pathlib import Path

OURS = ("src", "tests", "tools")
SLOWEST_SHOWN = 8
# From this much of a part's time on, one file decides how long the part takes. A share, not
# seconds: it is the same on a fast machine and on a slow one.
ONE_FILE_DECIDES = 0.85

# Read as ARM64EC. The last target given counts; the header stands in for what clang lacks there.
# (The one check is there because clang-tidy does not start for the compiler's warnings alone. With
# all of them it takes five times as long, and says nothing that it does not say of x64.)
AS_ARM64EC = (
    "--checks=-*,clang-diagnostic-*,misc-misplaced-const",
    "--extra-arg=--target=arm64ec-pc-windows-msvc",
    "--extra-arg=-DFOC_ANALYSIS_ONLY",
    f"--extra-arg=/FI{Path(__file__).resolve().parent / 'analysis' / 'arm64ec.h'}",
)


@dataclass(frozen=True, kw_only=True, slots=True)
class Checked:
    """One file's analysis: whether it is clean, what was said of it, how long it took."""

    file: Path
    clean: bool
    said: str
    seconds: float


def sources(build: Path, root: Path) -> list[Path]:
    """The project's own files in the build's compile_commands.json, each once. clang-tidy runs a
    file once for every command listed for it, so a build listing several configurations would do
    the same work several times: refused."""
    commands = json.loads((build / "compile_commands.json").read_text(encoding="utf-8"))
    configurations = {
        found[1]
        for command in commands
        if (found := re.search(r'CMAKE_INTDIR=\\*"(\w+)', command["command"]))
    }
    if len(configurations) > 1:
        raise SystemExit(f"{build} lists {sorted(configurations)}: use the `check` preset's build")
    files = {Path(command["file"]).resolve() for command in commands}
    return sorted(
        file
        for file in files
        if file.is_relative_to(root) and file.relative_to(root).parts[0] in OURS
    )


def parts(sizes: dict[Path, int], count: int) -> list[list[Path]]:
    """The files in `count` parts of about the same size, each part's largest first: the largest
    file not yet placed goes to the part that has least. The same files give the same parts on
    every machine."""
    made: list[list[Path]] = [[] for _ in range(count)]
    held = [0] * count
    for file in sorted(sizes, key=lambda f: (-sizes[f], f.as_posix())):
        least = held.index(min(held))
        made[least].append(file)
        held[least] += sizes[file]
    return made


def part_named(text: str) -> tuple[int, int]:
    found = re.fullmatch(r"(\d+)/(\d+)", text)
    if not found or not 1 <= int(found[1]) <= int(found[2]):
        raise argparse.ArgumentTypeError(f"{text!r} is not K/N with K from 1 to N")
    return int(found[1]), int(found[2])


def clang_tidy_of(build: Path) -> str:
    """The clang-tidy the build was configured with."""
    cache = (build / "CMakeCache.txt").read_text(encoding="utf-8")
    found = re.search(r"^FOC_CLANG_TIDY:\w+=(.+)$", cache, re.MULTILINE)
    if not found:
        raise SystemExit(f"{build} was configured without clang-tidy: use the `check` preset")
    return found[1].strip()


def check(clang_tidy: str, build: Path, how: Sequence[str], file: Path) -> Checked:
    began = time.perf_counter()
    done = subprocess.run(  # nosec B603  # the build's own clang-tidy on a file of this repository
        [
            clang_tidy,
            "--quiet",
            "-p",
            str(build),
            "--extra-arg-before=--driver-mode=cl",
            *how,
            str(file),
        ],
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        check=False,
    )
    return Checked(
        file=file,
        clean=done.returncode == 0,
        said=(done.stdout + done.stderr).strip(),
        seconds=time.perf_counter() - began,
    )


def deciding(results: Sequence[Checked], seconds: float) -> Checked | None:
    """The file that decides how long these took together, if one does. Then more machines would
    wait for it all the same; dividing the file is what helps."""
    longest = max(results, key=lambda result: result.seconds)
    decides = len(results) > 1 and longest.seconds >= ONE_FILE_DECIDES * seconds
    return longest if decides else None


def main(arguments: Sequence[str]) -> int:
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    parser.add_argument("build", type=Path)
    parser.add_argument("--part", type=part_named, default=(1, 1), metavar="K/N")
    parser.add_argument("--jobs", type=int, default=os.cpu_count() or 1)
    parser.add_argument("--arm64ec", action="store_true")
    given = parser.parse_args(arguments)
    root = Path(__file__).resolve().parent.parent
    build = given.build.resolve()
    every = sources(build, root)
    part, count = given.part
    mine = parts({file: file.stat().st_size for file in every}, count)[part - 1]
    if not mine:
        raise SystemExit(f"part {part} of {count} has no files ({len(every)} in all)")
    print(f"part {part} of {count}: {len(mine)} of {len(every)} files, {given.jobs} at a time")
    clang_tidy = clang_tidy_of(build)
    how = AS_ARM64EC if given.arm64ec else ()
    began = time.perf_counter()
    with ThreadPoolExecutor(max_workers=given.jobs) as pool:
        results = list(pool.map(lambda file: check(clang_tidy, build, how, file), mine))
    took = time.perf_counter() - began
    failed = [result for result in results if not result.clean]
    for result in failed:
        print(f"\n==== {result.file.relative_to(root).as_posix()}\n{result.said}")
    print(f"\n{len(failed)} of {len(mine)} files with findings, {took:.0f} s")
    for result in sorted(results, key=lambda r: -r.seconds)[:SLOWEST_SHOWN]:
        print(f"{result.seconds:7.1f} s  {result.file.relative_to(root).as_posix()}")
    if slow := deciding(results, took):
        print(
            f"{'::warning::' if os.environ.get('GITHUB_ACTIONS') else ''}"
            f"{slow.file.relative_to(root).as_posix()} took {slow.seconds / took:.0%} of the time: "
            "dividing that file helps, another machine does not"
        )
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

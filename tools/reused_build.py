"""Does a build folder that is used again give the same DLL as a new one, after something that is
not ours changed? What cmake/OutsideHeaders.cmake is for, proved by building.

A header of the foobar2000 SDK is changed so that the DLL must differ, and given an old date, as an
update's files have. Then, each a whole build:

  new folder                 what the sources give
  used again, changed        must be what a new folder gives with that change
  used again, put back       must be what the sources give
  new folder, changed        to compare with

And a used folder has to compile as many files as a new one: one that it leaves out may not show in
the DLL this time.

usage: reused_build.py <arch> [--installed]

<arch>        x64 or arm64ec: one for each compiler
--installed   also change, and put back, a header of the C++ library, one of Windows and the dates
              of the compiler and the linker, and see that each is noticed. Those are the machine's
              own: only for one that is thrown away afterwards (.github/workflows/reused-build.yml)
"""

import argparse
import hashlib
import os
import re
import shutil
import subprocess  # nosec B404  # cmake, an argument list, no shell
import sys
import time
from collections.abc import Iterator, Sequence
from contextlib import contextmanager
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SDK_HEADER = ROOT / "third_party/foobar2000-sdk/foobar2000/SDK/output.h"
MARK = b"\n// tools/reused_build.py: put back when it ends\n"
# An export: the DLL is another one, whatever the compiler makes of the rest.
CHANGE = MARK + b'extern "C" __declspec(dllexport) inline const int foc_reused_build = 1;\n'
OLDER_BY = 90 * 24 * 60 * 60


class Folder:
    """A build folder of its own, so that nobody's is deleted."""

    def __init__(self, arch: str) -> None:
        self.arch = arch
        self.path = ROOT / "build" / f"reused-{arch}"

    def remove(self) -> None:
        if self.path.exists():
            shutil.rmtree(self.path)

    def build(self, what: str, target: str = "foo_out_chromecast") -> str:
        """Builds and tells what was said."""
        began = time.perf_counter()
        said = cmake("--build", str(self.path), "--config", "Release", "--target", target)
        took = time.perf_counter() - began
        print(f"{what:44} {compiled(said):4} compiled, {took:4.0f} s", flush=True)
        return said

    def build_new(self, what: str) -> str:
        self.remove()
        cmake("--preset", self.arch, "-B", str(self.path))
        return self.build(what)

    def digest(self) -> str:
        dll = self.path / "src/component/Release/foo_out_chromecast.dll"
        return hashlib.sha256(dll.read_bytes()).hexdigest()

    def watched(self, name: str) -> Path:
        """The header of that name which this build's compiler reads."""
        for line in (self.path / "outside/read.txt").read_text(encoding="utf-8").splitlines():
            if line.lower().endswith(name):
                return Path(line.split(" ", 1)[1])
        raise SystemExit(f"no header {name} is watched")

    def tool(self, name: str) -> Path:
        """The program this build has for that: the first, where there are several."""
        settings = (self.path / "outside/settings.cmake").read_text(encoding="utf-8")
        found = re.search(rf"set\({name} \[==\[([^;\]]+)", settings)
        if not found:
            raise SystemExit(f"outside/settings.cmake names no {name}")
        return Path(found[1])

    def compiler(self) -> Path:
        """What compiles: MSVC's cl.exe only starts the DLL that does."""
        program = self.tool("COMPILER")
        library = program.with_name("c1xx.dll")
        return library if library.exists() else program


def compiled(said: str) -> int:
    """How many files, by what the build said."""
    return len(re.findall(r"\] Building CXX", said))


def cmake(*arguments: str) -> str:
    done = subprocess.run(  # nosec B603 B607  # cmake as the build has it
        ["cmake", *arguments],
        cwd=ROOT,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        check=False,
    )
    if done.returncode != 0:
        raise SystemExit(f"cmake {' '.join(arguments)}\n{done.stdout}{done.stderr}")
    return done.stdout


@contextmanager
def changed(file: Path, added: bytes) -> Iterator[None]:
    """The file with something added and an older date; afterwards as it was, date and all."""
    was = file.stat()
    contents = file.read_bytes()
    try:
        if added:
            file.write_bytes(contents + added)
        os.utime(file, ns=(was.st_atime_ns, was.st_mtime_ns - OLDER_BY * 10**9))
        yield
    finally:
        if added:
            file.write_bytes(contents)
        os.utime(file, ns=(was.st_atime_ns, was.st_mtime_ns))


def installed_noticed(folder: Folder) -> list[str]:
    """Whether a change of what is installed is noticed, and its being put back: what was not."""
    missed = []
    for file, added, named in (
        (folder.watched("/include/vector"), b"\n// changed\n", "/include/vector"),
        (folder.watched("/um/winbase.h"), b"\n// changed\n", "/um/winbase.h"),
        (folder.compiler(), b"", "the compiler"),
        (folder.tool("OTHER_TOOLS"), b"", "the linker"),
    ):
        with changed(file, added):
            while_changed = folder.build(f"{file.name} changed", "foc_outside")
        put_back = folder.build(f"{file.name} put back", "foc_outside")
        for when, said in (("changed", while_changed), ("put back", put_back)):
            told = re.search(r"compiled again: (.*)", said)
            if not told or named not in told[1].lower():
                missed.append(f"{file} {when}: not noticed")
    return missed


def main(arguments: Sequence[str]) -> int:
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    parser.add_argument("arch", choices=("x64", "arm64ec"))
    parser.add_argument("--installed", action="store_true")
    given = parser.parse_args(arguments)
    left = SDK_HEADER.read_bytes()
    if MARK in left:  # stopped half-way the last time
        SDK_HEADER.write_bytes(left.split(MARK)[0])
    folder = Folder(given.arch)

    files = compiled(folder.build_new("new folder"))
    new = folder.digest()
    wrong = []
    if compiled(folder.build("used again, nothing changed")):
        wrong.append("compiled again with nothing changed")
    with changed(SDK_HEADER, CHANGE):
        again = compiled(folder.build("used again, the SDK's header changed"))
        used_changed = folder.digest()
    folder.build("used again, the SDK's header put back")
    used = folder.digest()
    if given.installed:
        wrong += installed_noticed(folder)
    with changed(SDK_HEADER, CHANGE):
        folder.build_new("new folder, the SDK's header changed")
        new_changed = folder.digest()

    if again != files:
        wrong.append(f"used again with a changed header: {again} files compiled, not all {files}")
    if new == new_changed:
        wrong.append("the change of the SDK's header does not show in the DLL: nothing is proved")
    if used_changed != new_changed:
        wrong.append("used again with a changed header: not the DLL a new folder gives")
    if used != new:
        wrong.append("used again with the header put back: not the DLL a new folder gives")
    for text in wrong:
        print(f"WRONG: {text}")
    if wrong:
        print(f"the folder is kept: {folder.path}")
        return 1
    folder.remove()
    print(f"the same DLLs, used again or new: {new[:16]}, with the change {new_changed[:16]}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

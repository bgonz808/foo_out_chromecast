"""What the component's DLL is made of, by feature.

    python -I tools/size/size_by_feature.py <the.pdb> <the lld map> [--top N] [--files]

The release is linked with link-time optimisation: every source file of ours and of
foobar2000's SDK becomes one object, so a linker map alone cannot say which file a
function came from. Two readings are put together here:

  code  - the symbol file's line tables (llvm-pdbutil dump -l): every stretch of code
          with the source file its function was written in. Summed by folder: ours
          (core/video/encode, component/pages, ...), foobar2000's SDK, the C++ library's
          templates as our code uses them (their headers), the C and C++ runtime.
          Code inlined into a function counts where that function is.
  data  - the linker's own map (lld-link /lldmap:<file>): the largest tables, strings
          and objects by name; a static object of ours or a library's table of
          constants is found here, not in the code.

Both come from linking once more into a folder of its own, with /lldmap: added and
/out:, /pdb: and /implib: pointed there (the link is the last line of
`ninja -C build/x64 -f build-Release.ninja -t commands src/component/Release/foo_out_chromecast.dll`);
nothing of the build is changed.
"""  # noqa: E501 (the --help text: the ninja command stays whole, to be copied)

import argparse
import os
import re
import shutil
import subprocess  # nosec B404  # llvm-pdbutil only, an argument list, no shell
import sys
from collections import defaultdict
from collections.abc import Callable, Mapping
from pathlib import Path

type StrPath = str | os.PathLike[str]

RANGE = re.compile(r"^\s+([0-9A-Fa-f]{4}):([0-9A-Fa-f]{8})-([0-9A-Fa-f]{8}), line/addr entries")
MODULE = re.compile(r"^Mod \d+ \| `(.*)`:")
SOURCE = re.compile(r"^(\S.*?)(?: \((?:MD5|SHA-1|SHA-256): [0-9A-Fa-f]+\))?\s*$")
MAP_LINE = re.compile(r"^([0-9a-f]{8}) ([0-9a-f]{8})\s+(\d+) (\s*)(.*)$")
CHUNK = re.compile(r"^(.*):\(([^)]*)\)\s*$")
OURS = re.compile(r"(?:^|/)src/((?:core|component)/)", re.IGNORECASE)


def feature_of(source: str) -> str:
    """The feature a source file belongs to."""
    path = source.replace("\\", "/")
    low = path.lower()
    ours = OURS.search(path)
    if ours:
        folders = path[ours.start(1) :].split("/")[:-1]  # core|component, folders...
        return "/".join(folders) if len(folders) > 1 else f"{folders[0]} (its own files)"
    if "foobar2000-sdk" in low or "/pfc/" in low or "libppui" in low:
        part = "pfc" if "/pfc/" in low else "libPPUI" if "libppui" in low else "SDK"
        return f"foobar2000 {part}"
    # (Before anything named "tools": the compiler's own headers live under .../VC/Tools/MSVC/.)
    if "/msvc/" in low and "/include/" in low:
        return "C++ library's templates, as our code uses them"
    if any(
        part in low
        for part in (
            "/vctools/crt/",
            "appcrt/",
            "desktopcrt/",
            "/minkernel/crts/",
            "/ucrt/",
            "vcruntime",
            "/crt/",
            "/math/",
        )
    ):
        return "C and C++ runtime (linked in)"
    if (
        "windows kits" in low
        or "windowssdkinc" in low
        or "/um/" in low
        or "/shared/" in low
        or "/winrt/" in low
    ):
        return "Windows SDK headers"
    if "/tests/" in low or "/tools/" in low:
        return "tests and tools"
    return "other: " + path.rsplit("/", 1)[-1][:50]


def code_by_source(pdb: Path) -> defaultdict[str, int]:
    """Bytes of code by source file, from the line tables."""
    tool = shutil.which("llvm-pdbutil") or r"C:\Program Files\LLVM\bin\llvm-pdbutil.exe"
    dumped = subprocess.run(  # nosec B603  # llvm-pdbutil, an argument list, no shell
        [tool, "dump", "-l", str(pdb)], capture_output=True, text=True, errors="replace", check=True
    )
    by_source: defaultdict[str, int] = defaultdict(int)
    source: str | None = None
    for line in dumped.stdout.splitlines():
        if MODULE.match(line):
            source = None
            continue
        found = RANGE.match(line)
        if found:
            if source is not None:
                by_source[source] += int(found[3], 16) - int(found[2], 16)
            continue
        if (
            line
            and not line[0].isspace()
            and not line.startswith(("=", "Mod "))
            and "Lines" not in line
        ):
            named = SOURCE.match(line)
            if named:
                source = named[1]
    return by_source


def read_map(
    map_path: StrPath,
) -> tuple[defaultdict[str, int], defaultdict[tuple[str, str], int]]:
    """(bytes by output section, bytes by named piece of data)."""
    sections: defaultdict[str, int] = defaultdict(int)
    data: defaultdict[tuple[str, str], int] = defaultdict(int)
    section = ""
    waiting: tuple[int, str] | None = None  # a piece with a size, until the name after it is read
    with open(map_path, encoding="utf-8", errors="replace") as lines:
        for line in lines:
            found = MAP_LINE.match(line.rstrip("\n"))
            if not found:
                continue
            size, indent, text = int(found[2], 16), len(found[4]), found[5]
            if indent == 0:
                section, waiting = text.strip(), None
                continue
            if CHUNK.match(text):
                sections[section] += size
                waiting = (size, section) if size else None
            elif waiting:
                if not waiting[1].startswith(".text"):
                    data[(waiting[1], text.strip())] += waiting[0]
                waiting = None
    return sections, data


def table[Key](
    sizes: Mapping[Key, int], top: int | None = None, name: Callable[[Key], str] = str
) -> str:
    total = sum(sizes.values()) or 1
    rows = sorted(sizes.items(), key=lambda item: -item[1])
    shown = rows if top is None else rows[:top]
    out = [f"{size:>10,}  {100 * size / total:5.1f}%  {name(key)}" for key, size in shown]
    if top is not None and len(rows) > top:
        rest = sum(size for _, size in rows[top:])
        out.append(f"{rest:>10,}  {100 * rest / total:5.1f}%  ({len(rows) - top} more)")
    out.append(f"{total:>10,}  100.0%  all")
    return "\n".join(out)


def main() -> int:
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    parser.add_argument("pdb")
    parser.add_argument("map")
    parser.add_argument("--top", type=int, default=20)
    parser.add_argument("--files", action="store_true")
    arguments = parser.parse_args()
    by_source = code_by_source(Path(arguments.pdb))
    sections, data = read_map(arguments.map)
    if not by_source or not sections:
        print("nothing read (a .pdb of the link, and its /lldmap file?)")
        return 2
    print("the DLL's sections (bytes):")
    print(table(sections))
    by_feature: defaultdict[str, int] = defaultdict(int)
    for source, size in by_source.items():
        by_feature[feature_of(source)] += size
    code = sum(size for name, size in sections.items() if name.startswith(".text"))
    by_feature["(code with no source line: thunks, padding, assembly)"] = max(
        code - sum(by_source.values()), 0
    )
    print(
        "\ncode by feature (where the function was written; inlined code counts with its caller):"
    )
    print(table(by_feature))
    print(f"\nthe {arguments.top} largest pieces of data (tables, strings, static objects):")
    print(table(data, arguments.top, lambda key: f"{key[0]:<7} {key[1][:120]}"))
    if arguments.files:
        print(f"\nthe {arguments.top} largest source files by code:")
        print(table(by_source, arguments.top, lambda source: source.replace("\\", "/")[-90:]))
    return 0


if __name__ == "__main__":
    sys.exit(main())

"""Our allocations by where they are made, from a FOC_ALLOC_SITES build's record (core/diagnostics/own_heap.h).

usage: python -I tools/soak/alloc_sites.py <alloc-sites.txt> <foo_out_chromecast.dll (its .pdb beside it)> [top]

Each recorded call stack is named from the PDB (llvm-symbolizer); the frames of operator new and the standard
library's allocation plumbing are passed over, so a stack is told by the first frame of our own code that asked.
Printed: allocations a second and bytes a second per place, largest first, with the two callers above it.
"""
import json
import pathlib
import subprocess
import sys

SYMBOLIZER = r"C:\Program Files\LLVM\bin\llvm-symbolizer.exe"
IMAGE_BASE = 0x180000000
# Frames that only carry an allocation through: operator new, the counting, the standard library's plumbing.
PLUMBING = ("operator new", "foc::own_heap::", "std::", "_Allocate", "_Big_allocation", "allocator<",
            "_Construct", "_Emplace", "_Reallocate", "_Resize", "_Insert", "_Tidy", "_Growmap", "_Assign",
            "_Copy", "_Buy", "_Reset_ptr", "fmt::", "__std_")


def symbolize(dll, offsets):
    """offset -> list of (function, file:line), innermost (inlined) first."""
    text = "\n".join(hex(IMAGE_BASE + o) for o in offsets)
    out = subprocess.run([SYMBOLIZER, "--obj=" + dll, "--output-style=JSON", "--relativenames", "--demangle"],
                         input=text, capture_output=True, text=True, check=True).stdout
    named = {}
    for line, offset in zip(out.splitlines(), offsets):
        frames = []
        for symbol in json.loads(line).get("Symbol", []):
            where = f"{pathlib.PurePath(symbol.get('FileName', '?')).name}:{symbol.get('Line', 0)}"
            frames.append((symbol.get("FunctionName", "?"), where))
        named[offset] = frames or [("?", "?")]
    return named


def short(function):
    """A function's name without its parameter list or return type."""
    head = function.split("(")[0]
    return head.split(" ")[-1] if " " in head else head


def main():
    record, dll = sys.argv[1], sys.argv[2]
    top = int(sys.argv[3]) if len(sys.argv) > 3 else 25
    lines = pathlib.Path(record).read_text(encoding="utf-8", errors="replace").splitlines()
    seconds = float(lines[0].split()[1])
    stacks = []
    ours = set()
    module = pathlib.Path(dll).name.lower()
    for line in lines[1:]:
        parts = line.split()
        count, size, frames = int(parts[0]), int(parts[1]), []
        for frame in parts[2:]:
            name, _, offset = frame.rpartition("+0x")
            if name.lower() == module:
                frames.append(int(offset, 16))
                ours.add(int(offset, 16))
            else:
                frames.append(name)
        stacks.append((count, size, frames))
    named = symbolize(dll, sorted(ours))
    places = {}
    for count, size, frames in stacks:
        chain = []
        for frame in frames:
            if isinstance(frame, int):
                chain.extend(named[frame])
            else:
                chain.append((frame, ""))
        asking = [f for f in chain if not any(p in f[0] for p in PLUMBING) and f[1]]
        if not asking:
            asking = [(chain[0][0] if chain else "?", "")]
        key = asking[0]
        callers = " < ".join(short(f[0]) for f in asking[1:3])
        place = places.setdefault(key, [0, 0, {}])
        place[0] += count
        place[1] += size
        place[2][callers] = place[2].get(callers, 0) + count
    total = sum(p[0] for p in places.values())
    print(f"{total} allocations in {seconds:.1f} s: {total / seconds:.0f} a second "
          f"({sum(p[1] for p in places.values()) / seconds / 1e6:.1f} MB a second)")
    for (function, where), (count, size, callers) in sorted(places.items(), key=lambda item: -item[1][0])[:top]:
        print(f"{count / seconds:8.1f}/s {size / max(count, 1):9.0f} B each  {short(function)}  ({where})")
        for chain, n in sorted(callers.items(), key=lambda item: -item[1])[:2]:
            if chain:
                print(f"{'':30}{n / seconds:6.1f}/s from {chain}")


if __name__ == "__main__":
    main()

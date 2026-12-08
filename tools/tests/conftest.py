"""The tools' own folders on the import path, as each tool has them when it runs (python -I
tools/soak/foc_perf.py puts its folder first): a test imports perf_gate as foc_perf does."""

import sys
from pathlib import Path

TOOLS = Path(__file__).resolve().parent.parent
for folder in (TOOLS, TOOLS / "soak", TOOLS / "size"):
    if str(folder) not in sys.path:
        sys.path.insert(0, str(folder))

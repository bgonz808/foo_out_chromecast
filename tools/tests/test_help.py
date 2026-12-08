"""Every tool answers --help, and foc_perf.py each of its commands: run as the tools are run
(python -I), with nothing more on the command line - nothing is measured, nothing launched."""

import subprocess  # nosec B404  # runs the tools themselves with this Python, no shell
import sys
from pathlib import Path

import foc_perf
import pytest

TOOLS = Path(__file__).resolve().parent.parent
# (a tool, words its help holds)
WITH_HELP = [
    ("soak/foc_perf.py", "The one door to the performance tools"),
    ("size/size_by_feature.py", "What the component's DLL is made of, by feature."),
    ("soak/route_costs.py", "python -I route_costs.py <results.tsv>"),
    ("soak/alloc_sites.py", "usage: python -I tools/soak/alloc_sites.py <alloc-sites.txt>"),
    ("flac_verify.py", "usage: flac_verify.py <foc_flac.exe> <work-dir> <tracks>"),
    ("gen_d2d_target_proxy.py", "usage: gen_stand_in.py <d2d1.h> <out.inc>"),
    ("soak/winreads.py", "Windows read directly (ctypes)"),
    ("soak/thread_readout.py", "threads.ps1 in Python (ctypes)"),
    ("soak/fault_watch.py", "faults.ps1 in Python (ctypes)"),
]
# Parts of foc_perf.py with no command line of their own: run, they do nothing.
MODULES = ["soak/perf_gate.py", "soak/leak_summary.py", "soak/by_component.py", "soak/symbols.py"]


def run_tool(tool: str, *arguments: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run(  # nosec B603  # this Python on a tool of this repository, no shell
        [sys.executable, "-I", str(TOOLS / tool), *arguments],
        capture_output=True,
        text=True,
        timeout=60,
        check=False,
    )


@pytest.mark.parametrize(("tool", "words"), WITH_HELP)
def test_tool_answers_help(tool: str, words: str) -> None:
    done = run_tool(tool, "--help")
    assert done.returncode == 0, done.stderr
    assert words in done.stdout
    assert done.stderr == ""


@pytest.mark.parametrize("module", MODULES)
def test_module_alone_does_nothing(module: str) -> None:
    done = run_tool(module, "--help")
    assert (done.returncode, done.stdout, done.stderr) == (0, "", "")


def test_foc_perf_offers_every_command() -> None:
    done = run_tool("soak/foc_perf.py", "--help")
    assert "{" + ",".join(foc_perf.Command) + "}" in done.stdout


@pytest.mark.parametrize("command", [command.value for command in foc_perf.Command])
def test_foc_perf_command_answers_help(command: str) -> None:
    done = run_tool("soak/foc_perf.py", command, "--help")
    assert done.returncode == 0, done.stderr
    assert done.stdout.startswith(f"usage: foc_perf.py {command} ")

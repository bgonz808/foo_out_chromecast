"""size_by_feature: sources placed by feature, the linker map read, the tables. llvm-pdbutil is
stood in for: nothing is run."""

import shutil
import subprocess  # nosec B404  # its run is stood in for below; nothing is run
import sys
from pathlib import Path

import pytest
import size_by_feature

MAP = (
    " Address  Size     Align Out     In      Symbol\n"
    "00001000 00000100  4096 .text\n"
    "00001000 00000080    16         a.obj:(.text$mn)\n"
    "00001000 00000000     1                 func\n"
    "00002000 00000200  4096 .rdata\n"
    "00002000 00000040    16         a.obj:(.rdata)\n"
    "00002000 00000000     1                 table_x\n"
    "00002040 00000010    16         b.obj:(.rdata)\n"
    "00002040 00000000     1                 table_x\n"
    "00002050 00000000    16         c.obj:(.rdata)\n"
    "00002050 00000000     1                 empty\n"
)
DUMP = (
    "                             Lines\n"
    "============================================================\n"
    "Mod 0000 | `C:\\x\\a.obj`:\n"
    "C:\\src\\foo\\src\\core\\video\\encode\\a.cpp (MD5: 0123ABCD)\n"
    "  0001:00001000-00001010, line/addr entries = 3\n"
    "  0001:00001020-00001040, line/addr entries = 2\n"
    "C:\\VS\\VC\\Tools\\MSVC\\14\\include\\vector (SHA-256: AB12)\n"
    "  0001:00002000-00002100, line/addr entries = 9\n"
    "Mod 0001 | `C:\\x\\b.obj`:\n"
    "  0001:00003000-00003010, line/addr entries = 1\n"
)


@pytest.mark.parametrize(
    ("source", "feature"),
    [
        (r"C:\src\foo\src\core\video\encode\a.cpp", "core/video/encode"),
        ("C:/x/src/component/b.cpp", "component (its own files)"),
        ("C:/x/foobar2000-sdk/pfc/x.h", "foobar2000 pfc"),
        ("C:/x/foobar2000-sdk/libPPUI/x.h", "foobar2000 libPPUI"),
        ("C:/x/foobar2000-sdk/sdk/x.h", "foobar2000 SDK"),
        ("C:/VS/VC/Tools/MSVC/14/include/vector", "C++ library's templates, as our code uses them"),
        ("D:/a/_work/vctools/crt/x.c", "C and C++ runtime (linked in)"),
        ("C:/Windows Kits/10/um/x.h", "Windows SDK headers"),
        ("C:/x/tests/t.cpp", "tests and tools"),
        ("C:/x/elsewhere/strange-file-name.cpp", "other: strange-file-name.cpp"),
    ],
)
def test_feature_of(source: str, feature: str) -> None:
    assert size_by_feature.feature_of(source) == feature


def test_read_map(tmp_path: Path) -> None:
    lldmap = tmp_path / "the.map"
    lldmap.write_text(MAP, encoding="utf-8")
    sections, data = size_by_feature.read_map(lldmap)
    assert dict(sections) == {".text": 0x80, ".rdata": 0x50}
    assert dict(data) == {(".rdata", "table_x"): 0x50}  # (code is not data; empty pieces are not)


def test_table() -> None:
    sizes = {"a": 10, "b": 30, "c": 5}
    assert size_by_feature.table(sizes, 2, str.upper).splitlines() == [
        "        30   66.7%  B",
        "        10   22.2%  A",
        "         5   11.1%  (1 more)",
        "        45  100.0%  all",
    ]
    assert size_by_feature.table({}) == "         1  100.0%  all"


def stand_in(monkeypatch: pytest.MonkeyPatch) -> list[list[str]]:
    """llvm-pdbutil's place taken: its line tables are DUMP. The command lines it was given."""
    asked: list[list[str]] = []

    def run(command: list[str], **_: object) -> subprocess.CompletedProcess[str]:
        asked.append(command)
        return subprocess.CompletedProcess(command, 0, DUMP, "")

    monkeypatch.setattr(shutil, "which", lambda name: None)
    monkeypatch.setattr(subprocess, "run", run)
    return asked


def test_code_by_source(monkeypatch: pytest.MonkeyPatch) -> None:
    asked = stand_in(monkeypatch)
    assert dict(size_by_feature.code_by_source(Path("the.pdb"))) == {
        "C:\\src\\foo\\src\\core\\video\\encode\\a.cpp": 0x10 + 0x20,
        "C:\\VS\\VC\\Tools\\MSVC\\14\\include\\vector": 0x100,
    }
    assert asked == [[r"C:\Program Files\LLVM\bin\llvm-pdbutil.exe", "dump", "-l", "the.pdb"]]


def test_main(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    stand_in(monkeypatch)
    lldmap = tmp_path / "the.map"
    lldmap.write_text(MAP, encoding="utf-8")
    monkeypatch.setattr(sys, "argv", ["size_by_feature.py", "the.pdb", str(lldmap), "--files"])
    assert size_by_feature.main() == 0
    out = capsys.readouterr().out
    assert "\ncode by feature (where the function was written;" in out
    assert "       256   84.2%  C++ library's templates, as our code uses them\n" in out
    assert "        48   15.8%  core/video/encode\n" in out
    # The section holds 128 bytes of code, the line tables 304: none without a source line.
    assert "         0    0.0%  (code with no source line: thunks, padding, assembly)\n" in out
    assert "\nthe 20 largest source files by code:\n" in out


def test_main_with_nothing_read(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    stand_in(monkeypatch)
    empty = tmp_path / "empty.map"
    empty.write_text("", encoding="utf-8")
    monkeypatch.setattr(sys, "argv", ["size_by_feature.py", "the.pdb", str(empty)])
    assert size_by_feature.main() == 2
    assert capsys.readouterr().out == "nothing read (a .pdb of the link, and its /lldmap file?)\n"

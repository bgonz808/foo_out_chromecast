"""The fetch-files action's script (.github/actions/fetch-files), on small archives made here."""

import hashlib
import importlib.util
import io
import tarfile
from compression import zstd
from pathlib import Path
from types import ModuleType

import pytest

ACTION = Path(__file__).resolve().parent.parent.parent / ".github" / "actions" / "fetch-files"
FILES = [
    "bin/one.exe",
    "bin/two.exe",
    "bin/three.dll",
    "lib/first.lib",
    "lib/tool/1/include/a.h",
    "lib/tool/1/include/sub/b.h",
    "lib/tool/1/lib/c.lib",
    "share/last.txt",
]


@pytest.fixture(scope="module")
def script() -> ModuleType:
    spec = importlib.util.spec_from_file_location("fetch_files", ACTION / "fetch_files.py")
    assert spec is not None and spec.loader is not None
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def packed(names: list[str], top: str = "release-1/", cut: int | None = None) -> bytes:
    """A .tar.zst of files that hold their own names; `cut`: only so many bytes of the tar."""
    made = io.BytesIO()
    with tarfile.open(fileobj=made, mode="w") as tar:
        for name in names:
            member = tarfile.TarInfo(top + name)
            member.size = len(name)
            tar.addfile(member, io.BytesIO(name.encode()))
    return zstd.compress(made.getvalue()[:cut])


def written(folder: Path) -> set[str]:
    return {f.relative_to(folder).as_posix() for f in folder.rglob("*") if f.is_file()}


@pytest.mark.parametrize(
    ("patterns", "wanted"),
    [
        (["bin/one.exe"], {"bin/one.exe"}),
        (["bin/*.exe", "share/last.txt"], {"bin/one.exe", "bin/two.exe", "share/last.txt"}),
        (["lib/tool/*/include/**"], {"lib/tool/1/include/a.h", "lib/tool/1/include/sub/b.h"}),
        (["**/*.lib"], {"lib/first.lib", "lib/tool/1/lib/c.lib"}),
        (["**"], set(FILES)),
    ],
)
def test_the_files_that_match_and_no_others(
    script: ModuleType, tmp_path: Path, patterns: list[str], wanted: set[str]
) -> None:
    taken = script.unpack(packed(FILES), tmp_path, patterns, 1)
    assert written(tmp_path) == wanted
    assert {file.relative_to(tmp_path).as_posix() for file in taken} == wanted
    assert all((tmp_path / name).read_text("utf-8") == name for name in wanted)


def test_it_reads_no_further_than_the_last_folder_wanted(
    script: ModuleType, tmp_path: Path
) -> None:
    # (each file takes two blocks of 512 bytes: this archive breaks off inside lib/first.lib)
    broken = packed(FILES, cut=3 * 1024 + 700)
    script.unpack(broken, tmp_path / "in", ["bin/*.exe"], 1)
    assert written(tmp_path / "in") == {"bin/one.exe", "bin/two.exe"}
    with pytest.raises(tarfile.ReadError):
        script.unpack(broken, tmp_path / "all", ["bin/*.exe", "share/last.txt"], 1)


def test_a_pattern_without_a_file_is_named(script: ModuleType, tmp_path: Path) -> None:
    with pytest.raises(SystemExit, match="bin/no-such"):
        script.unpack(packed(FILES), tmp_path, ["bin/one.exe", "bin/no-such*"], 1)


def test_the_leading_folders_left_out(script: ModuleType, tmp_path: Path) -> None:
    script.unpack(packed(FILES, top=""), tmp_path / "none", ["bin/one.exe"], 0)
    script.unpack(packed(FILES, top="a/b/"), tmp_path / "two", ["bin/one.exe"], 2)
    assert written(tmp_path / "none") == written(tmp_path / "two") == {"bin/one.exe"}


def test_a_path_out_of_the_folder_is_refused(script: ModuleType, tmp_path: Path) -> None:
    with pytest.raises(tarfile.FilterError):
        script.unpack(packed(["bin/../../x.txt"]), tmp_path / "in", ["**"], 1)
    assert not (tmp_path / "x.txt").exists()


def test_the_digest_is_checked_first(script: ModuleType, tmp_path: Path) -> None:
    archive = tmp_path / "a.tar.zst"
    archive.write_bytes(packed(FILES))
    digest = hashlib.sha256(archive.read_bytes()).hexdigest()
    to = tmp_path / "to"
    given = ["--to", str(to), archive.as_uri(), "bin/one.exe"]
    with pytest.raises(SystemExit, match=digest):
        script.main(["--sha256", "0" * 64, *given])
    assert not to.exists()
    assert script.main(["--sha256", digest.upper(), *given]) == 0
    assert written(to) == {"bin/one.exe"}

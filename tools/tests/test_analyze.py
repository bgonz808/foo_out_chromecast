"""analyze: which files it takes and how it parts them - and, with a stand-in for clang-tidy, that a
finding in any file fails the part it is in."""

import argparse
import json
import sys
from collections.abc import Sequence
from pathlib import Path

import analyze
import pytest

ROOT = Path(__file__).resolve().parent.parent.parent
OURS = [ROOT / "tools" / "analyze.py", ROOT / "tools" / "flac_verify.py"]


def build_with(folder: Path, files: list[tuple[Path, str]], clang_tidy: str = "tidy") -> Path:
    commands = [
        {"file": str(file), "command": f'cl -DCMAKE_INTDIR=\\"{configuration}\\" {file}'}
        for file, configuration in files
    ]
    (folder / "compile_commands.json").write_text(json.dumps(commands), encoding="utf-8")
    (folder / "CMakeCache.txt").write_text(f"FOC_CLANG_TIDY:FILEPATH={clang_tidy}\n", "utf-8")
    return folder


@pytest.mark.parametrize("count", [1, 2, 3, 7])
def test_the_parts_are_every_file_once(count: int) -> None:
    sizes = {Path(f"file{number}.cpp"): (number * 37) % 101 for number in range(40)}
    made = analyze.parts(sizes, count)
    assert len(made) == count
    assert sorted(file for part in made for file in part) == sorted(sizes)
    assert made == analyze.parts(dict(reversed(sizes.items())), count)  # (whatever their order)


def test_the_largest_files_go_apart_and_first() -> None:
    sizes = {Path("a"): 100, Path("b"): 90, Path("c"): 10, Path("d"): 5}
    assert analyze.parts(sizes, 2) == [[Path("a"), Path("d")], [Path("b"), Path("c")]]


def test_only_our_own_files_each_once(tmp_path: Path) -> None:
    outside = ROOT / "third_party" / "sdk.cpp"
    build = build_with(tmp_path, [(OURS[0], "Debug"), (OURS[0], "Debug"), (outside, "Debug")])
    assert analyze.sources(build, ROOT) == [OURS[0]]


def test_a_build_of_several_configurations_is_refused(tmp_path: Path) -> None:
    build = build_with(tmp_path, [(OURS[0], "Debug"), (OURS[0], "Release")])
    with pytest.raises(SystemExit, match="Debug.*Release"):
        analyze.sources(build, ROOT)


@pytest.mark.parametrize("text", ["0/3", "4/3", "1", "1/0", "a/b", "1/3/5"])
def test_a_part_that_is_none_is_refused(text: str) -> None:
    with pytest.raises(argparse.ArgumentTypeError):
        analyze.part_named(text)


def test_a_finding_fails_the_part_it_is_in(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    build = build_with(tmp_path, [(file, "Debug") for file in OURS], sys.executable)

    def said(_tidy: str, _build: Path, _how: Sequence[str], file: Path) -> analyze.Checked:
        bad = file.name == "flac_verify.py"
        return analyze.Checked(file=file, clean=not bad, said="a finding", seconds=1.0)

    monkeypatch.setattr(analyze, "check", said)
    ends = [analyze.main([str(build), "--part", f"{part}/2"]) for part in (1, 2)]
    assert sorted(ends) == [0, 1]
    assert "==== tools/flac_verify.py\na finding" in capsys.readouterr().out
    assert analyze.main([str(build)]) == 1


def test_a_failing_clang_tidy_is_a_finding(tmp_path: Path) -> None:
    # (this Python refuses clang-tidy's arguments: an exit code that is not 0)
    result = analyze.check(sys.executable, tmp_path, (), OURS[0])
    assert not result.clean
    assert result.said


@pytest.mark.parametrize(("longest", "told"), [(50.0, False), (84.0, False), (90.0, True)])
def test_a_file_that_decides_the_time_is_told(longest: float, told: bool) -> None:
    files = [
        analyze.Checked(file=Path(name), clean=True, said="", seconds=seconds)
        for name, seconds in (("small", 10.0), ("large", longest), ("other", 30.0))
    ]
    slow = analyze.deciding(files, 100.0)
    assert (slow.file.name if slow else None) == ("large" if told else None)
    assert analyze.deciding(files[1:2], longest) is None  # alone there is nothing to divide among


def test_a_part_without_files_is_refused(tmp_path: Path) -> None:
    build = build_with(tmp_path, [(OURS[0], "Debug")])
    with pytest.raises(SystemExit, match="part 2 of 2 has no files"):
        analyze.main([str(build), "--part", "2/2"])

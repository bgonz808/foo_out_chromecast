"""Take the files that are wanted out of a .tar.zst, and leave the rest of it alone.

usage: fetch_files.py --sha256 DIGEST --to FOLDER [--strip N] URL PATTERN [PATTERN ...]

URL          the archive
PATTERN      a path inside it, with * for any name and ** for any folders; one that matches no
             file is an error
--sha256     the archive's digest, checked before anything in it is read
--to         where the files go, with their folders
--strip N    the leading folders to leave out, before the patterns are compared (default: 1, the
             one folder that release archives hold everything in)

The archive is unpacked as a stream, and only the wanted files are written. A .tar.zst has no index,
so it is decoded from its start, but no further than needed: an archive made from a folder has each
folder's files together, so one that has been passed is complete. (Python 3.14, for its zstd.)
"""

import argparse
import hashlib
import io
import itertools
import subprocess  # nosec B404  # curl, an argument list, no shell
import sys
import tarfile
import time
from collections.abc import Sequence
from compression import zstd
from pathlib import Path, PurePosixPath

BLOCK = 1 << 20


def download(url: str, sha256: str) -> bytes:
    """The archive, once its digest is the one expected."""
    curl = ["curl", "--fail", "--location", "--silent", "--show-error", "--retry", "3", url]
    done = subprocess.run(curl, stdout=subprocess.PIPE, check=False)  # nosec B603
    if done.returncode != 0:
        raise SystemExit(f"could not download {url}")
    if (actual := hashlib.sha256(done.stdout).hexdigest()) != sha256.lower():
        raise SystemExit(f"{url} is not the file expected: its SHA-256 is {actual}")
    return done.stdout


def home(pattern: str) -> PurePosixPath:
    """The folder that holds all a pattern can match (for a path without wildcards, the file)."""
    parts = PurePosixPath(pattern).parts
    return PurePosixPath(*itertools.takewhile(lambda part: not set(part) & set("*?["), parts))


def unpack(archive: bytes, folder: Path, patterns: Sequence[str], strip: int) -> list[Path]:
    """The files that match a pattern, written into `folder`."""
    unmatched = set(patterns)
    ahead = {home(pattern) for pattern in patterns}
    inside: set[PurePosixPath] = set()
    taken: list[Path] = []
    # An archive may be packed with a window larger than zstd allows unasked (LLVM's: 1 GiB).
    window = zstd.DecompressionParameter.window_log_max
    with (
        zstd.open(io.BytesIO(archive), options={window: window.bounds()[1]}) as stream,
        tarfile.open(fileobj=stream, mode="r|", bufsize=BLOCK) as tar,
    ):
        for member in tar:
            path = PurePosixPath(*PurePosixPath(member.name).parts[strip:])
            now = {folder for folder in ahead if path.is_relative_to(folder)}
            ahead -= inside - now  # (entered before, left now)
            if not ahead:
                break
            inside = now
            matched = {pattern for pattern in patterns if path.full_match(pattern)}
            if not matched or not member.isreg():
                continue
            tar.extract(member.replace(name=path.as_posix(), deep=False), folder, filter="data")
            unmatched -= matched
            taken.append(folder / path)
    if unmatched:
        raise SystemExit(f"nothing in the archive matches {', '.join(sorted(unmatched))}")
    return taken


def main(arguments: Sequence[str]) -> int:
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    parser.add_argument("--sha256", required=True)
    parser.add_argument("--to", type=Path, required=True)
    parser.add_argument("--strip", type=int, default=1)
    parser.add_argument("url")
    parser.add_argument("patterns", nargs="+", metavar="pattern")
    given = parser.parse_args(arguments)
    began = time.perf_counter()
    archive = download(given.url, given.sha256)
    fetched = time.perf_counter()
    taken = unpack(archive, given.to, given.patterns, given.strip)
    ended = time.perf_counter()
    megabytes = sum(file.stat().st_size for file in taken) / 1e6
    print(f"{len(archive) / 1e6:.0f} MB fetched and checked in {fetched - began:.1f} s")
    print(f"{len(taken)} files, {megabytes:.0f} MB, unpacked in {ended - fetched:.1f} s")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

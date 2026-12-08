"""winreads on this test run's own process (it reads, never touches) - and terminate's refusal of a
pattern that could reach a player other than the sandbox. Windows only, like the readers."""

import ctypes
import dataclasses
import os
import sys
import threading
import uuid

import pytest
import winreads

pytestmark = pytest.mark.skipif(sys.platform != "win32", reason="Windows' own calls")


@pytest.mark.parametrize(
    ("value", "digits", "printed"),
    [
        (2.5, 0, "3"),
        (3.5, 0, "4"),
        (-2.5, 0, "-3"),
        (1.25, 1, "1.3"),
        (0.0, 0, "0"),
        (12.3456, 3, "12.346"),
    ],
)
def test_numbers_print_as_dotnet_did(value: float, digits: int, printed: str) -> None:
    # .NET's "F<n>" rounds a midpoint away from zero; Python's format would print 2.5 as "2".
    assert winreads.fixed(value, digits) == printed


def test_this_process_is_in_the_systems_list() -> None:
    mine = next(r for r in winreads.processes() if r.pid == os.getpid())
    assert mine.image.lower().startswith("python")
    assert threading.get_native_id() in mine.threads
    assert mine.handles > 0 and mine.working_set > 0 and mine.private_bytes > 0


def test_a_pattern_that_matches_nothing_reads_gone() -> None:
    nowhere = f"*no-such-folder-{uuid.uuid4().hex}*"
    assert winreads.find(nowhere) is None
    for reader in (
        winreads.procstat,
        winreads.procfacts,
        winreads.procfacts_counters,
        winreads.handles,
    ):
        assert reader(nowhere) == "gone"
    assert winreads.terminate(nowhere) == 0


@pytest.mark.parametrize("like", ["*", "", "**", "?*?", " * "])
def test_terminate_refuses_a_pattern_that_names_no_folder(like: str) -> None:
    with pytest.raises(ValueError, match="names no folder"):
        winreads.terminate(like)


def test_this_process_modules_and_threads() -> None:
    names = [name.lower() for name in winreads.module_names(os.getpid())]
    assert "ntdll.dll" in names and any(name.startswith("python") for name in names)
    kernel32 = ctypes.WinDLL("kernel32")
    kernel32.GetCurrentThread.restype = ctypes.c_void_p
    kernel32.SetThreadDescription.argtypes = [ctypes.c_void_p, ctypes.c_wchar_p]
    kernel32.SetThreadDescription(kernel32.GetCurrentThread(), "winreads test thread")
    assert winreads.thread_description(threading.get_native_id()) == "winreads test thread"


def test_handle_kinds_are_named() -> None:
    names = set(winreads.handle_type_names().values())
    assert {"Event", "File", "Process", "Thread"} <= names


def test_card_memory_is_named_fields_or_none() -> None:
    card = winreads.card_memory(os.getpid())
    if card is not None:
        assert card.dedicated_mb >= 0 and card.shared_mb >= 0
    # Not a tuple: neither made nor unpacked by position.
    with pytest.raises(TypeError):
        winreads.CardMemory(1.0, 2.0)  # type: ignore[call-arg]
    assert not hasattr(winreads.CardMemory(dedicated_mb=1.0, shared_mb=2.0), "__iter__")
    assert dataclasses.is_dataclass(winreads.CardMemory)


def test_a_hidden_desktop_opens_and_closes() -> None:
    desktop = winreads.HiddenDesktop(f"winreads-test-{uuid.uuid4().hex[:8]}")
    assert desktop.handle
    desktop.close()
    assert desktop.handle is None
    desktop.close()  # (twice is fine)

"""-o verbose=<syslog level> * 100 + <stderr level>, and --verbose for the commands.

A syslog level above the stderr level must not leak informational
messages to stderr: the mount service runs altfs with verbose=200 so
that the journal, which records both, gets each message once. Only
stderr is checked here; syslog is checked on a real system by
tests/realdrive/service-check.sh.

Debug messages carry the level in their ID: D is level 3, C level 4, B
level 5 and A level 6. A verbose level shows its own letter and the lower
ones, so only the noisy messages demoted to C/B/A stay out of a busy log.

Most mounts fail on purpose (an unformatted tape), which gives both
informational and error messages without a daemon to clean up; the debug
level test mounts a formatted volume to exercise file read/write requests.
"""

import re
import subprocess

import pytest

from common.altfs import (
    format_tape,
    mount_tape_foreground,
    try_mount_tape,
    umount_tape_foreground,
)

INFO = re.compile(r"\bA[A-Z]{2}[0-9A-Z]{4}I\b")
ERROR = re.compile(r"\bA[A-Z]{2}[0-9A-Z]{4}E\b")


@pytest.fixture
def unformatted(tmp_path):
    tape = tmp_path / "tape"
    tape.mkdir()
    mnt = tmp_path / "mnt"
    mnt.mkdir()
    return tape, mnt


@pytest.mark.parametrize("opts, info", [
    ((), True),                  # default verbose=2
    (("verbose=200",), False),   # syslog INFO, stderr ERR
    (("verbose=202",), True),
    (("quiet",), False),
])
def test_stderr_level(unformatted, opts, info):
    tape, mnt = unformatted
    r = try_mount_tape(tape, mnt, extra_opts=opts)
    assert r.returncode != 0
    assert ERROR.search(r.stderr), r.stderr
    assert bool(INFO.search(r.stderr)) == info, r.stderr


DEBUG_D = re.compile(r"\bA[A-Z]{2}[0-9A-Z]{4}D\b")
DEBUG_C = re.compile(r"\bA[A-Z]{2}[0-9A-Z]{4}C\b")
DEBUG_B = re.compile(r"\bA[A-Z]{2}[0-9A-Z]{4}B\b")
DEBUG_A = re.compile(r"\bA[A-Z]{2}[0-9A-Z]{4}A\b")


def _format(tmp_path, *args):
    tape = tmp_path / "tape"
    tape.mkdir(exist_ok=True)
    return subprocess.run(
        ["mkaltfs", "-e", "file", "-d", str(tape), "-s", "VERB00", "-n", "verbose", "-f", *args],
        capture_output=True, text=True, timeout=120,
    )


@pytest.mark.parametrize("args, info, debug", [
    ((), True, False),               # default: informational, no debug
    (("--verbose=3",), True, True),  # level 3 (D) debug messages appear
    (("--verbose=0",), False, False),
    (("-q",), False, False),
])
def test_command_verbose(tmp_path, args, info, debug):
    r = _format(tmp_path, *args)
    assert r.returncode == 0, r.stderr
    assert bool(INFO.search(r.stderr)) == info, r.stderr
    assert bool(DEBUG_D.search(r.stderr)) == debug, r.stderr


@pytest.mark.parametrize("value, c, b", [
    ("3", False, False),
    ("4", True, False),
    ("5", True, True),
    ("6", True, True),
])
def test_command_verbose_debug_levels(tmp_path, value, c, b):
    """Each verbose level adds its own debug letter and not the deeper ones."""
    r = _format(tmp_path, f"--verbose={value}")
    assert r.returncode == 0, r.stderr
    assert DEBUG_D.search(r.stderr), r.stderr
    assert bool(DEBUG_C.search(r.stderr)) == c, r.stderr
    assert bool(DEBUG_B.search(r.stderr)) == b, r.stderr
    if value != "6":
        assert not DEBUG_A.search(r.stderr), r.stderr


def test_indextool_debug_levels(tmp_path):
    """The read path shows D, then C, B and finally A (per-block read return)."""
    tape = tmp_path / "tape"
    tape.mkdir()
    r = _format(tmp_path)
    assert r.returncode == 0, r.stderr
    for value, c, b, a in [
        ("3", False, False, False),
        ("4", True, False, False),
        ("5", True, True, False),
        ("6", True, True, True),
    ]:
        r = subprocess.run(
            ["altfsindextool", "-e", "file", "-d", str(tape),
             "--output-dir", str(tmp_path), f"--verbose={value}"],
            capture_output=True, text=True, timeout=120,
        )
        assert r.returncode == 0, (value, r.stderr)
        assert DEBUG_D.search(r.stderr), (value, r.stderr)
        assert bool(DEBUG_C.search(r.stderr)) == c, (value, r.stderr)
        assert bool(DEBUG_B.search(r.stderr)) == b, (value, r.stderr)
        assert bool(DEBUG_A.search(r.stderr)) == a, (value, r.stderr)


@pytest.mark.mount
def test_mount_verbose_filters_read_write_requests(tmp_path):
    """ALB0122C/ALB0124C trace every read/write request and start at level 4."""
    tape = tmp_path / "tape"
    mnt = tmp_path / "mnt"
    tape.mkdir()
    mnt.mkdir()
    format_tape(tape)
    log_path = tmp_path / "altfs-foreground.log"

    def mount_and_log(level, action):
        log_path.unlink(missing_ok=True)
        proc = mount_tape_foreground(
            tape, mnt, extra_opts=(f"verbose={level}",))
        try:
            action()
        finally:
            assert umount_tape_foreground(proc, mnt) == 0
        return log_path.read_text(errors="replace")

    # Level 3: the write request runs, but the C-level request traces stay out.
    log3 = mount_and_log(3, lambda: (mnt / "probe.txt").write_text("hello\n"))
    assert DEBUG_D.search(log3), log3
    assert not DEBUG_C.search(log3), log3

    # Level 4: read the file back after a remount and write another; both
    # per-request C messages appear while B and A stay hidden.
    def read_and_write():
        assert (mnt / "probe.txt").read_text() == "hello\n"
        (mnt / "probe2.txt").write_text("again\n")

    log4 = mount_and_log(4, read_and_write)
    assert DEBUG_D.search(log4), log4
    assert re.search(r"\bALB0122C\b", log4), log4
    assert re.search(r"\bALB0124C\b", log4), log4
    assert not DEBUG_B.search(log4), log4
    assert not DEBUG_A.search(log4), log4


def test_command_quiet_and_verbose_conflict(tmp_path):
    r = _format(tmp_path, "-q", "--verbose=3")
    assert r.returncode != 0
    assert "AMK0081E" in r.stderr, r.stderr


@pytest.mark.parametrize("option", ["-t", "--trace", "--syslogtrace", "-x", "--fulltrace"])
def test_trace_options_are_gone(tmp_path, option):
    """The trace shorthands were removed; getopt rejects them."""
    r = _format(tmp_path, option)
    assert r.returncode != 0, r.stderr


def test_mount_trace_options_are_gone(unformatted):
    """-o trace and -o fulltrace are not mount options any more; FUSE rejects them."""
    tape, mnt = unformatted
    for opt in ("trace", "fulltrace", "syslogtrace"):
        r = try_mount_tape(tape, mnt, extra_opts=(opt,))
        assert r.returncode != 0, r.stderr


@pytest.mark.parametrize("value", ["abc", "3x", "", "-1"])
def test_command_verbose_rejects_non_numbers(tmp_path, value):
    r = _format(tmp_path, f"--verbose={value}")
    assert r.returncode != 0
    assert "AMK0086E" in r.stderr, r.stderr


def test_command_verbose_above_debug_is_clamped(tmp_path):
    """Nothing logs above level 6 (A); a higher number is clamped with a warning."""
    r = _format(tmp_path, "--verbose=7")
    assert r.returncode == 0, r.stderr
    assert "ALG0025W" in r.stderr, r.stderr
    assert DEBUG_D.search(r.stderr), r.stderr
    assert DEBUG_C.search(r.stderr), r.stderr
    assert DEBUG_B.search(r.stderr), r.stderr

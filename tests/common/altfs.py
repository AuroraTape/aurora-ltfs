"""Format / mount / umount helpers for the altfs file backend.

Used by the module-scoped mounted_tape fixture in tests/conftest.py
and by tests that need to cycle through multiple mounts (e.g. the
index round-trip test). LTFS tape serial is fixed-width: exactly 6
characters.

ALTFS_TEST_MOUNT_OPTS, when set, is passed as one more `-o` to every
mount made through these helpers, e.g. ALTFS_TEST_MOUNT_OPTS=backend=fskit
to run the suite over macFUSE's FSKit backend instead of its kext.

Mounts are detached with fusermount -u on Linux and with umount on macOS.
"""

import os
import re
import signal
import subprocess
import sys
import time

_READY_TIMEOUT = 5.0
# Teardown can be slow: the final index flush on unmount takes a while
# on coverage builds or a loaded CI machine.
_TEARDOWN_TIMEOUT = 30.0
_POLL_INTERVAL = 0.1

# Exit codes of the LTFS command-line tools (src/libltfs/ltfs_error.h).
LTFSCK_NO_ERRORS = 0x00
LTFSCK_CORRECTED = 0x01
LTFSCK_UNCORRECTED = 0x04
LTFSCK_OPERATIONAL_ERROR = 0x08
LTFSCK_USAGE_SYNTAX_ERROR = 0x10
MKLTFS_UNFORMATTED = 0x01


def _wait_until(predicate, timeout=_READY_TIMEOUT, interval=_POLL_INTERVAL):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if predicate():
            return True
        time.sleep(interval)
    return False


# The process of macFUSE's FSKit module. There is one for all the FSKit
# volumes of the user, so killing it takes every macFUSE FSKit mount down.
_MACFUSE_FSKIT_MODULE = "io.macfuse.app.fsmodule.macfuse"


def _unmount(mnt, timeout=_TEARDOWN_TIMEOUT):
    """One attempt to detach a FUSE mount; returns the CompletedProcess.

    Linux: fusermount -u. macOS: umount, which on macFUSE's FSKit backend
    blocks for good when the altfs process serving the volume is gone
    (macfuse/macfuse#1201) until the module process is killed. umount runs
    in the background; when it has not returned after a moment the module
    process is killed, which lets it finish. A live volume unmounts well
    before that and nothing is killed.
    """
    if sys.platform != "darwin":
        return subprocess.run(["fusermount", "-u", str(mnt)],
                              capture_output=True, text=True, check=False)
    umount = subprocess.Popen(["umount", str(mnt)],
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    try:
        out, err = umount.communicate(timeout=2.0)
    except subprocess.TimeoutExpired:
        subprocess.run(["pkill", "-KILL", "-f", _MACFUSE_FSKIT_MODULE], check=False)
        try:
            out, err = umount.communicate(timeout=timeout)
        except subprocess.TimeoutExpired:
            umount.kill()
            raise RuntimeError(f"umount did not return: {mnt}")
    return subprocess.CompletedProcess(umount.args, umount.returncode, out, err)


def _is_mounted(mnt):
    """Whether mnt is mounted.

    On macOS the mount table is read instead of stat'ing the mount point,
    as os.path.ismount() does: on macFUSE's FSKit backend that stat blocks
    for good once the altfs process serving the volume is gone. The table
    lists the path as is, so a path with a space in it would not be found;
    the test directories have none.
    """
    if sys.platform != "darwin":
        return os.path.ismount(mnt)
    table = subprocess.run(["mount"], capture_output=True, text=True).stdout
    paths = {str(mnt), os.path.realpath(mnt)}
    return any(f" on {p} " in table for p in paths)


def _detach_mount(mnt, timeout=_TEARDOWN_TIMEOUT):
    """Detach a FUSE mount, retrying the unmount until it takes.

    fusermount -u can fail transiently (EBUSY) while the kernel still
    has an operation on the mount in flight. A silent single shot
    here used to leak a live mount + daemon into later tests whenever
    that race hit, so failing to detach is an error.
    """
    last = None

    def _try_detach():
        nonlocal last
        if not _is_mounted(mnt):
            return True
        last = _unmount(mnt)
        return not _is_mounted(mnt)

    if not _wait_until(_try_detach, timeout=timeout, interval=0.25):
        detail = last.stderr.strip() if last else "mount never detached"
        raise RuntimeError(f"could not unmount {mnt}: {detail}")


def format_tape(tape_dir, serial="TEST00", label="test"):
    subprocess.run(
        ["mkaltfs", "-e", "file", "-d", str(tape_dir),
         "-s", serial, "-n", label, "-f"],
        check=True,
    )


def env_mount_opts():
    """The `-o` arguments requested through ALTFS_TEST_MOUNT_OPTS."""
    opts = os.environ.get("ALTFS_TEST_MOUNT_OPTS")
    return ["-o", opts] if opts else []


def _mount_args(tape_dir, mnt, sync_type, extra_opts):
    # No tape_dir: no device, e.g. a metadata-only mount from an index file
    cmd = ["-o", "tape_backend=file"]
    if tape_dir is not None:
        cmd += ["-o", f"devname={tape_dir}"]
    cmd += ["-o", f"sync_type={sync_type}"] + env_mount_opts()
    for opt in extra_opts:
        cmd += ["-o", opt]
    cmd.append(str(mnt))
    return cmd


def mount_tape(tape_dir, mnt, sync_type="unmount", extra_opts=()):
    subprocess.run(
        ["altfs"] + _mount_args(tape_dir, mnt, sync_type, extra_opts),
        check=True,
    )
    if not _wait_until(lambda: os.path.ismount(mnt)):
        raise RuntimeError(f"FUSE mount did not become ready: {mnt}")


def mount_tape_foreground(tape_dir, mnt, sync_type="unmount", extra_opts=()):
    """Mount with altfs running in the foreground (-f) as our child.

    Unlike the daemonized default, this lets the caller prove — via
    umount_tape_foreground() — that a plain umount makes the daemon
    exit on its own: exit code observable, no signal, no kill.
    Daemon output goes to altfs-foreground.log next to the mount
    point so it survives for inspection when a test fails.
    """
    log = open(os.path.join(os.path.dirname(str(mnt)),
                            "altfs-foreground.log"), "ab")
    proc = subprocess.Popen(
        ["altfs", "-f"] + _mount_args(tape_dir, mnt, sync_type, extra_opts),
        stdout=log,
        stderr=log,
    )
    proc.altfs_log = log
    if not _wait_until(lambda: os.path.ismount(mnt)):
        proc.kill()
        proc.wait()
        log.close()
        raise RuntimeError(f"FUSE mount did not become ready: {mnt}")
    return proc


def umount_tape_foreground(proc, mnt):
    """Unmount a mount_tape_foreground() session and return the
    daemon's exit code.

    The daemon must terminate by itself in response to the umount;
    if it does not, that is an error (it is killed only to avoid
    leaking into later tests, after the failure is already decided).
    """
    try:
        _detach_mount(mnt)
        try:
            return proc.wait(timeout=_TEARDOWN_TIMEOUT)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
            raise RuntimeError(
                f"altfs did not exit on its own after umount: {mnt}")
    finally:
        proc.altfs_log.close()


def try_mount_tape(tape_dir, mnt, sync_type="unmount", timeout=30, extra_opts=()):
    """Attempt a mount that is expected to fail (e.g. damaged volume).

    Runs altfs in the foreground (-f): a mount that unexpectedly
    succeeds then blocks until `timeout` kills it, so TimeoutExpired
    doubles as the "volume mounted even though it should not have"
    failure — and there is no background daemon to leak either way.

    Returns the CompletedProcess so callers can assert on the exit
    status.
    """
    try:
        return subprocess.run(
            ["altfs", "-f"] + _mount_args(tape_dir, mnt, sync_type, extra_opts),
            capture_output=True,
            text=True,
            timeout=timeout,
        )
    except subprocess.TimeoutExpired:
        _detach_mount(mnt)
        raise


def run_altfsck(*args, tape_dir, timeout=30):
    """Run altfsck against a file-backend tape and capture its output."""
    return subprocess.run(
        ["altfsck", "-e", "file", *args, str(tape_dir)],
        capture_output=True,
        text=True,
        timeout=timeout,
    )


def crash_altfs_daemon(mnt, proc=None):
    """SIGKILL the altfs daemon serving mnt and detach the dead mount,
    simulating a crash: the final index write never happens, so the tape
    is left with data blocks newer than its newest index. `proc` is the
    Popen of a mount_tape_foreground() session, reaped and its log closed."""
    pattern = f"altfs.*{re.escape(str(mnt))}$"
    pids = [int(p) for p in subprocess.run(
        ["pgrep", "-f", pattern], capture_output=True, text=True).stdout.split()]
    assert pids, f"no altfs daemon found for {mnt}"
    for pid in pids:
        try:
            os.kill(pid, signal.SIGKILL)
        except ProcessLookupError:
            pass  # already gone
    try:
        # Detach the dead FUSE endpoint and wait for both the kernel and
        # the process to let go before anything touches the tape.
        deadline = time.monotonic() + 5.0
        while time.monotonic() < deadline:
            _unmount(mnt)
            alive = subprocess.call(["pgrep", "-f", pattern],
                                    stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL) == 0
            if not _is_mounted(mnt) and not alive:
                break
            time.sleep(0.1)
        else:
            raise RuntimeError(f"could not detach dead mount: {mnt}")
    finally:
        if proc is not None:
            proc.wait(timeout=_TEARDOWN_TIMEOUT)
            proc.altfs_log.close()


def umount_tape(mnt):
    _detach_mount(mnt)

    # The unmount returns as soon as the kernel detaches the mount,
    # but the altfs daemon still has its final index flush to do
    # (sync_type=unmount writes the index on the way out). Tests
    # that read the tape directory after umount race against that
    # flush — most visibly, altfs unlink+creates record files, so
    # an os.listdir hit can vanish a millisecond later. Wait for
    # the altfs process serving this mount to actually exit.
    pattern = f"altfs.*{re.escape(str(mnt))}$"
    daemon_gone = _wait_until(
        lambda: subprocess.call(
            ["pgrep", "-f", pattern],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        ) != 0,
        timeout=_TEARDOWN_TIMEOUT,
    )
    if not daemon_gone:
        survivors = subprocess.run(["pgrep", "-af", pattern],
                                   capture_output=True, text=True).stdout.strip()
        raise RuntimeError(
            f"altfs daemon did not exit after umount of {mnt}: {survivors}")

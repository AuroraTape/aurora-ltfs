"""Keep the real-drive check scripts in tests/realdrive working (issue #152).

The scripts are run by hand on a real drive as root. Here they run in
their dry-run modes against the file backend, so a change in altfs or in
the scripts that would break them shows up in CI instead of at the next
real-drive session. Dry run or not, the scripts mount the volume.
"""
import os
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

from common.altfs import format_tape
from common.changer import STORAGE_START, FileLibrary

pytestmark = [
    pytest.mark.mount,  # the scripts mount the file backend volume
    # The scripts are written for the Linux hosts the drives are on: dpkg,
    # journalctl, mountpoint, and a mount through the kernel module.
    pytest.mark.skipif(sys.platform != "linux", reason="Linux-only scripts"),
]

_SCRIPTS = Path(__file__).resolve().parents[1] / "realdrive"
_RECORD = 36    # file backend drive file: cartridge name or "empty", NUL padded


def _drive_writer(drive):
    """Shell command that puts NAME ("empty" or a cartridge) into the drive file."""
    return (f"{sys.executable} -c \"import sys; open(sys.argv[1], 'wb')"
            f".write(sys.argv[2].encode().ljust({_RECORD}, b'\\\\0'))\" "
            f"{drive}")


def test_wait_medium_check_dry_run(tmp_path):
    cartridge = tmp_path / "CART01"
    mnt = tmp_path / "mnt"
    cartridge.mkdir()
    mnt.mkdir()
    format_tape(cartridge, serial="CART01", label="waitmedium")
    drive = tmp_path / "Drive_DRV001.ULT3580-TD5"
    drive.write_bytes(b"empty".ljust(_RECORD, b"\0"))

    writer = _drive_writer(drive)
    env = dict(os.environ,
               WM_DRYRUN="1",
               WM_EXTRA_OPTS="-o tape_backend=file -o sync_type=unmount",
               WM_INSERT_CMD=f"{writer} CART01",
               WM_EJECT_CMD=f"{writer} empty",
               WM_LIMIT="4")
    r = subprocess.run([str(_SCRIPTS / "wait-medium-check.sh"),
                        "--device", str(drive), "--mnt", str(mnt)],
                       env=env, capture_output=True, text=True, timeout=600)
    assert r.returncode == 0, r.stdout + r.stderr
    assert "Summary: 21 passed, 0 failed" in r.stdout, r.stdout
    assert not os.path.ismount(mnt)


def test_host_check_prefix_dry_run(tmp_path):
    prefix = Path(shutil.which("altfs")).resolve().parents[1]
    mnt = tmp_path / "mnt"
    env = dict(os.environ, HC_DRYRUN="1")
    r = subprocess.run([str(_SCRIPTS / "host-check.sh"),
                        "--prefix", str(prefix), "--mnt", str(mnt)],
                       env=env, capture_output=True, text=True, timeout=600)
    assert r.returncode == 0, r.stdout + r.stderr
    assert " 0 failed" in r.stdout, r.stdout
    assert not os.path.ismount(mnt)


def _allow_other():
    try:
        return any(line.strip() == "user_allow_other" for line in open("/etc/fuse.conf"))
    except OSError:
        return False


def test_library_check_dry_run(tmp_path):
    # The volumes are mounted inside the mount of the library: fusermount wants
    # allow_other on that one for a user who is not root
    if os.geteuid() != 0 and not _allow_other():
        pytest.skip("allow_other needs user_allow_other in /etc/fuse.conf for a user who is not root")
    lib = FileLibrary(tmp_path / "lib", slots=4, drives=("DRV001.ULTRIUM-TD5",),
                      cartridges={STORAGE_START: "AAA001L5", STORAGE_START + 1: "AAA002L5"})
    mnt = tmp_path / "mnt"
    opts = "-o changer_backend=file -o tape_backend=file"
    if os.geteuid() != 0:
        opts += " -o allow_other"
    env = dict(os.environ, LC_DRYRUN="1", LC_EXTRA_OPTS=opts, LC_WAIT="60")
    r = subprocess.run([str(_SCRIPTS / "library-check.sh"),
                        "--changer", str(lib.dir), "--drive", "DRV001",
                        "--tape", "AAA001L5", "--tape2", "AAA002L5", "--erase-tapes",
                        "--mnt", str(mnt)],
                       env=env, capture_output=True, text=True, timeout=600)
    assert r.returncode == 0, r.stdout + r.stderr
    assert " 0 failed" in r.stdout, r.stdout
    assert "  FAIL  " not in r.stdout and r.stdout.count("  PASS  ") >= 40, r.stdout
    assert not os.path.ismount(mnt)


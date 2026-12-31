import errno
import os

import pytest

from common.altfs import (
    format_tape,
    mount_tape,
    mount_tape_foreground,
    umount_tape,
    umount_tape_foreground,
)
from common.helpers import get_xattr_int, set_xattr

_BLOCK = 512 * 1024
_REFERENCED_BLOCKS = "ltfs.vendor.Aurora.referencedBlocks"
_TRUNCATE_FAULT = "ALTFS_TEST_IOSCHED_TRUNCATE_ERROR"
_HOOK_WARNING = "ALP0132W"
_HOOK_INVALID_WARNING = "ALP0133W"


def test_truncate_to_zero(mounted_tape):
    p = mounted_tape / "t_zero.txt"
    p.write_bytes(b"abcdefghij")
    os.truncate(p, 0)
    assert p.stat().st_size == 0
    assert p.read_bytes() == b""


def test_truncate_shrink(mounted_tape):
    p = mounted_tape / "t_shrink.txt"
    p.write_bytes(b"abcdefghij")
    os.truncate(p, 5)
    assert p.stat().st_size == 5
    assert p.read_bytes() == b"abcde"


def test_truncate_grow_fills_with_zeros(mounted_tape):
    p = mounted_tape / "t_grow.txt"
    p.write_bytes(b"abcdefghij")
    os.truncate(p, 20)
    assert p.stat().st_size == 20
    assert p.read_bytes() == b"abcdefghij" + b"\x00" * 10


def test_truncate_same_size_is_noop(mounted_tape):
    p = mounted_tape / "t_same.txt"
    p.write_bytes(b"hello")
    os.truncate(p, 5)
    assert p.stat().st_size == 5
    assert p.read_bytes() == b"hello"


def test_ftruncate_via_fd(mounted_tape):
    p = mounted_tape / "t_ftrunc.txt"
    p.write_bytes(b"helloworld")
    with open(p, "r+b") as f:
        os.ftruncate(f.fileno(), 5)
    assert p.read_bytes() == b"hello"


def test_truncate_missing_raises(mounted_tape):
    with pytest.raises(FileNotFoundError):
        os.truncate(mounted_tape / "t_missing.txt", 10)


def test_truncate_directory_raises(mounted_tape):
    d = mounted_tape / "t_dir"
    d.mkdir()
    with pytest.raises(OSError):
        os.truncate(d, 0)


def test_truncate_updates_referenced_blocks(mounted_tape):
    before = get_xattr_int(mounted_tape, _REFERENCED_BLOCKS)
    p = mounted_tape / "t_blocks.bin"
    p.write_bytes(b"x" * (2 * _BLOCK + 1))
    set_xattr(mounted_tape, "ltfs.sync", "truncate block count")

    after_write = get_xattr_int(mounted_tape, _REFERENCED_BLOCKS)
    assert after_write >= before + 3
    os.truncate(p, 0)
    assert get_xattr_int(mounted_tape, _REFERENCED_BLOCKS) <= after_write - 3


def test_truncate_error_is_not_overwritten_by_block_count_update(tmp_path, monkeypatch):
    """A scheduler truncate error must reach the caller even though the
    follow-up used-block update would succeed (issue #326)."""
    tape_dir = tmp_path / "tape"
    mnt = tmp_path / "mnt"
    tape_dir.mkdir()
    mnt.mkdir()
    format_tape(tape_dir, serial="TRUNC0", label="trunc")
    payload = b"truncate me" * (16 * 1024)

    mount_tape(tape_dir, mnt)
    try:
        (mnt / "f").write_bytes(payload)
    finally:
        umount_tape(mnt)

    monkeypatch.setenv(_TRUNCATE_FAULT, str(-errno.EIO))
    proc = mount_tape_foreground(tape_dir, mnt)
    try:
        # The xattr request makes sure FUSE init, which calls iosched_init(),
        # has run and its warning is in the log before it is read.
        before = get_xattr_int(mnt, _REFERENCED_BLOCKS)
        log = (mnt.parent / "altfs-foreground.log").read_text(errors="replace")
        if _HOOK_WARNING not in log:
            if _HOOK_INVALID_WARNING in log:
                pytest.fail("altfs rejected the test hook value")
            pytest.skip("altfs was built without --enable-test-hooks")
        with pytest.raises(OSError) as exc:
            os.truncate(mnt / "f", 0)
        assert exc.value.errno == errno.EIO
        assert (mnt / "f").stat().st_size == len(payload)
        assert get_xattr_int(mnt, _REFERENCED_BLOCKS) == before
    finally:
        exit_code = umount_tape_foreground(proc, mnt)
    assert exit_code == 0

    monkeypatch.delenv(_TRUNCATE_FAULT)
    mount_tape(tape_dir, mnt)
    try:
        assert (mnt / "f").read_bytes() == payload
    finally:
        umount_tape(mnt)

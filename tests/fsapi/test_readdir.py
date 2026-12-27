"""readdir() behavior through the FUSE bridge.

os.listdir() drops "." and ".." before returning, so where the dot
entries matter (ltfs_fuse_readdir fills them explicitly before
walking the dentry list) the stream is read via `ls -a` instead.
"""

import os
import subprocess
import threading


def _raw_entries(path):
    """Full readdir stream including "." / ".." (ls -a keeps them)."""
    out = subprocess.run(
        ["ls", "-a", "-1", os.fspath(path)],
        check=True, capture_output=True, text=True,
    ).stdout
    return out.splitlines()


def test_listdir_returns_created_entries(mounted_tape):
    d = mounted_tape / "rd_basic"
    d.mkdir()
    expected = {f"f{i}.txt" for i in range(10)} | {"subdir"}
    for name in expected - {"subdir"}:
        (d / name).write_text(name)
    (d / "subdir").mkdir()
    assert set(os.listdir(d)) == expected


def test_readdir_includes_dot_and_dotdot(mounted_tape):
    d = mounted_tape / "rd_dots"
    d.mkdir()
    (d / "one.txt").write_text("1")
    entries = _raw_entries(d)
    assert "." in entries
    assert ".." in entries
    assert "one.txt" in entries


def test_readdir_empty_directory(mounted_tape):
    d = mounted_tape / "rd_empty"
    d.mkdir()
    assert os.listdir(d) == []
    assert sorted(_raw_entries(d)) == [".", ".."]


def test_readdir_has_no_duplicates(mounted_tape):
    d = mounted_tape / "rd_dup"
    d.mkdir()
    for i in range(50):
        (d / f"e{i:02d}").write_text("x")
    entries = _raw_entries(d)
    assert len(entries) == len(set(entries))
    assert len(entries) == 50 + 2  # files + "." + ".."


def test_readdir_tracks_create_and_unlink(mounted_tape):
    d = mounted_tape / "rd_track"
    d.mkdir()
    (d / "keep.txt").write_text("k")
    (d / "gone.txt").write_text("g")
    assert set(os.listdir(d)) == {"keep.txt", "gone.txt"}

    (d / "gone.txt").unlink()
    assert set(os.listdir(d)) == {"keep.txt"}

    (d / "new.txt").write_text("n")
    assert set(os.listdir(d)) == {"keep.txt", "new.txt"}


def test_readdir_large_directory(mounted_tape):
    """A directory big enough to need several READDIR round-trips
    (the FUSE buffer is 4 KiB-ish per batch) returns every entry
    exactly once."""
    d = mounted_tape / "rd_large"
    d.mkdir()
    expected = {f"file_{i:04d}.dat" for i in range(500)}
    for name in expected:
        (d / name).touch()
    listed = os.listdir(d)
    assert len(listed) == len(expected)
    assert set(listed) == expected


def test_readdir_stable_across_repeated_reads(mounted_tape):
    """Entry set is identical when the directory is re-read after the
    dentry cache has been populated by a previous full listing."""
    d = mounted_tape / "rd_reread"
    d.mkdir()
    expected = {f"r{i}" for i in range(20)}
    for name in expected:
        (d / name).touch()
    first = sorted(os.listdir(d))
    second = sorted(os.listdir(d))
    assert first == second == sorted(expected)


def test_readdir_concurrent_same_directory(mounted_tape):
    """Concurrent readdir() calls through separate handles on the same
    directory each return every entry exactly once (issue #325).

    The in-memory readdir path sorts the directory's shared child list
    before walking it, so overlapping enumerations used to race on the
    list links. dcache is never initialised in this tree, so every
    listing here takes that path.
    """
    d = mounted_tape / "rd_concurrent"
    d.mkdir()
    expected = {f"c{i:04d}" for i in range(200)}
    for name in expected:
        (d / name).touch()

    nthreads = 8
    rounds = 20
    barrier = threading.Barrier(nthreads)
    errors = []

    def worker():
        try:
            barrier.wait(timeout=10)
        except threading.BrokenBarrierError as exc:
            errors.append(f"start barrier failed: {exc!r}")
            return
        try:
            for _ in range(rounds):
                # Every scandir() call opens its own directory handle.
                with os.scandir(d) as it:
                    entries = [entry.name for entry in it]
                if len(entries) != len(expected):
                    errors.append(
                        f"got {len(entries)} entries, expected "
                        f"{len(expected)}")
                    return
                if len(entries) != len(set(entries)):
                    errors.append("duplicate entries in readdir result")
                    return
                if set(entries) != expected:
                    errors.append("readdir entries differ from expected set")
                    return
        except Exception as exc:
            errors.append(f"readdir failed: {exc!r}")

    threads = [threading.Thread(target=worker, daemon=True)
               for _ in range(nthreads)]
    for t in threads:
        t.start()
    for t in threads:
        t.join(timeout=60)
    alive = [t for t in threads if t.is_alive()]
    assert not alive, "concurrent readdir timed out"
    assert errors == []

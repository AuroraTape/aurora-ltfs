"""Library mount (altfs -o changer=<name>): the read side of the file system of a tape
library, on the file medium changer.

    tapes/list, tapes/<BARCODE>           every cartridge the mount uses, wherever it is
    drives/list, drives/<serial>/status   every drive the mount uses (-o drives=<serial>:...)
    drives/<serial>/<BARCODE>             the cartridge in that drive, the same text again
    ie-slot/<BARCODE>                     the cartridges in the import/export station
    excluded/tapes/, excluded/drives/     what the mount does not use

A read returns ``key=value`` lines for one object and one line per object for a list.

An operation is a rename. It returns when the request is accepted; the object moves when
the operation has ended well, and its text tells how the last one ended:

    mv excluded/drives/<serial> drives/     use the drive (open and reserve it)
    mv drives/<serial> excluded/drives/     stop using it
    mv tapes/<BARCODE> drives/<serial>/     move the cartridge into the drive
    mv drives/<serial>/<BARCODE> tapes/     move it back to storage
"""

import errno
import os
import shutil
import subprocess
import sys
import time
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from common.changer import DRIVE_START, IE_START, STORAGE_START, FileLibrary  # noqa: E402

pytestmark = pytest.mark.mount

S0, S1, S2, S3, S4 = (STORAGE_START + i for i in range(5))
D1, D2 = DRIVE_START, DRIVE_START + 1
IE0 = IE_START


def read(path):
    """The key=value lines of an object, one dict per block."""
    return [dict(line.split("=", 1) for line in block.splitlines())
            for block in Path(path).read_text().split("\n\n")]


def read_list(path):
    """The lines of a list: [(name, {key: value})]."""
    out = []
    for line in Path(path).read_text().splitlines():
        name, *fields = line.split()
        out.append((name, dict(f.split("=", 1) for f in fields)))
    return out


class Mount:
    def __init__(self, base, **library):
        library.setdefault("drives", ("DRV001.ULTRIUM-TD5", "DRV002.ULTRIUM-TD5"))
        library.setdefault("slots", 6)
        self.lib = FileLibrary(base / "lib", **library)
        self.mnt = base / "mnt"
        self.mnt.mkdir()

    def mount(self, *opts):
        cmd = ["altfs", "-o", f"changer={self.lib.dir}", "-o", "changer_backend=file", "-o", "tape_backend=file"]
        for opt in opts:
            cmd += ["-o", opt]
        return subprocess.run(cmd + [str(self.mnt)], capture_output=True, text=True)

    def umount(self):
        if os.path.ismount(self.mnt):
            subprocess.run(["fusermount", "-u", str(self.mnt)], check=True)


@pytest.fixture
def library(tmp_path):
    mounts = []

    def make(drives="DRV001", opts=(), **kwargs):
        m = Mount(tmp_path, **kwargs)
        mounts.append(m)
        r = m.mount(*([f"drives={drives}"] if drives else []), *opts)
        assert r.returncode == 0, r.stderr[-2000:]
        return m

    yield make
    for m in mounts:
        m.umount()


def test_tree(library):
    m = library(ie=1, cartridges={S0: "AAA001L5", D1: "AAA002L5", IE0: "AAA003L5", S3: "nolabel-1"})
    ls = lambda d: sorted(os.listdir(m.mnt / d))  # noqa: E731
    assert ls("") == ["drives", "excluded", "ie-slot", "tapes"]
    # tapes/ always has every cartridge the mount uses, wherever it is
    assert ls("tapes") == ["AAA001L5", "AAA002L5", "AAA003L5", "list"]
    assert ls("drives") == ["DRV001", "list"]
    assert ls("drives/DRV001") == ["AAA002L5", "status"]
    assert ls("ie-slot") == ["AAA003L5"]
    assert ls("excluded") == ["drives", "tapes"]
    assert ls("excluded/tapes") == ["list", "unlabeled0"]
    assert ls("excluded/drives") == ["DRV002", "list"]
    assert "altfs-library:FLIB0001" in Path("/proc/self/mountinfo").read_text()


def test_lists(library):
    m = library(ie=1, cartridges={S0: "AAA001L5", D1: "AAA002L5", IE0: "AAA003L5", S3: "nolabel-1"})
    tapes = dict(read_list(m.mnt / "tapes" / "list"))
    assert sorted(tapes) == ["AAA001L5", "AAA002L5", "AAA003L5"]
    assert tapes["AAA001L5"] == {"where": "storage", "address": str(S0), "drive": "-", "state": "available"}
    assert tapes["AAA002L5"] == {"where": "drive", "address": str(D1), "drive": "DRV001", "state": "loaded"}
    assert tapes["AAA003L5"]["where"] == "ie"

    assert read_list(m.mnt / "drives" / "list") == [
        ("DRV001", {"address": str(D1), "tape": "AAA002L5", "accessible": "yes"})]
    assert read_list(m.mnt / "excluded" / "drives" / "list") == [
        ("DRV002", {"address": str(D2), "tape": "-", "accessible": "yes"})]
    ((name, fields),) = read_list(m.mnt / "excluded" / "tapes" / "list")
    assert name == "unlabeled0" and fields["address"] == str(S3)


def test_tape_reads_the_same_under_each_of_its_names(library):
    m = library(ie=1, cartridges={S0: "AAA001L5", D1: "AAA002L5", IE0: "AAA003L5"})
    (tape,) = read(m.mnt / "tapes" / "AAA001L5")
    assert tape["where"] == "storage" and tape["address"] == str(S0)
    assert tape["state"] == "available" and tape["drive"] == ""

    (tape,) = read(m.mnt / "tapes" / "AAA002L5")
    assert tape["where"] == "drive" and tape["drive"] == "DRV001" and tape["state"] == "loaded"
    assert read(m.mnt / "drives" / "DRV001" / "AAA002L5") == [tape]

    (tape,) = read(m.mnt / "tapes" / "AAA003L5")
    assert tape["where"] == "ie" and tape["address"] == str(IE0)
    assert read(m.mnt / "ie-slot" / "AAA003L5") == [tape]

    # A name that is right somewhere else is not there
    assert not (m.mnt / "drives" / "DRV001" / "AAA001L5").exists()
    assert not (m.mnt / "ie-slot" / "AAA001L5").exists()


def test_drives_the_mount_uses_and_those_it_does_not(library):
    m = library(drives="DRV002", cartridges={D1: "AAA001L5", D2: "AAA002L5"})
    (drive,) = read(m.mnt / "drives" / "DRV002" / "status")
    assert drive.pop("last_finished")
    assert drive == {"serial": "DRV002", "address": str(D2), "used": "yes", "tape": "AAA002L5",
                     "accessible": "yes", "exception": "", "device": str(m.lib.drive_files[1]),
                     "job": "", "job_tape": "", "last_job": "use", "last_tape": "", "last_result": "0"}
    (drive,) = read(m.mnt / "excluded" / "drives" / "DRV001")
    assert drive["used"] == "no" and drive["tape"] == "AAA001L5"
    assert not (m.mnt / "drives" / "DRV001").exists()
    assert not (m.mnt / "excluded" / "drives" / "DRV002").exists()
    # The cartridge in a drive the mount does not use is still a cartridge of the mount
    (tape,) = read(m.mnt / "tapes" / "AAA001L5")
    assert tape["drive"] == "DRV001"


def test_no_drive_is_used_unless_named(library):
    m = library(drives=None, cartridges={S0: "AAA001L5"})
    assert os.listdir(m.mnt / "drives") == ["list"]
    assert (m.mnt / "drives" / "list").read_text() == ""
    assert sorted(os.listdir(m.mnt / "excluded" / "drives")) == ["DRV001", "DRV002", "list"]


def test_cartridges_that_share_a_barcode_are_one_name(library):
    m = library(cartridges={S0: "AAA001L5", S3: "AAA001L5"})
    assert sorted(os.listdir(m.mnt / "tapes")) == ["AAA001L5", "list"]
    first, second = read(m.mnt / "tapes" / "AAA001L5")
    assert {first["address"], second["address"]} == {str(S0), str(S3)}
    assert first["state"] == second["state"] == "duplicate"
    assert [name for name, _ in read_list(m.mnt / "tapes" / "list")] == ["AAA001L5", "AAA001L5"]


def test_cartridges_without_a_barcode_are_excluded(library):
    m = library(cartridges={S0: "AAA001L5", S1: "nolabel-1", S4: "nolabel-2"})
    assert sorted(os.listdir(m.mnt / "tapes")) == ["AAA001L5", "list"]
    assert sorted(os.listdir(m.mnt / "excluded" / "tapes")) == ["list", "unlabeled0", "unlabeled1"]
    (first,) = read(m.mnt / "excluded" / "tapes" / "unlabeled0")
    (second,) = read(m.mnt / "excluded" / "tapes" / "unlabeled1")
    # By element address, and the number is a rank that may change
    assert (first["address"], second["address"]) == (str(S1), str(S4))
    assert first["barcode"] == "" and first["number_is_stable"] == "no"
    assert not (m.mnt / "excluded" / "tapes" / "unlabeled2").exists()
    assert not (m.mnt / "excluded" / "tapes" / "unlabeled01").exists()
    assert not (m.mnt / "tapes" / "unlabeled0").exists()


def test_what_is_not_there_and_what_is_not_allowed(library):
    m = library(cartridges={S0: "AAA001L5"})
    for missing in ("tapes/ZZZ999L5", "drives/NOPE", "nothing", "tapes/AAA001L5/x", "drives/DRV001/x/y",
                    "excluded/nothing", "ie-slot/AAA001L5"):
        assert not (m.mnt / missing).exists()
    # Nothing can be opened for writing
    for name in ("tapes/list", "tapes/AAA001L5", "drives/DRV001/status", "excluded/drives/DRV002"):
        with pytest.raises(OSError) as e:
            open(m.mnt / name, "w")
        assert e.value.errno in (errno.EACCES, errno.EPERM)
    with pytest.raises(OSError):
        (m.mnt / "newfile").write_text("x")
    with pytest.raises(OSError):
        os.mkdir(m.mnt / "NEWDIR")
    with pytest.raises(OSError):
        os.unlink(m.mnt / "tapes" / "AAA001L5")
    with pytest.raises(OSError):
        os.rmdir(m.mnt / "drives" / "DRV001")


def test_inventory_follows_a_change_at_the_panel(library):
    m = library(cartridges={S0: "AAA001L5"})
    assert not (m.mnt / "tapes" / "AAA009L5").exists()
    # The operator puts a cartridge in; the changer holds a unit attention for it
    m.lib.put(S2, "AAA009L5")
    m.lib.inject("ua 06/2800")
    deadline = time.time() + 30
    while time.time() < deadline and not (m.mnt / "tapes" / "AAA009L5").exists():
        time.sleep(0.5)
    (tape,) = read(m.mnt / "tapes" / "AAA009L5")
    assert tape["address"] == str(S2)
    assert len(read_list(m.mnt / "tapes" / "list")) == 2


def _wait(predicate, timeout=10):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        if predicate():
            return True
        time.sleep(0.05)
    return predicate()


def _mv(src, dst):
    return subprocess.run(["mv", str(src), str(dst)], capture_output=True, text=True, stdin=subprocess.DEVNULL)


def test_drive_is_used_and_excluded_with_mv(library):
    m = library(cartridges={D2: "AAA002L5"})
    used, excluded = m.mnt / "drives", m.mnt / "excluded" / "drives"
    (before,) = read(excluded / "DRV002")
    assert before["used"] == "no" and before["device"] == "" and before["last_job"] == ""

    assert _mv(excluded / "DRV002", str(used) + "/").returncode == 0
    assert _wait(lambda: (used / "DRV002").is_dir())
    assert sorted(os.listdir(used)) == ["DRV001", "DRV002", "list"]
    assert sorted(os.listdir(excluded)) == ["list"]
    (status,) = read(used / "DRV002" / "status")
    assert status["used"] == "yes" and status["job"] == ""
    assert status["last_job"] == "use" and status["last_result"] == "0" and status["last_finished"]
    assert status["device"] == str(m.lib.drive_files[1])
    # The cartridge that was in the drive is where it was, and shows in the drive now
    assert sorted(os.listdir(used / "DRV002")) == ["AAA002L5", "status"]
    assert m.lib.content(D2) == "AAA002L5"

    assert _mv(used / "DRV002", str(excluded) + "/").returncode == 0
    assert _wait(lambda: (excluded / "DRV002").is_file())
    assert sorted(os.listdir(used)) == ["DRV001", "list"]
    (after,) = read(excluded / "DRV002")
    assert after["used"] == "no" and after["device"] == ""
    assert after["last_job"] == "exclude" and after["last_result"] == "0"
    assert m.lib.content(D2) == "AAA002L5"

    # And once more: the drive can be taken again
    os.rename(excluded / "DRV002", used / "DRV002")
    assert _wait(lambda: (used / "DRV002").is_dir())


def test_drive_that_cannot_be_opened_stays_excluded(library):
    if os.geteuid() == 0:
        pytest.skip("root opens the drive file whatever its mode is")
    m = library()
    used, excluded = m.mnt / "drives", m.mnt / "excluded" / "drives"
    os.chmod(m.lib.drive_files[1], 0o444)
    # The request is accepted; the failure is in the text of the drive
    os.rename(excluded / "DRV002", used / "DRV002")
    assert _wait(lambda: read(excluded / "DRV002")[0]["last_job"] == "use")
    (status,) = read(excluded / "DRV002")
    assert status["used"] == "no" and status["job"] == "" and int(status["last_result"]) > 0
    assert not (used / "DRV002").exists()

    os.chmod(m.lib.drive_files[1], 0o644)
    os.rename(excluded / "DRV002", used / "DRV002")
    assert _wait(lambda: (used / "DRV002").is_dir())
    assert read(used / "DRV002" / "status")[0]["last_result"] == "0"


def test_renames_that_are_no_operation(library):
    m = library()
    used, excluded = m.mnt / "drives", m.mnt / "excluded" / "drives"

    def refused(src, dst, *errnos):
        with pytest.raises(OSError) as e:
            os.rename(src, dst)
        assert e.value.errno in errnos, e.value

    refused(excluded / "DRV002", used / "DRV009", errno.EINVAL)        # a drive has one name
    refused(used / "DRV001", excluded / "DRV009", errno.EINVAL)
    refused(excluded / "DRV009", used / "DRV009", errno.ENOENT)
    refused(used / "DRV002", excluded / "DRV002", errno.ENOENT)        # not used
    refused(excluded / "DRV002", m.mnt / "DRV002", errno.EPERM)
    refused(used / "list", excluded / "list", errno.EPERM)
    refused(m.mnt / "tapes", m.mnt / "tapes2", errno.EPERM)
    assert sorted(os.listdir(used)) == ["DRV001", "list"]
    assert sorted(os.listdir(excluded)) == ["DRV002", "list"]


def test_drive_named_at_the_mount_that_is_not_there_or_cannot_be_opened(tmp_path):
    if os.geteuid() == 0:
        pytest.skip("root opens the drive file whatever its mode is")
    m = Mount(tmp_path)
    os.chmod(m.lib.drive_files[1], 0o444)
    r = m.mount("drives=DRV001:DRV002:DRV009")
    try:
        assert r.returncode == 0, r.stderr[-2000:]
        assert "AFS0173I" in r.stderr and "AFS0174W" in r.stderr and "AFS0176W" in r.stderr
        assert sorted(os.listdir(m.mnt / "drives")) == ["DRV001", "list"]
        (status,) = read(m.mnt / "excluded" / "drives" / "DRV002")
        assert status["last_job"] == "use" and int(status["last_result"]) > 0
    finally:
        m.umount()


def _done(path, job):
    """Wait until the last operation on the object is job; its text."""
    assert _wait(lambda: read(path)[0]["job"] == "" and read(path)[0]["last_job"] == job), read(path)
    return read(path)[0]


def test_cartridge_is_moved_into_a_drive_and_back_with_mv(library):
    m = library(cartridges={S0: "AAA001L5", S2: "AAA002L5"})
    tapes, drive = m.mnt / "tapes", m.mnt / "drives" / "DRV001"

    assert _mv(tapes / "AAA002L5", str(drive) + "/").returncode == 0
    tape = _done(tapes / "AAA002L5", "move")
    assert tape["last_result"] == "0" and tape["last_drive"] == "DRV001"
    assert tape["where"] == "drive" and tape["drive"] == "DRV001" and tape["home"] == str(S2)
    assert sorted(os.listdir(drive)) == ["AAA002L5", "status"]
    # tapes/ is the list of the cartridges, not a place: the name stays
    assert sorted(os.listdir(tapes)) == ["AAA001L5", "AAA002L5", "list"]
    assert read(drive / "AAA002L5") == [tape]
    status = read(drive / "status")[0]
    assert status["tape"] == "AAA002L5" and status["last_job"] == "move" and status["last_tape"] == "AAA002L5"
    assert m.lib.content(D1) == "AAA002L5" and m.lib.content(S2) is None

    # The destination of the way back exists, and mv replaces it without a question
    assert _mv(drive / "AAA002L5", str(tapes) + "/").returncode == 0
    tape = _done(tapes / "AAA002L5", "return")
    assert tape["last_result"] == "0" and tape["where"] == "storage" and tape["address"] == str(S2)
    assert os.listdir(drive) == ["status"]
    assert m.lib.content(D1) is None and m.lib.content(S2) == "AAA002L5"

    os.rename(tapes / "AAA001L5", drive / "AAA001L5")
    assert _done(tapes / "AAA001L5", "move")["where"] == "drive"


def test_mv_from_a_terminal_does_not_ask(library):
    if not shutil.which("script"):
        pytest.skip("script(1) is needed for a terminal")
    m = library(cartridges={D1: "AAA001L5"})
    r = subprocess.run(["script", "-qec", f"mv {m.mnt}/drives/DRV001/AAA001L5 {m.mnt}/tapes/", "/dev/null"],
                       capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=30)
    assert r.returncode == 0 and r.stdout.strip() == "", r.stdout
    assert _done(m.mnt / "tapes" / "AAA001L5", "return")["where"] == "storage"


def test_cartridge_goes_back_while_its_file_is_open(library):
    m = library(cartridges={D1: "AAA001L5"})
    with open(m.mnt / "tapes" / "AAA001L5") as f:
        os.rename(m.mnt / "drives" / "DRV001" / "AAA001L5", m.mnt / "tapes" / "AAA001L5")
        assert "where=drive" in f.read()
    assert _done(m.mnt / "tapes" / "AAA001L5", "return")["where"] == "storage"
    assert sorted(os.listdir(m.mnt / "tapes")) == ["AAA001L5", "list"]


def test_moves_that_are_refused(library):
    m = library(drives="DRV001:DRV002", ie=1, slots=6,
                cartridges={S0: "AAA001L5", S1: "AAA002L5", D2: "AAA003L5", IE0: "AAA004L5",
                            S2: "DUP001L5", S3: "DUP001L5", S4: "nolabel"})
    tapes, d1, d2 = m.mnt / "tapes", m.mnt / "drives" / "DRV001", m.mnt / "drives" / "DRV002"

    def refused(src, dst, *errnos):
        with pytest.raises(OSError) as e:
            os.rename(src, dst)
        assert e.value.errno in errnos, e.value

    refused(tapes / "AAA001L5", d2 / "AAA001L5", errno.EBUSY)           # the drive is full
    refused(tapes / "AAA003L5", d2 / "AAA003L5", errno.EEXIST)          # it is there already
    refused(tapes / "AAA003L5", d1 / "AAA003L5", errno.EBUSY)           # it is in another drive
    refused(tapes / "AAA004L5", d1 / "AAA004L5", errno.EPERM)           # import/export station
    refused(tapes / "DUP001L5", d1 / "DUP001L5", errno.ENOTUNIQ)
    refused(tapes / "AAA001L5", d1 / "AAA009L5", errno.EPERM)           # no such operation
    refused(tapes / "AAA009L5", d1 / "AAA009L5", errno.ENOENT)
    refused(tapes / "AAA001L5", m.mnt / "drives" / "DRV009" / "AAA001L5", errno.ENOENT)
    refused(m.mnt / "excluded" / "tapes" / "unlabeled0", d1 / "unlabeled0", errno.EPERM)
    refused(d2 / "AAA003L5", tapes / "AAA001L5", errno.EINVAL)          # a cartridge has one name
    refused(d1 / "AAA001L5", tapes / "AAA001L5", errno.ENOENT)          # it is not in that drive
    refused(d2 / "AAA003L5", m.mnt / "ie-slot" / "AAA003L5", errno.EPERM)
    assert m.lib.content(S0) == "AAA001L5" and m.lib.content(D2) == "AAA003L5"

    # A cartridge in a drive this mount does not use cannot be returned by it
    os.rename(d2, m.mnt / "excluded" / "drives" / "DRV002")
    assert _wait(lambda: not d2.exists())
    refused(d2 / "AAA003L5", tapes / "AAA003L5", errno.ENOENT)
    refused(tapes / "AAA001L5", d2 / "AAA001L5", errno.ENOENT)


def test_move_that_fails_is_told_by_the_cartridge_and_the_drive(library):
    m = library(cartridges={S0: "AAA001L5"})
    tapes, drive = m.mnt / "tapes", m.mnt / "drives" / "DRV001"
    m.lib.inject("fail move 05/3B0D")
    # The request is accepted; the changer refuses the move afterwards
    os.rename(tapes / "AAA001L5", drive / "AAA001L5")
    tape = _done(tapes / "AAA001L5", "move")
    assert int(tape["last_result"]) > 0 and tape["where"] == "storage"
    status = read(drive / "status")[0]
    assert status["last_job"] == "move" and status["last_result"] == tape["last_result"]
    assert os.listdir(drive) == ["status"] and m.lib.content(S0) == "AAA001L5"

    os.rename(tapes / "AAA001L5", drive / "AAA001L5")
    assert _wait(lambda: read(tapes / "AAA001L5")[0]["where"] == "drive")
    assert read(tapes / "AAA001L5")[0]["last_result"] == "0"


@pytest.mark.parametrize("drives", ["", "DRV001"])
def test_option_of_the_tape_backend_with_and_without_a_drive(library, drives):
    # The option is the tape backend's, and FUSE must not see it: also when no drive is open
    m = library(drives=drives, opts=("strict_drive",))
    assert sorted(os.listdir(m.mnt / "drives")) == ([drives] if drives else []) + ["list"]
    os.rename(m.mnt / "excluded" / "drives" / "DRV002", m.mnt / "drives" / "DRV002")
    assert _wait(lambda: (m.mnt / "drives" / "DRV002").is_dir())


def test_unmount_closes_the_drives(library, tmp_path):
    m = library("DRV001:DRV002")
    pid = subprocess.run(["pgrep", "-x", "altfs", "-n"], capture_output=True, text=True).stdout.strip()
    m.umount()
    assert _wait(lambda: not pid or not os.path.exists(f"/proc/{pid}"))


def test_mount_fails_without_a_changer_to_open(tmp_path):
    m = Mount(tmp_path)
    r = subprocess.run(["altfs", "-o", f"changer={tmp_path / 'no-such-library'}", "-o", "changer_backend=file",
                        str(m.mnt)], capture_output=True, text=True)
    assert r.returncode != 0 and "AFS0166E" in r.stderr
    assert not os.path.ismount(m.mnt)

    r = subprocess.run(["altfs", "-o", f"changer={m.lib.dir}", "-o", "changer_backend=no-such-backend",
                        str(m.mnt)], capture_output=True, text=True)
    assert r.returncode != 0 and "AFS0164E" in r.stderr
    assert not os.path.ismount(m.mnt)

"""Library mount (altfs -o changer=<name>): the read side of the file system of a tape
library, on the file medium changer.

    tapes/list, tapes/<BARCODE>           every cartridge the mount uses, wherever it is
    drives/list, drives/<serial>/status   every drive the mount uses (-o drives=<serial>:...)
    drives/<serial>/<BARCODE>             the cartridge in that drive, the same text again
    ie-slot/<BARCODE>                     the cartridges in the import/export station
    excluded/tapes/, excluded/drives/     what the mount does not use

A read returns ``key=value`` lines for one object and one line per object for a list.
Nothing is written to them yet.
"""

import errno
import os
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
        cmd = ["altfs", "-o", f"changer={self.lib.dir}", "-o", "changer_backend=file"]
        for opt in opts:
            cmd += ["-o", opt]
        return subprocess.run(cmd + [str(self.mnt)], capture_output=True, text=True)

    def umount(self):
        if os.path.ismount(self.mnt):
            subprocess.run(["fusermount", "-u", str(self.mnt)], check=True)


@pytest.fixture
def library(tmp_path):
    mounts = []

    def make(drives="DRV001", **kwargs):
        m = Mount(tmp_path, **kwargs)
        mounts.append(m)
        r = m.mount(*([f"drives={drives}"] if drives else []))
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
    assert drive == {"serial": "DRV002", "address": str(D2), "used": "yes", "tape": "AAA002L5",
                     "accessible": "yes", "exception": ""}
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
    # No operation is taken yet: nothing can be opened for writing
    for name in ("tapes/list", "tapes/AAA001L5", "drives/DRV001/status", "excluded/drives/DRV002"):
        with pytest.raises(OSError) as e:
            open(m.mnt / name, "w")
        assert e.value.errno in (errno.EACCES, errno.EPERM)
    with pytest.raises(OSError):
        (m.mnt / "newfile").write_text("x")
    with pytest.raises(OSError):
        os.mkdir(m.mnt / "NEWDIR")
    with pytest.raises(OSError):
        os.rename(m.mnt / "tapes" / "AAA001L5", m.mnt / "drives" / "DRV001" / "AAA001L5")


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

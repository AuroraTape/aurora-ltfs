"""Library mount (altfs -o devname=<medium changer>): the read side of the file system of a tape
library, on the file medium changer.

    tapes/list, tapes/<BARCODE>           every cartridge the mount uses, wherever it is
    drives/list, drives/<serial>/status   every drive the mount uses (-o drives=<serial>:...)
    drives/<serial>/<BARCODE>             the cartridge in that drive, the same text again
    ie-slot/<BARCODE>                     the cartridges in the import/export station
    excluded/tapes/, excluded/drives/     what the mount does not use

A read returns JSON: one object on one line for a cartridge or a drive, and one such line
for each member of a list.

An operation is a rename. It returns when the request is accepted; the object moves when
the operation has ended well, and its text tells how the last one ended:

    mv excluded/drives/<serial> drives/     use the drive (open and reserve it)
    mv drives/<serial> excluded/drives/     stop using it
    mv tapes/<BARCODE> drives/<serial>/     move the cartridge into the drive
    mv drives/<serial>/<BARCODE> tapes/     move it back to storage
    mv tapes/<BARCODE> drives/<serial>/mount                mount the volume on <BARCODE>/
    mv drives/<serial>/<BARCODE> drives/<serial>/mount      in the root of the mount
    mv drives/<serial>/<BARCODE> drives/<serial>/unmount
"""

import errno
import json
import os
import shutil
import signal
import stat
import subprocess
import sys
import threading
import time
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from common.altfs import format_tape  # noqa: E402
from common.changer import DRIVE_START, IE_START, STORAGE_START, FileLibrary  # noqa: E402

# The mount of a tape library is for Linux
pytestmark = [pytest.mark.mount, pytest.mark.skipif(sys.platform != "linux", reason="the library mount is for Linux")]

S0, S1, S2, S3, S4 = (STORAGE_START + i for i in range(5))
D1, D2 = DRIVE_START, DRIVE_START + 1
IE0 = IE_START


LAYERS = ("altfs", "changer")


def _drive_says(m, index, what, value=""):
    """What the file drive says of itself: 'alert' (TapeAlert flags in hex) or 'hwerror'. None takes it back."""
    path = m.lib.drive_files[index]
    path = path.with_name(f".{path.name}.{what}")
    if value is None:
        path.unlink()
    else:
        path.write_text(value + "\n")


FORMAT_KEYS = ("observed", "mount_result", "lock", "dp_space", "ip_space", "write_failed", "in_service",
               "unmount_result", "label_barcode", "volume_uuid", "generation", "valid_blocks")
MEDIA_KEYS = ("observed", "cart_type", "density", "encrypted", "worm", "write_protect", "total_dp",
              "remaining_dp", "total_ip", "remaining_ip", "tape_alert", "mam_barcode", "read_errors",
              "last_read_error")


def read_objects(path):
    """The objects of a text as they are: one JSON object on each line."""
    return [json.loads(line) for line in Path(path).read_text().splitlines()]


def read(path):
    """The objects of a text with the members of their layers side by side. No key is in
    two layers, which this checks."""
    out = []
    for obj in read_objects(path):
        flat = {k: v for k, v in obj.items() if k not in LAYERS}
        for layer in LAYERS:
            assert not set(flat) & set(obj[layer]), (layer, obj)
            flat.update(obj[layer])
        out.append(flat)
    return out


def read_list(path):
    """The members of a list: [(name, object)], read as read() does."""
    return [(obj.get("name", obj.get("serial")), obj) for obj in read(path)]


def _allow_other():
    """The process of a volume mounts inside the mount of the library, which fusermount
    reaches as root: a user who is not root has to let others into the mount."""
    if os.geteuid() == 0:
        return True
    try:
        return any(line.strip() == "user_allow_other" for line in Path("/etc/fuse.conf").read_text().splitlines())
    except OSError:
        return False


class Mount:
    def __init__(self, base, **library):
        library.setdefault("drives", ("DRV001.ULTRIUM-TD5", "DRV002.ULTRIUM-TD5"))
        library.setdefault("slots", 6)
        self.lib = FileLibrary(base / "lib", **library)
        self.mnt = base / "mnt"
        self.mnt.mkdir()
        # What the mount keeps of the library, by the serial number of the file changer
        self.data = base / "tapelib"
        self.state = self.data / "FLIB0001" / "state"

    def mount(self, *opts):
        cmd = ["altfs", "-o", f"devname={self.lib.dir}", "-o", "changer_backend=file", "-o", "tape_backend=file",
               "-o", f"tapelib_data_dir={self.data}"]
        for opt in opts:
            cmd += ["-o", opt]
        return subprocess.run(cmd + [str(self.mnt)], capture_output=True, text=True)

    def pids(self):
        """The processes of this mount, the oldest first: the parent, then one per volume."""
        out = subprocess.run(["pgrep", "-f", f"devname={self.lib.dir} "], capture_output=True, text=True).stdout
        started = []
        for pid in (int(p) for p in out.split()):
            # A process can end after pgrep has seen it: it is not one of the mount any more
            try:
                started.append((os.stat(f"/proc/{pid}").st_ctime, pid))
            except FileNotFoundError:
                pass
        return [pid for _, pid in sorted(started)]

    def umount(self):
        if os.path.ismount(self.mnt):
            # The kernel refuses a plain unmount while a volume is mounted inside
            if subprocess.run(["fusermount", "-u", str(self.mnt)], capture_output=True).returncode != 0:
                subprocess.run(["fusermount", "-u", "-z", str(self.mnt)], check=True)
        end = time.monotonic() + 30
        while self.pids() and time.monotonic() < end:
            time.sleep(0.05)
        assert not self.pids()


@pytest.fixture
def library(tmp_path):
    mounts = []

    def make(drives="DRV001", opts=(), library_drives=None, **kwargs):
        if "allow_other" in opts and not _allow_other():
            pytest.skip("allow_other needs user_allow_other in /etc/fuse.conf for a user who is not root")
        if library_drives:
            kwargs["drives"] = library_drives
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
    assert ls("") == ["drives", "excluded", "ie-slot", "tape-library", "tapes"]
    # tapes/ always has every cartridge the mount uses, wherever it is
    assert ls("tapes") == ["AAA001L5", "AAA002L5", "AAA003L5", "list"]
    assert ls("drives") == ["DRV001", "list"]
    assert ls("drives/DRV001") == ["AAA002L5", "check", "format", "rollback", "rollback-points", "status", "unformat"]
    assert ls("ie-slot") == ["AAA003L5"]
    assert ls("excluded") == ["drives", "tapes"]
    assert ls("excluded/tapes") == ["list", "unlabeled0"]
    assert ls("excluded/drives") == ["DRV002", "list"]
    assert ls("tape-library") == ["status"]
    assert "altfs-library:FLIB0001" in Path("/proc/self/mountinfo").read_text()


def test_lists(library):
    m = library(ie=1, cartridges={S0: "AAA001L5", D1: "AAA002L5", IE0: "AAA003L5", S3: "nolabel-1"})
    tapes = dict(read_list(m.mnt / "tapes" / "list"))
    assert sorted(tapes) == ["AAA001L5", "AAA002L5", "AAA003L5"]
    # A line of a list is the object that the file of the member returns
    for barcode in tapes:
        assert [tapes[barcode]] == read(m.mnt / "tapes" / barcode)
    assert (tapes["AAA001L5"]["where"], tapes["AAA001L5"]["address"]) == ("storage", S0)
    assert (tapes["AAA002L5"]["where"], tapes["AAA002L5"]["drive"]) == ("drive", "DRV001")
    assert tapes["AAA003L5"]["where"] == "ie"

    assert read(m.mnt / "drives" / "list") == read(m.mnt / "drives" / "DRV001" / "status")
    assert read(m.mnt / "excluded" / "drives" / "list") == read(m.mnt / "excluded" / "drives" / "DRV002")
    ((name, fields),) = read_list(m.mnt / "excluded" / "tapes" / "list")
    assert name == "unlabeled0" and fields["address"] == S3
    assert [fields] == read(m.mnt / "excluded" / "tapes" / "unlabeled0")


def test_text_is_one_json_object_on_a_line_with_its_layers(library):
    m = library(cartridges={S0: "AAA001L5", D1: "AAA002L5"})
    text = (m.mnt / "tapes" / "AAA002L5").read_text()
    assert text.endswith("}\n") and text.count("\n") == 1 and " " not in text
    (tape,) = read_objects(m.mnt / "tapes" / "AAA002L5")
    # Nothing is known of a cartridge that was never mounted: every key is there, with null
    assert tape.pop("ltfsformat") == dict.fromkeys(FORMAT_KEYS)
    assert tape.pop("media") == dict.fromkeys(MEDIA_KEYS) | {"read_errors": 0}
    assert tape.pop("changer").keys() == {"where", "address", "drive", "state", "home", "exception",
                                          "raw_volume_tag", "first_seen", "last_seen"}
    assert tape == {"schema": 1, "status": "NOT_MOUNTED_YET", "severity": "OK", "name": "AAA002L5",
                    "name_is_stable": True, "barcode": "AAA002L5",
                    "altfs": {"volume": None, "mountpoint": None, "mount_mode": None, "action": None,
                              "action_drive": None, "last_action": None, "last_drive": None, "last_result": None,
                              "last_finished": None, "check": None, "format_id": "L5",
                              "format_id_source": "barcode",
                              "label_mismatch": None, "excluded_reasons": [],
                              "available_actions": ["mount", "return", "format", "check", "rollback", "unformat"]}}

    (drive,) = read_objects(m.mnt / "drives" / "DRV001" / "status")
    assert drive["altfs"].pop("last_finished").endswith("Z")
    observed = drive["device"]["observed"]
    assert drive == {"schema": 1, "status": "AVAILABLE", "severity": "OK", "serial": "DRV001",
                     "altfs": {"used": True, "devname": str(m.lib.drive_files[0]), "action": None,
                               "action_tape": None, "last_action": "use", "last_tape": None, "last_result": 0,
                               "volume": None, "volume_pid": None, "check": None,
                               "available_actions": ["exclude", "format", "check", "rollback", "unformat"]},
                     "changer": {"address": D1, "full": True, "tape": "AAA002L5", "accessible": True,
                                 "exception": None},
                     "device": {"observed": observed, "tape_alert": "0000000000000000",
                                "cleaning_requested": False, "error": None, "error_time": None,
                                "read_errors": 0, "last_read_error": None}}
    assert observed.endswith("Z")

    text = (m.mnt / "tape-library" / "status").read_text()
    assert text.endswith("}\n") and text.count("\n") == 1
    (lib,) = read_objects(m.mnt / "tape-library" / "status")
    assert lib.pop("changer").pop("inventory_time").endswith("Z")
    assert lib == {"schema": 1, "status": "AVAILABLE", "severity": "OK", "serial": "FLIB0001",
                   "altfs": {"stopping": False, "running_actions": 0, "volumes": 0, "available_actions": ["refresh"]}}
    (lib,) = read_objects(m.mnt / "tape-library" / "status")
    assert lib["changer"].keys() == {"vendor", "model", "product_rev", "ready", "not_ready_reason", "stale",
                                     "inventory_time", "tapes", "unlabeled", "drives", "storage_free",
                                     "storage_unusable", "ie_free"}
    assert (lib["changer"]["ready"], lib["changer"]["stale"], lib["changer"]["not_ready_reason"]) == (True, False, None)
    assert (lib["changer"]["tapes"], lib["changer"]["unlabeled"], lib["changer"]["drives"]) == (2, 0, 2)


def test_tape_reads_the_same_under_each_of_its_names(library):
    m = library(ie=1, cartridges={S0: "AAA001L5", D1: "AAA002L5", IE0: "AAA003L5"})
    (tape,) = read(m.mnt / "tapes" / "AAA001L5")
    assert tape["where"] == "storage" and tape["address"] == S0
    assert tape["state"] == "available" and tape["drive"] is None

    (tape,) = read(m.mnt / "tapes" / "AAA002L5")
    assert tape["where"] == "drive" and tape["drive"] == "DRV001" and tape["state"] == "loaded"
    assert read(m.mnt / "drives" / "DRV001" / "AAA002L5") == [tape]

    (tape,) = read(m.mnt / "tapes" / "AAA003L5")
    assert tape["where"] == "ie" and tape["address"] == IE0
    assert read(m.mnt / "ie-slot" / "AAA003L5") == [tape]

    # A name that is right somewhere else is not there
    assert not (m.mnt / "drives" / "DRV001" / "AAA001L5").exists()
    assert not (m.mnt / "ie-slot" / "AAA001L5").exists()


def test_drives_the_mount_uses_and_those_it_does_not(library):
    m = library(drives="DRV002", cartridges={D1: "AAA001L5", D2: "AAA002L5"})
    (drive,) = read(m.mnt / "drives" / "DRV002" / "status")
    assert drive["used"] is True and drive["tape"] == "AAA002L5" and drive["address"] == D2
    assert drive["devname"] == str(m.lib.drive_files[1]) and drive["last_action"] == "use"
    (drive,) = read(m.mnt / "excluded" / "drives" / "DRV001")
    assert drive["used"] is False and drive["tape"] == "AAA001L5"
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
    assert {first["address"], second["address"]} == {S0, S3}
    assert first["state"] == second["state"] == "duplicate"
    assert [name for name, _ in read_list(m.mnt / "tapes" / "list")] == ["AAA001L5", "AAA001L5"]


def test_cartridges_without_a_barcode_are_excluded(library):
    m = library(cartridges={S0: "AAA001L5", S1: "nolabel-1", S4: "nolabel-2"})
    assert sorted(os.listdir(m.mnt / "tapes")) == ["AAA001L5", "list"]
    assert sorted(os.listdir(m.mnt / "excluded" / "tapes")) == ["list", "unlabeled0", "unlabeled1"]
    (first,) = read(m.mnt / "excluded" / "tapes" / "unlabeled0")
    (second,) = read(m.mnt / "excluded" / "tapes" / "unlabeled1")
    # By element address, and the number is a rank that may change
    assert (first["address"], second["address"]) == (S1, S4)
    assert first["barcode"] is None and first["name_is_stable"] is False and first["name"] == "unlabeled0"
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
    # Nothing watches the changer, and a read does not ask it: the tables are the ones
    # that were committed last
    assert "AAA009L5" not in os.listdir(m.mnt / "tapes")
    # An operation gets the unit attention and reads the library again
    _refresh(m)
    assert sorted(os.listdir(m.mnt / "tape-library")) == ["status"]
    assert _status(m.mnt / "tape-library" / "status") == ("AVAILABLE", "OK")
    (tape,) = read(m.mnt / "tapes" / "AAA009L5")
    assert tape["address"] == S2
    assert len(read_list(m.mnt / "tapes" / "list")) == 2


def _refresh(m):
    """mv tape-library/status tape-library/refresh: ask the changer what has changed.

    Only an operation does that. A read returns the tables as they were committed last.
    """
    os.rename(m.mnt / "tape-library" / "status", m.mnt / "tape-library" / "refresh")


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
    assert before["used"] is False and before["devname"] is None and before["last_action"] is None

    assert _mv(excluded / "DRV002", str(used) + "/").returncode == 0
    assert _wait(lambda: (used / "DRV002").is_dir())
    assert sorted(os.listdir(used)) == ["DRV001", "DRV002", "list"]
    assert sorted(os.listdir(excluded)) == ["list"]
    (status,) = read(used / "DRV002" / "status")
    assert status["used"] is True and status["action"] is None
    assert status["last_action"] == "use" and status["last_result"] == 0 and status["last_finished"]
    assert status["devname"] == str(m.lib.drive_files[1])
    # The cartridge that was in the drive is where it was, and shows in the drive now
    assert sorted(os.listdir(used / "DRV002")) == ["AAA002L5", "check", "format", "rollback", "rollback-points", "status", "unformat"]
    assert m.lib.content(D2) == "AAA002L5"

    assert _mv(used / "DRV002", str(excluded) + "/").returncode == 0
    assert _wait(lambda: (excluded / "DRV002").is_file())
    assert sorted(os.listdir(used)) == ["DRV001", "list"]
    (after,) = read(excluded / "DRV002")
    assert after["used"] is False and after["devname"] is None
    assert after["last_action"] == "exclude" and after["last_result"] == 0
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
    assert _wait(lambda: read(excluded / "DRV002")[0]["last_action"] == "use")
    (status,) = read(excluded / "DRV002")
    assert status["used"] is False and status["action"] is None and int(status["last_result"]) > 0
    assert not (used / "DRV002").exists()

    os.chmod(m.lib.drive_files[1], 0o644)
    os.rename(excluded / "DRV002", used / "DRV002")
    assert _wait(lambda: (used / "DRV002").is_dir())
    assert read(used / "DRV002" / "status")[0]["last_result"] == 0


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
        assert "ACL0025I" in r.stderr and "ACL0026W" in r.stderr and "ACL0028W" in r.stderr
        assert sorted(os.listdir(m.mnt / "drives")) == ["DRV001", "list"]
        (status,) = read(m.mnt / "excluded" / "drives" / "DRV002")
        assert status["last_action"] == "use" and int(status["last_result"]) > 0
    finally:
        m.umount()


def _done(path, action):
    """Wait until the last operation on the object is action; its text."""
    assert _wait(lambda: read(path)[0]["action"] is None and read(path)[0]["last_action"] == action), read(path)
    return read(path)[0]


def test_cartridge_is_moved_into_a_drive_and_back_with_mv(library):
    m = library(cartridges={S0: "AAA001L5", S2: "AAA002L5"})
    tapes, drive = m.mnt / "tapes", m.mnt / "drives" / "DRV001"

    assert _mv(tapes / "AAA002L5", str(drive) + "/").returncode == 0
    tape = _done(tapes / "AAA002L5", "move")
    assert tape["last_result"] == 0 and tape["last_drive"] == "DRV001"
    assert tape["where"] == "drive" and tape["drive"] == "DRV001" and tape["home"] == S2
    assert sorted(os.listdir(drive)) == ["AAA002L5", "check", "format", "rollback", "rollback-points", "status", "unformat"]
    # tapes/ is the list of the cartridges, not a place: the name stays
    assert sorted(os.listdir(tapes)) == ["AAA001L5", "AAA002L5", "list"]
    assert read(drive / "AAA002L5") == [tape]
    status = read(drive / "status")[0]
    assert status["tape"] == "AAA002L5" and status["last_action"] == "move" and status["last_tape"] == "AAA002L5"
    assert m.lib.content(D1) == "AAA002L5" and m.lib.content(S2) is None

    # The destination of the way back exists, and mv replaces it without a question
    assert _mv(drive / "AAA002L5", str(tapes) + "/").returncode == 0
    tape = _done(tapes / "AAA002L5", "return")
    assert tape["last_result"] == 0 and tape["where"] == "storage" and tape["address"] == S2
    assert sorted(os.listdir(drive)) == ["check", "format", "rollback", "rollback-points", "status", "unformat"]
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
        assert '"where":"drive"' in f.read()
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
    assert status["last_action"] == "move" and status["last_result"] == tape["last_result"]
    assert sorted(os.listdir(drive)) == ["check", "format", "rollback", "rollback-points", "status", "unformat"] and m.lib.content(S0) == "AAA001L5"

    os.rename(tapes / "AAA001L5", drive / "AAA001L5")
    assert _wait(lambda: read(tapes / "AAA001L5")[0]["where"] == "drive")
    assert read(tapes / "AAA001L5")[0]["last_result"] == 0


# A volume is mounted by a child of the mount, through fusermount: it has to get into the
# file system of the library, which only root may without allow_other
VOLUMES = () if os.geteuid() == 0 else ("allow_other",)
LTFS_VOLUME_BUSY, LTFS_VOLUME_SERVER_ENDED = 6016, 6017


def _formatted(m, *names):
    for name in names:
        format_tape(m.lib.cartridge_dir(name), serial=name[:6], label=name)


def _mounted(m, barcode, serial="DRV001"):
    tape = _done(m.mnt / "tapes" / barcode, "mount")
    assert tape["last_result"] == 0 and tape["volume"] == "mounted", tape
    assert tape["mountpoint"] == str(m.mnt / barcode) and tape["drive"] == serial
    assert os.path.ismount(m.mnt / barcode)
    return tape


def test_volume_is_mounted_and_unmounted_with_mv(library):
    m = library(opts=VOLUMES, cartridges={S0: "AAA001L5", S1: "AAA002L5"})
    _formatted(m, "AAA001L5")
    tapes, drive, vol = m.mnt / "tapes", m.mnt / "drives" / "DRV001", m.mnt / "AAA001L5"
    assert sorted(os.listdir(m.mnt)) == ["drives", "excluded", "ie-slot", "tape-library", "tapes"]

    # From storage: the cartridge is moved, then mounted
    assert _mv(tapes / "AAA001L5", drive / "mount").returncode == 0
    _mounted(m, "AAA001L5")
    assert sorted(os.listdir(m.mnt)) == ["AAA001L5", "drives", "excluded", "ie-slot", "tape-library", "tapes"]
    assert m.lib.content(D1) == "AAA001L5"
    # The target of the rename was a word, not a name: nothing is called mount
    assert sorted(os.listdir(drive)) == ["AAA001L5", "check", "format", "rollback", "rollback-points", "status", "unformat"] and not (drive / "mount").exists()
    status = read(drive / "status")[0]
    assert status["volume"] == "mounted" and int(status["volume_pid"]) in m.pids()[1:]
    assert len(m.pids()) == 2
    (vol / "file").write_text("one")
    assert os.stat(vol).st_dev != os.stat(m.mnt).st_dev

    # Unmount only: the cartridge stays in the drive
    assert _mv(drive / "AAA001L5", drive / "unmount").returncode == 0
    tape = _done(tapes / "AAA001L5", "unmount")
    assert tape["last_result"] == 0 and tape["volume"] is None and tape["mountpoint"] is None
    assert tape["where"] == "drive" and m.lib.content(D1) == "AAA001L5"
    assert not vol.exists() and "AAA001L5" not in os.listdir(m.mnt)
    assert not (drive / "unmount").exists() and len(m.pids()) == 1
    assert read(drive / "status")[0]["volume_pid"] is None

    # From the drive, and the file that was written is on the tape
    os.rename(drive / "AAA001L5", drive / "mount")
    _mounted(m, "AAA001L5")
    assert (vol / "file").read_text() == "one"
    (vol / "file2").write_text("two")

    # Back to storage while mounted: unmounted first
    os.rename(drive / "AAA001L5", tapes / "AAA001L5")
    tape = _done(tapes / "AAA001L5", "return")
    assert tape["last_result"] == 0 and tape["where"] == "storage" and tape["volume"] is None
    assert not vol.exists() and m.lib.content(D1) is None and len(m.pids()) == 1

    os.rename(tapes / "AAA001L5", drive / "mount")
    _mounted(m, "AAA001L5")
    assert sorted(os.listdir(vol)) == ["file", "file2"]


def test_drive_serves_one_volume_after_another_and_two_drives_two_at_once(library):
    m = library(drives="DRV001:DRV002", opts=VOLUMES, cartridges={S0: "AAA001L5", S1: "AAA002L5"})
    _formatted(m, "AAA001L5", "AAA002L5")
    tapes, d1, d2 = m.mnt / "tapes", m.mnt / "drives" / "DRV001", m.mnt / "drives" / "DRV002"

    os.rename(tapes / "AAA001L5", d1 / "mount")
    os.rename(tapes / "AAA002L5", d2 / "mount")
    _mounted(m, "AAA001L5", "DRV001")
    _mounted(m, "AAA002L5", "DRV002")
    assert len(m.pids()) == 3
    (m.mnt / "AAA001L5" / "a").write_text("on 1")
    (m.mnt / "AAA002L5" / "b").write_text("on 2")
    # Two file systems: a rename from one to the other is no rename
    with pytest.raises(OSError) as e:
        os.rename(m.mnt / "AAA001L5" / "a", m.mnt / "AAA002L5" / "a")
    assert e.value.errno == errno.EXDEV

    for barcode, drive in (("AAA001L5", d1), ("AAA002L5", d2)):
        os.rename(drive / barcode, tapes / barcode)
    assert _done(tapes / "AAA001L5", "return")["where"] == "storage"
    assert _done(tapes / "AAA002L5", "return")["where"] == "storage"

    # The other way round: each drive has seen the other cartridge before
    os.rename(tapes / "AAA002L5", d1 / "mount")
    os.rename(tapes / "AAA001L5", d2 / "mount")
    _mounted(m, "AAA002L5", "DRV001")
    _mounted(m, "AAA001L5", "DRV002")
    assert os.listdir(m.mnt / "AAA001L5") == ["a"] and (m.mnt / "AAA001L5" / "a").read_text() == "on 1"
    assert os.listdir(m.mnt / "AAA002L5") == ["b"] and (m.mnt / "AAA002L5" / "b").read_text() == "on 2"


def test_unmount_is_refused_while_a_file_is_open(library):
    m = library(opts=VOLUMES, cartridges={D1: "AAA001L5"})
    _formatted(m, "AAA001L5")
    tapes, drive, vol = m.mnt / "tapes", m.mnt / "drives" / "DRV001", m.mnt / "AAA001L5"
    os.rename(drive / "AAA001L5", drive / "mount")
    _mounted(m, "AAA001L5")

    with open(vol / "file", "w") as f:
        f.write("kept")
        f.flush()
        # The request is accepted; the kernel refuses the unmount afterwards
        os.rename(drive / "AAA001L5", drive / "unmount")
        tape = _done(tapes / "AAA001L5", "unmount")
        assert int(tape["last_result"]) == LTFS_VOLUME_BUSY and tape["volume"] == "mounted"
        # The same for the way back to storage, and the cartridge stays
        os.rename(drive / "AAA001L5", tapes / "AAA001L5")
        tape = _done(tapes / "AAA001L5", "return")
        assert int(tape["last_result"]) == LTFS_VOLUME_BUSY and tape["where"] == "drive"
        assert os.path.ismount(vol)
        f.write(" and written")

    os.rename(drive / "AAA001L5", drive / "unmount")
    assert _done(tapes / "AAA001L5", "unmount")["last_result"] == 0
    os.rename(drive / "AAA001L5", drive / "mount")
    _mounted(m, "AAA001L5")
    assert (vol / "file").read_text() == "kept and written"


def test_forced_unmount_does_not_wait_for_an_open_file(library):
    m = library(opts=VOLUMES, cartridges={D1: "AAA001L5"})
    _formatted(m, "AAA001L5")
    tapes, drive, vol = m.mnt / "tapes", m.mnt / "drives" / "DRV001", m.mnt / "AAA001L5"
    os.rename(drive / "AAA001L5", drive / "mount")
    _mounted(m, "AAA001L5")

    fd = os.open(vol / "file", os.O_WRONLY | os.O_CREAT)
    os.write(fd, b"written before the unmount")
    os.rename(drive / "AAA001L5", drive / "unmount")
    assert int(_done(tapes / "AAA001L5", "unmount")["last_result"]) == LTFS_VOLUME_BUSY

    # The forced one goes through: the volume is gone, the cartridge stays, the library goes on
    os.rename(drive / "AAA001L5", drive / "unmount-force")
    tape = _done(tapes / "AAA001L5", "unmount")
    assert tape["last_result"] == 0 and tape["volume"] is None and tape["where"] == "drive"
    assert not os.path.ismount(vol) and len(m.pids()) == 1
    assert not (drive / "unmount-force").exists()
    # The file that was open answers no more
    with pytest.raises(OSError) as e:
        os.write(fd, b"after")
    assert e.value.errno == errno.ENOTCONN
    with pytest.raises(OSError):
        os.close(fd)

    # What was written before is on the tape
    os.rename(drive / "AAA001L5", drive / "mount")
    _mounted(m, "AAA001L5")
    assert (vol / "file").read_text() == "written before the unmount"
    # A volume that is not mounted has nothing to force
    os.rename(drive / "AAA001L5", drive / "unmount-force")
    assert _done(tapes / "AAA001L5", "unmount")["last_result"] == 0
    with pytest.raises(OSError) as e:
        os.rename(drive / "AAA001L5", drive / "unmount-force")
    assert e.value.errno == errno.EINVAL


def test_mount_that_fails_leaves_the_cartridge_in_the_drive(library):
    m = library(opts=VOLUMES, cartridges={S0: "AAA001L5", S1: "AAA002L5"})
    _formatted(m, "AAA002L5")
    tapes, drive = m.mnt / "tapes", m.mnt / "drives" / "DRV001"

    # Not formatted: the mount fails in the parent, with the error code of libaltfs
    os.rename(tapes / "AAA001L5", drive / "mount")
    tape = _done(tapes / "AAA001L5", "mount")
    assert int(tape["last_result"]) > 0 and tape["volume"] is None and tape["where"] == "drive"
    status = read(drive / "status")[0]
    assert status["last_action"] == "mount" and status["last_result"] == tape["last_result"]
    assert status["volume"] is None and status["used"] is True
    assert "AAA001L5" not in os.listdir(m.mnt) and len(m.pids()) == 1

    # The drive is as usable as before
    os.rename(drive / "AAA001L5", tapes / "AAA001L5")
    assert _done(tapes / "AAA001L5", "return")["where"] == "storage"
    os.rename(tapes / "AAA002L5", drive / "mount")
    _mounted(m, "AAA002L5")


def test_mounts_and_unmounts_that_are_refused(library):
    m = library(drives="DRV001:DRV002", opts=VOLUMES,
                cartridges={S0: "AAA001L5", S1: "AAA002L5", D2: "AAA003L5", IE0: "AAA004L5"}, ie=1)
    _formatted(m, "AAA001L5")
    tapes, d1, d2 = m.mnt / "tapes", m.mnt / "drives" / "DRV001", m.mnt / "drives" / "DRV002"

    def refused(src, dst, *errnos):
        with pytest.raises(OSError) as e:
            os.rename(src, dst)
        assert e.value.errno in errnos, e.value

    refused(tapes / "AAA002L5", d2 / "mount", errno.EBUSY)              # the drive is full
    refused(tapes / "AAA003L5", d1 / "mount", errno.EBUSY)              # it is in another drive
    refused(tapes / "AAA004L5", d1 / "mount", errno.EPERM)              # import/export station
    refused(tapes / "AAA009L5", d1 / "mount", errno.ENOENT)
    refused(tapes / "AAA001L5", m.mnt / "drives" / "DRV009" / "mount", errno.ENOENT)
    refused(d2 / "AAA003L5", d1 / "mount", errno.EPERM)                 # the word of another drive
    refused(d2 / "AAA003L5", d2 / "unmount", errno.EINVAL)              # it is not mounted
    refused(tapes / "AAA003L5", d2 / "unmount", errno.EPERM)
    refused(d2 / "status", d2 / "mount", errno.EPERM)

    os.rename(tapes / "AAA001L5", d1 / "mount")
    _mounted(m, "AAA001L5")
    refused(d1 / "AAA001L5", d1 / "mount", errno.EEXIST)                # mounted already
    refused(tapes / "AAA001L5", d1 / "mount", errno.EEXIST)
    refused(d1, m.mnt / "excluded" / "drives" / "DRV001", errno.EBUSY)  # a drive with a volume stays
    # The directory of the volume is where a file system is mounted: the kernel keeps it
    refused(m.mnt / "AAA001L5", m.mnt / "AAA009L5", errno.EBUSY, errno.EXDEV)
    with pytest.raises(OSError):
        os.rmdir(m.mnt / "AAA001L5")
    with pytest.raises(OSError):
        os.mkdir(m.mnt / "AAA009L5")
    assert os.path.ismount(m.mnt / "AAA001L5")


@pytest.mark.parametrize("open_file", [False, True], ids=["closed", "open"])
def test_volumes_end_by_themselves_when_the_parent_is_gone(library, open_file):
    m = library(drives="DRV001:DRV002", opts=VOLUMES, cartridges={D1: "AAA001L5", D2: "AAA002L5"})
    _formatted(m, "AAA001L5", "AAA002L5")
    fd = None
    for serial, barcode in (("DRV001", "AAA001L5"), ("DRV002", "AAA002L5")):
        os.rename(m.mnt / "drives" / serial / barcode, m.mnt / "drives" / serial / "mount")
        _mounted(m, barcode, serial)
        (m.mnt / barcode / "closed").write_text("closed before " + barcode)
    if open_file:
        fd = os.open(m.mnt / "AAA001L5" / "open", os.O_WRONLY | os.O_CREAT)
        os.write(fd, b"open before")
    assert len(m.pids()) == 3

    # The parent goes without a word. Nobody can ask the children for an unmount any more:
    # each of them writes its index and ends, with or without an open file
    os.kill(m.pids()[0], signal.SIGKILL)
    assert _wait(lambda: not m.pids(), timeout=30)
    if fd is not None:
        with pytest.raises(OSError):
            os.close(fd)
    # What the parent left in the tree answers no more, and is taken away by hand
    with pytest.raises(OSError):
        os.listdir(m.mnt)
    subprocess.run(["fusermount", "-u", "-z", str(m.mnt)], check=True)

    # The cartridges are where they were, and the volumes have what was written
    r = m.mount("drives=DRV001:DRV002", *VOLUMES)
    assert r.returncode == 0, r.stderr[-2000:]
    assert m.lib.content(D1) == "AAA001L5" and m.lib.content(D2) == "AAA002L5"
    for serial, barcode in (("DRV001", "AAA001L5"), ("DRV002", "AAA002L5")):
        os.rename(m.mnt / "drives" / serial / barcode, m.mnt / "drives" / serial / "mount")
        _mounted(m, barcode, serial)
        assert (m.mnt / barcode / "closed").read_text() == "closed before " + barcode
    if open_file:
        assert (m.mnt / "AAA001L5" / "open").read_text() == "open before"


def test_volume_whose_process_dies_is_cleaned_up_after(library):
    m = library(opts=VOLUMES, cartridges={D1: "AAA001L5"})
    _formatted(m, "AAA001L5")
    tapes, drive, vol = m.mnt / "tapes", m.mnt / "drives" / "DRV001", m.mnt / "AAA001L5"
    os.rename(drive / "AAA001L5", drive / "mount")
    _mounted(m, "AAA001L5")
    os.kill(int(read(drive / "status")[0]["volume_pid"]), signal.SIGKILL)
    tape = _done(tapes / "AAA001L5", "serve")
    assert int(tape["last_result"]) == LTFS_VOLUME_SERVER_ENDED
    assert tape["volume"] is None and tape["where"] == "drive"
    # Its mount is gone with it, and nothing is mounted again on its own
    assert _wait(lambda: "AAA001L5" not in os.listdir(m.mnt))
    assert not os.path.ismount(vol) and len(m.pids()) == 1
    time.sleep(0.5)
    assert read(tapes / "AAA001L5")[0]["volume"] is None

    os.rename(drive / "AAA001L5", drive / "mount")
    _mounted(m, "AAA001L5")

    # With data on the tape that no index tells of, the volume needs a recovery: the mount
    # says so, as it does for a single drive
    (vol / "file").write_text("not in an index")
    with open(vol / "file") as f:
        os.fsync(f.fileno())
    os.kill(int(read(drive / "status")[0]["volume_pid"]), signal.SIGKILL)
    assert int(_done(tapes / "AAA001L5", "serve")["last_result"]) == LTFS_VOLUME_SERVER_ENDED
    os.rename(drive / "AAA001L5", drive / "mount")
    tape = _done(tapes / "AAA001L5", "mount")
    assert int(tape["last_result"]) > 0 and tape["volume"] is None and tape["where"] == "drive"


def test_volume_unmounted_from_outside_is_noticed(library):
    m = library(opts=VOLUMES, cartridges={D1: "AAA001L5"})
    _formatted(m, "AAA001L5")
    tapes, drive, vol = m.mnt / "tapes", m.mnt / "drives" / "DRV001", m.mnt / "AAA001L5"
    os.rename(drive / "AAA001L5", drive / "mount")
    _mounted(m, "AAA001L5")
    (vol / "file").write_text("written")

    subprocess.run(["fusermount", "-u", str(vol)], check=True)
    # The child wrote the index and ended with 0: no failure, and the volume is gone
    tape = _done(tapes / "AAA001L5", "serve")
    assert tape["last_result"] == 0 and tape["volume"] is None and tape["where"] == "drive"
    assert "AAA001L5" not in os.listdir(m.mnt)

    os.rename(drive / "AAA001L5", drive / "mount")
    _mounted(m, "AAA001L5")
    assert (vol / "file").read_text() == "written"


def test_end_of_the_mount_ends_its_volumes(library, tmp_path):
    m = library(drives="DRV001:DRV002", opts=VOLUMES, cartridges={D1: "AAA001L5", D2: "AAA002L5"})
    _formatted(m, "AAA001L5", "AAA002L5")
    for serial, barcode in (("DRV001", "AAA001L5"), ("DRV002", "AAA002L5")):
        os.rename(m.mnt / "drives" / serial / barcode, m.mnt / "drives" / serial / "mount")
        _mounted(m, barcode, serial)
        (m.mnt / barcode / "file").write_text(barcode)
    assert len(m.pids()) == 3

    # A plain unmount of the library is refused by the kernel while volumes are inside
    assert subprocess.run(["fusermount", "-u", str(m.mnt)], capture_output=True).returncode != 0
    assert os.path.ismount(m.mnt / "AAA001L5")

    # The stop of the service: each child writes its index, and all of them end
    os.kill(m.pids()[0], signal.SIGTERM)
    assert _wait(lambda: not m.pids(), timeout=30)
    assert not os.path.ismount(m.mnt)
    # The cartridges are back in storage
    assert m.lib.content(D1) is None and m.lib.content(D2) is None

    r = m.mount("drives=DRV001:DRV002", *VOLUMES)
    assert r.returncode == 0, r.stderr[-2000:]
    for serial, barcode in (("DRV001", "AAA001L5"), ("DRV002", "AAA002L5")):
        os.rename(m.mnt / "tapes" / barcode, m.mnt / "drives" / serial / "mount")
        _mounted(m, barcode, serial)
        assert (m.mnt / barcode / "file").read_text() == barcode


def test_end_of_the_mount_does_not_wait_for_an_open_file(library):
    m = library(opts=VOLUMES, cartridges={D1: "AAA001L5"})
    _formatted(m, "AAA001L5")
    drive, vol = m.mnt / "drives" / "DRV001", m.mnt / "AAA001L5"
    os.rename(drive / "AAA001L5", drive / "mount")
    _mounted(m, "AAA001L5")

    fd = os.open(vol / "file", os.O_WRONLY | os.O_CREAT)
    os.write(fd, b"written before the stop")
    # The open file keeps the file system of the volume alive after the lazy unmount: the
    # parent tells the child to end, and the child writes the index
    os.kill(m.pids()[0], signal.SIGTERM)
    assert _wait(lambda: not m.pids(), timeout=30)
    with pytest.raises(OSError):
        os.close(fd)

    r = m.mount("drives=DRV001", *VOLUMES)
    assert r.returncode == 0, r.stderr[-2000:]
    os.rename(m.mnt / "tapes" / "AAA001L5", drive / "mount")
    _mounted(m, "AAA001L5")
    assert (vol / "file").read_text() == "written before the stop"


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
    # What is not a medium changer is taken for the drive of one tape, and fails as that
    r = subprocess.run(["altfs", "-o", f"devname={tmp_path / 'no-such-library'}", "-o", "changer_backend=file",
                        "-o", "tape_backend=file", str(m.mnt)], capture_output=True, text=True)
    assert r.returncode != 0 and "ACL0021E" not in r.stderr
    assert not os.path.ismount(m.mnt)

    r = subprocess.run(["altfs", "-o", f"devname={m.lib.dir}", "-o", "changer_backend=no-such-backend",
                        str(m.mnt)], capture_output=True, text=True)
    assert r.returncode != 0 and "AFS0164E" in r.stderr
    assert not os.path.ismount(m.mnt)


def test_device_says_whether_it_is_a_library_or_a_drive(library, tmp_path):
    # A medium changer mounts its library, with nothing but its name
    m = library(cartridges={S0: "AAA001L5"})
    assert "altfs-library:" in Path("/proc/self/mountinfo").read_text()
    assert sorted(os.listdir(m.mnt)) == ["drives", "excluded", "ie-slot", "tape-library", "tapes"]

    # The directory of a cartridge is the drive of one tape, also with a medium changer backend
    # at hand. -o drives is of a library and is refused there.
    _formatted(m, "AAA001L5")
    single = tmp_path / "single"
    single.mkdir()
    base = ["altfs", "-o", f"devname={m.lib.cartridge_dir('AAA001L5')}", "-o", "changer_backend=file",
            "-o", "tape_backend=file"]
    r = subprocess.run(base + ["-o", "drives=DRV001", str(single)], capture_output=True, text=True)
    assert r.returncode != 0 and "AFS0169E" in r.stderr and not os.path.ismount(single)
    r = subprocess.run(base + [str(single)], capture_output=True, text=True)
    assert r.returncode == 0, r.stderr[-2000:]
    try:
        assert os.path.ismount(single) and os.listdir(single) == []
    finally:
        subprocess.run(["fusermount", "-u", str(single)], check=True)


def test_condition_record_follows_the_mount_and_the_unmount(library, tmp_path):
    cache = tmp_path / "tapelib" / "FLIB0001" / "state"
    m = library(opts=VOLUMES, cartridges={S0: "AAA001L5"})
    _formatted(m, "AAA001L5")
    tapes, drive = m.mnt / "tapes", m.mnt / "drives" / "DRV001"

    os.rename(tapes / "AAA001L5", drive / "mount")
    tape = _mounted(m, "AAA001L5")
    fmt, media = tape["ltfsformat"], tape["media"]
    assert tuple(fmt) == FORMAT_KEYS and tuple(media) == MEDIA_KEYS
    assert fmt["observed"] and fmt["mount_result"] == 0 and fmt["in_service"] is True
    assert (fmt["lock"], fmt["dp_space"], fmt["ip_space"]) == ("unlocked", "ok", "ok")
    assert fmt["write_failed"] == 0 and fmt["unmount_result"] is None
    assert fmt["label_barcode"] == "AAA001" and len(fmt["volume_uuid"]) == 36 and fmt["generation"] >= 1
    assert media["observed"] and media["cart_type"] and media["density"]
    assert media["write_protect"] == "none" and media["worm"] is False
    assert media["total_dp"] > media["total_ip"] > 0 and media["remaining_dp"] > 0
    assert media["read_errors"] == 0 and media["last_read_error"] is None
    # The record is a file of its own, written by the process that holds the drive
    record = json.loads((cache / "AAA001L5.cond").read_text())
    assert record == {"schema": 1, "ltfsformat": fmt, "media": media}

    (m.mnt / "AAA001L5" / "file").write_text("x")
    os.rename(drive / "AAA001L5", drive / "unmount")
    tape = _done(tapes / "AAA001L5", "unmount")
    after = tape["ltfsformat"]
    assert after["in_service"] is False and after["unmount_result"] == 0
    assert after["generation"] > fmt["generation"] and after["volume_uuid"] == fmt["volume_uuid"]

    # In storage, the record is what was seen last
    os.rename(drive / "AAA001L5", tapes / "AAA001L5")
    tape = _done(tapes / "AAA001L5", "return")
    assert tape["where"] == "storage" and tape["ltfsformat"] == after


def test_condition_record_of_a_mount_that_fails_and_of_a_process_that_dies(library, tmp_path):
    cache = tmp_path / "tapelib" / "FLIB0001" / "state"
    m = library(opts=VOLUMES, cartridges={S0: "AAA001L5", S1: "AAA002L5"})
    _formatted(m, "AAA002L5")
    tapes, drive = m.mnt / "tapes", m.mnt / "drives" / "DRV001"

    # Not formatted: the parent writes how the mount went, and what the drive says of the medium
    os.rename(tapes / "AAA001L5", drive / "mount")
    tape = _done(tapes / "AAA001L5", "mount")
    fmt = tape["ltfsformat"]
    assert fmt["mount_result"] == tape["last_result"] > 0 and fmt["in_service"] is False
    assert fmt["lock"] is None and fmt["generation"] is None
    assert tape["media"]["observed"] and tape["media"]["cart_type"]
    os.rename(drive / "AAA001L5", tapes / "AAA001L5")
    _done(tapes / "AAA001L5", "return")

    # The process ends without an unmount: nobody has looked at the format since
    os.rename(tapes / "AAA002L5", drive / "mount")
    _mounted(m, "AAA002L5")
    os.kill(read(drive / "status")[0]["volume_pid"], signal.SIGKILL)
    tape = _done(tapes / "AAA002L5", "serve")
    assert tape["ltfsformat"] == dict.fromkeys(FORMAT_KEYS)
    assert tape["media"]["observed"] and tape["media"]["cart_type"]
    assert json.loads((cache / "AAA002L5.cond").read_text())["ltfsformat"]["in_service"] is True


def _status(path):
    (obj,) = read(path)
    return obj["status"], obj["severity"]


def test_overall_status_of_a_cartridge_follows_what_the_layers_say(library, tmp_path):
    cache = tmp_path / "tapelib" / "FLIB0001" / "state"
    m = library(opts=VOLUMES, ie=1,
                cartridges={S0: "AAA001L5", S1: "AAA002L5", S2: "BBB001L5", S3: "nolabel-1", S4: "CLN001L1"})
    _formatted(m, "AAA001L5", "BBB001L5")
    tapes, drive = m.mnt / "tapes", m.mnt / "drives" / "DRV001"

    # Nobody has looked at the tape: the kind is a guess from the barcode
    (tape,) = read(tapes / "AAA001L5")
    assert (tape["status"], tape["severity"]) == ("NOT_MOUNTED_YET", "OK")
    assert (tape["format_id"], tape["format_id_source"], tape["label_mismatch"]) == ("L5", "barcode", None)
    # Not used at all: no barcode, and a cleaning cartridge
    (tape,) = read(m.mnt / "excluded" / "tapes" / "unlabeled0")
    assert (tape["status"], tape["severity"], tape["excluded_reasons"]) == ("EXCLUDED", "INFO", ["unlabeled"])
    assert tape["available_actions"] == [] and tape["format_id"] is None
    assert not (tapes / "CLN001L1").exists()
    (tape,) = read(m.mnt / "excluded" / "tapes" / "CLN001L1")
    assert (tape["status"], tape["excluded_reasons"], tape["available_actions"]) == ("EXCLUDED", ["cleaning"], [])
    assert sorted(os.listdir(m.mnt / "excluded" / "tapes")) == ["CLN001L1", "list", "unlabeled0"]
    with pytest.raises(OSError) as e:
        os.rename(m.mnt / "excluded" / "tapes" / "CLN001L1", tapes / "CLN001L1")
    assert e.value.errno == errno.EPERM

    os.rename(tapes / "AAA001L5", drive / "mount")
    tape = _mounted(m, "AAA001L5")
    assert (tape["status"], tape["severity"]) == ("WRITABLE", "OK")
    # The drive said what the cartridge is, and the label of the volume is the one of the barcode
    assert (tape["format_id"], tape["format_id_source"], tape["label_mismatch"]) == ("L5", "drive", False)
    os.rename(drive / "AAA001L5", tapes / "AAA001L5")
    tape = _done(tapes / "AAA001L5", "return")
    # In storage, the status is the one of what was seen last
    assert (tape["status"], tape["where"]) == ("WRITABLE", "storage")

    # Not formatted
    os.rename(tapes / "AAA002L5", drive / "mount")
    tape = _done(tapes / "AAA002L5", "mount")
    assert (tape["status"], tape["severity"]) == ("NEED_FORMAT", "INFO") and tape["label_mismatch"] is None
    os.rename(drive / "AAA002L5", tapes / "AAA002L5")
    _done(tapes / "AAA002L5", "return")

    # The process dies while it serves: nobody knows the format until the next mount, which
    # finds the volume as the process left it
    os.rename(tapes / "BBB001L5", drive / "mount")
    _mounted(m, "BBB001L5")
    (m.mnt / "BBB001L5" / "file").write_text("x")
    os.kill(read(drive / "status")[0]["volume_pid"], signal.SIGKILL)
    tape = _done(tapes / "BBB001L5", "serve")
    assert (tape["status"], tape["severity"]) == ("NOT_MOUNTED_YET", "OK")


def test_overall_status_from_a_record(library, tmp_path):
    """The conditions that a file backend does not get into by itself, from a record as a
    process would have left it."""
    cache = tmp_path / "tapelib" / "FLIB0001" / "state"
    m = library(opts=VOLUMES, cartridges={S0: "AAA001L5"})
    _formatted(m, "AAA001L5")
    tapes, drive = m.mnt / "tapes", m.mnt / "drives" / "DRV001"
    os.rename(tapes / "AAA001L5", drive / "mount")
    _mounted(m, "AAA001L5")
    os.rename(drive / "AAA001L5", tapes / "AAA001L5")
    _done(tapes / "AAA001L5", "return")
    assert _status(tapes / "AAA001L5") == ("WRITABLE", "OK")
    good = json.loads((cache / "AAA001L5.cond").read_text())

    def status(ltfsformat=(), media=()):
        record = json.loads(json.dumps(good))
        record["ltfsformat"].update(ltfsformat)
        record["media"].update(media)
        (cache / "AAA001L5.cond").write_text(json.dumps(record, separators=(",", ":")) + "\n")
        return _status(tapes / "AAA001L5")

    failed = {"lock": None, "dp_space": None, "ip_space": None, "write_failed": None, "generation": None,
              "valid_blocks": None}
    assert status({"lock": "locked"}) == ("WRITE_PROTECTED", "OK")
    assert status(media={"write_protect": "physical"}) == ("WRITE_PROTECTED", "OK")
    assert status({"dp_space": "less"}) == ("METADATA_WRITABLE", "INFO")
    assert status({"dp_space": "none"}) == ("FULL", "INFO")
    assert status({"dp_space": "none", "lock": "locked"}) == ("FULL", "INFO")
    assert status(failed | {"mount_result": 1099}) == ("MOUNT_FAILED", "ERROR")
    assert status({"unmount_result": 1099}) == ("NEED_RECOVERY", "ERROR")
    assert status({"write_failed": 1099, "dp_space": "none"}) == ("NEED_RECOVERY", "ERROR")
    assert status(failed | {"mount_result": 1015}) == ("NEED_RECOVERY", "ERROR")
    assert status(failed | {"mount_result": 1012}) == ("NEED_FORMAT", "INFO")
    assert status(failed | {"mount_result": 1038}) == ("NEED_HBA_CHECK", "ERROR")
    assert status(failed | {"mount_result": 21603}) == ("UNDECRYPTABLE", "ERROR")
    # A read that failed outweighs what is wrong with writing, and a mount that fails
    assert status(media={"read_errors": 1}) == ("READ_ERROR", "DEGRADED")
    assert status(failed | {"mount_result": 1015}, {"read_errors": 3}) == ("READ_ERROR", "DEGRADED")
    # The label of the volume is of another cartridge: told, and no status of its own
    status({"label_barcode": "ZZZ999"})
    (tape,) = read(tapes / "AAA001L5")
    assert (tape["status"], tape["label_mismatch"]) == ("WRITABLE", True)


def test_overall_status_of_drives_and_of_the_library(library):
    m = library(cartridges={S0: "AAA001L5", S1: "AAA001L5", S2: "AAA003L5"})
    tapes, drive = m.mnt / "tapes", m.mnt / "drives" / "DRV001"
    lib = m.mnt / "tape-library" / "status"
    assert _status(drive / "status") == ("AVAILABLE", "OK")
    assert _status(m.mnt / "excluded" / "drives" / "DRV002") == ("EXCLUDED", "INFO")
    assert _status(lib) == ("AVAILABLE", "OK")
    # Two cartridges with one barcode: two lines, and neither can be asked for
    for tape in read(tapes / "AAA001L5"):
        assert (tape["status"], tape["severity"], tape["available_actions"]) == ("DUPLICATED", "WARNING", [])

    # A return that fails leaves the cartridge in the drive
    os.rename(tapes / "AAA003L5", drive / "AAA003L5")
    _done(tapes / "AAA003L5", "move")
    m.lib.inject("fail move 05/3B0D")
    os.rename(drive / "AAA003L5", tapes / "AAA003L5")
    tape = _done(tapes / "AAA003L5", "return")
    assert tape["last_result"] > 0 and tape["where"] == "drive"
    assert _status(drive / "status") == ("STUCK", "ERROR")
    os.rename(drive / "AAA003L5", tapes / "AAA003L5")
    _done(tapes / "AAA003L5", "return")
    assert _status(drive / "status") == ("AVAILABLE", "OK")


def test_drive_without_a_cleaning_cartridge_in_the_library_needs_cleaning(library):
    m = library(cartridges={S0: "AAA001L5"})
    tapes, drive = m.mnt / "tapes", m.mnt / "drives" / "DRV001"
    # TapeAlert flag 20, clean now. Nothing asks the drive between operations.
    _drive_says(m, 0, "alert", "80000")
    assert _status(drive / "status") == ("AVAILABLE", "OK")
    os.rename(tapes / "AAA001L5", drive / "AAA001L5")
    _done(tapes / "AAA001L5", "move")
    (status,) = read_objects(drive / "status")
    # With a cartridge in it the request is only shown: the library cleans an empty drive
    assert status["device"]["tape_alert"] == "0000000000080000" and status["device"]["cleaning_requested"] is True
    assert (status["status"], status["altfs"]["available_actions"]) == ("AVAILABLE", ["exclude", "format", "check", "rollback", "unformat"])
    os.rename(drive / "AAA001L5", tapes / "AAA001L5")
    _done(tapes / "AAA001L5", "return")
    # Empty, still asking, and the library has nothing to clean it with
    assert _status(drive / "status") == ("NEED_CLEANING", "WARNING")
    assert "load" in read(drive / "status")[0]["available_actions"]

    # A cleaning cartridge is put in: the library takes care of it from here
    m.lib.put(S3, "CLN001L1")
    m.lib.inject("ua 06/2800")
    _refresh(m)
    assert _status(drive / "status") == ("AVAILABLE", "OK")
    assert read_objects(drive / "status")[0]["device"]["cleaning_requested"] is True
    # After the cleaning the drive says so at the next operation on it
    _drive_says(m, 0, "alert", None)
    os.rename(tapes / "AAA001L5", drive / "AAA001L5")
    _done(tapes / "AAA001L5", "move")
    assert read_objects(drive / "status")[0]["device"]["cleaning_requested"] is False


def test_error_of_the_drive_under_a_mounted_volume_reaches_the_drive(library, tmp_path):
    cache = tmp_path / "tapelib" / "FLIB0001" / "state"
    m = library(opts=VOLUMES, cartridges={S0: "AAA001L5", S1: "AAA002L5"})
    _formatted(m, "AAA001L5")
    tapes, drive = m.mnt / "tapes", m.mnt / "drives" / "DRV001"
    record = cache / "DRV001.drive"

    def mount():
        os.rename(tapes / "AAA001L5", drive / "mount")
        assert _done(tapes / "AAA001L5", "mount")["last_result"] == 0

    def unmount():
        os.rename(drive / "AAA001L5", drive / "unmount")
        assert _done(tapes / "AAA001L5", "unmount")["last_result"] == 0

    # Data that is on the tape and in no cache of the volume
    mount()
    (m.mnt / "AAA001L5" / "f").write_bytes(b"x" * 600000)
    unmount()
    mount()
    assert not record.exists()

    # Sense key 3 is of the cartridge; the drive counts it and stays as it is. One read of
    # the file can be more than one read of the tape.
    _drive_says(m, 0, "readerror", "3")
    with pytest.raises(OSError):
        (m.mnt / "AAA001L5" / "f").read_bytes()
    d = read_objects(drive / "status")[0]
    assert (d["status"], d["device"]["error"]) == ("AVAILABLE", None)
    count = d["device"]["read_errors"]
    assert count >= 1 and d["device"]["last_read_error"]
    assert read(tapes / "AAA001L5")[0]["media"]["read_errors"] == count

    # Sense key 4 is of the drive: it is known while the volume is still served
    _drive_says(m, 0, "readerror", "4")
    with pytest.raises(OSError):
        (m.mnt / "AAA001L5" / "f").read_bytes()
    d = read_objects(drive / "status")[0]
    assert (d["status"], d["severity"]) == ("DEVICE_ERROR", "ERROR")
    assert d["device"]["error"] == 20400 and d["device"]["error_time"]
    assert d["device"]["read_errors"] == count
    assert read(tapes / "AAA001L5")[0]["media"]["read_errors"] == count
    assert json.loads(record.read_text())["device"]["error"] == 20400
    _drive_says(m, 0, "readerror", None)

    # The volume goes on until it is unmounted; the cartridge goes back, and nothing comes in
    unmount()
    assert _status(drive / "status") == ("DEVICE_ERROR", "ERROR")
    assert read(tapes / "AAA001L5")[0]["available_actions"] == ["return"]
    with pytest.raises(OSError) as e:
        os.rename(drive / "AAA001L5", drive / "mount")
    assert e.value.errno == errno.EIO
    os.rename(drive / "AAA001L5", tapes / "AAA001L5")
    assert _done(tapes / "AAA001L5", "return")["last_result"] == 0
    with pytest.raises(OSError) as e:
        os.rename(tapes / "AAA002L5", drive / "AAA002L5")
    assert e.value.errno == errno.EIO

    # Opened again by a request: the record of the drive begins anew
    os.rename(drive, m.mnt / "excluded" / "drives" / "DRV001")
    assert _wait(lambda: (m.mnt / "excluded" / "drives" / "DRV001").is_file())
    assert not record.exists()
    os.rename(m.mnt / "excluded" / "drives" / "DRV001", drive)
    assert _wait(lambda: drive.is_dir())
    assert _status(drive / "status") == ("AVAILABLE", "OK")
    d = read_objects(drive / "status")[0]["device"]
    assert (d["error"], d["read_errors"], d["last_read_error"]) == (None, 0, None)


def test_drive_with_an_error_of_its_own_takes_no_cartridge_until_it_is_opened_again(library):
    m = library(opts=VOLUMES, cartridges={S0: "AAA001L5", S1: "AAA002L5"})
    _formatted(m, "AAA001L5")
    tapes, drive = m.mnt / "tapes", m.mnt / "drives" / "DRV001"
    excluded = m.mnt / "excluded" / "drives"
    # The drive fails the load with sense key 4
    _drive_says(m, 0, "hwerror")
    os.rename(tapes / "AAA001L5", drive / "AAA001L5")
    tape = _done(tapes / "AAA001L5", "move")
    assert tape["last_result"] == 20400 and tape["where"] == "drive"
    (status,) = read_objects(drive / "status")
    assert (status["status"], status["severity"]) == ("DEVICE_ERROR", "ERROR")
    assert status["device"]["error"] == 20400 and status["device"]["error_time"].endswith("Z")

    # The error stays when the drive works again: somebody has to say that it is well
    _drive_says(m, 0, "hwerror", None)
    assert read(tapes / "AAA001L5")[0]["available_actions"] == ["return"]
    with pytest.raises(OSError) as e:
        os.rename(drive / "AAA001L5", drive / "mount")
    assert e.value.errno == errno.EIO
    # What is in the drive goes back, and nothing else comes in
    os.rename(drive / "AAA001L5", tapes / "AAA001L5")
    assert _done(tapes / "AAA001L5", "return")["where"] == "storage"
    assert _status(drive / "status") == ("DEVICE_ERROR", "ERROR")
    assert "load" not in read(drive / "status")[0]["available_actions"]
    with pytest.raises(OSError) as e:
        os.rename(tapes / "AAA002L5", drive / "AAA002L5")
    assert e.value.errno == errno.EIO

    # Given up and opened again, the drive is as good as any
    os.rename(drive, excluded / "DRV001")
    assert _wait(lambda: (excluded / "DRV001").is_file())
    os.rename(excluded / "DRV001", m.mnt / "drives" / "DRV001")
    assert _wait(lambda: drive.is_dir())
    (status,) = read_objects(drive / "status")
    assert (status["status"], status["device"]["error"]) == ("AVAILABLE", None)
    os.rename(tapes / "AAA001L5", drive / "mount")
    assert _done(tapes / "AAA001L5", "mount")["last_result"] == 0


def test_drive_that_was_asked_for_and_cannot_be_opened_is_not_excluded_by_its_status(library):
    if os.geteuid() == 0:
        pytest.skip("root opens the drive file whatever its mode is")
    m = library()
    used, excluded = m.mnt / "drives", m.mnt / "excluded" / "drives"
    os.chmod(m.lib.drive_files[1], 0o444)
    os.rename(excluded / "DRV002", used / "DRV002")
    assert _wait(lambda: read(excluded / "DRV002")[0]["last_action"] == "use")
    (status,) = read(excluded / "DRV002")
    assert (status["status"], status["severity"], status["available_actions"]) == ("OPEN_FAILED", "ERROR", ["use"])
    os.chmod(m.lib.drive_files[1], 0o644)


def test_actions_are_the_renames_that_are_taken_now(library):
    m = library(opts=VOLUMES, cartridges={S0: "AAA001L5", S1: "AAA002L5"})
    _formatted(m, "AAA001L5")
    tapes, drive = m.mnt / "tapes", m.mnt / "drives" / "DRV001"
    actions = lambda path: read(path)[0]["available_actions"]  # noqa: E731

    assert actions(tapes / "AAA001L5") == ["move", "mount", "exclude"]
    assert actions(drive / "status") == ["exclude", "load"]
    assert actions(m.mnt / "excluded" / "drives" / "DRV002") == ["use"]

    os.rename(tapes / "AAA001L5", drive / "AAA001L5")
    _done(tapes / "AAA001L5", "move")
    assert actions(tapes / "AAA001L5") == ["mount", "return", "format", "check", "rollback", "unformat"]
    # The drive is taken: the other cartridge gets in only in the place of the one there
    assert actions(tapes / "AAA002L5") == ["exclude", "exchange"] and actions(drive / "status") == ["exclude", "format", "check", "rollback", "unformat"]

    os.rename(drive / "AAA001L5", drive / "mount")
    _mounted(m, "AAA001L5")
    assert actions(tapes / "AAA001L5") == ["unmount", "return"]
    # A drive with a volume is not given up
    assert actions(drive / "status") == []
    with pytest.raises(OSError):
        os.rename(drive, m.mnt / "excluded" / "drives" / "DRV001")

    os.rename(drive / "AAA001L5", drive / "unmount")
    _done(tapes / "AAA001L5", "unmount")
    assert actions(tapes / "AAA001L5") == ["mount", "return", "format", "check", "rollback", "unformat"]


def test_operation_waits_for_the_inventory_that_another_one_started(library):
    # The changer takes 3 seconds to report its elements
    m = library(conf={"elements_ms": 3000}, cartridges={S0: "AAA001L5"})
    tapes = m.mnt / "tapes"
    m.lib.put(S2, "AAA009L5")
    m.lib.inject("ua 06/2800")
    ended = {}

    def run(name, operation):
        try:
            operation()
        except OSError as e:
            ended[name + "_error"] = e.errno
        ended[name] = time.monotonic()

    # The first operation gets the unit attention and reads the whole library again
    start = time.monotonic()
    first = threading.Thread(target=run, args=("first", lambda: _refresh(m)))
    first.start()
    time.sleep(0.5)

    # A read does not wait for that: it returns the tables that were committed last
    before = time.monotonic()
    assert sorted(os.listdir(tapes)) == ["AAA001L5", "list"]
    assert [name for name, _ in read_list(tapes / "list")] == ["AAA001L5"]
    assert time.monotonic() - before < 1 and "first" not in ended

    # A second operation, from another thread, waits until the tables are there
    second = threading.Thread(
        target=run, args=("second", lambda: os.rename(tapes / "AAA001L5", m.mnt / "drives" / "DRV001" / "AAA001L5")))
    second.start()
    time.sleep(0.5)
    assert "second" not in ended and "first" not in ended
    first.join(30)
    second.join(30)
    assert "first_error" not in ended and "second_error" not in ended, ended
    assert ended["first"] - start >= 2.9
    assert ended["second"] >= ended["first"] - 0.05, ended
    # It worked on the new tables: the cartridge that was put in has its name
    assert "AAA009L5" in os.listdir(tapes)
    assert _wait(lambda: read(tapes / "AAA001L5")[0]["where"] == "drive" and read(tapes / "AAA001L5")[0]["action"] is None,
                 timeout=30)


def test_no_cartridge_is_moved_while_the_changer_is_not_ready(library):
    m = library(opts=VOLUMES, cartridges={S0: "AAA001L5", D1: "AAA002L5"})
    _formatted(m, "AAA002L5")
    tapes, drive = m.mnt / "tapes", m.mnt / "drives" / "DRV001"
    lib = m.mnt / "tape-library" / "status"
    # The door is opened; the mount finds out at its next operation
    m.lib.inject("door_open 3600")
    assert _status(lib) == ("AVAILABLE", "OK")
    with pytest.raises(BlockingIOError):
        _refresh(m)
    assert _status(lib) == ("NOT_READY", "ERROR")
    (status,) = read(lib)
    assert status["ready"] is False and status["not_ready_reason"] > 0

    (tape,) = read(tapes / "AAA002L5")
    # What is in a drive is mounted without the changer; it cannot go back
    assert tape["available_actions"] == ["mount", "format", "check", "rollback", "unformat"]
    assert read(drive / "status")[0]["available_actions"] == ["exclude", "format", "check", "rollback", "unformat"]
    with pytest.raises(OSError) as e:
        os.rename(drive / "AAA002L5", tapes / "AAA002L5")
    assert e.value.errno == errno.EAGAIN
    os.rename(drive / "AAA002L5", drive / "mount")
    _mounted(m, "AAA002L5")
    os.rename(drive / "AAA002L5", drive / "unmount")
    _done(tapes / "AAA002L5", "unmount")

    # The end of the mount does not wait for the changer: the cartridge stays in its drive
    start = time.monotonic()
    m.umount()
    assert time.monotonic() - start < 10 and m.lib.content(D1) == "AAA002L5"


LTFS_UNSUPPORTED_MEDIUM = 1016


def test_cartridge_with_a_read_error_on_record_is_mounted_read_only(library, tmp_path):
    cache = tmp_path / "tapelib" / "FLIB0001" / "state"
    m = library(opts=VOLUMES, cartridges={S0: "AAA001L5", S1: "AAA002L5"})
    _formatted(m, "AAA001L5", "AAA002L5")
    tapes, drive, vol = m.mnt / "tapes", m.mnt / "drives" / "DRV001", m.mnt / "AAA001L5"

    def cycle(barcode, inside):
        os.rename(tapes / barcode, drive / "mount")
        tape = _mounted(m, barcode)
        inside(tape)
        os.rename(drive / barcode, tapes / barcode)
        return _done(tapes / barcode, "return")

    def first(tape):
        assert tape["mount_mode"] == "rw"
        (vol / "file").write_text("kept")
    assert cycle("AAA001L5", first)["mount_mode"] is None

    # A read ended with a medium error while the volume was served
    record = json.loads((cache / "AAA001L5.cond").read_text())
    record["media"]["read_errors"] = 2
    (cache / "AAA001L5.cond").write_text(json.dumps(record, separators=(",", ":")) + "\n")
    assert _status(tapes / "AAA001L5") == ("READ_ERROR", "DEGRADED")

    def second(tape):
        assert (tape["mount_mode"], tape["status"]) == ("ro", "READ_ERROR")
        # What is there is read; nothing is added
        assert (vol / "file").read_text() == "kept"
        with pytest.raises(OSError) as e:
            (vol / "more").write_text("x")
        assert e.value.errno == errno.EROFS
    tape = cycle("AAA001L5", second)
    # The mount does not forget the error, and the unmount of a read-only volume ends well
    assert tape["media"]["read_errors"] == 2 and tape["ltfsformat"]["unmount_result"] == 0
    assert tape["last_result"] == 0 and tape["status"] == "READ_ERROR"

    # The drive mounts the next cartridge as usual
    def other(tape):
        assert tape["mount_mode"] == "rw"
        (m.mnt / "AAA002L5" / "file").write_text("x")
    cycle("AAA002L5", other)


def test_cartridge_no_drive_can_handle_is_excluded(library, tmp_path):
    m = library(opts=VOLUMES,
                cartridges={S0: "AAA001L5", S1: "AAA008L8", S2: "AAA003"})
    _formatted(m, "AAA008L8")
    tapes, excluded, drive = m.mnt / "tapes", m.mnt / "excluded" / "tapes", m.mnt / "drives" / "DRV001"

    # The drives are of generation 5: by its barcode, AAA008L8 is not for them. A barcode
    # that does not tell the kind leaves nothing out.
    assert sorted(os.listdir(tapes)) == ["AAA001L5", "AAA003", "list"]
    assert sorted(os.listdir(excluded)) == ["AAA008L8", "list"]
    assert [name for name, _ in read_list(tapes / "list")] == ["AAA001L5", "AAA003"]
    ((name, tape),) = read_list(excluded / "list")
    assert name == "AAA008L8" and [tape] == read(excluded / "AAA008L8")
    assert (tape["status"], tape["severity"], tape["excluded_reasons"]) == ("EXCLUDED", "INFO", ["unsupported"])
    assert (tape["format_id"], tape["format_id_source"], tape["available_actions"]) == ("L8", "barcode", ["use"])
    assert read(tapes / "AAA003")[0]["format_id"] is None
    # It is in no operation
    for target in (drive / "AAA008L8", drive / "mount"):
        with pytest.raises(OSError) as e:
            os.rename(tapes / "AAA008L8", target)
        assert e.value.errno == errno.ENOENT

    # The user says the barcode is wrong, and here it is: the cartridge is an L5 inside
    os.rename(excluded / "AAA008L8", tapes / "AAA008L8")
    assert sorted(os.listdir(excluded)) == ["list"]
    (tape,) = read(tapes / "AAA008L8")
    assert (tape["status"], tape["excluded_reasons"], tape["available_actions"]) == (
        "NOT_MOUNTED_YET", [], ["move", "mount", "exclude"])
    os.rename(tapes / "AAA008L8", drive / "mount")
    tape = _mounted(m, "AAA008L8")
    assert (tape["status"], tape["format_id"], tape["format_id_source"]) == ("WRITABLE", "L5", "drive")
    os.rename(drive / "AAA008L8", tapes / "AAA008L8")
    _done(tapes / "AAA008L8", "return")
    assert (tapes / "AAA008L8").exists()


def test_cartridge_in_a_drive_is_formatted_by_a_write(library):
    m = library(opts=VOLUMES, cartridges={S0: "AAA001L5", S1: "AAA002L5"})
    tapes, drive = m.mnt / "tapes", m.mnt / "drives" / "DRV001"

    def fmt(**request):
        (drive / "format").write_text(json.dumps(request) + "\n")

    def ask(text=None, **request):
        with pytest.raises(OSError) as e:
            (drive / "format").write_text(text if text is not None else json.dumps(request))
        return e.value.errno

    # The file takes requests and has nothing to read
    assert stat.S_IMODE(os.stat(drive / "format").st_mode) == 0o200
    with pytest.raises(OSError) as e:
        (drive / "format").read_text()
    assert e.value.errno == errno.EACCES
    # Only the cartridge in the drive, by its name
    assert ask(tape="AAA001L5") == errno.ENOENT
    os.rename(tapes / "AAA001L5", drive / "AAA001L5")
    assert _done(tapes / "AAA001L5", "move")["available_actions"] == ["mount", "return", "format", "check", "rollback", "unformat"]
    assert read(drive / "status")[0]["available_actions"] == ["exclude", "format", "check", "rollback", "unformat"]
    assert ask(tape="AAA002L5") == errno.ENOENT
    # One JSON object with the members that are known, and the cartridge named
    for text in ("\n", "AAA001L5\n", '{"force":true}', '{"tape":"AAA001L5","quickly":true}',
                 '{"tape":"AAA001L5","force":"yes"}', '{"tape":"AAA001L5","density":"L5"}',
                 '{"tape":"AAA001L5"} more', '{"tape":"AAA001L5",}x'):
        assert ask(text) == errno.EINVAL, text

    fmt(tape="AAA001L5", volume_name="first volume", no_compression=True)
    tape = _done(tapes / "AAA001L5", "format")
    # It stays in the drive, not mounted. The new volume was read back: it is known
    assert (tape["last_result"], tape["where"], tape["volume"], tape["status"]) == (0, "drive", None, "WRITABLE")
    assert (tape["label_mismatch"], len(m.pids())) == (False, 1)
    record = read_objects(tapes / "AAA001L5")[0]
    assert record["ltfsformat"]["label_barcode"] == "AAA001" and record["media"]["total_dp"] > 0
    os.rename(drive / "AAA001L5", drive / "mount")
    tape = _mounted(m, "AAA001L5")
    assert (tape["status"], tape["label_mismatch"]) == ("WRITABLE", False)
    assert os.getxattr(m.mnt / "AAA001L5", "user.ltfs.volumeName") == b"first volume"
    assert read_objects(tapes / "AAA001L5")[0]["ltfsformat"]["label_barcode"] == "AAA001"
    (m.mnt / "AAA001L5" / "kept").write_text("data")

    # Not while the volume is mounted
    assert ask(tape="AAA001L5", force=True) == errno.EBUSY
    os.rename(drive / "AAA001L5", drive / "unmount")
    _done(tapes / "AAA001L5", "unmount")

    # A cartridge that carries a volume is formatted only on force
    fmt(tape="AAA001L5")
    assert _done(tapes / "AAA001L5", "format")["last_result"] == 1136
    os.rename(drive / "AAA001L5", drive / "mount")
    _mounted(m, "AAA001L5")
    assert (m.mnt / "AAA001L5" / "kept").read_text() == "data"
    os.rename(drive / "AAA001L5", drive / "unmount")
    _done(tapes / "AAA001L5", "unmount")
    fmt(tape="AAA001L5", force=True, blocksize=65536)
    assert _done(tapes / "AAA001L5", "format")["last_result"] == 0
    os.rename(drive / "AAA001L5", drive / "mount")
    _mounted(m, "AAA001L5")
    assert os.listdir(m.mnt / "AAA001L5") == []
    os.rename(drive / "AAA001L5", drive / "unmount")
    _done(tapes / "AAA001L5", "unmount")

    # A read of the cartridge failed once: it is not used again
    path = m.state / "AAA001L5.cond"
    record = json.loads(path.read_text())
    record["media"]["read_errors"] = 1
    path.write_text(json.dumps(record, separators=(",", ":")) + "\n")
    assert read(tapes / "AAA001L5")[0]["available_actions"] == ["mount", "return"]
    assert ask(tape="AAA001L5", force=True) == errno.EPERM


def test_cartridge_that_the_drive_only_reads_is_mounted_read_only(library):
    # A drive of generation 7 reads a cartridge of generation 5 and does not write it
    m = library(drives="DRV001:DRV002", library_drives=("DRV001.ULTRIUM-TD7", "DRV002.ULTRIUM-TD5"),
                opts=VOLUMES, cartridges={S0: "AAA001L5"})
    _formatted(m, "AAA001L5")
    tapes, vol = m.mnt / "tapes", m.mnt / "AAA001L5"

    def cycle(serial):
        drive = m.mnt / "drives" / serial
        os.rename(tapes / "AAA001L5", drive / "mount")
        mode = _mounted(m, "AAA001L5", serial)["mount_mode"]
        try:
            (vol / serial).write_text("x")
            error = None
        except OSError as e:
            error = e.errno
        os.rename(drive / "AAA001L5", tapes / "AAA001L5")
        _done(tapes / "AAA001L5", "return")
        return mode, error

    assert cycle("DRV001") == ("ro", errno.EROFS)
    # The same cartridge in a drive of its own generation
    assert cycle("DRV002") == ("rw", None)
    # And it cannot be formatted where it cannot be written
    drive = m.mnt / "drives" / "DRV001"
    os.rename(tapes / "AAA001L5", drive / "AAA001L5")
    _done(tapes / "AAA001L5", "move")
    # What writes is not offered there, and a request for it is refused when it is made
    assert read(tapes / "AAA001L5")[0]["available_actions"] == ["mount", "return"]
    assert read(drive / "status")[0]["available_actions"] == ["exclude"]
    for name, text in (("format", '{"tape":"AAA001L5","force":true}'), ("check", '{"tape":"AAA001L5"}'),
                       ("rollback", '{"tape":"AAA001L5","generation":1}'), ("unformat", '{"tape":"AAA001L5"}')):
        with pytest.raises(OSError) as e:
            (drive / name).write_text(text)
        assert e.value.errno == errno.EROFS, name
    assert read(tapes / "AAA001L5")[0]["last_action"] == "move"
    # The list of its indexes only reads
    (drive / "rollback").write_text('{"tape":"AAA001L5","list":true}')
    assert _done(tapes / "AAA001L5", "list")["last_result"] == 0
    # In the drive that writes it, all of it is back
    os.rename(drive / "AAA001L5", tapes / "AAA001L5")
    _done(tapes / "AAA001L5", "return")
    os.rename(tapes / "AAA001L5", m.mnt / "drives" / "DRV002" / "AAA001L5")
    _done(tapes / "AAA001L5", "move")
    assert read(tapes / "AAA001L5")[0]["available_actions"] == ["mount", "return", "format", "check", "rollback", "unformat"]


def test_cartridge_takes_the_place_of_the_one_in_a_drive(library):
    m = library(opts=VOLUMES, ie=1, cartridges={S0: "AAA001L5", S1: "AAA002L5", S2: "AAA003L5", IE0: "AAA004L5"})
    _formatted(m, "AAA001L5", "AAA002L5", "AAA003L5")
    tapes, drive = m.mnt / "tapes", m.mnt / "drives" / "DRV001"

    def refused(old, new):
        with pytest.raises(OSError) as e:
            os.rename(drive / old, drive / new)
        return e.value.errno

    os.rename(tapes / "AAA001L5", drive / "AAA001L5")
    _done(tapes / "AAA001L5", "move")
    assert read(tapes / "AAA002L5")[0]["available_actions"] == ["exclude", "exchange"]
    # Not a cartridge that is not there, not one from the import/export station
    assert refused("AAA001L5", "AAA009L5") == errno.ENOENT
    assert refused("AAA001L5", "AAA004L5") == errno.EPERM

    # The one in the drive was only loaded: so is the one that comes
    os.rename(drive / "AAA001L5", drive / "AAA002L5")
    new = _done(tapes / "AAA002L5", "exchange")
    old = _done(tapes / "AAA001L5", "exchange")
    assert (new["last_result"], new["where"], new["volume"]) == (0, "drive", None)
    assert (old["where"], old["address"]) == ("storage", S0)
    assert sorted(os.listdir(drive)) == ["AAA002L5", "check", "format", "rollback", "rollback-points", "status", "unformat"]
    assert read_objects(tapes / "AAA002L5")[0]["media"]["observed"]

    # The one in the drive is mounted: so is the one that comes
    os.rename(drive / "AAA002L5", drive / "mount")
    _mounted(m, "AAA002L5")
    (m.mnt / "AAA002L5" / "two").write_text("2")
    os.rename(drive / "AAA002L5", drive / "AAA003L5")
    new = _done(tapes / "AAA003L5", "exchange")
    assert (new["last_result"], new["where"], new["volume"], new["status"]) == (0, "drive", "mounted", "WRITABLE")
    assert not (m.mnt / "AAA002L5").exists() and read(tapes / "AAA002L5")[0]["where"] == "storage"
    (m.mnt / "AAA003L5" / "three").write_text("3")
    assert len(m.pids()) == 2

    # What was written went to the tape before the cartridge left
    os.rename(drive / "AAA003L5", drive / "AAA002L5")
    _done(tapes / "AAA002L5", "exchange")
    assert (m.mnt / "AAA002L5" / "two").read_text() == "2"

    # A file that is open keeps the volume, and the cartridge stays
    with open(m.mnt / "AAA002L5" / "two"):
        os.rename(drive / "AAA002L5", drive / "AAA001L5")
        tape = _done(tapes / "AAA002L5", "exchange")
    assert tape["last_result"] != 0 and (tape["where"], tape["volume"]) == ("drive", "mounted")
    assert read(tapes / "AAA001L5")[0]["where"] == "storage"


def test_process_of_a_volume_holds_no_other_drive(library):
    m = library(drives="DRV001:DRV002", opts=VOLUMES, cartridges={S0: "AAA001L5", S1: "AAA002L5"})
    _formatted(m, "AAA001L5", "AAA002L5")
    tapes, d1, d2 = m.mnt / "tapes", m.mnt / "drives" / "DRV001", m.mnt / "drives" / "DRV002"

    def held(pid):
        out = set()
        for fd in os.listdir(f"/proc/{pid}/fd"):
            try:
                out.add(os.readlink(f"/proc/{pid}/fd/{fd}"))
            except OSError:
                pass
        return {str(f) for f in m.lib.drive_files} & out

    os.rename(tapes / "AAA001L5", d1 / "mount")
    _mounted(m, "AAA001L5", "DRV001")
    parent, child = m.pids()
    # The parent holds every drive that the mount uses; the child the one of its volume
    assert held(parent) == {str(m.lib.drive_files[0]), str(m.lib.drive_files[1])}
    assert held(child) == {str(m.lib.drive_files[0])}

    # The other drive works as before, in the parent and in a child of its own
    os.rename(tapes / "AAA002L5", d2 / "mount")
    _mounted(m, "AAA002L5", "DRV002")
    (m.mnt / "AAA002L5" / "b").write_text("on 2")
    other = [p for p in m.pids() if p not in (parent, child)]
    assert len(other) == 1 and held(other[0]) == {str(m.lib.drive_files[1])}
    for barcode, drive in (("AAA001L5", d1), ("AAA002L5", d2)):
        os.rename(drive / barcode, tapes / barcode)
        assert _done(tapes / barcode, "return")["where"] == "storage"


def test_volume_is_taken_off_a_cartridge_by_a_write(library):
    m = library(opts=VOLUMES, cartridges={S0: "AAA001L5", S1: "AAA002L5"})
    _formatted(m, "AAA001L5")
    tapes, drive = m.mnt / "tapes", m.mnt / "drives" / "DRV001"

    def ask(text=None, **request):
        with pytest.raises(OSError) as e:
            (drive / "unformat").write_text(text if text is not None else json.dumps(request))
        return e.value.errno

    assert stat.S_IMODE(os.stat(drive / "unformat").st_mode) == 0o200
    # Only the cartridge in the drive, by its name
    assert ask(tape="AAA001L5") == errno.ENOENT
    os.rename(tapes / "AAA001L5", drive / "mount")
    _mounted(m, "AAA001L5")
    (m.mnt / "AAA001L5" / "gone").write_text("data")
    # Not while the volume is mounted
    assert ask(tape="AAA001L5") == errno.EBUSY
    os.rename(drive / "AAA001L5", drive / "unmount")
    assert "unformat" in _done(tapes / "AAA001L5", "unmount")["available_actions"]
    # What is for a format is not known here
    for text in ('{"long_wipe":true}', '{"tape":"AAA001L5","force":true}', '{"tape":"AAA001L5","volume_name":"x"}',
                 '{"tape":"AAA001L5","long_wipe":1}'):
        assert ask(text) == errno.EINVAL, text

    (drive / "unformat").write_text('{"tape":"AAA001L5"}\n')
    tape = _done(tapes / "AAA001L5", "unformat")
    # It stays in the drive, and is known to carry no volume without a mount that finds out
    assert (tape["last_result"], tape["where"], tape["volume"], tape["status"]) == (0, "drive", None, "NEED_FORMAT")
    assert len(m.pids()) == 1
    os.rename(drive / "AAA001L5", drive / "mount")
    tape = _done(tapes / "AAA001L5", "mount")
    assert tape["last_result"] != 0 and tape["status"] == "NEED_FORMAT" and not os.path.ismount(m.mnt / "AAA001L5")

    # A cartridge without a volume is unformatted again, with a long erase too, and formatted after
    (drive / "unformat").write_text('{"tape":"AAA001L5","long_wipe":true,"destructive":false}')
    assert _done(tapes / "AAA001L5", "unformat")["last_result"] == 0
    (drive / "format").write_text('{"tape":"AAA001L5"}')
    tape = _done(tapes / "AAA001L5", "format")
    assert (tape["last_result"], tape["status"]) == (0, "WRITABLE")
    os.rename(drive / "AAA001L5", drive / "mount")
    _mounted(m, "AAA001L5")
    assert os.listdir(m.mnt / "AAA001L5") == []


def test_load_tells_under_which_barcode_the_cartridge_was_formatted(library):
    m = library(opts=VOLUMES, cartridges={S0: "AAA001L5", S1: "AAA002L5", S2: "AAA003L5"})
    _formatted(m, "AAA001L5")
    # Formatted under another barcode than the one on its outside
    format_tape(m.lib.cartridge_dir("AAA002L5"), serial="ZZZ999", label="other")
    tapes, drive = m.mnt / "tapes", m.mnt / "drives" / "DRV001"

    def loaded(barcode):
        os.rename(tapes / barcode, drive / barcode)
        tape = _done(tapes / barcode, "move")
        media = read_objects(tapes / barcode)[0]["media"]
        os.rename(drive / barcode, tapes / barcode)
        _done(tapes / barcode, "return")
        return tape["label_mismatch"], media["mam_barcode"]

    # Known from the load on, without a mount
    assert read(tapes / "AAA001L5")[0]["label_mismatch"] is None
    assert loaded("AAA001L5") == (False, "AAA001")
    assert loaded("AAA002L5") == (True, "ZZZ999")
    # A cartridge that was never formatted says nothing
    assert loaded("AAA003L5") == (None, None)

    # It is told and stops nothing
    os.rename(tapes / "AAA002L5", drive / "mount")
    tape = _mounted(m, "AAA002L5")
    assert (tape["status"], tape["label_mismatch"]) == ("WRITABLE", True)


def test_root_reports_the_sum_of_the_capacities_that_a_drive_has_told(library):
    m = library(opts=VOLUMES, cartridges={S0: "AAA001L5", S1: "AAA002L5", S2: "AAA003L5"})
    _formatted(m, "AAA001L5", "AAA002L5", "AAA003L5")
    tapes, drive = m.mnt / "tapes", m.mnt / "drives" / "DRV001"

    def cycle(barcode):
        os.rename(tapes / barcode, drive / "mount")
        _mounted(m, barcode)
        os.rename(drive / barcode, tapes / barcode)
        _done(tapes / barcode, "return")
        return read_objects(tapes / barcode)[0]["media"]

    one, two = cycle("AAA001L5"), cycle("AAA002L5")
    assert one["total_dp"] > 0 and read_objects(tapes / "AAA003L5")[0]["media"]["total_dp"] is None
    # A cartridge with a read error keeps its place in the sum and has nothing to write to
    path = m.state / "AAA002L5.cond"
    record = json.loads(path.read_text())
    record["media"]["read_errors"] = 1
    path.write_text(json.dumps(record, separators=(",", ":")) + "\n")

    # AAA003L5 was never mounted: it has no capacity yet and is not counted
    st = os.statvfs(m.mnt)
    assert st.f_frsize == 1024 * 1024
    assert st.f_blocks == one["total_dp"] + two["total_dp"]
    assert st.f_bfree == one["remaining_dp"] + two["remaining_dp"]
    assert st.f_bavail == one["remaining_dp"]

    # A format reads the new volume back: a cartridge that was never mounted counts after it
    os.rename(tapes / "AAA003L5", drive / "AAA003L5")
    _done(tapes / "AAA003L5", "move")
    (drive / "format").write_text('{"tape":"AAA003L5","force":true}')
    assert _done(tapes / "AAA003L5", "format")["last_result"] == 0
    three = read_objects(tapes / "AAA003L5")[0]["media"]
    st = os.statvfs(m.mnt)
    assert st.f_blocks == one["total_dp"] + two["total_dp"] + three["total_dp"]
    assert st.f_bavail == one["remaining_dp"] + three["remaining_dp"]


def test_drive_file_without_a_product_is_a_drive_of_the_default_product(library):
    """A file drive named Drive_<serial>, with no product, made altfs die when it was opened."""
    m = library(drives="DRV001", opts=VOLUMES, library_drives=("DRV001",), cartridges={S0: "AAA001L5"})
    assert read_objects(m.mnt / "drives" / "DRV001" / "status")[0]["status"] == "AVAILABLE"
    _formatted(m, "AAA001L5")
    assert _mv(m.mnt / "tapes" / "AAA001L5", m.mnt / "drives" / "DRV001" / "mount").returncode == 0
    _mounted(m, "AAA001L5")


def _user_xattrs(path):
    probe = path / "probe"
    probe.write_text("")
    try:
        os.setxattr(probe, "user.altfs.probe", b"1")
    except OSError:
        return False
    finally:
        probe.unlink()
    return True


def test_indexes_of_the_volumes_are_cached_by_default(library, tmp_path):
    """Without an option the copies of the indexes go to cache/ next to state/, and the next
    mount of a volume that was not written since reads its index from there."""
    if not _user_xattrs(tmp_path):
        pytest.skip("the file system of the test directory has no user extended attributes")
    m = library(opts=VOLUMES, cartridges={S0: "AAA001L5"})
    tapes, drive = m.mnt / "tapes", m.mnt / "drives" / "DRV001"
    copy = m.data / "FLIB0001" / "cache" / "AAA001.index.xml"
    _formatted(m, "AAA001L5")
    os.rename(tapes / "AAA001L5", drive / "mount")
    _mounted(m, "AAA001L5")
    (m.mnt / "AAA001L5" / "a").write_text("a")
    os.rename(drive / "AAA001L5", drive / "unmount")
    assert _done(tapes / "AAA001L5", "unmount")["last_result"] == 0
    assert copy.is_file() and "user.altfs.vcr" in os.listxattr(copy)

    # The name in the copy alone is changed: the mount that shows it did not read the tape
    text = copy.read_text()
    assert text.count("<name>a</name>") == 1
    with open(copy, "r+") as f:
        f.write(text.replace("<name>a</name>", "<name>z</name>"))
    os.rename(drive / "AAA001L5", drive / "mount")
    _mounted(m, "AAA001L5")
    assert os.listdir(m.mnt / "AAA001L5") == ["z"]


def test_index_cache_dir_and_capture_index_are_refused_together_at_the_start(tmp_path):
    m = Mount(tmp_path)
    r = m.mount(f"index_cache_dir={tmp_path / 'mine'}", f"capture_index={tmp_path / 'captured'}")
    assert r.returncode != 0 and "AFS0162E" in r.stderr and not os.path.ismount(m.mnt)


def test_no_default_index_cache_with_a_place_of_its_own_or_a_capture(library, tmp_path):
    for opt in (f"index_cache_dir={tmp_path / 'mine'}", f"capture_index={tmp_path / 'captured'}"):
        m = library(opts=VOLUMES + (opt,), cartridges={S0: "AAA001L5"})
        _formatted(m, "AAA001L5")
        os.rename(m.mnt / "tapes" / "AAA001L5", m.mnt / "drives" / "DRV001" / "mount")
        _mounted(m, "AAA001L5")
        assert not (m.data / "FLIB0001" / "cache").exists(), opt
        m.umount()
        shutil.rmtree(m.lib.dir.parent / "lib")
        shutil.rmtree(m.data)
        m.mnt.rmdir()


def test_altfsctl_show_prints_the_texts_as_tables(library):
    """altfsctl show reads the keys the mount writes."""
    altfsctl = shutil.which("altfsctl")
    if altfsctl is None:
        pytest.skip("altfsctl is installed on Linux only")
    m = library(drives="DRV001:DRV002", opts=VOLUMES, library_drives=("DRV001.ULTRIUM-TD5", "DRV002.ULTRIUM-TD5"),
                cartridges={S0: "AAA001L5", S1: "AAA002L5", S3: "nolabel-1"})
    _formatted(m, "AAA001L5")
    assert _mv(m.mnt / "tapes" / "AAA001L5", m.mnt / "drives" / "DRV001" / "mount").returncode == 0
    _mounted(m, "AAA001L5")
    os.rename(m.mnt / "drives" / "DRV002", m.mnt / "excluded" / "drives" / "DRV002")
    # The rename only starts the action
    assert _wait(lambda: not (m.mnt / "drives" / "DRV002").exists())

    r = subprocess.run([altfsctl, "show", str(m.mnt)], capture_output=True, text=True, timeout=30)
    assert r.returncode == 0, r.stderr
    lines = r.stdout.splitlines()
    assert lines[0].startswith("Library ") and "AVAILABLE (OK)" in lines[0]
    rows = {line.split()[0]: line.split() for line in lines if line.strip()}
    assert rows["DRIVE"][:3] == ["DRIVE", "STATUS", "CARTRIDGE"]
    assert rows["DRV001"][1:4] == ["AVAILABLE", "AAA001L5", "mounted"]
    assert rows["DRIVE"][4:] == ["ACTION", "LAST", "ACTION"]
    assert rows["DRV001"][4:] == ["-", "mount", "AAA001L5:", "0"]
    assert any("actions in progress 0" in line for line in lines)
    assert rows["DRV002"][1] == "EXCLUDED"
    tape = rows["AAA001L5"]
    assert tape[1:4] == ["WRITABLE", "DRV001", "rw"]
    assert float(tape[4]) > 0 and float(tape[5]) > 0 and tape[6] == "0"
    assert rows["AAA002L5"][1:7] == ["NOT_MOUNTED_YET", "storage", str(S1), "-", "-", "-"]


def test_volume_in_a_drive_is_checked_and_rolled_back_by_a_write(library):
    m = library(opts=VOLUMES, cartridges={S0: "AAA001L5", S1: "AAA002L5"})
    tapes, drive = m.mnt / "tapes", m.mnt / "drives" / "DRV001"
    _formatted(m, "AAA001L5")

    def ask(name, text=None, **request):
        with pytest.raises(OSError) as e:
            (drive / name).write_text(text if text is not None else json.dumps(request))
        return e.value.errno

    def remount(*files):
        os.rename(drive / "AAA001L5", drive / "mount")
        _mounted(m, "AAA001L5")
        for name in files:
            (m.mnt / "AAA001L5" / name).write_text(name)
        found = sorted(os.listdir(m.mnt / "AAA001L5"))
        os.rename(drive / "AAA001L5", drive / "unmount")
        assert _done(tapes / "AAA001L5", "unmount")["last_result"] == 0
        return found

    assert sorted(os.listdir(drive)) == ["check", "format", "rollback", "rollback-points", "status", "unformat"]
    for name in ("check", "rollback"):
        assert stat.S_IMODE(os.stat(drive / name).st_mode) == 0o200
        with pytest.raises(OSError) as e:
            (drive / name).read_text()
        assert e.value.errno == errno.EACCES
    assert read(drive / "status")[0]["check"] is None
    # Nothing was listed yet
    assert stat.S_IMODE(os.stat(drive / "rollback-points").st_mode) == 0o400
    assert (drive / "rollback-points").read_text() == ""

    # Only the cartridge in the drive, by its name
    assert ask("check", tape="AAA001L5") == errno.ENOENT
    os.rename(tapes / "AAA001L5", drive / "AAA001L5")
    _done(tapes / "AAA001L5", "move")
    assert read(tapes / "AAA001L5")[0]["check"] is None
    assert ask("check", tape="AAA002L5") == errno.ENOENT
    # The members of each request, and a rollback says where to
    for text in ("\n", '{"tape":"AAA001L5","generation":1}', '{"tape":"AAA001L5","deep_recovery":1}',
                 '{"deep_recovery":true}', '{"tape":"AAA001L5"} more'):
        assert ask("check", text) == errno.EINVAL, text
    for text in ('{"tape":"AAA001L5"}', '{"tape":"AAA001L5","generation":0}',
                 '{"tape":"AAA001L5","generation":"2"}', '{"tape":"AAA001L5","generation":2,"deep_recovery":true}',
                 '{"tape":"AAA001L5","list":true,"generation":2}', '{"tape":"AAA001L5","list":true,"dry_run":true}',
                 '{"tape":"AAA001L5","list":1}'):
        assert ask("rollback", text) == errno.EINVAL, text

    # A volume that is in order: nothing is written, and it stays in the drive, not mounted
    (drive / "check").write_text('{"tape":"AAA001L5"}\n')
    tape = _done(tapes / "AAA001L5", "check")
    assert (tape["last_result"], tape["where"], tape["volume"], len(m.pids())) == (0, "drive", None, 1)
    check = tape["check"]
    assert check.pop("finished").endswith("Z")
    first = check["generation_after"]
    assert check == {"action": "check", "tape": "AAA001L5", "drive": "DRV001", "result": 0,
                     "verdict": "consistent", "stage": "done", "deep_recovery": False,
                     "full_recovery": False, "eod_recovered": False, "lock": "unlocked",
                     "eod_ip": "good", "eod_dp": "good", "generation_before": first,
                     "generation_after": first, "readonly_ip": 0, "readonly_dp": 0}
    assert read(drive / "status")[0]["check"]["verdict"] == "consistent"
    assert tape["status"] == "WRITABLE"

    # Two more generations, then back to the one between
    assert remount("a") == ["a"]
    (drive / "check").write_text('{"tape":"AAA001L5"}')
    middle = _done(tapes / "AAA001L5", "check")["check"]["generation_after"]
    assert middle > first
    assert remount("b") == ["a", "b"]

    # Not while the volume is mounted
    os.rename(drive / "AAA001L5", drive / "mount")
    _mounted(m, "AAA001L5")
    assert ask("rollback", tape="AAA001L5", generation=middle) == errno.EBUSY
    assert ask("check", tape="AAA001L5") == errno.EBUSY
    os.rename(drive / "AAA001L5", drive / "unmount")
    _done(tapes / "AAA001L5", "unmount")

    # The indexes to go back to: the list reads the tape, and its result is a text of the drive
    (drive / "rollback").write_text('{"tape":"AAA001L5","list":true}')
    tape = _done(tapes / "AAA001L5", "list")
    assert (tape["last_result"], tape["volume"], len(m.pids())) == (0, None, 1)
    check = tape["check"]
    head, *points = read_objects(drive / "rollback-points")
    assert head == {"schema": 1, "tape": "AAA001L5", "drive": "DRV001", "result": 0, "points": len(points)}
    assert (check["action"], check["result"], check["verdict"], check["points"]) == (
        "list", 0, "consistent", len(points))
    generations = [p["generation"] for p in points]
    assert {first, middle} < set(generations) and max(generations) == check["generation_after"]
    for p in points:
        assert sorted(p) == ["block", "commit_message", "generation", "partition", "time"]
        assert p["partition"] in ("a", "b") and p["block"] > 0 and p["time"].endswith("Z")
    assert remount() == ["a", "b"]

    # A dry run finds the index and writes nothing
    (drive / "rollback").write_text(json.dumps({"tape": "AAA001L5", "generation": middle, "dry_run": True}))
    check = _done(tapes / "AAA001L5", "rollback")["check"]
    assert (check["action"], check["result"], check["point_generation"], check["dry_run"]) == (
        "rollback", 0, middle, True)
    assert remount() == ["a", "b"]

    # No index of that generation
    (drive / "rollback").write_text(json.dumps({"tape": "AAA001L5", "generation": 999}))
    tape = _done(tapes / "AAA001L5", "rollback")
    check = tape["check"]
    assert tape["last_result"] == check["result"] == 1053               # LTFS_NO_INDEX
    assert (check["verdict"], check["point_generation"]) == ("failed", None) and check["stage"] != "done"
    assert remount() == ["a", "b"]

    (drive / "rollback").write_text(json.dumps({"tape": "AAA001L5", "generation": middle}))
    tape = _done(tapes / "AAA001L5", "rollback")
    check = tape["check"]
    assert (tape["last_result"], tape["volume"], len(m.pids())) == (0, None, 1)
    assert (check["verdict"], check["stage"], check["point_generation"], check["current"]) == (
        "corrected", "done", middle, False)
    assert check["generation_after"] is not None and check["erase_history"] is False
    assert remount() == ["a"]

    # A read of the cartridge failed once: it is neither repaired nor rolled back
    path = m.state / "AAA001L5.cond"
    record = json.loads(path.read_text())
    record["media"]["read_errors"] = 1
    path.write_text(json.dumps(record, separators=(",", ":")) + "\n")
    assert read(tapes / "AAA001L5")[0]["available_actions"] == ["mount", "return"]
    assert ask("check", tape="AAA001L5") == errno.EPERM
    assert ask("rollback", tape="AAA001L5", generation=middle) == errno.EPERM


def test_volume_that_lost_its_last_index_is_repaired_by_a_check(library):
    m = library(opts=VOLUMES, cartridges={S0: "AAA001L5"})
    tapes, drive = m.mnt / "tapes", m.mnt / "drives" / "DRV001"
    _formatted(m, "AAA001L5")
    assert _mv(tapes / "AAA001L5", drive / "mount").returncode == 0
    _mounted(m, "AAA001L5")
    (m.mnt / "AAA001L5" / "kept").write_text("data")
    os.setxattr(m.mnt / "AAA001L5", "user.ltfs.sync", b"kept")
    (m.mnt / "AAA001L5" / "lost").write_text("data")
    # The process of the volume dies with a file that no index knows
    os.kill(int(read(drive / "status")[0]["volume_pid"]), signal.SIGKILL)
    _done(tapes / "AAA001L5", "serve")

    (drive / "check").write_text('{"tape":"AAA001L5"}')
    tape = _done(tapes / "AAA001L5", "check")
    assert tape["last_result"] == 0 and tape["check"]["verdict"] == "corrected"
    os.rename(drive / "AAA001L5", drive / "mount")
    _mounted(m, "AAA001L5")
    assert os.listdir(m.mnt / "AAA001L5") == ["kept"]


def _decisions(m):
    return [json.loads(line) for line in (m.state / "decisions.jsonl").read_text().splitlines()]


def test_cartridge_is_left_out_by_a_request_and_stays_out_over_a_restart(library):
    m = library(opts=VOLUMES, cartridges={S0: "AAA001L5", S1: "AAA002L5"})
    _formatted(m, "AAA001L5", "AAA002L5")
    tapes, excluded, drive = m.mnt / "tapes", m.mnt / "excluded" / "tapes", m.mnt / "drives" / "DRV001"

    # Not while it is in a drive
    os.rename(tapes / "AAA002L5", drive / "AAA002L5")
    _done(tapes / "AAA002L5", "move")
    assert "exclude" not in read(tapes / "AAA002L5")[0]["available_actions"]
    for name, code in ((tapes / "AAA002L5", errno.EBUSY), (drive / "AAA002L5", errno.EPERM)):
        with pytest.raises(OSError) as e:
            os.rename(name, excluded / "AAA002L5")
        assert e.value.errno == code
    os.rename(drive / "AAA002L5", tapes / "AAA002L5")
    _done(tapes / "AAA002L5", "return")

    os.rename(tapes / "AAA001L5", excluded / "AAA001L5")
    assert sorted(os.listdir(tapes)) == ["AAA002L5", "list"]
    assert sorted(os.listdir(excluded)) == ["AAA001L5", "list"]
    (tape,) = read(excluded / "AAA001L5")
    assert (tape["status"], tape["severity"], tape["excluded_reasons"], tape["available_actions"]) == (
        "EXCLUDED", "INFO", ["user"], ["use"])
    # It is in no operation
    for target in (drive / "AAA001L5", drive / "mount"):
        with pytest.raises(OSError) as e:
            os.rename(tapes / "AAA001L5", target)
        assert e.value.errno == errno.ENOENT
    assert _decisions(m) == [{"schema": 1}, {"tape": "AAA001L5", "excluded": True}]

    # The next life of the mount knows
    m.umount()
    assert m.mount("drives=DRV001", *VOLUMES).returncode == 0
    assert sorted(os.listdir(excluded)) == ["AAA001L5", "list"]
    assert read(excluded / "AAA001L5")[0]["excluded_reasons"] == ["user"]

    os.rename(excluded / "AAA001L5", tapes / "AAA001L5")
    assert sorted(os.listdir(excluded)) == ["list"]
    assert _decisions(m) == [{"schema": 1}]
    os.rename(tapes / "AAA001L5", drive / "mount")
    assert _mounted(m, "AAA001L5")["status"] == "WRITABLE"


def test_request_about_a_drive_stands_over_the_option_in_the_next_life_of_the_mount(library):
    m = library(cartridges={S0: "AAA001L5"})
    used, excluded = m.mnt / "drives", m.mnt / "excluded" / "drives"
    assert not (m.state / "decisions.jsonl").exists()

    os.rename(used / "DRV001", excluded / "DRV001")
    assert _wait(lambda: (excluded / "DRV001").is_file())
    os.rename(excluded / "DRV002", used / "DRV002")
    assert _wait(lambda: (used / "DRV002").is_dir())
    assert sorted(_decisions(m)[1:], key=lambda d: d["drive"]) == [
        {"drive": "DRV001", "used": False}, {"drive": "DRV002", "used": True}]

    # -o drives says what is used until a request says otherwise
    m.umount()
    r = m.mount("drives=DRV001")
    assert r.returncode == 0, r.stderr[-2000:]
    assert sorted(os.listdir(used)) == ["DRV002", "list"]
    assert sorted(os.listdir(excluded)) == ["DRV001", "list"]

    # An error of the drive itself is kept the same way, until the drive is taken again
    m.umount()
    (m.state / "DRV002.drive").write_text(
        '{"schema":1,"device":{"error":20400,"error_time":"2026-12-31T00:00:00.000000000Z",'
        '"read_errors":0,"last_read_error":null}}\n')
    assert m.mount().returncode == 0
    (status,) = read_objects(used / "DRV002" / "status")
    assert (status["status"], status["device"]["error"]) == ("DEVICE_ERROR", 20400)
    os.rename(used / "DRV002", excluded / "DRV002")
    assert _wait(lambda: (excluded / "DRV002").is_file())
    assert not (m.state / "DRV002.drive").exists()


def test_mount_fails_without_a_directory_for_what_is_known_of_the_library(tmp_path):
    m = Mount(tmp_path)
    m.data = tmp_path / "file"
    m.data.write_text("")
    r = m.mount("drives=DRV001")
    assert r.returncode != 0 and "ACL0041E" in r.stderr
    assert not os.path.ismount(m.mnt)


def test_cartridge_the_drive_says_it_cannot_handle_goes_back_and_stays_excluded(library, tmp_path):
    cache = tmp_path / "tapelib" / "FLIB0001" / "state"
    m = library(opts=VOLUMES, cartridges={S0: "AAA001L5"})
    _formatted(m, "AAA001L5")
    tapes, excluded, drive = m.mnt / "tapes", m.mnt / "excluded" / "tapes", m.mnt / "drives" / "DRV001"
    # The barcode says L5, and the cartridge is an L8
    conf = m.lib.cartridge_dir("AAA001L5") / "filedebug_tc_conf.xml"
    conf.write_text(conf.read_text().replace("<cart_type>L5</cart_type>", "<cart_type>L8</cart_type>")
                    .replace("<density_code>58</density_code>", "<density_code>5e</density_code>"))
    assert read(tapes / "AAA001L5")[0]["format_id_source"] == "barcode"

    os.rename(tapes / "AAA001L5", drive / "mount")
    assert _wait(lambda: (excluded / "AAA001L5").exists())
    (tape,) = read(excluded / "AAA001L5")
    assert _wait(lambda: read(excluded / "AAA001L5")[0]["action"] is None)
    (tape,) = read(excluded / "AAA001L5")
    assert (tape["last_action"], tape["last_result"]) == ("mount", LTFS_UNSUPPORTED_MEDIUM)
    # No drive of this mount can handle it: it is not left in one
    assert tape["where"] == "storage" and sorted(os.listdir(drive)) == ["check", "format", "rollback", "rollback-points", "status", "unformat"]
    assert (tape["status"], tape["excluded_reasons"]) == ("EXCLUDED", ["unsupported"])
    assert (tape["format_id"], tape["format_id_source"], tape["available_actions"]) == ("L8", "drive", [])
    assert not (tapes / "AAA001L5").exists()
    # What a drive said stands
    with pytest.raises(OSError) as e:
        os.rename(excluded / "AAA001L5", tapes / "AAA001L5")
    assert e.value.errno == errno.EPERM


def test_cartridges_are_judged_again_when_the_drives_change(library):
    m = library(drives="DRV001", library_drives=("DRV001.ULTRIUM-TD5", "DRV002.ULTRIUM-HH8"),
                cartridges={S0: "AAA001L5", S1: "AAA008L8"})
    tapes, excluded = m.mnt / "tapes", m.mnt / "excluded" / "tapes"
    used, unused = m.mnt / "drives", m.mnt / "excluded" / "drives"
    assert sorted(os.listdir(excluded)) == ["AAA008L8", "list"]

    # A drive of generation 8 comes into use
    os.rename(unused / "DRV002", used / "DRV002")
    assert _wait(lambda: (tapes / "AAA008L8").exists())
    assert sorted(os.listdir(excluded)) == ["list"]
    assert read(tapes / "AAA008L8")[0]["status"] == "NOT_MOUNTED_YET"
    # ... and the cartridge of generation 5 is still one that a drive handles
    assert (tapes / "AAA001L5").exists()

    os.rename(used / "DRV002", unused / "DRV002")
    assert _wait(lambda: (excluded / "AAA008L8").exists())
    # The only drive goes: with none, there is nothing to judge by
    os.rename(used / "DRV001", unused / "DRV001")
    assert _wait(lambda: (tapes / "AAA008L8").exists())
    assert sorted(os.listdir(excluded)) == ["list"]


def test_cartridge_goes_only_into_a_drive_that_can_use_it(library):
    # Both kinds are in use, so neither cartridge is excluded: the question is the drive
    m = library(drives="DRV001:DRV002", library_drives=("DRV001.ULTRIUM-TD5", "DRV002.ULTRIUM-HH8"),
                cartridges={S0: "AAA001L5", S1: "AAA008L8", S2: "AAA009L8"})
    tapes, five, eight = m.mnt / "tapes", m.mnt / "drives" / "DRV001", m.mnt / "drives" / "DRV002"
    excluded = m.mnt / "excluded" / "tapes"
    assert sorted(os.listdir(excluded)) == ["list"]

    # A library moves a cartridge into any drive: the mount refuses before the move
    for source, target in ((tapes / "AAA008L8", five / "AAA008L8"), (tapes / "AAA008L8", five / "mount"),
                           (tapes / "AAA001L5", eight / "AAA001L5"), (tapes / "AAA001L5", eight / "mount")):
        with pytest.raises(OSError) as e:
            os.rename(source, target)
        assert e.value.errno == errno.EMEDIUMTYPE, (source, target)
    assert read(tapes / "AAA008L8")[0]["where"] == "storage" and read(tapes / "AAA008L8")[0]["last_action"] is None

    os.rename(tapes / "AAA001L5", five / "AAA001L5")
    assert _done(tapes / "AAA001L5", "move")["last_result"] == 0
    # ... and an exchange brings in a cartridge that the drive can use, too
    with pytest.raises(OSError) as e:
        os.rename(five / "AAA001L5", five / "AAA009L8")
    assert e.value.errno == errno.EMEDIUMTYPE

    # The emulated cartridges are L5 inside, whatever their barcode says. The user says
    # that the barcode of AAA008L8 is wrong, by taking it out of use and back: the guess
    # stops the move no more, and the load tells what the cartridge is
    os.rename(five / "AAA001L5", tapes / "AAA001L5")
    _done(tapes / "AAA001L5", "return")
    os.rename(tapes / "AAA008L8", excluded / "AAA008L8")
    os.rename(excluded / "AAA008L8", tapes / "AAA008L8")
    os.rename(tapes / "AAA008L8", five / "AAA008L8")
    tape = _done(tapes / "AAA008L8", "move")
    assert (tape["last_result"], tape["format_id"], tape["format_id_source"]) == (0, "L5", "drive")
    os.rename(five / "AAA008L8", tapes / "AAA008L8")
    _done(tapes / "AAA008L8", "return")
    # From then on the drive has the word: the drive of generation 8 does not take it
    with pytest.raises(OSError) as e:
        os.rename(tapes / "AAA008L8", eight / "AAA008L8")
    assert e.value.errno == errno.EMEDIUMTYPE


def test_check_after_a_format_in_the_same_mount_says_that_it_wrote_nothing(library):
    m = library(opts=VOLUMES, cartridges={S0: "AAA001L5"})
    tapes, drive = m.mnt / "tapes", m.mnt / "drives" / "DRV001"
    os.rename(tapes / "AAA001L5", drive / "AAA001L5")
    assert _done(tapes / "AAA001L5", "move")["last_result"] == 0
    # The format writes through the drive, which stays open for the check after it
    (drive / "format").write_text('{"tape":"AAA001L5"}\n')
    assert _done(tapes / "AAA001L5", "format")["last_result"] == 0
    (drive / "check").write_text('{"tape":"AAA001L5"}\n')
    tape = _done(tapes / "AAA001L5", "check")
    assert (tape["last_result"], tape["check"]["verdict"]) == (0, "consistent")


def test_drive_loads_the_cartridge_after_the_move_and_says_what_it_is(library, tmp_path):
    cache = tmp_path / "tapelib" / "FLIB0001" / "state"
    m = library(opts=VOLUMES, cartridges={S0: "AAA001L5", S1: "AAA002L5"})
    tapes, excluded, drive = m.mnt / "tapes", m.mnt / "excluded" / "tapes", m.mnt / "drives" / "DRV001"
    (tape,) = read(tapes / "AAA001L5")
    assert tape["format_id_source"] == "barcode" and tape["media"]["observed"] is None

    # A move is the move of the changer and the load of the drive: no mount is needed
    # to know the medium. Nobody has looked at the format.
    os.rename(tapes / "AAA001L5", drive / "AAA001L5")
    tape = _done(tapes / "AAA001L5", "move")
    assert tape["last_result"] == 0 and tape["where"] == "drive"
    assert (tape["format_id"], tape["format_id_source"]) == ("L5", "drive")
    assert tape["media"]["observed"] and tape["media"]["cart_type"] == 0x58
    assert tape["ltfsformat"]["observed"] is None and tape["status"] == "NOT_MOUNTED_YET"
    os.rename(drive / "AAA001L5", tapes / "AAA001L5")
    _done(tapes / "AAA001L5", "return")

    # The barcode says L5, and the cartridge is an L8: the move finds out
    conf = m.lib.cartridge_dir("AAA001L5") / "filedebug_tc_conf.xml"
    (m.lib.cartridge_dir("AAA002L5") / "filedebug_tc_conf.xml").write_text(
        conf.read_text().replace("<cart_type>L5</cart_type>", "<cart_type>L8</cart_type>")
        .replace("<density_code>58</density_code>", "<density_code>5e</density_code>"))
    os.rename(tapes / "AAA002L5", drive / "AAA002L5")
    assert _wait(lambda: (excluded / "AAA002L5").exists())
    assert _wait(lambda: read(excluded / "AAA002L5")[0]["action"] is None)
    (tape,) = read(excluded / "AAA002L5")
    assert (tape["last_action"], tape["last_result"], tape["where"]) == ("move", LTFS_UNSUPPORTED_MEDIUM, "storage")
    assert (tape["format_id"], tape["format_id_source"], tape["available_actions"]) == ("L8", "drive", [])
    assert sorted(os.listdir(drive)) == ["check", "format", "rollback", "rollback-points", "status", "unformat"]


def test_records_of_a_cartridge_are_forgotten_when_it_leaves_the_library(library, tmp_path):
    cache = tmp_path / "tapelib" / "FLIB0001" / "state"
    cache.mkdir(parents=True)
    # What an earlier life of the mount left of a cartridge that is not there now
    (cache / "ZZZ999L5.cond").write_text("{}\n")
    m = library(opts=VOLUMES, ie=1, cartridges={S0: "AAA001L5", S1: "AAA002L5"})
    assert not (cache / "ZZZ999L5.cond").exists()
    _formatted(m, "AAA001L5", "AAA002L5")
    tapes, drive, record = m.mnt / "tapes", m.mnt / "drives" / "DRV001", cache / "AAA001L5.cond"

    for barcode in ("AAA001L5", "AAA002L5"):
        os.rename(tapes / barcode, drive / "mount")
        _mounted(m, barcode)
        os.rename(drive / barcode, tapes / barcode)
        _done(tapes / barcode, "return")
    data = json.loads(record.read_text())
    data["media"]["read_errors"] = 1
    record.write_text(json.dumps(data, separators=(",", ":")) + "\n")
    assert _status(tapes / "AAA001L5") == ("READ_ERROR", "DEGRADED")

    # In the import/export station the cartridge is still in the library
    m.lib.put(S0, None)
    m.lib.put(IE0, "AAA001L5")
    m.lib.inject("ua 06/2800")
    _refresh(m)
    assert read(tapes / "AAA001L5")[0]["where"] == "ie"
    assert record.exists() and _status(tapes / "AAA001L5") == ("READ_ERROR", "DEGRADED")

    # While the changer does not answer, nothing is forgotten
    m.lib.inject("door_open 3600")
    with pytest.raises(BlockingIOError):
        _refresh(m)
    assert _status(m.mnt / "tape-library" / "status")[0] == "NOT_READY"
    # The tables are the ones that were committed last
    assert sorted(os.listdir(tapes)) == ["AAA001L5", "AAA002L5", "list"]
    assert record.exists() and (cache / "AAA002L5.cond").exists()
    # The operator takes the cartridge out and closes the door
    m.lib.put(IE0, None)
    (m.lib.dir / "state.conf").write_text("")
    # The next operation finds the changer ready again, and the cartridge gone
    _refresh(m)
    assert sorted(os.listdir(tapes)) == ["AAA002L5", "list"]
    assert not record.exists() and (cache / "AAA002L5.cond").exists()
    assert _status(tapes / "AAA002L5") == ("WRITABLE", "OK")

    # It comes back as a cartridge that nobody has seen
    m.lib.put(S0, "AAA001L5")
    m.lib.inject("ua 06/2800")
    _refresh(m)
    (tape,) = read(tapes / "AAA001L5")
    assert (tape["status"], tape["format_id_source"]) == ("NOT_MOUNTED_YET", "barcode")
    assert tape["media"]["read_errors"] == 0 and tape["media"]["observed"] is None

# Mounting a tape library

`altfs` can mount a whole tape library instead of one drive. The mount point
then shows the cartridges and the drives of the library as files. Reading a
file tells the state of a cartridge or a drive, and renaming one with `mv`
moves a cartridge, mounts its volume or takes a drive out of use. A mounted
volume appears as a directory named after its barcode.

The mount of a tape library is available on Linux.

This guide covers starting such a mount, reading its state, the actions and
running it as a service. The mount options are in
[altfs(8)](reference/altfs.md) and the service commands in
[altfsctl(8)](reference/altfsctl.md).

## What the mount does and does not do

- Nothing moves on its own. A cartridge goes into a drive, and its volume is
  mounted, only when an action asks for it. Opening a path never loads a
  cartridge.
- A volume is used through its own directory, `<mount point>/<BARCODE>/`, the
  same way as the volume of a single drive. No file spans two cartridges.
- A cartridge needs a barcode. One without a readable barcode is listed under
  `excluded/tapes/` and cannot be moved, because the mount could not check
  that it moved the right cartridge.
- Cartridges are not imported or exported through the import/export station.
  `ie-slot/` only lists what is there.

## Starting the mount

Give `-o devname` the medium changer instead of a drive. `altfs` tells the two
apart by itself.

```
# altfs -o devname=<changer> -o drives=<serial>:<serial> /mnt/lib
```

| Option | Meaning |
| --- | --- |
| `-o devname=<changer>` | The medium changer of the library |
| `-o drives=<serial>[:<serial>...]` | The drives of the library that the mount opens at its start. A drive that is not named starts under `excluded/drives/` and can be taken into use later |
| `-o changer_backend=<name>` | The changer plugin. Without it, the default of `altfs.conf` is used |
| `-o tapelib_data_dir=<dir>` | Where the mount keeps what it knows of the library. The default is `/var/lib/altfs/tapelib` |
| `-o index_cache_dir=<dir>` | Another place for the copies of the indexes. See below |

The other mount options, such as `-o sync_type` and `-o gid`, apply to every
volume of the library.

A user who is not root has to add `-o allow_other`, which needs
`user_allow_other` in `/etc/fuse.conf`: a volume is mounted inside the mount
of the library, and `fusermount` reaches that place as root. `altfsctl check
--fix-fuse-conf` sets the line, and the service passes the option itself.

A library mount keeps a copy of the latest index of each volume on disk, in
`<tapelib_data_dir>/<library serial>/cache`, and mounts a volume from the copy
when the cartridge was not written since. `-o index_cache_dir` moves the
copies, and with `-o capture_index` none are kept. The directory needs a file
system with user extended attributes; without them every mount reads the index
from the tape.

The changer plugins are `sg` for a library attached to a Linux host, which
has not been verified on hardware yet, and `file`, which emulates a library on
a directory for testing. With `file`, `<changer>` is that directory.

A drive named in `-o drives` that cannot be opened does not stop the mount. It
shows the status `OPEN_FAILED`, and the rest of the library works.

Unmount with `umount /mnt/lib`, or stop the service. The mount first unmounts
every volume and moves every cartridge back to its storage slot.

## The tree

```
tape-library/status       the library
tapes/list                every cartridge the mount uses, one per line
tapes/<BARCODE>           one cartridge, wherever it is
drives/list               every drive the mount uses, one per line
drives/<serial>/status    one drive
drives/<serial>/<BARCODE> the cartridge in that drive: tapes/<BARCODE> again
drives/<serial>/format    takes a request to format the cartridge in the drive
drives/<serial>/unformat  takes a request to take the volume off it
drives/<serial>/check     takes a request to check its volume
drives/<serial>/rollback  takes a request to roll its volume back
drives/<serial>/rollback-points  the indexes that the last list found
ie-slot/<BARCODE>         the cartridges in the import/export station
excluded/tapes/           cartridges the mount does not use
excluded/drives/          drives the mount does not use
<BARCODE>/                a mounted volume
```

The files can be read, and the actions asked for, by root and by the user
who started the mount. Under the service that user is `altfs`.

## Reading the state

Each file holds one JSON object on one line. A `list` file holds one such line
per member, so one read returns everything. Reading never sends a command to
the changer or to a drive.

```
$ cat /mnt/lib/tapes/AAA001L5 | python3 -m json.tool
```

Every object starts with `schema`, `status` and `severity`. The rest is grouped
by where the value comes from:

| Group | Source |
| --- | --- |
| `altfs` | The mount: the running action, the last one and its result, the volume, `available_actions` |
| `changer` | The medium changer: where the cartridge is, whether a drive is full |
| `ltfsformat` | The LTFS volume on the cartridge, as the last mount found it |
| `media` | The drive, about the cartridge: kind, capacity, write protection |
| `device` | The drive, about itself: TapeAlert flags, a cleaning request, its last error |

A value that is not known is `null`. `ltfsformat` and the capacity in `media`
are known once the cartridge was mounted; they are kept across restarts of the
mount. Capacities are in MiB.

`available_actions` names the actions that would be accepted right now. It is the
state at the time of the read: the answer that counts is the result of the
action.

`altfsctl show` prints the same texts as tables:

```
$ altfsctl show /mnt/lib
Library FLIB0001: AVAILABLE (OK)
  ...
DRIVE   STATUS     CARTRIDGE  VOLUME   ACTION     LAST ACTION
DRV001  AVAILABLE  AAA001L5   mounted  -          mount AAA001L5: 0
CARTRIDGE   STATUS           WHERE         MOUNT  GiB  FREE GiB  READ ERRORS
AAA001L5    WRITABLE         DRV001        rw     2.9  2.8       0
AAA002L5    NOT_MOUNTED_YET  storage 1026  -      -    -         0
```

### Status of a cartridge

When several lines apply, the first one in this table is shown.

| Status | Severity | Meaning |
| --- | --- | --- |
| `EXCLUDED` | INFO | The mount does not use it: no barcode, a cleaning cartridge, a kind no drive of the mount handles, or taken out by a request |
| `INACCESSIBLE` | WARNING | The changer cannot reach it |
| `DUPLICATED` | WARNING | Another cartridge carries the same barcode |
| `READ_ERROR` | DEGRADED | A read failed with a medium error. Copy its data to another cartridge |
| `WRITE_ERROR` | DEGRADED | Writes failed on both partitions |
| `WRITE_FENCED` | DEGRADED | A write failed on one partition. It can be read |
| `UNDECRYPTABLE` | ERROR | The key for the cartridge is missing or wrong |
| `NEED_HBA_CHECK` | ERROR | The label could not be read in a way that points at the host adapter |
| `NEED_FORMAT` | INFO | No LTFS volume |
| `NEED_RECOVERY` | ERROR | The volume is not consistent. See [Checking and rolling back](#checking-and-rolling-back) |
| `MOUNT_FAILED` | ERROR | The last mount failed for another reason. `ltfsformat.mount_result` has the code |
| `NOT_MOUNTED_YET` | OK | The mount has not looked at the volume yet |
| `FULL` | INFO | No space left |
| `METADATA_WRITABLE` | INFO | Only space for the index is left |
| `WRITE_PROTECTED` | OK | Write protected |
| `WRITABLE` | OK | Ready for writing |

A cartridge with a read error is mounted read-only from then on and is not
formatted, unformatted, checked or rolled back. The mount forgets the error when the
cartridge has left the library.

### Status of a drive and of the library

| Drive status | Severity | Meaning |
| --- | --- | --- |
| `EXCLUDED` | INFO | The mount does not use it |
| `INACCESSIBLE` | WARNING | The changer cannot reach it |
| `OPEN_FAILED` | ERROR | The drive could not be opened |
| `DEVICE_ERROR` | ERROR | An action failed with an error of the drive itself. It takes no cartridge until it is taken out of use and into use again |
| `STUCK` | ERROR | A cartridge could not be moved out |
| `NEED_CLEANING` | WARNING | The drive asks for cleaning and is empty |
| `AVAILABLE` | OK | In use by the mount |

| Library status | Severity | Meaning |
| --- | --- | --- |
| `STOPPING` | INFO | The mount is going down |
| `NOT_READY` | ERROR | The changer does not answer, for example while its door is open |
| `STALE` | WARNING | The tables of the mount may not match the library |
| `AVAILABLE` | OK | Ready |

Cleaning is left to the automatic cleaning of the library.

## Actions

An action is a `mv`. It returns as soon as the request is accepted, and the
work goes on in the background. Read the cartridge or the drive to see how it
ended: `altfs.action` is the running action, `altfs.last_action` the one that
ended last, and `altfs.last_result` its result, `0` for success or an LTFS
error code.

| Command | Effect |
| --- | --- |
| `mv tapes/<B> drives/<S>/` | Moves the cartridge into the drive and loads it |
| `mv tapes/<B> drives/<S>/mount` | Moves it into the drive and mounts its volume on `<B>/` |
| `mv drives/<S>/<B> drives/<S>/mount` | Mounts the volume of the cartridge in the drive |
| `mv drives/<S>/<B> drives/<S>/unmount` | Unmounts the volume. The cartridge stays in the drive. An open file or a process inside the volume refuses it |
| `mv drives/<S>/<B> drives/<S>/unmount-force` | Unmounts the volume whatever is open. What was written is on the tape with its index. A file that was open fails from then on (`ENOTCONN`) |
| `mv drives/<S>/<B> tapes/` | Unmounts if needed and moves the cartridge back to storage |
| `mv drives/<S>/<B> drives/<S>/<B2>` | Puts cartridge `<B2>` in the place of `<B>`. If `<B>` was mounted, `<B2>` is mounted |
| `mv tapes/<B> excluded/tapes/` | Takes the cartridge out of use. It has to be in storage |
| `mv excluded/tapes/<B> tapes/` | Takes it back into use |
| `mv excluded/drives/<S> drives/` | Takes the drive into use: opens and reserves it |
| `mv drives/<S> excluded/drives/` | Takes the drive out of use |
| `mv tape-library/status tape-library/refresh` | Reads the library again |

The `mv` itself fails when the request cannot be accepted:

| Error | Reason |
| --- | --- |
| `ENOENT` | No such cartridge or drive, or the cartridge is excluded |
| `EBUSY` | An action is running on the drive or the cartridge, or the drive is in the wrong state for it |
| `EIO` | The drive has an error of its own |
| `EROFS` | A format, an unformat, a check or a rollback of a cartridge that the drive reads and does not write, such as an LTO-5 cartridge in an LTO-7 drive. Move it to a drive that writes it |
| `EMEDIUMTYPE` | A move, a mount or an exchange that would bring a cartridge into a drive that cannot use it, such as an LTO-6 cartridge into an LTO-8 drive. Until a drive has loaded the cartridge, its kind is read from the end of the barcode. When the barcode is wrong, take the cartridge out of use and back into use: the next move is not stopped, and the load tells what the cartridge is |
| `EAGAIN` | The changer cannot move cartridges now: the library is `NOT_READY` or `STALE` |
| `EACCES` | Not root and not the user of the mount |
| `EPERM` | The rename is not an action |

One action runs on a drive at a time, and one on a cartridge.

A cartridge that was put in at the panel of the library shows up after the
next action, because only actions ask the changer. `mv
tape-library/status tape-library/refresh` is the action that does nothing
else.

Taking a cartridge or a drive out of use is remembered across restarts of the
mount.

### Example

```
# cd /mnt/lib
# mv tapes/AAA001L5 drives/DRV001/mount
# python3 -m json.tool < tapes/AAA001L5 | grep -e '"action"' -e last_result
        "action": null,
        "last_result": 0,
# cp -a /data/project AAA001L5/
# mv drives/DRV001/AAA001L5 tapes/
```

## Formatting

Write a JSON object to `drives/<serial>/format`. `tape` names the cartridge,
which has to be the one in the drive and not mounted.

```
# echo '{"tape":"AAA001L5","volume_name":"project"}' > drives/DRV001/format
```

| Member | Meaning |
| --- | --- |
| `tape` | Barcode of the cartridge. Required |
| `volume_name` | Name of the volume |
| `force` | Also format a cartridge that carries a volume |
| `density` | `J4`, `J5`, `J5A`, `J6` or `J7`, for the cartridges that take more than one. Without it, the default of the drive |
| `blocksize` | Block size in bytes |
| `rules` | Data placement rules |
| `no_compression` | Turn compression off |
| `keep_capacity` | Do not reset the capacity of the cartridge |
| `destructive` | Use the destructive form of the FORMAT MEDIUM command |

A member that is not known makes the write fail with `EINVAL`. The volume
serial of the label is the first six characters of the barcode. After the
format, the mount reads the new volume back; the cartridge stays in the drive,
not mounted.

### Taking the volume off

A write to `drives/<serial>/unformat` leaves the cartridge with one partition
and no volume, as `mkaltfs --wipe` does. Everything on the cartridge is lost.
The request is not asked about twice, and there is no `force` to give.

```
# echo '{"tape":"AAA001L5"}' > drives/DRV001/unformat
```

| Member | Meaning |
| --- | --- |
| `tape` | Barcode of the cartridge. Required |
| `long_wipe` | Erase the whole tape after that, as `mkaltfs --long-wipe` does. It takes hours, and the drive does nothing else until it ends |
| `destructive` | Use the destructive form of the FORMAT MEDIUM command |

The cartridge stays in the drive, and its status becomes `NEED_FORMAT`.

## Checking and rolling back

`drives/<serial>/check` and `drives/<serial>/rollback` take requests the same
way. They do what [altfsck(8)](reference/altfsck.md) does for a single drive.

```
# echo '{"tape":"AAA001L5"}' > drives/DRV001/check
# echo '{"tape":"AAA001L5","generation":12}' > drives/DRV001/rollback
```

| File | Member | Meaning |
| --- | --- | --- |
| `check` | `tape` | Barcode of the cartridge. Required |
| | `deep_recovery` | Recover a missing EOD |
| | `full_recovery` | Keep the blocks after the last index in `_ltfs_lostandfound` |
| `rollback` | `tape`, `generation` | The cartridge and the index generation to go back to. Both required |
| | `erase_history` | Drop the indexes after that generation |
| | `dry_run` | Find the index and write nothing |
| | `list` | List the indexes the volume can go back to, and change nothing. Takes `tape` only |

`altfs.check` in the text of the cartridge and of the drive tells what the last
of these actions found: `result`, `verdict` (`consistent`, `corrected` or
`failed`), `stage` (where it stopped), and the index generation before and
after. It is kept until the mount ends.

To see which generations a volume can go back to, ask for the list and read
`rollback-points` of the drive when the action has ended:

```
# echo '{"tape":"AAA001L5","list":true}' > drives/DRV001/rollback
# cat drives/DRV001/rollback-points
{"schema":1,"tape":"AAA001L5","drive":"DRV001","result":0,"points":3}
{"generation":4,"time":"2026-12-31T09:12:44Z","partition":"a","block":5,"commit_message":null}
...
```

The first line tells what was listed and how it ended, and each line after it
is one index. The list reads both partitions of the tape, which takes time on
a volume with many indexes. The file is empty until a list has run on the
drive.

## Running it as a service

On Linux with systemd, `altfsctl add-library` sets the mount up as
`altfs@<changer serial>.service`, the unit that also serves single drives.
[Running a drive as a service](SERVICE.md) describes the unit, its log and the
environment it needs.

```
# altfsctl add-library --drives 10WT019481,10WT019482 --enable 78A1234 /mnt/lib
# systemctl start altfs@78A1234.service
# altfsctl show 78A1234
```

The instance runs as the user `altfs`, so reading the files and `altfsctl
show` need root or that user.

`--drives` names the drives the mount opens at its start. A drive that
`altfs -o device_list` does not list is reported and does not stop the setup.
The command creates `/var/lib/altfs/tapelib` for the user `altfs`.

Do not set up a drive of the library as an instance of its own while the
library mount uses it.

Stopping the instance unmounts every volume and returns every cartridge. The
unit allows 11 minutes for that.

If the process of the mount ends without a stop (it crashed, or it was killed),
each volume that was mounted writes its index and ends by itself. The
cartridges stay in their drives. The mount point answers no more
(`Transport endpoint is not connected`): take it away with
`fusermount -u -z <mount point>` before the mount is started again.

## Files

| Path | Content |
| --- | --- |
| `<tapelib_data_dir>/<library serial>/state/<BARCODE>.cond` | What is known of a cartridge, including its read errors |
| `<tapelib_data_dir>/<library serial>/state/<serial>.drive` | The last error of a drive |
| `<tapelib_data_dir>/<library serial>/state/decisions.jsonl` | The drives and cartridges taken out of use or into use by a request |
| `<tapelib_data_dir>/<library serial>/cache/` | The copies of the indexes. They can be deleted: the next mount reads the tape |

Do not delete the `state` directory to clean up: the read errors and the
decisions are not written anywhere else.

# Real-drive checks

CI has no tape hardware: it exercises Aurora LTFS through the `file` backend
and, for the basic flow of a tape library mount, through a virtual tape
library ([tests/mhvtl](../mhvtl/README.md)). The scripts in this directory
are run by hand on a host with a real tape drive, before a release and when a
change touches the drive or the system integration.

They are **not** run by the test runners (`tests/fsapi`, `tests/scenarios`).
`tests/scenarios/test_realdrive_scripts.py` runs them in their dry-run modes
against the `file` backend, so that CI notices when they stop working.

## Before you start

- Run as **root** (`sudo`). Without `CAP_SYS_RAWIO` the kernel's sg command
  filter rejects most tape commands (REWIND, LOCATE, SPACE, WRITE FILEMARKS,
  READ POSITION, ...), so a real drive cannot be driven as a normal user.
- Use a **scratch cartridge**. The tape phases format it (`--erase-tape`,
  `--format`).
- Find the drive's serial number with `sudo altfs -o device_list`. Prefer it
  over `/dev/sgN`, which can change after a reboot.
- Nothing else may be mounted from LTFS: stopping `altfs.service` sends SIGTERM
  to every `altfs` process on the host, so `host-check.sh` refuses to run while
  other LTFS volumes are mounted.
- **Host transfer limit.** A tape block is transferred with one command, so the
  host path limits the usable block size. An HBA behind a Thunderbolt or USB4
  port, for example, is limited to 256 KiB. The sg backend reports
  the limit at open (`ATG0107I`, `ATG0108W` below 512 KiB), and `mkaltfs`
  picks a block size within it (since 1.0.2). With older versions, format with
  `-b 262144` on such a host.

Which build is tested:

| Mode | Option | What is checked |
|:--|:--|:--|
| Packages | `--deb-dir DIR` (install) or `--skip-install` | the installed deb packages, including the system integration |
| Build tree | `--prefix DIR` | the commands in `DIR/bin` (a `make install` with `--prefix=DIR`) |

## `host-check.sh`

Checks an installation on a systemd host (Debian / Ubuntu) and, with
`--device`, runs a sniff test on the drive.

`--deb-dir` takes a directory with the `.deb` files: unpack the bundle of
the host's Ubuntu release (`aurora-ltfs-<version>-ubuntu<release>-amd64.tar.gz`
of the GitHub Release) and pass the directory it contains.

```bash
# packages of a release candidate, then the drive
sudo ./host-check.sh --deb-dir ./rc --expect-version '1.0.2~rc.1' \
    --device <serial> --erase-tape

# upgrade from the previous release
sudo ./host-check.sh --old-deb-dir ./old --deb-dir ./rc

# a build tree on the drive (no package or systemd checks)
sudo ./host-check.sh --prefix ~/altfs-build --device <serial> --erase-tape
```

Package mode checks: package installation (and upgrade with `--old-deb-dir`),
`altfs.service` enabled and active, the rsyslog rule and the logrotate
configuration, log lines in `/var/log/altfs.log` and not in the system log,
`ltfs.softwareProduct`, `altfs_ordered_copy`, a package reinstall with a volume
mounted (it must stay mounted), `systemctl stop altfs.service` with a volume
mounted (clean unmount, index written), and a log rotation.

Tape phase (`--device ... --erase-tape`): `mkaltfs`, mount, 200 small files
and a large file (`--big-size`, default 2G), unmount, remount **without** a
full consistency check (`ALB0028I` would mean the VCR / VCI were not in sync),
checksums, stop with the tape mounted (`systemctl stop altfs.service` in
package mode, a plain unmount in `--prefix` mode), clean remount, `altfsck`.
`altfsck` prints `ACK0019I Volume is consistent` and returns 0
(`LTFSCK_NO_ERRORS`), or 1 (`LTFSCK_CORRECTED`) when it had to write to the
cartridge (an index after a recovery); the script accepts both.

Not covered: a reboot with a volume mounted; `service-check.sh --reboot` does
that for the mount service. A mount started by hand from a desktop terminal
lives under `user@UID.service`, which is stopped after 5 s on Ubuntu.

## `wait-medium-check.sh`

Checks `altfs -o wait_medium` on a real drive. The drive must be
**empty** at the start (`--format` formats the cartridge that is in the drive
first and then asks you to eject it).

```bash
sudo ./wait-medium-check.sh --device <serial> [--prefix DIR] --format
```

| Step | Drive | Expected |
|:--|:--|:--|
| A | empty, no option | fails at once (about 2 s), exit status 1, no drive dump |
| B | empty, `wait_medium=20` | `AFS0142I`, gives up with `AFS0145E`, exit 1 |
| C | empty, `wait_medium`, SIGTERM | `AFS0144I`, exit 0, drive released |
| D1 | cartridge **pushed fully in** while waiting | the drive loads it by itself ("becoming ready"), `AFS0143I`, mount, write, clean unmount and remount |
| D2 | cartridge stopped at the **lock position** while waiting | altfs issues the LOAD, same checks as D1 |

**Insert the cartridge only when the script tells you to.** Before that,
`altfs` is still in its initial load attempt (a few seconds on a real drive),
and the cartridge would be loaded through the regular path instead of the wait.

## `service-check.sh`

Checks the mount service (`altfs@<serial>.service`, set up by
`altfsctl`, running `altfs` as the `altfs` user) on a systemd host. Uses the
installed packages, or installs them with `--deb-dir`. The cartridge must be in
the drive at the start, LTFS formatted with a block size the host can transfer;
the script writes a directory `service-check-<time>` to it and changes nothing
else on the volume.

```bash
sudo ./service-check.sh --device <serial> [--deb-dir DIR] [--fix-fuse-conf] [--reboot]
# after the reboot that --reboot asks for:
sudo ./service-check.sh --device <serial> --after-reboot
```

| Step | Expected |
|:--|:--|
| S1 | `altfsctl add` (group of `--user`, default the sudo user; umask 007), then `altfsctl check`. `user_allow_other` missing in `/etc/fuse.conf` fails the step unless `--fix-fuse-conf` |
| S2 | `systemctl start` returns at once; mounted; `altfs` runs as `altfs` with `CAP_SYS_RAWIO` in the ambient set; `allow_other` |
| S3 | `--user` creates, writes and reads 20 MB through the group; `nobody` cannot list the volume |
| S4 | `AFS0025I` once in the unit's journal (no stderr duplicate), and in `/var/log/altfs.log` |
| S5 | `systemctl stop`: `ALB0035I`, unmounted, `Result=success`; restart: data there, no `ALB0028I` |
| S6 | eject when asked: the instance waits (`AFS0141I`), stops cleanly while waiting (`AFS0144I`); started again, push the cartridge in when asked: mounted, data there |
| S7 | `--reboot`: the instance is enabled and left mounted with a marker file; reboot; `--after-reboot`: `ALB0035I` in the previous boot's log, mounted again at boot without `ALB0028I`, data and marker there |

At the end (or after `--after-reboot`) the instance is stopped and removed;
`--keep` leaves it set up. The mount point is left in place. The reboot state
is kept in `/var/lib/altfs-service-check/` (root only). Checking the shutdown
after the reboot needs a persistent journal (`/var/log/journal`). Run the
script from a terminal: S6 waits for you to eject and insert the cartridge.

## `library-check.sh`

Checks a tape library mount on a library with its drives: the medium changer
through its plugin and a drive through its backend. The drive must be
**empty**, and the cartridges must be in storage slots.

```bash
sudo ./library-check.sh --changer <serial> --drive <serial> \
    --tape <BARCODE> --erase-tapes [--tape2 <BARCODE>] [--prefix DIR]
```

`--tape` names a scratch cartridge: **it is formatted**, and `--erase-tapes`
says that this is meant. `--tape2` is moved and not written.

| Step | What is done | Expected |
|:--|:--|:--|
| A | mount the library | the tree is there, the drive is used, the cartridges are listed in storage |
| B | move the cartridge to the drive | result 0, the cartridge is in the drive |
| C | format | result 0 |
| D | mount the volume, write 64 MiB | the volume is on `<mount point>/<BARCODE>` |
| E | unmount with a file open, then `unmount-force` | the first is refused (`LTFS_VOLUME_BUSY`), the second goes through and the open file fails |
| F | mount again | the data is the same |
| G | unmount, exchange with `--tape2` | the first cartridge is back in storage, the second is in the drive |
| H | return to storage | the drive is empty |
| I | unmount the library | no `altfs` process is left |

The records of the mount go to a directory of the run, not to
`/var/lib/altfs`. Without a library, the same script runs on a virtual one:
see [tests/mhvtl/README.md](../mhvtl/README.md).

## Safety rules the scripts follow

- A mounted or mounting `altfs` is never killed with SIGKILL except as a last
  resort. A killed `altfs` leaves the medium locked (PREVENT MEDIUM REMOVAL)
  and a dead mount behind. If that happens: `sudo umount -l <mnt>`, mount the
  cartridge once more and unmount it normally, which releases the lock.
- The mount point has to be empty; a failed mount must not make later steps
  write to the local disk.
- Logs and a report are kept in `/var/tmp/altfs-host-check.*` /
  `/var/tmp/wait-medium-check.*` / `/var/tmp/service-check.*` (for
  `service-check.sh`: the report always, the logs and test data when a check
  fails).

## Reporting

Attach the summary and, for a failure, the matching part of `/var/log/altfs.log`
(or the work directory) to the pull request or issue, together with the drive
(vendor, model, firmware from `altfs -o device_list`), the HBA and the kernel.
For a drive not yet listed as maintained, use the **Drive report** issue
template.

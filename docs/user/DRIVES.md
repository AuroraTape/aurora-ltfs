# Supported tape drives

| Vendor  | Drive Type              | Minimum F/W Level | Status                     | Verified Form Factor | Verified I/F  |
|:-------:|:-----------------------:|:-----------------:|:---------------------------|:--------------------:|:-------------:|
| IBM     | LTO5                    | B170              | Maintained                 | Full height          | Fibre Channel |
| IBM     | LTO6                    | None              | Community verified (1.5.0) | Half height          | SAS           |
| IBM     | LTO7                    | None              | Inherited                  | -                    | -             |
| IBM     | LTO8                    | HB81              | Inherited                  | -                    | -             |
| IBM     | LTO9                    | None              | Inherited                  | -                    | -             |
| IBM     | TS1140                  | 3694              | Inherited                  | -                    | -             |
| IBM     | TS1150                  | None              | Inherited                  | -                    | -             |
| IBM     | TS1155                  | None              | Inherited                  | -                    | -             |
| IBM     | TS1160                  | None              | Inherited                  | -                    | -             |
| HP      | LTO5                    | Not determined    | Community verified (1.5.0) | Not recorded         | Fibre Channel |
| HP      | LTO6                    | Not determined    | Community verified (1.0.0) | Half height          | Not recorded  |
| HP      | LTO7                    | Not determined    | Untested                   | -                    | -             |
| HP      | LTO8                    | Not determined    | Untested                   | -                    | -             |
| HP      | LTO9                    | Not determined    | Untested                   | -                    | -             |
| Quantum | LTO5 (Only Half Height) | Not determined    | Untested                   | -                    | -             |
| Quantum | LTO6 (Only Half Height) | Not determined    | Untested                   | -                    | -             |
| Quantum | LTO7 (Only Half Height) | Not determined    | Untested                   | -                    | -             |
| Quantum | LTO8 (Only Half Height) | Not determined    | Untested                   | -                    | -             |
| Quantum | LTO9 (Only Half Height) | Not determined    | Untested                   | -                    | -             |

Status:

- **Maintained** - the maintainers develop and test with this drive. Today
  that is the IBM LTO5 only.
- **Inherited** - listed as supported, with this minimum firmware level, by
  the reference implementation Aurora LTFS is based on, and handled by the
  same code. Not re-verified with Aurora LTFS, because the maintainers do not
  have the drive.
- **Community verified (version)** - a community member verified the drive on
  real hardware with that Aurora LTFS version. HP LTO6 (1.0.0), HP LTO5
  (1.5.0, over Fibre Channel, #298) and IBM LTO6 (1.5.0, half-height over
  SAS, #343) were verified this way. The firmware level of the reporting
  drive is not a tested minimum, so the column keeps what it said before the
  report: "Not determined" for the HP drives, the inherited "None" for the
  IBM LTO6.
- **Untested** - the drive is recognized and its code path exists, but no
  minimum firmware level was ever established and nobody has reported a
  result with Aurora LTFS. It may work, work with limitations, or fail.

"Verified Form Factor" and "Verified I/F" describe the drive that a
"Maintained" or "Community verified" status rests on. A drive of the same
generation with another form factor or interface was not reported. "Not
recorded" means that the report did not say: the form factor of the HP LTO5,
and the interface of the HP LTO6 verified with 1.0.0.

## Vendor notes

Drives are told apart by the vendor and product strings of INQUIRY. HP and
HPE drives, and the Tandberg LTO5 and LTO6 half-height drives, take the HP
code paths; Quantum has two product lines ("ULTRIUM-HHn", and "ULTRIUM n"
for LTO5 and LTO6). What differs per vendor, and what users of those drives
do not get:

**HP LTO5 and LTO6.** These drives have neither the Read/Write Control mode
page (0x25) nor the Device Configuration Extension sub-page (0x10, sub-page
0x01). The `sg` backend answers requests for them as unsupported, and
libltfs skips, silently, what depends on them:

- the density code update when a cartridge is formatted (the cartridge
  keeps the density the drive chooses);
- the programmable early warning setting (the drive's own early warning is
  still honoured);
- append-only mode, which cannot be enabled or read.

Encryption still works: the key is set without the mode page. These
adaptations exist in the `sg` backend only: on macOS (`iokit`) and FreeBSD
(`cam`) the mode page requests go to the drive as they are. An HP LTO6 was
nevertheless seen working with `iokit` (see
[Drives the maintainers have](#drives-the-maintainers-have)); an HP LTO5 was
not tried with `iokit`, and neither drive with `cam`.

**HP LTO, all generations.** With the `sg` backend the `ltfs.mediaEncrypted`
attribute is answered from the Next Block Encryption Status page (SECURITY
PROTOCOL IN 0x21) and `ltfs.driveEncryptionState` from the Data Encryption
Status page (0x20); the other vendors read the Read/Write Control mode page
for both.

**Volume Coherency Information.** Some drives do not flush the volume
coherency information with a non-immediate WRITE FILEMARKS; HP LTO6 was
observed doing this, and the next mount then ran a full consistency check.
Aurora LTFS issues one more `WRITE FILEMARKS(0)` after every non-immediate
file mark write, on every drive; on drives that flush as specified the extra
command is short, since the data and the coherency information were already
flushed.

**HP LTO5, first mount after formatting.** The first mount of a cartridge
that `mkaltfs` has just formatted runs a full consistency check
(`ALB0028I`), which adds about 20 seconds. The check finds the volume
consistent and rewrites the volume coherency information, so later mounts
skip it; no data is at risk. The likely cause, not confirmed by reading the
values from the drive, is that the drive changes the volume change reference
when `mkaltfs` writes the remaining cartridge memory attributes after the
coherency information, so that the reference stored with it no longer
matches. A change of the reference by an attribute write is not what the
format specifies, and Aurora LTFS does not work around it.

**Remaining capacity.** LTO5 drives of any vendor, HP LTO6 and the Quantum
"ULTRIUM 5" and "ULTRIUM 6" read the remaining capacity from the Tape
Capacity log page (0x31); the other drives from the Volume Statistics log
page (0x17). The `sg`, `iokit` and `cam` backends all do this.

**IBM only.** Logical block protection (the `scsi_lbprotect` option of the
`sg` backend) is set up on IBM drives only; on HP and Quantum drives the
option has no effect. Drive dumps on an error are taken from IBM drives only
(see [Troubleshooting](TROUBLESHOOTING.md#drive-and-host-problems)). The
minimum firmware level is checked for IBM drives only, which is why the
other rows of the table say "Not determined".

**Timeouts and sense codes.** Command timeouts come from the drive's own
REPORT SUPPORTED OPERATION CODES when it answers; otherwise from a table per
vendor (IBM, HP, Quantum), and failing that from the IBM table. An op code
the drive leaves out of its answer takes its timeout from those tables as
well (HP LTO5 omits LOG SENSE, for example). Sense codes are translated with
a standard table plus a vendor table for IBM, HP and Quantum. A drive that
answers a LOCATE, REWIND or SPACE with "operation in progress" (an HP LTO5
over Fibre Channel was seen doing this, #304) is polled with TEST UNIT READY
until it is ready, and the command is issued once more.

## Drive testing policy

CI has no tape hardware at all (it exercises the `file` backend), so:

- Releases are tested by the maintainers on the IBM LTO5, the one drive of
  [those they have](#drives-the-maintainers-have) that is used for it.
- Every other row depends on reports from the community. Fixes for those
  drives are developed together with the reporter, who verifies them on the
  real drive.
- A "Community verified" status names the Aurora LTFS version that was
  verified. It is not re-verified for later versions unless someone reports
  again.

### Drives the maintainers have

| Drive    | Product ID     | Form factor | Interface     | Used for                        |
|:---------|:---------------|:------------|:--------------|:--------------------------------|
| IBM LTO5 | ULT3580-TD5    | Full height | Fibre Channel | Development and release testing |
| IBM LTO6 | ULTRIUM-TD6    | Full height | Fibre Channel | Checked once, see below         |
| HP LTO6  | Ultrium 6-SCSI | Full height | Fibre Channel | Checked once, see below         |

The two LTO6 drives were donated. Each was run once through `mkaltfs`, a
read-write mount, a remount that compared the files written, and `altfsck`,
all successful, on macOS with the `iokit` backend and a development build
after 1.5.0. The IBM LTO6 (firmware J450) is a library drive taken out of
its sled; the HP LTO6 has firmware J5EZ. Releases are not tested on them
yet, so their rows in the table of supported drives keep the status they
had.

**Hardware donations are welcome.** A donated or loaned drive is tested for
every release, and its row moves to "Maintained" with the first release
tested on it. Wanted most:

- IBM LTO8 and LTO9, the generations most sites run today
- HP and Quantum drives of any generation, to verify the vendor-specific
  paths described in "Vendor notes"
- IBM enterprise drives (TS1140 to TS1160)

Tape libraries are welcome as well, for example an IBM TS2900 or TS4300.

Any form factor and interface can be used: internal, external (tabletop) or
library drives, including drives taken out of a library in their sleds,
with SAS or Fibre Channel. A time-limited loan of a drive or a library, or
remote access to a machine with one attached, helps as much as a donation.
Media are useful too. Running the real-drive checks on your own drive and
sending a report (see below) helps even without any hardware changing
hands.

Write to `auroratape@googlegroups.com`; only the maintainers can read the
messages sent to this address. Please do not post shipping addresses or
company details in an issue.

## Host bus adapters

Aurora LTFS reaches the drive through the SCSI pass-through of the OS and
has no code for a particular HBA, so there is no list of supported HBAs.
These were seen working:

| HBA                                               | I/F           | OS                                | Drives                      | Source      |
|:--------------------------------------------------|:--------------|:----------------------------------|:----------------------------|:------------|
| Apple 2 Port 4Gbps Fibre Channel Card (LSI7204EP) | Fibre Channel | macOS 15, Intel and Apple silicon | IBM LTO5, IBM LTO6, HP LTO6 | Maintainers |
| QLogic ISP8324 based, 16Gb                        | Fibre Channel | Ubuntu 24.04                      | HP LTO5, IBM TS1170         | #298, #330  |
| LSI SAS2008 based, IT mode firmware P20           | SAS           | Ubuntu 24.04                      | IBM LTO6 (half height)      | #343        |

The Apple card sits in a Thunderbolt PCIe enclosure and runs with the driver
that comes with macOS; on Apple silicon it was used with the IBM LTO5 only.
The IBM TS1170 needed the fix made for #330, which came after 1.5.0.
Troubleshooting describes two things that depend on the host side: the
[transfer limit](TROUBLESHOOTING.md#drive-and-host-problems) of the path to
the drive, and [sleep on macOS](TROUBLESHOOTING.md#macos).

An HBA is reported with the **HBA report** issue template, or with the HBA
column of a drive report.

## Reporting a drive

Reports are welcome for any row that is not "Maintained", whether the drive
works or not. Open an issue with the **Drive report** template and include:

- Drive vendor, model, generation and form factor, and the firmware level
- The line of `altfs -o device_list` that shows the drive
- HBA and interface (SAS, FC, ...), OS / distribution, Aurora LTFS version or
  commit hash
- What was tried: `mkaltfs`, mount, writing and reading files, unmount,
  remount, `altfsck`
- For a failure: the log around the first error, preferably with
  `-o verbose=3` (from the terminal, or `/var/log/altfs.log` / the journal)

The scripts in [tests/realdrive](../../tests/realdrive/README.md) run a drive
through these steps and write a report you can attach.

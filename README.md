# Aurora LTFS

[![Build](https://github.com/AuroraTape/aurora-ltfs/actions/workflows/build.yml/badge.svg)](https://github.com/AuroraTape/aurora-ltfs/actions/workflows/build.yml)
[![Scenario tests](https://github.com/AuroraTape/aurora-ltfs/actions/workflows/scenario.yml/badge.svg)](https://github.com/AuroraTape/aurora-ltfs/actions/workflows/scenario.yml)
[![Coverage](https://codecov.io/gh/AuroraTape/aurora-ltfs/graph/badge.svg)](https://codecov.io/gh/AuroraTape/aurora-ltfs)
[![Code LOC](https://img.shields.io/endpoint?url=https://raw.githubusercontent.com/AuroraTape/aurora-ltfs/badges/loc.json)](https://github.com/AuroraTape/aurora-ltfs/actions/workflows/build.yml)
[![BSD License](https://img.shields.io/badge/license-BSD-blue.svg?style=flat)](LICENSE)

<details>
<summary>Coverage graph</summary>

[![Coverage sunburst](https://codecov.io/gh/AuroraTape/aurora-ltfs/graphs/sunburst.svg)](https://codecov.io/gh/AuroraTape/aurora-ltfs)

The inner ring is the whole project, moving outward through directories down to individual files. The size of a slice is proportional to the number of statements; the color shows coverage (green = covered, red = not).

</details>

Aurora LTFS is a filesystem implementation that allows mounting LTFS-formatted tapes as regular filesystems. Once mounted, users can access tape contents through standard filesystem APIs.

This project is based on the [Linear Tape File System (LTFS)](https://github.com/LinearTapeFileSystem/ltfs) reference implementation and aims to be compliant with the LTFS format specifications defined by [SNIA](https://www.snia.org/tech_activities/standards/curr_standards/ltfs).

The current target is the [LTFS Format Specification 2.5.1](https://www.snia.org/sites/default/files/technical-work/ltfs/release/SNIA-LTFS-Format-2-5-1-Standard.pdf).

## Goals

Aurora LTFS 1.0 (September 2026) and 1.5 (October 2026) completed the foundation phase. The goals below start from there; the work is tracked in the [milestones](https://github.com/AuroraTape/aurora-ltfs/milestones).

### Reached — Foundation (1.0 and 1.5)

- **CI and tests** — Unit, scenario and incremental index recovery tests on every push, with coverage on Codecov; builds and mount-free tests on macOS, FreeBSD and NetBSD; the mounted test suite also runs on macOS over FSKit.
- **Distribution** — Signed apt and dnf repositories, a Homebrew tap, a container image, and release lines that receive fixes for six months after the next minor release.
- **LTFS Format Specification 2.5.1** — The first implementation of the current SNIA standard: incremental indexes with all-or-nothing recovery in `altfsck`, and a write policy that keeps the format version of an existing volume.
- **Platform support policy** — Tiered support that tracks OS lifecycles instead of corporate product plans; macOS mounts through macFUSE's FSKit backend without a kernel extension.
- **Operations** — Mounting as a system service, waiting for a cartridge, browsing the tree of an index file without the tape, one log level option in every command.
- **Project infrastructure** — Documentation by reader, design documents, governance, a release process, Dev Containers and AI-assisted development.

### Short term — 2.0

- **Tape library support** — Automated operation with medium changers, the theme of the [2.0 milestone](https://github.com/AuroraTape/aurora-ltfs/milestone/3).
- **New I/O scheduler** — A more efficient and more elegant implementation of the data path, which among other things reads ahead so that out-of-order and concurrent reads are served from buffered blocks and a sequential read stays a pure READ stream ([#234](https://github.com/AuroraTape/aurora-ltfs/issues/234)).
- **Up-to-date interfaces** — Migrate the FUSE bridge to FUSE3 ([#89](https://github.com/AuroraTape/aurora-ltfs/issues/89)) and add the sg v4 interface to the Linux backend ([#90](https://github.com/AuroraTape/aurora-ltfs/issues/90)).
- **arm64 packages** — Build the deb and rpm packages and the container image for arm64 as well as x86_64, so that Linux on Arm gets the same installation as the Apple silicon bottle does today.
- **Dentry plugin** — Make the dentry layer a plugin like the tape backend and the I/O scheduler: one is always loaded, never bypassed. The current in-memory directory tree becomes the `dentry_memory` plugin and stays the default; the dormant `dcache_ops` interface is the starting point, and a plugin that keeps the tree on disk can follow.
- **Layered libaltfs** — Restructure the inherited codebase into layers with one job each: the filesystem operations on top, an object layer for files and directories with the dentry cache beside it, a metadata layer that holds the in-memory dentries and extents and is updated by the I/O scheduler as it moves data, an index layer that reads and writes that metadata on tape, and the tape layer over the backends. Code modernization continues as each layer is carved out. The target layering is described in [docs/developer/design/COMPONENTS.md](docs/developer/design/COMPONENTS.md).

### Middle term — Expansion

- **Hardware coverage** — Verify IBM LTO6 to LTO9, the HP and Quantum drives, and tape libraries on real hardware, which depends on donations and loans (see [docs/user/DRIVES.md](docs/user/DRIVES.md)).
- **Mounting on more platforms** — Make the mounted test suite pass on FreeBSD and NetBSD so they can move up a tier.
- **Expanded test coverage** — Broaden the automated tests, including checks against real drives.
- **Metrics** — Expose what a mounted volume is doing, first of all the transfer rate to and from the drive, in a form that monitoring systems can collect, so that a drive that stops streaming is noticed while it happens.
- **Community-driven development** — Open governance and transparent decision-making to grow the tape storage community.
- **HSM (Hierarchical Storage Management) support** — Integrate with HSM workflows for automated data migration between disk and tape.

### Long term — Growth

- **Multi-node support** — Let several hosts share the drives and cartridges of one tape library, coordinating who holds a drive and a cartridge.
- **S3 interface** — Serve an LTFS volume through an S3-compatible API as a second front end beside the FUSE file system, both on the same `libaltfs` filesystem operations.
- **Windows support** — Bring LTFS to the Windows platform to broaden accessibility.

## Platform Support Policy

| Tier | Definition | Platforms |
|:----:|:-----------|:----------|
| Tier 1 | CI tested. Build failures block releases. | Ubuntu 24.04 (x86\_64), Rocky Linux 9 (x86\_64) |
| Tier 2 | Best effort. Builds are verified in CI, but failures do not block releases. | Ubuntu 26.04, Rocky Linux 10, macOS, Debian, FreeBSD |
| Tier 3 | Community-contributed. No guarantees from maintainers. | NetBSD, other platforms |

A minor release line (`X.Y`) receives fixes until six months after the next minor release. How the tiers are chosen, what the CI verifies on each platform and when Tier 1 moves to a newer release: [docs/project/PLATFORM_SUPPORT.md](docs/project/PLATFORM_SUPPORT.md).

## Supported Tape Drives

The maintainers develop and test with an IBM LTO5. IBM LTO6 to LTO9 and TS1140 to TS1160 are handled by the same code and listed as supported by the reference implementation, but not re-verified with Aurora LTFS, except IBM LTO6, verified by a community member; HP LTO5 to LTO9 and Quantum LTO5 to LTO9 (half height) drives are recognized but untested, except HP LTO5 and LTO6, verified by community members. The drive table with the minimum firmware levels, the testing policy and how to report a drive: [docs/user/DRIVES.md](docs/user/DRIVES.md). Donations and loans of drives and libraries are welcome: see the same document for what is wanted, and write to `auroratape@googlegroups.com`.

## LTFS Format Specifications

Aurora LTFS reads volumes of any format version from 1.0 to 2.x. A volume it formats is written at version 2.5.0; an existing volume keeps its format version within 2.4.0 to 2.5.0 (one older than 2.4 is written at 2.4.0, one newer than 2.5 at 2.5.0), and only a volume written at 2.5.0 receives incremental indexes. The reference implementation and the products built on it mount a 2.5 volume after a clean unmount, with a warning that the index is newer than the software; after a failure they cannot use its incremental indexes, which only `altfsck` replays. The specification versions, incremental indexes and interoperability with other implementations: [docs/user/FORMAT.md](docs/user/FORMAT.md).

# Installing packages

Packages of the final releases are served from apt and dnf repositories on GitHub Pages, built for Ubuntu 24.04 and 26.04 and for Rocky Linux 9 and 10, and from a Homebrew tap for macOS. The packages for Ubuntu 26.04 and Rocky Linux 10 start with the release after 1.5.0; the 1.0.x releases are built for Ubuntu 24.04 and Rocky Linux 9 only. The repository metadata is signed with the project key, fingerprint `0CDE88E44068BEE3E9E42A66077C8C2ED60935A6`. Release candidates are not published there, only as assets of their [GitHub Release](https://github.com/AuroraTape/aurora-ltfs/releases), which also carries the packages of every release: one `aurora-ltfs-<version>-<distribution>-<arch>.tar.gz` per distribution (loose files up to 1.5.0). To build from source instead, see [docs/developer/BUILDING.md](docs/developer/BUILDING.md).

## Ubuntu 24.04 and 26.04

Check that `gpg --show-keys` prints the fingerprint above before installing the key:

```
# curl -fsSL https://auroratape.github.io/aurora-ltfs/aurora-ltfs.gpg -o /tmp/aurora-ltfs.gpg
# gpg --show-keys /tmp/aurora-ltfs.gpg
# install -D -m 0644 /tmp/aurora-ltfs.gpg /etc/apt/keyrings/aurora-ltfs.gpg
# curl -fsSL https://auroratape.github.io/aurora-ltfs/aurora-ltfs.sources -o /etc/apt/sources.list.d/aurora-ltfs.sources
# apt update
# apt install altfs
```

The entry above is the one for Ubuntu 24.04 (suite `noble`). On Ubuntu 26.04, download `aurora-ltfs.resolute.sources` instead; the other commands are the same.

## Rocky Linux and RHEL, 9 and 10

dnf shows the fingerprint when it imports the key; compare it before answering yes:

```
# curl -fsSL https://auroratape.github.io/aurora-ltfs/aurora-ltfs.repo -o /etc/yum.repos.d/aurora-ltfs.repo
# dnf install aurora-ltfs
```

The Python `xattr` module that `altfs_ordered_copy` needs is in CRB or EPEL (see [below](#the-altfs_ordered_copy-utility)).

## macOS

Through the Homebrew tap [AuroraTape/homebrew-tap](https://github.com/AuroraTape/homebrew-tap); macFUSE comes first, as a cask:

```
$ brew install --cask macfuse
$ brew install auroratape/tap/aurora-ltfs
```

Apple silicon gets a pre-built bottle (Homebrew in its default prefix, `/opt/homebrew`); Intel Macs build from source. macOS is a Tier 2 platform: the formula is built and tested on CI without mounting, and mounting goes through macFUSE's FSKit backend, set up as described [below](#macos-mounting-through-fskit).

## Container image

Release images are published to GHCR for x86_64. The image is Ubuntu 26.04
with the `.deb` packages of the release installed; the images of the 1.x
releases are Ubuntu 24.04. Images are tagged
`X.Y.Z` / `X.Y` / `X` only — there is deliberately no `latest` tag, so the
version you run never changes behind your back. Pick one explicitly: `X.Y`
follows the newest patch release of that line, `X` the newest release of
that major version (a patch release of an older line does not move it),
`X.Y.Z` never moves.

```
# docker pull ghcr.io/auroratape/aurora-ltfs:1.5
```

The image has no entrypoint; it is a toolbox containing `altfs`, `mkaltfs`,
`altfsck` and `altfsindextool`. Tape access needs the SCSI generic device
passed through, and mounting additionally needs FUSE and `SYS_ADMIN`:

```
# List drives
docker run --rm ghcr.io/auroratape/aurora-ltfs:1.5 \
  altfs -o device_list

# Format a tape
docker run --rm --device /dev/sg0 ghcr.io/auroratape/aurora-ltfs:1.5 \
  mkaltfs -d /dev/sg0

# Mount a tape (foreground; Ctrl-C unmounts)
docker run --rm -it \
  --device /dev/fuse --device /dev/sg0 \
  --cap-add SYS_ADMIN --security-opt apparmor=unconfined \
  ghcr.io/auroratape/aurora-ltfs:1.5 \
  altfs -f -o devname=/dev/sg0 /ltfs
```

To make the mounted filesystem visible on the host instead of only inside
the container, bind-mount a host directory with shared propagation and
mount onto it: add `-v /mnt/ltfs:/ltfs:rshared` (the host path must be on a
mount with shared propagation).

## Updates

Updates come with `apt upgrade` / `dnf upgrade` / `brew upgrade`. The apt and dnf repositories carry every release line, so an upgrade moves to the newest release, also to a new minor version. To stay on a line, e.g. 1.0.x:

- apt: create `/etc/apt/preferences.d/aurora-ltfs` with

  ```
  Package: altfs libaltfs0 libaltfs-dev
  Pin: version 1.0.*
  Pin-Priority: 990
  ```

  New installs and upgrades then take the newest 1.0.x; a newer version that is already installed is not downgraded.
- dnf: add `includepkgs=aurora-ltfs-1.0.* libaltfs-1.0.* libaltfs-devel-1.0.*` to `/etc/yum.repos.d/aurora-ltfs.repo`. The repository then offers 1.0.x only.
- Homebrew: the tap carries only the newest release; `brew pin aurora-ltfs` keeps the installed version.

When the signing key is renewed (announced in the release notes beforehand), fetch `aurora-ltfs.gpg` again for apt; dnf imports the renewed key by itself.

## Uninstalling

```
# apt remove altfs libaltfs0
# rm /etc/apt/sources.list.d/aurora-ltfs.sources /etc/apt/keyrings/aurora-ltfs.gpg
```

```
# dnf remove aurora-ltfs libaltfs
# rm /etc/yum.repos.d/aurora-ltfs.repo
```

```
$ brew uninstall aurora-ltfs
$ brew untap auroratape/tap
```

The `altfs` user that the deb / rpm packages create for the mount service stays.

# Quick Start

This section is for users who already have Aurora LTFS installed.

## Step 1: List tape drives

```
# altfs -o device_list
```

The output shows available tape drives. Use the "Device Name" field (e.g., `/dev/sg43`) or the serial number as the argument to altfs commands.

```
Tape Device list:
Device Name = /dev/sg43, Vender ID = IBM    , Product ID = ULTRIUM-TD5    , Serial Number = 9A700L0077, Product Name = [ULTRIUM-TD5]
Device Name = /dev/sg38, Vender ID = IBM    , Product ID = ULT3580-TD6    , Serial Number = 00013B0119, Product Name = [ULT3580-TD6]
Device Name = /dev/sg37, Vender ID = IBM    , Product ID = ULT3580-TD7    , Serial Number = 00078D00C2, Product Name = [ULT3580-TD7]
```

## Step 2: Format a tape

LTFS uses the partition feature of the tape drive, so tapes must be formatted before first use.

```
# mkaltfs -d 9A700L0077
```

You can use either the serial number or the device name (e.g., `/dev/sg43`).

## Step 3: Mount a tape

```
# altfs -o devname=9A700L0077 /altfs
```

After successful mounting, access the tape contents through the `/altfs` directory.

> **Note:** Do not access any `st` devices while altfs is mounting a tape.

## Step 4: Unmount

```
# umount /altfs
```

The unmount command triggers the altfs process to write metadata and close the tape cleanly. The actual unmount completes when the altfs process finishes.

Messages of `altfs`, `mkaltfs`, `altfsck` and `altfsindextool` go to syslog. With the deb / rpm packages and rsyslog they are written to `/var/log/altfs.log` (RFC 3339 timestamps, rotated by logrotate) instead of the system log; see [conf/README.md](conf/README.md), which also has a syslog-ng example.

On Linux the deb / rpm packages install and enable `altfs.service`, which unmounts every mounted LTFS volume this way at shutdown or reboot and waits for the indexes to be written. It does nothing while the system is running, and a package upgrade never stops it. A build from source installs it too; see [docs/developer/BUILDING.md](docs/developer/BUILDING.md) for registering it.

## Mounting as a service (Linux)

A mount started from a login shell is stopped with the login session at shutdown, with a timeout too short for the index write. For a drive that should be mounted all the time, or at boot, run the mount as a service instead: `altfs@<serial>.service` runs `altfs` as the unprivileged user `altfs`, with its own stop timeout, and waits for the drive and for a cartridge when they are not ready. `altfsctl` sets it up:

```
# altfsctl check 9A700L0077
# altfsctl add --gid tapeusers --umask 007 --enable 9A700L0077 /mnt/ltfs
# systemctl start altfs@9A700L0077.service
```

[docs/user/SERVICE.md](docs/user/SERVICE.md) walks through the setup, who can access the volume, day-to-day operation, the logs and troubleshooting.

## Browsing a tape without the tape

The directory tree of a cartridge can be mounted from an index file, with no drive and no cartridge: names, sizes, timestamps and extended attributes are there, file contents are not. Capture the index while the tape is available, either all the indexes on a partition with `altfsindextool`, or the latest one at every mount with `-o capture_index=<dir>`:

```
# altfsindextool -d 9A700L0077 --partition=1 --output-dir=/srv/catalog/9A700L0077
# altfs -o devname=9A700L0077 -o capture_index=/srv/catalog /altfs
```

Then mount the captured file:

```
# altfs -o index_file=/srv/catalog/9A700L0077.index.xml /mnt/9A700L0077
```

The mount is read-only. Reading a file fails with `ENODATA`; `ltfs.*` attributes that come from the index (`ltfs.volumeUUID`, `ltfs.indexGeneration`, `ltfs.startblock`, ...) are available, those that need the cartridge or the drive fail with `ENODATA`. The file must hold a full index; an incremental index alone does not describe the tree and is rejected. With `-o devname` as well, the tape is mounted read-only with that index and file contents can be read. See `-o index_file` in `altfs(8)`.

## macOS: mounting through FSKit

On macOS, altfs mounts through macFUSE 5 (5.4 or later, macOS 15.4 or later) and its FSKit backend, Apple's framework for file systems in user space: no kernel extension, and on Apple silicon no change to the startup security policy. Select it with `-o backend=fskit`:

```
# altfs -o devname=0 -o backend=fskit /path/to/mountpoint
```

- Enable the FSKit module once: launch `/Library/Filesystems/macfuse.fs/Contents/Resources/macfuse.app`, then turn macFUSE on under System Settings > General > Login Items & Extensions > File System Extensions. Installing or upgrading the macfuse cask alone does not register it.
- Use version 1.0.2 or later. Earlier versions silently lose data written through FSKit: a write request larger than a tape block lost its tail.
- FSKit does not check permissions, so on macOS altfs refuses itself to open, truncate or set an extended attribute on a read-only file (`chmod a-w`), for root as well. Earlier versions let such writes through on FSKit.
- Writing reaches the drive's rate (about 130 MB/s of incompressible data on LTO-5). Reading a file sequentially is slower than the drive, between 50 and 90 MB/s on LTO-5 depending on where the file is on the tape, because FSKit issues its reads concurrently and out of order and every reordering costs a tape locate.
- Intel Macs: FSKit there needs macFUSE 5.5.0 or later (5.4.0 crashes when the file system binary is unsigned), and we have not been able to bring up an FSKit volume on an Intel Mac yet.
- If the altfs process dies while mounted, unmounting that volume can hang and block Finder and anything else that lists mounts. Killing that volume's `io.macfuse.app.fsmodule.macfuse-local` process releases it.
- The macFUSE kernel extension backend, which macFUSE uses when `-o backend=fskit` is not given, is not supported any more and not tested.

Keep the Mac awake while a tape is mounted, e.g. by running the session under `caffeinate -i` on AC power. Apple's FC driver for LSI HBAs (`AppleLSIFusionMPT`) has been seen to panic when tape I/O arrives while the system is asleep.

## The `altfs_ordered_copy` utility

[`altfs_ordered_copy`](src/cmd/altfs_ordered_copy/altfs_ordered_copy) is a Python utility to copy files with LTFS order optimization. It requires Python 3 and a Python `xattr` module, either `pyxattr` or `xattr` (both work). The deb package depends on `python3-pyxattr | python3-xattr`. On RHEL-likes both providers live in repositories that are not enabled by default (`python3-pyxattr` in CRB, `python3-xattr` in EPEL), so the rpm only recommends them: enable one of those repositories, or `pip install pyxattr`.

# Building from source

See [docs/developer/BUILDING.md](docs/developer/BUILDING.md) for the build dependencies, the build on Linux, macOS, FreeBSD and NetBSD, the test suites, and building the packages.

# Documentation

[docs/README.md](docs/README.md) is the index, grouped by reader:

- User: the [command reference](docs/user/reference/README.md) (the man pages), [running a drive as a service](docs/user/SERVICE.md), [troubleshooting](docs/user/TROUBLESHOOTING.md) (including `altfsck`), [supported tape drives](docs/user/DRIVES.md), the [LTFS format versions](docs/user/FORMAT.md), configuration, checking a real drive
- Developer: [building from source](docs/developer/BUILDING.md), coding style, AI policy, message IDs, man pages
- Project: governance, [platform support](docs/project/PLATFORM_SUPPORT.md), the [release process](docs/project/RELEASE.md)

## Contributing

Please read [CONTRIBUTING.md](.github/CONTRIBUTING.md) for details on our code of conduct and the process for submitting pull requests.

## Security

Please report vulnerabilities privately, not in an issue: see [SECURITY.md](SECURITY.md).

## License

This project is licensed under the BSD License - see the [LICENSE](LICENSE) file for details.

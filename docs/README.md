# Documentation

The [README](../README.md) covers what Aurora LTFS is, the supported platforms
and drives, installing the packages and a quick start. The documents here are
grouped by reader.

## User

- [Command reference](user/reference/README.md): the man pages of
  `altfs(8)`, `mkaltfs(8)`, `altfsck(8)`, `altfsindextool(8)`, `altfsctl(8)`
  (Linux only) and `altfs_ordered_copy(1)`, also installed with the commands
- [Running a drive as a service](user/SERVICE.md) (Linux): mounting with
  `altfs@<serial>.service`, set up by `altfsctl`; access, operation, logs,
  shutdown, troubleshooting
- [Mounting a tape library](user/TAPE_LIBRARY.md): the files of a library
  mount, reading the state of cartridges and drives, moving and mounting with
  `mv`, formatting, checking and rolling back, running it as a service
- [Configuration](user/CONFIGURATION.md): `altfs.conf` and
  `altfs.conf.local`, plugins and defaults, encryption keys, the mount
  options a site usually sets, logging
  - [conf/README.md](../conf/README.md): the syslog, logrotate and systemd
    files, and a syslog-ng example
- [Troubleshooting](user/TROUBLESHOOTING.md): a volume that does not mount,
  using `altfsck` (check, deep recovery, rollback points, rolling back), a
  killed `altfs`, drive and host problems, what to send with a bug report
- [Supported tape drives](user/DRIVES.md): the drive table with the minimum
  firmware levels, what differs per vendor and what HP and Quantum drives do
  not get, the testing policy, how to report a drive
- [tests/realdrive/README.md](../tests/realdrive/README.md): checking a real
  tape drive, and what to send when reporting one
- [LTFS format versions](user/FORMAT.md): the specification versions, what
  Aurora LTFS reads and writes, incremental indexes, interoperability with
  other implementations

## Developer

- [How to build](developer/BUILDING.md): build dependencies, building on
  Linux, macOS, FreeBSD and NetBSD, running the test suites, building the
  packages
- [Writing tests](developer/TESTING.md): the suites and what belongs where,
  the shared helpers and the `mount` marker, the `file` tape backend and how
  to put a volume into a state that is hard to produce on a drive, what CI
  runs on each platform
- [Contributing](../.github/CONTRIBUTING.md): how to propose a change
- [Coding style](developer/CODING_STYLE.md)
- [AI policy](developer/AI_POLICY.md)
- [Message IDs](../messages/README): the message catalogs and how IDs are
  allocated
- [Man pages](../man/README.md): maintaining the DocBook sources
- Design documents, in `developer/design/`: how libaltfs is built and why,
  for a reader who is about to change it:
  - [Components and layers](developer/design/COMPONENTS.md): how a file
    system call reaches the tape, the volume, index and dentry structures
    and their locks, where the index is read and written, the plugins
  - [Backend interfaces](developer/design/BACKENDS.md): the four plugin
    tables (tape backend, I/O scheduler, dentry cache, key manager), how a
    plugin is loaded, what each operation must do, what the dispatch layers
    in libaltfs add around them, the existing implementations
  - [Error handling](developer/design/ERROR_HANDLING.md): the `LTFS_*` and
    `EDEV_*` code spaces and their `AEI`/`AED` message IDs, who logs what,
    retries and revalidation, the mapping to errno, the conditions that make
    a volume read-only, adding a code
  - [Path failover and revalidation](developer/design/REVALIDATION.md): what
    happens when the path to the drive is lost or the drive reports that the
    cartridge may have changed; reservations and the medium lock; what the
    user sees and what is tested

## Project

- [Governance](project/GOVERNANCE.md): roles and decisions
- [Platform support](project/PLATFORM_SUPPORT.md): the tiers, what the CI
  verifies on each platform, the Tier 1 selection policy, the support window
- [Release process](project/RELEASE.md): versioning, branches, backports,
  the release checklist, the package repositories and the Homebrew tap,
  branch protection
- [Security policy](../SECURITY.md): the versions that receive security
  fixes, how to report a vulnerability privately, what counts as one
- [Code of conduct](../CODE_OF_CONDUCT.md), and how to report an incident

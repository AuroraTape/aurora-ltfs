# AGENTS.md

This file provides guidance to AI agents when working with code in this repository.

## Project Overview

Aurora LTFS is a filesystem implementation that allows mounting LTFS-formatted tapes as regular filesystems using FUSE (Filesystem in Userspace).

This project is based on the reference implementation of the LTFS format specifications from SNIA, targeting the [LTFS Format Specification 2.5.1](https://www.snia.org/sites/default/files/technical-work/ltfs/release/SNIA-LTFS-Format-2-5-1-Standard.pdf).

See [AI_POLICY.md](docs/developer/AI_POLICY.md) for the project's AI usage policy.

## AI Agent Files

| File | Tracked | Purpose |
|:-----|:-------:|:--------|
| `AGENTS.md` | Yes | Common instructions for all AI agents (project structure, build, rules) |
| `CLAUDE.md` | Yes | Claude Code specific configuration (references `AGENTS.md`) |
| `.agents/skills/` | Yes | Skills shared by all AI agents: step-by-step procedures for project tasks, with their helper scripts (Codex reads this directory; for Claude Code, link `.claude/skills/<name>` to `.agents/skills/<name>`) |
| `.claude/`, `.codex/` | No | Tool-local settings and hooks of Claude Code and Codex |
| `.agent-memory.md` | No | Agent's working memory within this repository, persists across sessions |
| `PROMPT.md` | No | User-written instructions, context, and task descriptions for AI agents |

`.agent-memory.md` and `PROMPT.md` are listed in `.gitignore` and must not be committed.

## Build Commands

### Linux Build Configuration
```bash
./autogen.sh
./configure --prefix=</path_to_install>
```

### Linux Build
```bash
make
make install
# May need: sudo ldconfig -v
```

### macOS Build Configuration
```bash
# Setup environment first (see docs/developer/BUILDING.md):
export PKG_CONFIG_PATH="$(brew --prefix icu4c)/lib/pkgconfig:$(brew --prefix libxml2)/lib/pkgconfig:/usr/local/lib/pkgconfig"
export PATH="$(brew --prefix icu4c)/bin:$(brew --prefix libxml2)/bin:$PATH"

./autogen.sh
LDFLAGS="-framework CoreFoundation -framework IOKit" ./configure --prefix=</path_to_install>
```

### macOS Build
```bash
make
make install
```

### Clean Build
```bash
make clean
```

### Clean up everything
```bash
make clean
make distclean
```

## Core Architecture

### Main Components

1. **libaltfs** (`src/libltfs/`) - Core LTFS library
   - `ltfs.c/h` - Main LTFS data structures and operations
   - `ltfs_fsops.c` - Filesystem operations implementation
   - `tape.c/h` - Tape drive abstraction layer
   - `index_criteria.c` - Index management logic
   - `xml_reader.c/xml_writer.c` - XML index parsing/generation

2. **Tape Drivers** (`src/tape_drivers/`)
   - Platform-specific tape drive implementations
   - `linux/sg/` - Linux SCSI generic driver
   - `osx/iokit/` - macOS IOKit driver
   - `freebsd/cam/` - FreeBSD CAM driver
   - `netbsd/scsipi-ibmtape/` - NetBSD scsipi driver
   - `generic/file/` - Debug purpose tape emulation on a directory (for creating situations hard to recreate)
   - `generic/itdtimg/` - Read-only access to an image taken by IBM Tape Diagnostic Tool

3. **I/O Schedulers** (`src/iosched/`)
   - `fcfs.c` - First-come-first-served scheduler (This is sample of I/O scheduler. Not used at all.)
   - `unified.c` - Unified I/O scheduler with optimization (This I/O scheduler can create 512KB block from chunked requests from FUSE layer)

4. **Key Management** (`src/kmi/`)
   - `simple.c` - Simple key management interface, receive keys from options
   - `flatfile.c` - Flat file-based key storage, receive keys specified unencrypted file

5. **Commands** (`src/cmd/`)
   - `altfs/` - FUSE filesystem daemon (entry point and FUSE-LTFS bridge)
   - `mkaltfs/` - Format tapes for LTFS like `mkfs`
   - `altfsck/` - Check and repair LTFS volumes like `fsck`
   - `altfsindextool/` - Manipulate LTFS indexes outside of LTFS filesystem implementation
   - `altfs_ordered_copy/` - Python script for optimized file copying
   - `altfsctl/` - Python script setting up LTFS mounts as system services (`altfs@<serial>.service`, Linux)

6. **ltfs internal filesystem operations** (`src/libltfs/ltfs_fsops.c/h`)
   - This is the ltfs own filesystem operations implementation

### Key Design Patterns

- **Plugin Architecture**: Tape drivers, I/O schedulers, and key management are implemented as plugins loaded at runtime and called indirectly by pointer
- **FUSE Integration**: Uses FUSE (Filesystem in Userspace) for filesystem operations
- **XML Indexes**: Filesystem metadata stored as XML on tape (following LTFS format spec)
- **Dual Partition**: Uses tape partition feature - index on Index Partition, data on Data Partition

### Important Files to Understand

- `src/libltfs/ltfs_internal.c`  - This is low level function called from ltfs.c
- `src/libltfs/ltfs_fsops_raw.c` - This is low level function to handle LTFS format called sequence is FUSE->FUSE-LTFS bridge->ltfs internal filesystem operations->I/O scheduler->low level function to handle LTFS format

# Tech Stack
- Language: C99 with gcc

# Project Structure
- `contrib`:               Contribution code that is not a part of the project but is valuable for this project
- `conf`:                  System configuration files (rsyslog, syslog-ng, systemd)
- `docs`:                  Documentation by reader: `docs/user` (command reference, service, configuration, troubleshooting, drives, format), `docs/developer` (building, coding style, AI policy), `docs/project` (governance, release process); index in `docs/README.md`
- `examples`:              Example and sample configuration files
- `init.d`:                Service script for init
- `man`:                   man pages for the commands provided by the project
- `man/sgml`:              Original documents for man pages written by docbook 4.1 format
- `messages`:              Message files used in the code tree
- `src/libltfs`:           Source files for libaltfs, the library that handles logical layer of the LTFS format
- `src/iosched`:           I/O scheduler plugins for libaltfs. The libaltfs makes indirect calls to an ioschead plugin loaded when a command is launched for creating 512KB block for tape R/W
- `src/tape_drivers`:      Tape drive handling plugins for libaltfs. The libaltfs makes indirect calls to an tape drive plugin loaded when a command is launched for issuing SCSI commands to different type of tape drives
- `src/kmi`:               Encryption key management plugins for libaltfs
- `src/cmd/altfs`:         FUSE filesystem daemon (entry point and FUSE-LTFS bridge)
- `src/cmd/mkaltfs`:       Formatting tool for the LTFS like `mkfs`
- `src/cmd/altfsck`:       Recovery tool for the LTFS like `fsck`
- `src/cmd/altfsindextool`: Tools for capturing indexes on the tape
- `src/cmd/altfs_ordered_copy`: Python script for optimized file copying
- `src/cmd/altfsctl`:      Service setup script (`altfs@<serial>.service`, Linux)

## Common Development Tasks

### Running LTFS Commands

```bash
# List available tape drives
altfs -o device_list

# Format a tape
mkaltfs -d <device_name>

# Mount a tape
altfs -o devname=<device_name> <mount_point>

# Unmount
umount <mount_point>

# Check/repair LTFS volume
altfsck -d <device_name>
```

### Debugging

- Use `--enable-debug` configure option for debug builds
- Set the log level with `-o verbose=<level>` (0 errors, 1 warnings, 2 informational, 3 to 6 debug; `<syslog level> * 100 + <stderr level>` sets the two); `mkaltfs`, `altfsck` and `altfsindextool` take `--verbose=<level>`
- Check syslog for LTFS messages

## Platform-Specific Notes

- **Linux**: Uses sg (SCSI generic) driver
- **macOS**: Uses IOKit driver
- **FreeBSD**: Uses CAM driver (`freebsd/cam`)
- **NetBSD**: Uses scsipi driver (`netbsd/scsipi-ibmtape`)

## Message System

### Message Structure
- Messages defined in `messages/` directory
- Message ID format: `A` + 2-letter component code + 4-digit number + severity letter (`E`rror, `W`arning, `I`nfo; debug levels `D`=3, `C`=4, `B`=5, `A`=6)
  - Example: `AFS0001I`, `ALC0002E`, `AED0098E`, `ATF0100C`
  - The full format description and the component-code table are in `messages/README`
- Number part of message must be unique within its prefix
  - It means AFS0001W must not be used if AFS0001I is used (AFS0001 and ACK0001 can coexist)
- Number part of message must not be reused once used
  - It means AFS0001[EWIDCBA] must not be used if AFS0001[EWIDCBA] is already commented out
- Message ID must be commented out when it is not required anymore
- Each component has its own message file
- Consistency between source and catalogs is checked by `validate_error_messages.py` (repository root)

### Message ID Rules

**Uniqueness:**
- Number part of message must be unique across all severities within its prefix
  - Example: If `AFS0001I` is used, `AFS0001E`, `AFS0001W`, and any debug letter (`AFS0001D`, `AFS0001C`, `AFS0001B`, `AFS0001A`) cannot be used

**Once Released (in any release/tag):**
- Message IDs must NEVER be reused after a release
- Message number must NEVER be reused, even with different severity
  - Example: If `AFS0123I` existed in a release, you cannot later add `AFS0123E`
- Exception: a debug message may move between `D`, `C`, `B` and `A` under the same number (a noisy message demoted to a deeper level). The number stays with the same message; the severity of E, W and I messages never changes, and the debug group as a whole is fixed
- Obsolete messages must be commented out (not deleted) to reserve the ID
  - When commenting out, add `unused` prefix before the message ID
  - Example: `//unused AFS0123I:string { "Old message" }`

**Release Branches:**
- Messages added on a release branch use letter-bearing shapes of the 4-character field (e.g. `AFSA001E` for 1.0.x, `AFSAA01E` for 1.1.x, `AFSBA01E` for 2.1.x) so parallel lines draw from disjoint pools and cannot collide — see `messages/README` ("Release-branch ID shapes") for the full rules
- New `AEI`/`AED` error constants are added on HEAD only; release branches backport them

**During Development (before release):**
- Message numbers should be kept consecutive without gaps
- If a message is removed before release, renumber subsequent messages to fill the gap
- This keeps message IDs compact and organized
- Exception: `AEI`/`AED` numbers are derived from the `LTFS_*`/`EDEV_*` constants in `src/libltfs/ltfs_error.h` (see `messages/README`), not allocated consecutively

### Workflow
1. Add new messages using the next available consecutive number (`python3 .agents/skills/add-message/next_id.py <PREFIX>` prints it, counting retired IDs; the full procedure is in `.agents/skills/add-message/SKILL.md`)
2. Run `make -C messages` to regenerate the message bundles (it runs `make_message_src.sh` with the right environment; do not run the script by hand)
3. Before committing, ensure no duplicate message numbers exist

# Do Not Section
- Do not commit directly to the release branches
- Do not provide any changes which cannot be compiled
- Do not use duplicated message number under the `messages` directory
- Do not reuse any message number which is commented out under the `messages` directory
- Do not change the severity letter of a released E, W or I message; a debug message may only move between `D`, `C`, `B` and `A` under the same number

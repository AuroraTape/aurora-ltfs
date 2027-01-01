#!/bin/bash
#
# Check of a tape library mount on a library with its drives: the medium
# changer through its plugin and the drives through theirs. Run as root (the
# sg command filter needs CAP_SYS_RAWIO). See README.md in this directory.
#
#   sudo ./library-check.sh --changer <serial> --drive <serial> --tape <BARCODE> \
#        --erase-tapes [--tape2 <BARCODE>] [--prefix DIR] [--mnt DIR]
#
#   --changer SERIAL  medium changer: its serial number or /dev/sgN
#   --drive SERIAL    a drive of that library, empty now
#   --tape BARCODE    a scratch cartridge in a storage slot. IT IS FORMATTED
#   --tape2 BARCODE   a second cartridge in a storage slot, for the exchange.
#                     It is moved and not written
#   --erase-tapes     required: says that --tape may be formatted
#   --prefix DIR      test the build installed in DIR (default: the installed
#                     commands found in PATH)
#   --mnt DIR         mount point (default: /mnt/altfs-lib, must be empty)
#
# The state of the library mount (records of cartridges and drives) goes to a
# directory of this run, not to /var/lib/altfs.
#
#   A  mount the library             -> the tree is there, the drive is used,
#                                       the cartridges are listed
#   B  move the cartridge to the drive
#   C  format it
#   D  mount the volume, write 64 MiB
#   E  unmount with a file open      -> refused (LTFS_VOLUME_BUSY);
#      unmount-force                 -> goes through, the open file fails
#   F  mount again                   -> the data is the same
#   G  unmount; exchange with --tape2 (skipped without it); the first
#      cartridge is back in storage and the second is in the drive
#   H  return the cartridge to storage
#   I  unmount the library           -> altfs ends, the drive is empty
#
# Works on a real library, on mhVTL (tests/mhvtl) and, in its dry-run mode, on
# the file backends.

set -u
export LANG=C.UTF-8
CHANGER="" ; DRIVE="" ; TAPE="" ; TAPE2="" ; PREFIX="" ; MNT="/mnt/altfs-lib" ; ERASE=0
while [ $# -gt 0 ]; do
	case "$1" in
		--changer) CHANGER="$2"; shift 2 ;;
		--drive)   DRIVE="$2"; shift 2 ;;
		--tape)    TAPE="$2"; shift 2 ;;
		--tape2)   TAPE2="$2"; shift 2 ;;
		--prefix)  PREFIX="$2"; shift 2 ;;
		--mnt)     MNT="$2"; shift 2 ;;
		--erase-tapes) ERASE=1; shift ;;
		-h|--help) sed -n '2,37p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
		*) echo "unknown option: $1" >&2; exit 2 ;;
	esac
done
if [ -n "$PREFIX" ]; then
	export PATH="$PREFIX/bin:$PATH" LD_LIBRARY_PATH="$PREFIX/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
fi
ALTFS="$(command -v altfs)"
# Dry-run hooks for testing this script with the file backends (the scenario
# tests use them; not needed on a library): LC_DRYRUN=1 skips the root
# check, LC_EXTRA_OPTS adds altfs options, LC_WAIT replaces the 1800 s that
# one action may take.
[ "$(id -u)" -eq 0 ] || [ "${LC_DRYRUN:-0}" = 1 ] || { echo "run as root" >&2; exit 2; }
[ -n "$CHANGER" ] || { echo "--changer <serial> is required" >&2; exit 2; }
[ -n "$DRIVE" ] || { echo "--drive <serial> is required" >&2; exit 2; }
[ -n "$TAPE" ] || { echo "--tape <BARCODE> is required" >&2; exit 2; }
[ "$ERASE" = 1 ] || { echo "--erase-tapes is required: $TAPE is formatted" >&2; exit 2; }
[ -n "$ALTFS" ] && [ -x "$ALTFS" ] || { echo "altfs not found (use --prefix)" >&2; exit 2; }
command -v python3 >/dev/null || { echo "python3 not found" >&2; exit 2; }
mkdir -p "$MNT"
if mountpoint -q "$MNT" || [ -n "$(ls -A "$MNT")" ]; then
	echo "$MNT is mounted or not empty" >&2; exit 2
fi

WORK="$(mktemp -d /var/tmp/library-check.XXXXXX)"
WAIT="${LC_WAIT:-1800}"
LTFS_VOLUME_BUSY=6016
PASS=0; FAIL=0
D="$MNT/drives/$DRIVE"
say()  { echo "$*" | tee -a "$WORK/report.txt"; }
pass() { PASS=$((PASS+1)); say "  PASS  $*"; }
fail() { FAIL=$((FAIL+1)); say "  FAIL  $*"; }
info() { say "  ....  $*"; }
check() {  # check DESCRIPTION COMMAND...
	local what="$1"; shift
	if "$@"; then pass "$what"; else fail "$what"; fi
}
unmount_library() {
	fusermount3 -u "$MNT" 2>/dev/null || fusermount -u "$MNT" 2>/dev/null \
		|| fusermount3 -u -z "$MNT" 2>/dev/null || fusermount -u -z "$MNT" 2>/dev/null
}
altfs_pids() { pgrep -f "tapelib_data_dir=$WORK/tapelib " || true; }
cleanup() {
	exec 9>&- 2>/dev/null
	if mountpoint -q "$MNT" 2>/dev/null || ! ls "$MNT" >/dev/null 2>&1; then
		unmount_library
	fi
	echo; echo "logs: $WORK"
}
trap cleanup EXIT

# one member of the JSON text of a cartridge or a drive: field FILE a.b.c
field() {
	python3 - "$1" "$2" <<'EOF' 2>/dev/null
import json, sys
value = json.load(open(sys.argv[1]))
for key in sys.argv[2].split("."):
    value = value[key]
print("null" if value is None else value)
EOF
}
# wait until the action on the cartridge has ended; says how it went
done_action() {  # done_action BARCODE
	local tape="$MNT/tapes/$1" i
	for ((i = 0; i < WAIT * 5; i++)); do
		[ "$(field "$tape" altfs.action)" = "null" ] && break
		sleep 0.2
	done
	info "$1: last_action=$(field "$tape" altfs.last_action) last_result=$(field "$tape" altfs.last_result)" \
		 "volume=$(field "$tape" altfs.volume) where=$(field "$tape" changer.where)"
	[ "$(field "$tape" altfs.action)" = "null" ]
}
result_is() {  # result_is BARCODE ACTION RESULT
	[ "$(field "$MNT/tapes/$1" altfs.last_action)" = "$2" ] && [ "$(field "$MNT/tapes/$1" altfs.last_result)" = "$3" ]
}
where_is() { [ "$(field "$MNT/tapes/$1" changer.where)" = "$2" ]; }

say "library-check: changer $CHANGER, drive $DRIVE, cartridge $TAPE${TAPE2:+, second cartridge $TAPE2}"
say "altfs: $ALTFS"

say "A  mount the library"
# shellcheck disable=SC2086
"$ALTFS" -o devname="$CHANGER" -o tapelib_data_dir="$WORK/tapelib" -o drives="$DRIVE" \
	${LC_EXTRA_OPTS:-} "$MNT" > "$WORK/mount.log" 2>&1
check "altfs mounts the library (exit 0)" [ $? -eq 0 ]
check "the mount point is mounted" mountpoint -q "$MNT"
if ! mountpoint -q "$MNT"; then
	tail -20 "$WORK/mount.log"
	say "Summary: $PASS passed, $((FAIL)) failed"; exit 1
fi
check "the tree has drives, tapes and tape-library" [ -d "$MNT/drives" -a -d "$MNT/tapes" -a -d "$MNT/tape-library" ]
check "the drive $DRIVE is used by the mount" [ -d "$D" ]
check "the cartridge $TAPE is listed" [ -e "$MNT/tapes/$TAPE" ]
check "the cartridge $TAPE is in storage" where_is "$TAPE" storage
check "the library says it is ready" [ "$(field "$MNT/tape-library/status" changer.ready)" = "True" ]
if [ -n "$TAPE2" ]; then
	check "the cartridge $TAPE2 is listed" [ -e "$MNT/tapes/$TAPE2" ]
	check "the cartridge $TAPE2 is in storage" where_is "$TAPE2" storage
fi
if [ ! -d "$D" ] || [ ! -e "$MNT/tapes/$TAPE" ]; then
	say "Summary: $PASS passed, $FAIL failed"; exit 1
fi

say "B  move the cartridge to the drive"
check "the move is accepted" mv "$MNT/tapes/$TAPE" "$D/"
done_action "$TAPE"
check "the move ended with 0" result_is "$TAPE" move 0
check "the cartridge is in the drive" where_is "$TAPE" drive

say "C  format"
check "the format is accepted" sh -c "echo '{\"tape\":\"$TAPE\",\"force\":true}' > '$D/format'"
done_action "$TAPE"
check "the format ended with 0" result_is "$TAPE" format 0

say "D  mount the volume and write"
check "the mount is accepted" mv "$D/$TAPE" "$D/mount"
done_action "$TAPE"
check "the mount ended with 0" result_is "$TAPE" mount 0
check "the volume is mounted on $MNT/$TAPE" mountpoint -q "$MNT/$TAPE"
check "64 MiB are written" dd if=/dev/urandom of="$MNT/$TAPE/data" bs=1M count=64 status=none
SUM="$(sha256sum "$MNT/$TAPE/data" 2>/dev/null | cut -d' ' -f1)"

say "E  unmount with a file open"
exec 9>"$MNT/$TAPE/open"
echo "written before the unmount" >&9
check "the unmount is accepted" mv "$D/$TAPE" "$D/unmount"
done_action "$TAPE"
check "the unmount is refused for the open file (LTFS_VOLUME_BUSY)" result_is "$TAPE" unmount "$LTFS_VOLUME_BUSY"
check "the volume is still mounted" mountpoint -q "$MNT/$TAPE"
check "the forced unmount is accepted" mv "$D/$TAPE" "$D/unmount-force"
done_action "$TAPE"
check "the forced unmount ended with 0" result_is "$TAPE" unmount 0
check "the volume is gone from the tree" [ ! -e "$MNT/$TAPE" ]
check "the cartridge stays in the drive" where_is "$TAPE" drive
if echo "after" >&9 2>/dev/null; then fail "a write to the file that was open fails"; else pass "a write to the file that was open fails"; fi
exec 9>&- 2>/dev/null

say "F  mount again"
check "the mount is accepted" mv "$D/$TAPE" "$D/mount"
done_action "$TAPE"
check "the mount ended with 0" result_is "$TAPE" mount 0
check "the 64 MiB are the same" [ -n "$SUM" -a "$(sha256sum "$MNT/$TAPE/data" 2>/dev/null | cut -d' ' -f1)" = "$SUM" ]
check "what the open file had written is there" grep -q "written before the unmount" "$MNT/$TAPE/open"

say "G  unmount and exchange"
check "the unmount is accepted" mv "$D/$TAPE" "$D/unmount"
done_action "$TAPE"
check "the unmount ended with 0" result_is "$TAPE" unmount 0
LAST="$TAPE"
if [ -n "$TAPE2" ]; then
	check "the exchange is accepted" mv "$D/$TAPE" "$D/$TAPE2"
	done_action "$TAPE2"
	check "the exchange ended with 0" result_is "$TAPE2" exchange 0
	check "$TAPE is back in storage" where_is "$TAPE" storage
	check "$TAPE2 is in the drive" where_is "$TAPE2" drive
	LAST="$TAPE2"
else
	info "no --tape2: the exchange is skipped"
fi

say "H  return to storage"
check "the return is accepted" mv "$D/$LAST" "$MNT/tapes/"
done_action "$LAST"
check "the return ended with 0" result_is "$LAST" return 0
check "$LAST is in storage" where_is "$LAST" storage
check "the drive is empty" [ "$(field "$D/status" changer.full)" = "False" ]

say "I  unmount the library"
check "the library is unmounted" unmount_library
for ((i = 0; i < 300; i++)); do [ -z "$(altfs_pids)" ] && break; sleep 0.2; done
check "no altfs process of this mount is left" [ -z "$(altfs_pids)" ]
check "the mount point is empty" [ -z "$(ls -A "$MNT" 2>/dev/null)" ]

say "Summary: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]

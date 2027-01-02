#!/bin/bash
#
# Build and start mhVTL (a virtual tape library for Linux, as a kernel module
# and daemons) on this host, with the change that the sg tape backend needs.
# For a throwaway host: a virtual machine (vm.sh in this directory) or a CI
# runner. It installs packages and loads a kernel module. See README.md.
#
#   sudo ./install-mhvtl.sh [--src DIR]
#
#   --src DIR   where the source of mhVTL goes (default: /usr/local/src/mhvtl)
#
# Debian and Ubuntu. The commit of mhVTL is fixed below. It is of a fork: mhVTL
# with one commit on top, which answers PERSISTENT RESERVE IN, READ FULL
# STATUS. The sg tape backend asks for it when it opens a drive, and mhVTL
# answers the service actions 0 to 2 only.

set -eu
export LANG=C.UTF-8
MHVTL_REPO="https://github.com/piste-jp/mhvtl.git"
MHVTL_COMMIT="206e9b5fac8dbc749994cb00a915c0a31f0024ed"  # branch aurora/read-full-status
SRC="/usr/local/src/mhvtl"
while [ $# -gt 0 ]; do
	case "$1" in
		--src) SRC="$2"; shift 2 ;;
		-h|--help) sed -n '2,15p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
		*) echo "unknown option: $1" >&2; exit 2 ;;
	esac
done
[ "$(id -u)" -eq 0 ] || { echo "run as root" >&2; exit 2; }
command -v apt-get >/dev/null || { echo "apt-get not found: Debian or Ubuntu only" >&2; exit 2; }

echo "== packages"
export DEBIAN_FRONTEND=noninteractive NEEDRESTART_SUSPEND=1
apt-get update -qq
apt-get install -y -qq \
	build-essential "linux-headers-$(uname -r)" pkg-config git ca-certificates \
	zlib1g-dev liblzo2-dev liblz4-dev libzstd-dev libisal-dev libudev-dev libsystemd-dev \
	lsscsi sg3-utils mtx >/dev/null

echo "== source ($MHVTL_COMMIT)"
if [ ! -d "$SRC/.git" ]; then
	mkdir -p "$SRC"
	git -C "$SRC" init -q
	git -C "$SRC" remote add origin "$MHVTL_REPO"
fi
git -C "$SRC" fetch -q --depth 1 origin "$MHVTL_COMMIT"
git -C "$SRC" checkout -q -f FETCH_HEAD

echo "== build"
systemctl stop mhvtl.target 2>/dev/null || true
make -C "$SRC" -j"$(nproc)" >"$SRC/build-user.log" 2>&1 || { tail -20 "$SRC/build-user.log"; exit 1; }
make -C "$SRC/kernel" -j"$(nproc)" >"$SRC/build-kernel.log" 2>&1 || { tail -20 "$SRC/build-kernel.log"; exit 1; }
make -C "$SRC" install >"$SRC/install-user.log" 2>&1 || { tail -20 "$SRC/install-user.log"; exit 1; }
make -C "$SRC/kernel" install >"$SRC/install-kernel.log" 2>&1 || { tail -20 "$SRC/install-kernel.log"; exit 1; }

# The configuration that mhVTL installs has two libraries. The check uses the
# first one, so the second one and its drives are taken out: fewer devices to
# start and to wait for. A record of the file ends at a blank line.
CONF=/etc/mhvtl/device.conf
FIRST="$(awk '/^Library:/{print $2; exit}' "$CONF")"
[ -n "$FIRST" ] || { echo "mhVTL: no library in $CONF" >&2; exit 1; }
awk -v RS= -v ORS='\n\n' -v id="$FIRST" '
	/^Library:/ { if ($2 == id) print; next }
	/^Drive:/   { if ($0 ~ "\n Library ID: " id " ") print; next }
	{ print }' "$CONF" >"$CONF.new"
mv "$CONF.new" "$CONF"
for f in /etc/mhvtl/library_contents.*; do
	[ "$f" = "/etc/mhvtl/library_contents.$FIRST" ] || rm -f "$f"
done

echo "== start"
systemctl daemon-reload
systemctl start mhvtl.target
# The devices are there when each has its sg node and answers an INQUIRY of
# its serial number: the daemons take a moment after the unit has started.
# mhVTL adds its devices one by one, so a list without a gap is not the whole
# list yet. The configuration says how many devices there will be.
ready() {
	local want nodes node
	want="$(grep -c '^\(Library\|Drive\):' "$CONF")"
	[ "$want" -ge 2 ] || return 1
	nodes="$(lsscsi -g | awk '/ mediumx | tape /{print $NF}')"
	[ "$(echo "$nodes" | grep -c '^/dev/sg')" -eq "$want" ] || return 1
	for node in $nodes; do
		[ -c "$node" ] || return 1
		sg_inq --page=0x80 "$node" >/dev/null 2>&1 || return 1
	done
}
for _ in $(seq 1 120); do
	udevadm settle 2>/dev/null || true
	ready && break
	sleep 1
done
lsscsi -g | grep ' mediumx \| tape ' || true
ready || { echo "mhVTL: a device is missing or does not answer" >&2; exit 1; }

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

echo "== start"
systemctl daemon-reload
systemctl start mhvtl.target
for _ in $(seq 1 60); do
	[ "$(lsscsi | grep -c 'mediumx')" -ge 1 ] && [ "$(lsscsi | grep -c ' tape ')" -ge 1 ] && break
	sleep 1
done
lsscsi -g | grep 'mediumx\| tape ' || { echo "mhVTL shows no device" >&2; exit 1; }

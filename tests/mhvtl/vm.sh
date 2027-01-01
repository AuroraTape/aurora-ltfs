#!/bin/bash
#
# A virtual machine of this host with mhVTL in it, to check a tape library
# mount on the sg changer and the sg tape backend without a library. No root
# on this host: QEMU with KVM, as the user. See README.md.
#
#   ./vm.sh up        make the machine if needed (downloads an Ubuntu cloud
#                     image, about 600 MB) and start it
#   ./vm.sh check     in the machine: install mhVTL if needed, build this
#                     source tree and run tests/realdrive/library-check.sh
#   ./vm.sh ssh [COMMAND...]   a shell, or one command, in the machine
#   ./vm.sh down      stop the machine (its disk is kept)
#   ./vm.sh destroy   stop it and delete its files
#
# Environment:
#   MHVTL_VM_DIR   files of the machine
#                  (default: ${XDG_CACHE_HOME:-$HOME/.cache}/aurora-ltfs/mhvtl-vm)
#   MHVTL_VM_PORT  port of this host for its ssh (default: 2322)
#   MHVTL_VM_MEM   memory (default: 4G)
#   MHVTL_VM_CPUS  processors (default: 4)
#
# The source tree is shared with the machine read-only. "check" copies the
# files that git knows or does not ignore, so a change that is not committed
# is checked too.

set -eu
export LANG=C.UTF-8
HERE="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"
DIR="${MHVTL_VM_DIR:-${XDG_CACHE_HOME:-$HOME/.cache}/aurora-ltfs/mhvtl-vm}"
PORT="${MHVTL_VM_PORT:-2322}"
MEM="${MHVTL_VM_MEM:-4G}"
CPUS="${MHVTL_VM_CPUS:-4}"
IMAGE_URL="https://cloud-images.ubuntu.com/noble/current/noble-server-cloudimg-amd64.img"
# The library and the cartridges of the configuration that mhVTL installs
CHANGER="XYZZY_A" ; DRIVE="00XYZZY_A1" ; TAPE="E01001L8" ; TAPE2="E01002L8"

ssh_vm() {
	ssh -i "$DIR/id_vm" -p "$PORT" -o StrictHostKeyChecking=no -o UserKnownHostsFile="$DIR/known_hosts" \
		-o ConnectTimeout=5 -o LogLevel=ERROR tester@127.0.0.1 "$@"
}
running() { [ -f "$DIR/qemu.pid" ] && kill -0 "$(cat "$DIR/qemu.pid")" 2>/dev/null; }

up() {
	local tool
	for tool in qemu-system-x86_64 qemu-img xorriso ssh-keygen curl; do
		command -v "$tool" >/dev/null || { echo "$tool not found" >&2; exit 2; }
	done
	[ -w /dev/kvm ] || { echo "/dev/kvm is not writable for this user" >&2; exit 2; }
	if running; then echo "the machine runs already"; return; fi
	mkdir -p "$DIR"
	[ -s "$DIR/base.img" ] || { echo "== image"; curl -fsSL -o "$DIR/base.img.part" "$IMAGE_URL"; mv "$DIR/base.img.part" "$DIR/base.img"; }
	[ -f "$DIR/id_vm" ] || ssh-keygen -q -t ed25519 -N '' -f "$DIR/id_vm" -C mhvtl-vm
	if [ ! -f "$DIR/disk.qcow2" ]; then
		qemu-img create -q -f qcow2 -b "$DIR/base.img" -F qcow2 "$DIR/disk.qcow2" 20G
		mkdir -p "$DIR/seed"
		cat > "$DIR/seed/user-data" <<SEED
#cloud-config
users:
  - name: tester
    sudo: ALL=(ALL) NOPASSWD:ALL
    shell: /bin/bash
    ssh_authorized_keys:
      - $(cat "$DIR/id_vm.pub")
SEED
		printf 'instance-id: mhvtl-vm-1\nlocal-hostname: mhvtl-vm\n' > "$DIR/seed/meta-data"
		xorriso -as mkisofs -quiet -o "$DIR/seed.iso" -V cidata -J -r "$DIR/seed/user-data" "$DIR/seed/meta-data"
	fi
	echo "== start"
	qemu-system-x86_64 -enable-kvm -cpu host -smp "$CPUS" -m "$MEM" -display none \
		-serial "file:$DIR/console.log" \
		-drive "file=$DIR/disk.qcow2,if=virtio" \
		-drive "file=$DIR/seed.iso,if=virtio,format=raw,readonly=on" \
		-netdev "user,id=n0,hostfwd=tcp:127.0.0.1:$PORT-:22" -device virtio-net-pci,netdev=n0 \
		-virtfs "local,path=$REPO,mount_tag=repo,security_model=none,readonly=on" \
		-pidfile "$DIR/qemu.pid" -daemonize
	for _ in $(seq 1 60); do ssh_vm true 2>/dev/null && break; sleep 5; done
	ssh_vm 'cloud-init status --wait >/dev/null; uname -r'
}

check() {
	running || up
	ssh_vm 'bash -s' -- "$CHANGER" "$DRIVE" "$TAPE" "$TAPE2" <<'REMOTE'
set -eu
# The locale of this host comes with ssh, and the machine may not have it
export LC_ALL=C.UTF-8
mountpoint -q /repo || { sudo mkdir -p /repo; sudo mount -t 9p -o trans=virtio,ro,version=9p2000.L repo /repo; }
git config --global --get-all safe.directory | grep -qx /repo || git config --global --add safe.directory /repo
echo "== source"
rm -rf "$HOME/aurora"; mkdir -p "$HOME/aurora"
(cd /repo && git ls-files -co --exclude-standard -z | tar --null -T - -cf - 2>/dev/null) | tar -C "$HOME/aurora" -xf -
lsscsi 2>/dev/null | grep -q mediumx || sudo "$HOME/aurora/tests/mhvtl/install-mhvtl.sh"
echo "== build"
sudo DEBIAN_FRONTEND=noninteractive NEEDRESTART_SUSPEND=1 apt-get install -y -qq autoconf automake libtool make gcc pkg-config \
	libfuse-dev fuse3 libxml2-dev libicu-dev uuid-dev icu-devtools python3 >/dev/null
cd "$HOME/aurora"
./autogen.sh >"$HOME/autogen.log" 2>&1
./configure --prefix="$HOME/inst" >"$HOME/configure.log" 2>&1 || { tail -20 "$HOME/configure.log"; exit 1; }
make -j"$(nproc)" >"$HOME/make.log" 2>&1 || { grep -n ' error' "$HOME/make.log" | head; exit 1; }
make install >"$HOME/install.log" 2>&1
echo "== check"
sudo "$HOME/aurora/tests/realdrive/library-check.sh" --prefix "$HOME/inst" \
	--changer "$1" --drive "$2" --tape "$3" --tape2 "$4" --erase-tapes
REMOTE
}

down() {
	if running; then
		ssh_vm 'sudo poweroff' 2>/dev/null || true
		for _ in $(seq 1 30); do running || break; sleep 1; done
		running && kill "$(cat "$DIR/qemu.pid")"
	fi
	rm -f "$DIR/qemu.pid"
}

case "${1:-}" in
	up) up ;;
	check) check ;;
	ssh) shift; running || { echo "the machine does not run: ./vm.sh up" >&2; exit 2; }; ssh_vm "$@" ;;
	down) down ;;
	destroy) down; rm -rf "$DIR" ;;
	*) sed -n '2,24p' "$0" | sed 's/^# \{0,1\}//'; exit 2 ;;
esac

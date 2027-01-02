# Library check on mhVTL

[mhVTL](https://github.com/markh794/mhvtl) is a virtual tape library for
Linux. Its kernel module shows a medium changer and tape drives as SCSI
devices, so Aurora LTFS reaches them through the `sg` changer plugin and the
`sg` tape backend, the same code that a real library is driven with.

The scripts here run the check of a tape library mount
([tests/realdrive/library-check.sh](../realdrive/README.md)) on mhVTL. CI
runs them in a job of its own (`Library check on mhVTL` in `scenario.yml`),
and they can be run by hand. The test runners do not run them.

What this tells and what it does not:

- It tells that the basic flow works through the `sg` plugins: open the
  changer, read the inventory, move, load, format, mount, read and write,
  unmount, exchange and return.
- mhVTL is an emulator. A pass here does not replace a check on a real
  library.
- mhVTL does not take EXCHANGE MEDIUM, so an exchange is done with two moves.

## On this host, in a virtual machine

`vm.sh` runs a virtual machine with QEMU and KVM as the user, without root on
this host. It needs `qemu-system-x86_64`, `qemu-img`, `xorriso`, `ssh-keygen`,
`curl` and a `/dev/kvm` that the user can write.

```bash
./vm.sh up        # downloads an Ubuntu 24.04 cloud image (about 600 MB) the first time
./vm.sh check     # installs mhVTL, builds this source tree, runs the check
./vm.sh down
```

`check` copies the files of the source tree that git knows or does not
ignore, so a change that is not committed is checked too. The first `check`
installs mhVTL and takes longer than the later ones.

The files of the machine are in `~/.cache/aurora-ltfs/mhvtl-vm` (set
`MHVTL_VM_DIR` for another place). `./vm.sh destroy` deletes them.
`./vm.sh ssh` gives a shell in the machine.

## On a host of its own

On a throwaway Debian or Ubuntu host with root (a virtual machine, a CI
runner), install mhVTL and run the check yourself:

```bash
sudo ./install-mhvtl.sh
sudo ../realdrive/library-check.sh --prefix <DIR> \
    --changer XYZZY_A --drive 00XYZZY_A1 --tape E01001L8 --tape2 E01002L8 --erase-tapes
```

`install-mhvtl.sh` installs packages, builds mhVTL from a fixed commit of a
fork (see below) and loads its kernel module. Do not run it on a host that
you keep.

The names in the command are those of the configuration that mhVTL installs:
a library `XYZZY_A` (STK L700) with four drives, and `E01001L8` and
`E01002L8` among its cartridges. That configuration has a second library
(STK L80), which the check does not use; `install-mhvtl.sh` takes it and its
drives out before it starts mhVTL.

## The fork of mhVTL

The `sg` tape backend sends PERSISTENT RESERVE IN with the READ FULL STATUS
service action when it opens a drive, to see who holds the reservation. mhVTL
answers the service actions 0 to 2 only, so no drive of it can be opened.

`install-mhvtl.sh` therefore builds mhVTL from a fork,
<https://github.com/piste-jp/mhvtl>, branch `aurora/read-full-status`: mhVTL
with one commit on top that answers READ FULL STATUS. The script names the
commit, not the branch.

The change is in the fork and not in this repository: it is a change to
mhVTL, under the license of mhVTL (GPL version 2).

# Phase 1 — Results: kios kernel and boot system

**Status:** ✅ Complete *(verified in QEMU/KVM: Legacy BIOS and UEFI)*

> Russian version: [PHASE1_STATUS.md](PHASE1_STATUS.md)

---

## What works

### 1. Linux kernel 7.3.6
- Official stable release from kernel.org, SHA256 verified
- Config: `x86_64_defconfig` + EFI/EFI_STUB, squashfs+xa, loop, tmpfs+ACL,
  virtio (blk/net/console), ext4+ACL, ISO9660, BLK_DEV_SR, IKCONFIG
- `make -j4` builds clean; `bzImage` produced
- Modules installed locally via `INSTALL_MOD_PATH=kernel/modroot`
  (**not** into the host system)

### 2. kidinit (custom init system, C)
```
[kidinit] started, PID=1
[kidinit] runlevel: 3
[kidinit] loaded services: 5
[kidinit] dependency graph: nodes=5 edges=6
[kidinit] parallel start, parallelism=2
[kidinit] result: ok=5, skipped=0
[kidinit] system running (runlevel 3); waiting for signals
```
- Runs as **PID 1**, statically linked (dynamic would give ENOENT without ld-linux)
- Parses `openrc-run`-style headers (header block ends at the first blank line)
- Dependency graph + Kahn topological sort, **parallel** service startup
- retry / fallback / critical (emergency shell) / skipping dependents
- SysV runlevels (0/1/3/5/6), signals, `reboot(2)`, orphan reaping (SIGCHLD)
- Services: `mount-proc`, `modules`, `syslog`, `net`, `console`

### 3. Test rootfs (busybox 1.38.0)
- Static build, **407** applets, 406 symlinks, zero broken links
- `results/mkrootfs.sh` is reproducible: two runs produce the **same sha256**

### 4. Boot — both methods verified

| Method | Chain | Result |
|---|---|---|
| Legacy BIOS | SeaBIOS → GRUB → initramfs → kidinit → shell | ✅ 5/5 services |
| UEFI | OVMF → GRUB (EFI) → initramfs → kidinit → shell | ✅ 5/5 services |
| Direct (debug) | kernel → kidinit (`init=`) → shell | ✅ |

### 5. initramfs (dracut — replaced mkinitcpio)
- `initramfs/dracut-kios.conf`: `hostonly=no` (universal image),
  `compress=zstd`, full `omit` list for systemd/plymouth/network
- `scripts/mkinitramfs.sh` runs `dracut --no-hostonly --kmoddir
  kernel/modroot/...` (kios kernel modules; the host is untouched)
- `results/initramfs.img` — `/init` (dracut), bash, `switch_root`, `blkid`
- *Historically built with mkinitcpio (`initramfs/mkinitcpio-kios.conf`) —
  replaced by dracut on 28.11.2026; the old config was removed.*
- **Fix after migration:** dracut restores the kernel's original `PATH`
  before `switch_root` (no `/bin`, `/sbin`) → kidinit services failed with
  "command not found". `setup_path()` was added to `kidinit.c` — init now
  sets a canonical PATH itself instead of trusting the bootloader.

### 6. Scripts
```bash
./results/mkrootfs.sh        # rootfs (busybox + kidinit + /etc)
./scripts/mkinitramfs.sh     # initramfs
./scripts/mkiso.sh           # results/kios.iso  (GRUB: BIOS + UEFI)
./scripts/boot-qemu.sh       # boot the rootfs image in QEMU
```

---

## Known problems and limitations

1. ~~**`grub-install` cannot run without access to host block devices**~~
   — **solved 29.11.2026**: `scripts/mkedisk.sh` re-execs itself under
   `sudo` (loop devices + `losetup -P`) and passes `--boot-directory` on the
   **mounted target disk** — otherwise grub-install embeds the host's UUID
   (`/dev/sda2`) into `load.cfg` and GRUB drops to rescue. Tests: QEMU BIOS ✅
   and UEFI ✅ (5/5 services, coreutils, poweroff). ISO creation worked
   before too (`grub-mkrescue`).
2. **The ISO is its own read-only root (iso9660)** — El Torito artefacts show
   up in `/` (`/boot.catalog`, `/efi.img`, `/mach_kernel`). A real live layer
   (squashfs + installer) arrives in Phase 4.
3. **`kidinit` limitations:** no timeout for a hung start script, no
   `restart`/runlevel switching on the fly, multiple `provide` of one label →
   alphabetically first wins, daemons are not supervised after `start()`.
4. **The console shell has no job control** (`can't access tty`) because it
   is started by a kidinit service on `/dev/console` instead of a getty.
   A proper getty (login) comes in Phase 4.
5. **Almost no kernel modules** (everything is built in) — dracut builds the
   image without external modules (normal for a VM target); for real
   hardware `kernel-modules` pulls what is needed from `kernel/modroot`.
6. **Not done in Phase 1:** installing to a real disk (see item 1),
   GRUB `make install`, multi-seat (single-user is tested from the menu).

---

## How to reproduce the test

```bash
# 1. kernel
make -C kernel/linux-7.3.6 -j4

# 2. rootfs + initramfs + ISO
./results/mkrootfs.sh
./scripts/mkinitramfs.sh
./scripts/mkiso.sh

# 3. Legacy BIOS
qemu-system-x86_64 -enable-kvm -cpu host -m 1024 -smp 2 \
    -cdrom results/kios.iso -boot d -nographic -no-reboot

# 4. UEFI
cp /usr/share/edk2/x64/OVMF_VARS.4m.fd /tmp/vars.fd
qemu-system-x86_64 -enable-kvm -cpu host -m 1024 -smp 2 \
    -drive if=pflash,format=raw,readonly=on,file=/usr/share/edk2/x64/OVMF_CODE.4m.fd \
    -drive if=pflash,format=raw,file=/tmp/vars.fd \
    -cdrom results/kios.iso -nographic -no-reboot
```

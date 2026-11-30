# kios

**kios** is a custom Linux operating system built in the spirit of Linux From Scratch.

> Russian version: [README.md](README.md)

## What it is

A console-only x86_64 system with its own core components:

| Component | Description |
|---|---|
| **kidinit** | Custom init system (C) following OpenRC philosophy: SysV runlevels, **parallel** service startup driven by the dependency graph |
| **kpm** | Package manager (C): builds from source (AUR-style), own repository, automatic dependencies, plus an `kpm-port` command that converts foreign packages to kpm format |
| **Installer** | TUI installer (C + ncurses) and a live mode inside the ISO |

## Key decisions

- **Platform:** x86_64, development and testing under QEMU/KVM
- **Boot:** UEFI + Legacy BIOS, GRUB, initramfs via dracut
- **Kernel:** official stable release from kernel.org
- **libc:** glibc; **utilities:** GNU coreutils; **shell:** bash
- **Filesystem:** Ext4, classic directory layout
- **Users:** full multi-user support + sudo
- **Networking:** iwctl (iwd)
- **Package format:** tar.zst + JSON metadata + .PKGINFO + deb-control
- **CI/CD:** GitHub Actions builds the kernel, packages and ISO
- **Base system:** batteries-included; graphics arrive in Phase 5 (lightweight WM)

## Project layout

```
osas/
├── ROADMAP.md            # Overall plan (phases and decisions)
├── scripts/              # Build and boot-test scripts
├── kernel/               # Linux kernel sources
├── kidinit/              # Init system (C)
├── kpm/                  # Package manager (C)
├── packages/             # Built packages (busybox, etc.)
├── installer/            # TUI installer (C + ncurses)
├── src/                  # Custom code
├── docs/                 # Documentation (RU + EN)
└── results/              # Rootfs, logs, test results
```

## Quick start

```bash
# 1. Kernel (already built; rebuild after .config changes)
make -C kernel/linux-7.3.6 -j$(nproc)

# 2. kidinit (static build)
make -C kidinit STATIC=1

# 3. Root filesystem (busybox + coreutils + nano + users + sudo)
./results/mkrootfs.sh

# 4. initramfs (dracut) and ISO (GRUB: BIOS + UEFI)
./scripts/mkinitramfs.sh
./scripts/mkiso.sh

# 5. Boot in QEMU
./scripts/qemu-bios.sh        # Legacy BIOS
./scripts/qemu-uefi.sh        # UEFI (OVMF)

# 6. Install disk (re-execs itself under sudo)
./scripts/mkedisk.sh
```

Full self-build guide (what to touch, what to leave alone):
**[HOW_BUILD_ONESELF_EN.md](HOW_BUILD_ONESELF_EN.md)**
(RU: [HOW_BUILD_ONESELF.md](HOW_BUILD_ONESELF.md)).

## Phases

1. **Kernel & boot** — kernel, kidinit, GRUB, boot to shell ✅
2. **Basic packages** — busybox, GNU coreutils, nano, toolchain ✅
3. **Users & kpm** — multi-user support, sudo ✅, package manager *(current)*
4. **User experience** — bash setup, installer, live ISO, documentation
5. **Future** — graphics (WM), sound, networking, branding

Details live in [ROADMAP.md](ROADMAP.md).

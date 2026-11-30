#!/usr/bin/env bash
# mkiso.sh — сборка ISO-образа kios (GRUB: Legacy BIOS + UEFI, El Torito)
#
# Структура ISO:
#   /boot/bzImage          — ядро
#   /boot/grub/grub.cfg    — меню GRUB
#
# Корень (Фаза 1) — сам ISO (iso9660, только чтение): kidinit пишет
# только в /run (tmpfs), поэтому ro-корня достаточно.
# Позже сюда попадёт squashfs-слой + initramfs (dracut) → live-режим.
#
# Использование: ./scripts/mkiso.sh
# Результат: results/kios.iso
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
RESULTS="$ROOT/results"
KERNEL_IMG="$ROOT/kernel/linux-7.3.6/arch/x86_64/boot/bzImage"
ISO="$RESULTS/kios.iso"
STAGE="$RESULTS/iso-root"

log() { printf '+ %s\n' "$*"; }
[ -f "$KERNEL_IMG" ] || { echo "нет ядра: $KERNEL_IMG" >&2; exit 1; }

# ---------------------------------------------------------------------------
# 1. Каркас ISO
# ---------------------------------------------------------------------------
log "каркас ISO: $STAGE"
rm -rf "$STAGE"
mkdir -p "$STAGE/boot/grub"
install -m 644 "$KERNEL_IMG" "$STAGE/boot/bzImage"

# Содержимое корня: тот же rootfs, что и на диске (busybox, kidinit, /etc).
# ISO9660 + RockRidge (grub-mkrescue включает -r) сохраняет симлинки busybox.
log "копирую rootfs в ISO"
if [ ! -d "$RESULTS/rootfs" ]; then
    echo "нет rootfs: запусти results/mkrootfs.sh" >&2
    exit 1
fi
cp -a "$RESULTS/rootfs/." "$STAGE/"
# proc/sys/dev/tmp оставляем пустыми каталогами: kidinit смонтирует туда
# свои файловые системы; удалять их нельзя (mount упал бы на несуществующей точке)
rm -rf "$STAGE/boot/grub"
mkdir -p "$STAGE/boot/grub"

INITRD_LINE=""
if [ -f "$RESULTS/initramfs.img" ]; then
    install -m 644 "$RESULTS/initramfs.img" "$STAGE/boot/initramfs.img"
    INITRD_LINE="    initrd  /boot/initramfs.img"
    log "initramfs подключён"
fi

# Корень: сам CD (El Torito) — /dev/sr0; без initramfs (Фаза 1)
ROOT_DEV="/dev/sr0"
if [ -n "$INITRD_LINE" ] && [ -f "$STAGE/live-root.squashfs" ]; then
    ROOT_DEV="/dev/ram0"        # initramfs распакует squashfs сам
fi

cat > "$STAGE/boot/grub/grub.cfg" <<EOF
# kios — GRUB (El Torito: Legacy BIOS + UEFI)
set default=0
set timeout=5
insmod all_video

menuentry 'kios 0.1 (Linux 7.3.6)' {
    echo 'Загрузка kios с CD...'
    linux   /boot/bzImage root=$ROOT_DEV rootfstype=iso9660 ro init=/bin/bash console=ttyS0
$INITRD_LINE
}

menuentry 'kios 0.1 (single-user)' {
    linux   /boot/bzImage root=$ROOT_DEV rootfstype=iso9660 ro single console=ttyS0
$INITRD_LINE
}

menuentry 'kios 0.1 (verbose, без quiet)' {
menuentry 'kios 0.1 (Live)' {
    echo 'Загрузка kios Live-режима...'
    linux   /boot/bzImage root=$ROOT_DEV rootfstype=iso9660 ro init=/bin/bash console=ttyS0 live=1

}
    linux   /boot/bzImage root=$ROOT_DEV rootfstype=iso9660 ro init=/bin/bash console=ttyS0 ignore_loglevel
$INITRD_LINE
}
EOF

# ---------------------------------------------------------------------------
# 2. Сборка ISO (grub-mkrescue сам добавляет i386-pc и x86_64-efi)
# ---------------------------------------------------------------------------
log "grub-mkrescue → $ISO"
rm -f "$ISO"
grub-mkrescue -o "$ISO" "$STAGE" 2>&1 | grep -viE 'xorriso : (note|warning) |Cleaning up|^$' || true

[ -s "$ISO" ] || { echo "ISO не собран" >&2; exit 1; }

log "готово"
xorriso -indev "$ISO" -report_el_torito plain 2>/dev/null | grep -E 'EL TORITO|Boot' | head -8 || true
ls -lh "$ISO"

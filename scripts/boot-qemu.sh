#!/usr/bin/env bash
# Сборка и загрузка kios в QEMU/KVM
#
# Использование:
#   ./scripts/boot-qemu.sh          # собрать rootfs-образ (если нет) и загрузиться
#   ./scripts/boot-qemu.sh --rebuild  # пересобрать образ rootfs
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
KERNEL="$ROOT/kernel/linux-7.3.6/arch/x86_64/boot/bzImage"
ROOTFS_DIR="$ROOT/results/rootfs"
ROOTFS_IMG="$ROOT/results/kios-rootfs.img"
SIZE_MB=2048

# --- 1. Образ файловой системы (ext4, наполняется mke2fs -d без root) ---
build_image() {
    [ -d "$ROOTFS_DIR" ] || {
        echo "ОШИБКА: нет каталога $ROOTFS_DIR — сначала собери rootfs (results/mkrootfs.sh)" >&2
        exit 1
    }
    echo ">> Создаю ext4-образ ${SIZE_MB}МБ..."
    rm -f "$ROOTFS_IMG"
    truncate -s "${SIZE_MB}M" "$ROOTFS_IMG"
    # -d наполняет образ содержимым каталога; -F force; root dir = каталог rootfs
    mkfs.ext4 -q -F -d "$ROOTFS_DIR" -L kios-root "$ROOTFS_IMG"
    echo ">> Образ готов: $ROOTFS_IMG"
}

if [ "${1:-}" = "--rebuild" ] || [ ! -f "$ROOTFS_IMG" ]; then
    build_image
fi

# --- 2. Проверка ядра ---
if [ ! -f "$KERNEL" ]; then
    echo "ОШИБКА: ядро не найдено: $KERNEL" >&2
    echo "       Сначала собери ядро: make -C kernel/linux-7.3.6 -j4" >&2
    exit 1
fi

# --- 3. Ускорение ---
ACCEL_ARGS=(-cpu qemu64)
if [ -e /dev/kvm ]; then
    ACCEL_ARGS=(-enable-kvm -cpu host)
    echo ">> Использую KVM"
else
    echo ">> KVM недоступен, чистая эмуляция (будет медленно)"
fi

# --- 4. Загрузка ---
# Режим по умолчанию: графический оконный; консоль = ttyS0 для логов
exec qemu-system-x86_64 \
    "${ACCEL_ARGS[@]}" \
    -m 1024 \
    -smp "$(nproc)" \
    -kernel "$KERNEL" \
    -append "console=ttyS0 root=/dev/vda rw" \
    -drive "file=$ROOTFS_IMG,format=raw,if=virtio" \
    -netdev user,id=net0 -device virtio-net-pci,netdev=net0 \
    -nographic \
    -no-reboot

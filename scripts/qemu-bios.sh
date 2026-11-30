#!/usr/bin/env bash
# qemu-bios.sh — запуск ISO kios в QEMU с Legacy BIOS (SeaBIOS)
#
# Использование:
#   ./scripts/qemu-bios.sh              # results/kios.iso
#   ./scripts/qemu-bios.sh <изо>        # свой образ
#   ./scripts/qemu-bios.sh --window     # вместо -nographic открыть окно
#   ./scripts/qemu-bios.sh --no-kvm     # без KVM (чистая эмуляция)
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
ISO="$ROOT/results/kios.iso"

EXTRA=()
CONSOLE=(-nographic -no-reboot)
ACCEL=(-enable-kvm -cpu host)

for arg in "$@"; do
    case "$arg" in
    --window)
        # Графическая консоль: убрать -nographic, VGA по умолчанию
        CONSOLE=(-no-reboot -vga std)
        ;;
    --no-kvm)
        ACCEL=(-cpu qemu64)
        ;;
    --help | -h)
        sed -n '2,10p' "$0" | sed 's/^# \?//'
        exit 0
        ;;
    *)
        if [ -f "$arg" ]; then
            ISO="$(cd "$(dirname "$arg")" && pwd)/$(basename "$arg")"
        else
            echo "не найден файл: $arg" >&2
            exit 1
        fi
        ;;
    esac
done

[ -f "$ISO" ] || {
    echo "нет ISO: $ISO (собери: ./scripts/mkiso.sh)" >&2
    exit 1
}

[ -e /dev/kvm ] || echo "внимание: KVM недоступен, будет медленно"

exec qemu-system-x86_64 \
    "${ACCEL[@]}" \
    -m 1024 -smp "$(nproc)" \
    -cdrom "$ISO" \
    -boot d \
    -netdev user,id=net0 -device virtio-net-pci,netdev=net0 \
    "${CONSOLE[@]}" \
    "${EXTRA[@]}"

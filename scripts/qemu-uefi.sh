#!/usr/bin/env bash
# qemu-uefi.sh — запуск ISO kios в QEMU с UEFI (OVMF/EDK2)
#
# Использование:
#   ./scripts/qemu-uefi.sh              # results/kios.iso
#   ./scripts/qemu-uefi.sh <изо>        # свой образ
#   ./scripts/qemu-uefi.sh --window     # графическая консоль вместо ttyS0
#   ./scripts/qemu-uefi.sh --no-kvm     # без KVM
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
ISO="$ROOT/results/kios.iso"
VARS_SRC="/usr/share/edk2/x64/OVMF_VARS.4m.fd"
CODE="/usr/share/edk2/x64/OVMF_CODE.4m.fd"

# Старые имена (если edk2-ovmf сменил пакет)
if [ ! -f "$CODE" ]; then
    for cand in /usr/share/ovmf/x64/OVMF_CODE.fd /usr/share/ovmf/OVMF_CODE.fd \
                /usr/share/edk2/ovmf/OVMF_CODE.fd; do
        [ -f "$cand" ] && CODE="$cand" && break
    done
fi
[ -f "$VARS_SRC" ] || VARS_SRC="$(dirname "$CODE")/OVMF_VARS.fd"

command -v qemu-system-x86_64 >/dev/null || {
    echo "нет qemu-system-x86_64" >&2; exit 1; }
[ -f "$CODE" ] || {
    echo "нет OVMF_CODE (pacman -S edk2-ovmf): искали в /usr/share/{edk2,ovmf}" >&2
    exit 1; }

# VARS нельзя менять напрямую в системном файле — копия на сессию
VARS="$(mktemp /tmp/kios-ovmf-vars.XXXXXX.fd)"
trap 'rm -f "$VARS"' EXIT
cp "$VARS_SRC" "$VARS"

EXTRA=()
CONSOLE=(-nographic -no-reboot)
ACCEL=(-enable-kvm -cpu host)

for arg in "$@"; do
    case "$arg" in
    --window) CONSOLE=(-no-reboot -vga std) ;;
    --no-kvm) ACCEL=(-cpu qemu64) ;;
    --help | -h)
        sed -n '2,9p' "$0" | sed 's/^# \?//'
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
    exit 1; }

[ -e /dev/kvm ] || echo "внимание: KVM недоступен, будет медленно"

exec qemu-system-x86_64 \
    "${ACCEL[@]}" \
    -m 1024 -smp "$(nproc)" \
    -machine q35 \
    -drive "if=pflash,format=raw,readonly=on,file=$CODE" \
    -drive "if=pflash,format=raw,file=$VARS" \
    -cdrom "$ISO" \
    -netdev user,id=net0 -device virtio-net-pci,netdev=net0 \
    "${CONSOLE[@]}" \
    "${EXTRA[@]}"

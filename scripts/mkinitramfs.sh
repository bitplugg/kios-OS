#!/usr/bin/env bash
# mkinitramfs.sh — сборка initramfs ОС kios через dracut
#
# Результат: results/initramfs.img
# Подхватывается scripts/mkiso.sh (кладёт /boot/initramfs.img в ISO) и GRUB.
#
# Использование: ./scripts/mkinitramfs.sh [версия ядра]
#
# Почему dracut (а не mkinitcpio): dracut умеет собирать универсальный
# образ без привязки к хосту (-N), принимает свой конфиг (-c) и свой каталог
# модулей (-k), а модульный набор описывается декларативно.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
CONF="$ROOT/initramfs/dracut-kios.conf"
OUT="$ROOT/results/initramfs.img"
MODROOT="$ROOT/kernel/modroot"
KERNEL_VER="${1:-7.3.6}"
KMODDIR="$MODROOT/lib/modules/$KERNEL_VER"

log() { printf '+ %s\n' "$*"; }

command -v dracut >/dev/null 2>&1 || {
    echo "нет dracut — установи: sudo pacman -S dracut" >&2; exit 1; }

[ -f "$CONF" ] || { echo "нет конфига: $CONF" >&2; exit 1; }

# Модули должны быть установлены локально (make modules_install INSTALL_MOD_PATH=...):
# dracut не должен трогать /lib/modules хоста.
if [ ! -d "$KMODDIR" ]; then
    cat >&2 <<EOF
нет каталога модулей: $KMODDIR

Сначала установи модули ядра kios локально:
  make -C $ROOT/kernel/linux-7.3.6 modules_install \\
       INSTALL_MOD_PATH=$MODROOT
EOF
    exit 1
fi

# Временный каталог — в /tmp (dracut по умолчанию пишет в /var/tmp)
TMPDIR="$(mktemp -d /tmp/kios-dracut.XXXXXX)"
trap 'rm -rf "$TMPDIR"' EXIT

log "dracut $KERNEL_VER → $OUT (конфиг: $CONF)"
dracut \
    --force \
    --conf "$CONF" \
    --no-hostonly \
    --kmoddir "$KMODDIR" \
    --tmpdir "$TMPDIR" \
    --no-early-microcode \
    "$OUT" "$KERNEL_VER"

[ -s "$OUT" ] || { echo "initramfs не собран" >&2; exit 1; }

# ---------------------------------------------------------------------------
# Проверка содержимого: в образе обязательно должен быть /init
# ---------------------------------------------------------------------------
log "проверка содержимого:"
if command -v lsinitrd >/dev/null 2>&1; then
    # ВАЖНО: lsinitrd читаем ЦЕЛИКОМ в переменную. Прямой вывод в `head`
    # обрывает lsinitrd по SIGPIPE, а под set -e это валит весь скрипт (141).
    listing="$(lsinitrd "$OUT" 2>/dev/null)" || true

    printf '%s\n' "$listing" | sed -n '1,25p' | sed 's/^/    /'
    echo "    ..."

    # Строка lsinitrd выглядит как «-rwxr-xr-x 1 root root 11941 ... init» —
    # ищем последнее поле, равное «init» (корень образа, без пути).
    if printf '%s\n' "$listing" | awk '{print $NF}' | grep -qx 'init'; then
        log "/init присутствует ✅"
    else
        echo "  ОШИБКА: /init не найден в initramfs" >&2
        printf '%s\n' "$listing" | grep -E 'init' | sed 's/^/    /' >&2 || true
        exit 1
    fi

    # systemd как PID1 = бинарник usr/lib/systemd/systemd (и dracut-systemd).
    # libsystemd.so в образе — норма: её тянет udevadm (нужен модулю base).
    # Каталог usr/lib/systemd (там лежат udev-файлы) — не PID1, не считаем.
    if printf '%s\n' "$listing" | awk '{print $NF}' | grep -qE '(usr/lib/systemd/systemd|usr/bin/systemd$|dracut-systemd)'; then
        echo "  предупреждение: в initramfs попал systemd (не должен)" >&2
    else
        log "systemd как PID1 в образе нет ✅"
    fi
fi

log "готово:"
ls -lh "$OUT"

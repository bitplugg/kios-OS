#!/usr/bin/env bash
# mkdisk.sh — сборка загружаемого диска kios: GPT + GRUB (BIOS и UEFI) + ядро + rootfs
#
# Раскладка диска (GPT):
#   s1  1..2MiB    bios_grub  — загрузочный код GRUB для Legacy BIOS
#   s2  2..66MiB   ESP        — FAT32 (BOOTX64.EFI, ядро)
#   s3  66MiB..end root       — ext4 (содержимое results/rootfs + /boot)
#   последний 1MiB            — резерв под резервную таблицу GPT
#
# Порядок сборки:
#   1) разделы-заготовки (пустые образы разделов)
#   2) разметка GPT на диске
#   3) ядро + grub.cfg (+ initramfs) → staging → образ корня ext4
#   4) вставка разделов в диск
#   5) losetup -P: диск поднимается с разделами, оба grub-install
#      получают --boot-directory на ЦЕЛЕВОМ разделе — иначе GRUB
#      встраивает в load.cfg UUID/пути хоста (/dev/sda2) и не грузится
#   6) mcopy в ESP (ядро, grub.cfg — запасной путь загрузки с ESP)
#
# Использование: ./scripts/mkedisk.sh   (перезапускается сам через sudo)
# Результат: results/kios-disk.img
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
RESULTS="$ROOT/results"
KERNEL_SRC="$ROOT/kernel/linux-7.3.6"
KERNEL_IMG="$KERNEL_SRC/arch/x86_64/boot/bzImage"
ROOTFS_DIR="$RESULTS/rootfs"
INITRAMFS="$RESULTS/initramfs.img"
DISK="$RESULTS/kios-disk.img"

DISK_MB=2560
ESP_MB=64

log() { printf '+ %s\n' "$*"; }
[ -f "$KERNEL_IMG" ] || { echo "нет ядра: $KERNEL_IMG" >&2; exit 1; }
[ -d "$ROOTFS_DIR" ] || { echo "нет rootfs: $ROOTFS_DIR (запусти results/mkrootfs.sh)" >&2; exit 1; }

# ---------------------------------------------------------------------------
# Права: нужны root для (а) losetup/loop-монтирования целевого диска
# (grub-install обязан видеть --boot-directory на самом диске, иначе
# в load.cfg попадают UUID/пути хоста и загрузка падает), и (б)
# grub-install i386-pc — он открывает устройство установки.
# ---------------------------------------------------------------------------
if [ "$(id -u)" -ne 0 ]; then
    log "нужны права root (losetup + grub-install) — перезапуск через sudo"
    # -S: читаем пароль из stdin — работает и из терминала, и из пайпа
    exec sudo -S -p 'Пароль sudo: ' "$0" "$@"
fi

work="$(mktemp -d /tmp/kios-mkdisk.XXXXXX)"
LOOP=""
R_MNT="$work/rootmnt"
E_MNT="$work/efimnt"
cleanup() {
    mountpoint -q "$E_MNT" 2>/dev/null && umount "$E_MNT" 2>/dev/null || true
    mountpoint -q "$R_MNT" 2>/dev/null && umount "$R_MNT" 2>/dev/null || true
    [ -n "$LOOP" ] && losetup -d "$LOOP" 2>/dev/null || true
    rm -rf "$work"
}
trap cleanup EXIT

ESP_IMG="$work/esp.img"
ROOT_IMG="$work/root.img"

# ---------------------------------------------------------------------------
# 1. Пустые образы разделов
# ---------------------------------------------------------------------------
# 1MiB в конце диска резервируется под резервную таблицу GPT —
# без неё parted ругается «Резервная таблица GPT повреждена»,
# а UEFI-загрузчики некоторых машин могут отказаться грузиться.
log "образы разделов: ESP ${ESP_MB}MiB (FAT32), корень $((DISK_MB - ESP_MB - 3))MiB (ext4, минус 1MiB под backup GPT)"
truncate -s "${ESP_MB}M"  "$ESP_IMG"
mkfs.fat -F 32 -n KIOS_EFI "$ESP_IMG" >/dev/null
truncate -s "$((DISK_MB - ESP_MB - 3))M" "$ROOT_IMG"

# ---------------------------------------------------------------------------
# 2. Итоговый диск + разметка GPT (разделы пока пустые)
# ---------------------------------------------------------------------------
log "разметка GPT на $DISK"
rm -f "$DISK"
truncate -s "${DISK_MB}M" "$DISK"
parted -s "$DISK" mklabel gpt
parted -s "$DISK" mkpart primary 1MiB 2MiB
parted -s "$DISK" set 1 bios_grub on
parted -s "$DISK" mkpart primary fat32 2MiB $((2 + ESP_MB))MiB
parted -s "$DISK" set 2 esp on
parted -s "$DISK" mkpart primary ext4 $((2 + ESP_MB))MiB 100%

# ---------------------------------------------------------------------------
# 3. /boot (ядро, опциональный initramfs, grub.cfg) → staging → ext4
# ---------------------------------------------------------------------------
# UUID генерируем ЗДЕСЬ, а не читаем из образа: root.img ещё пустой,
# а grub.cfg должен знать UUID заранее. mkfs.ext4 получит тот же UUID
# через -U — расхождений не бывает.
ROOT_UUID="$(cat /proc/sys/kernel/random/uuid)"
log "UUID корня: $ROOT_UUID"

BOOT_DIR="$work/boot"           # /boot для staging (потом окажется в корне)
mkdir -p "$BOOT_DIR/grub"
install -m 644 "$KERNEL_IMG" "$BOOT_DIR/bzImage"

INITRD_LINE=""
if [ -f "$INITRAMFS" ]; then
    install -m 644 "$INITRAMFS" "$BOOT_DIR/initramfs.img"
    INITRD_LINE="    initrd  /boot/initramfs.img"
    log "initramfs подключён"
else
    log "initramfs нет — грузим без него (ядро смонтирует корень само)"
fi

cat > "$BOOT_DIR/grub/grub.cfg" <<EOF
# kios — GRUB (UEFI и Legacy BIOS)
set default=0
set timeout=5

menuentry 'kios 0.1 (Linux 7.3.6)' {
    search --no-floppy --fs-uuid --set=root $ROOT_UUID
    echo 'Загрузка kios...'
    linux   /boot/bzImage root=UUID=$ROOT_UUID rw console=ttyS0
$INITRD_LINE
}

menuentry 'kios 0.1 (single-user)' {
    search --no-floppy --fs-uuid --set=root $ROOT_UUID
    linux   /boot/bzImage root=UUID=$ROOT_UUID rw single console=ttyS0
}
EOF

log "staging: rootfs + /boot"
STAGE="$work/stage"
cp -a "$ROOTFS_DIR" "$STAGE"
mkdir -p "$STAGE/boot"
cp -a "$BOOT_DIR/." "$STAGE/boot/"

# Владение: скрипт часто запускается НЕ от root — cp -a сохранит uid
# пользователя, и на диске sudo/passwd окажутся «не root'овыми»
# (sudo откажется работать: «must be owned by uid 0»).
# mkfs.ext4 -d пишет в образ то, что видит сейчас → переводим всё в root.
chown -R 0:0 "$STAGE"
# ВАЖНО: chown по стандарту СНИМАЕТ биты setuid/setgid — возвращаем
# их там, где они обязательны (sudo — иначе «must be owned by uid 0
# and have the setuid bit set»; unix_chkpwd — иначе PAM не проверяет пароли)
if [ -e "$STAGE/usr/bin/sudo" ]; then
    chmod 4755 "$STAGE/usr/bin/sudo"
fi
if [ -e "$STAGE/usr/bin/unix_chkpwd" ]; then
    chmod 6755 "$STAGE/usr/bin/unix_chkpwd"
fi

log "сборка ext4-образа корня (mke2fs -d, без root)"
mkfs.ext4 -q -F -U "$ROOT_UUID" -d "$STAGE" -L kios-root "$ROOT_IMG"

# ---------------------------------------------------------------------------
# 4. Вставка разделов в диск
# ---------------------------------------------------------------------------
log "вставка разделов в диск"
dd if="$ESP_IMG"  of="$DISK" bs=1M seek=2          conv=notrunc status=none
dd if="$ROOT_IMG" of="$DISK" bs=1M seek=$((2 + ESP_MB)) conv=notrunc status=none

# ---------------------------------------------------------------------------
# 5. GRUB: диск поднимается с разделами (losetup -P)
# ---------------------------------------------------------------------------
# ВАЖНО: --boot-directory обязан лежать НА ЦЕЛЕВОМ ДИСКЕ. Если указать
# каталог на /home (хостовый /dev/sda2), grub-install встроит в load.cfg
# UUID хоста и хостовый путь — GRUB в QEMU не находит такое устройство
# и падает в rescue. Смонтированный раздел диска даёт правильный
# (,gpt3)/boot/grub.
log "losetup -P: $DISK → разделы"
LOOP="$(losetup -fP --show "$DISK")"
mkdir -p "$R_MNT" "$E_MNT"
mount "${LOOP}p3" "$R_MNT"
mount "${LOOP}p2" "$E_MNT"

log "grub-install x86_64-efi (--removable → EFI/BOOT/BOOTX64.EFI)"
grub-install \
    --target=x86_64-efi \
    --efi-directory="$E_MNT" \
    --boot-directory="$R_MNT/boot" \
    --removable --no-nvram --recheck \
    >/dev/null

log "grub-install i386-pc (Legacy BIOS, в MBR + раздел bios_grub)"
grub-install \
    --target=i386-pc \
    --boot-directory="$R_MNT/boot" \
    --recheck \
    "$DISK" >/dev/null

# Убедимся, что хостовые пути/UUID не попали в load.cfg
if grep -rq "$(findmnt -no UUID "$RESULTS" 2>/dev/null || echo __none__)" \
    "$R_MNT/boot/grub" 2>/dev/null; then
    echo "ОШИБКА: в load.cfg остался UUID хоста" >&2
    exit 1
fi
log "load.cfg без хостовых UUID ✅"

# ESP уже наполнен grub-ом (через loop) — только ядро и grub.cfg
log "mcopy → ESP (ядро, grub.cfg)"
mmd     -i "${LOOP}p2" ::/boot 2>/dev/null || true
mmd     -i "${LOOP}p2" ::/boot/grub 2>/dev/null || true
mcopy   -i "${LOOP}p2" "$R_MNT/boot/bzImage" ::/boot/bzImage
mcopy   -i "${LOOP}p2" "$R_MNT/boot/grub/grub.cfg" ::/boot/grub/grub.cfg

umount "$E_MNT"
umount "$R_MNT"
losetup -d "$LOOP"
LOOP=""

log "готово"
parted -s "$DISK" print | sed 's/^/    /'
ls -lh "$DISK"

# ---------------------------------------------------------------------------
# 6. Права: при запуске под sudo диск оказывается root'овским —
#    возвращаем его реальному пользователю, чтобы дальше скрипты
#    (QEMU, git) работали без sudo.
#    chown применяем ТОЛЬКО к диску: chown -R по всему results
#    снимал бы setuid/setgid у sudo/unix_chkpwd в rootfs
#    (chown по стандарту сбрасывает эти биты).
# ---------------------------------------------------------------------------
if [ -n "${SUDO_USER:-}" ] && [ "$(id -u)" -eq 0 ]; then
    log "chown → $SUDO_USER (только kios-disk.img)"
    # группа: основная группа реального пользователя (иначе файл
    # остаётся в группе root из-за umask sudo)
    SUDO_GROUP="$(id -gn "$SUDO_USER")"
    chown "$SUDO_USER:$SUDO_GROUP" "$DISK" 2>/dev/null || true
fi

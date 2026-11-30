# Фаза 1 — Итоги: ядро и система загрузки kios

**Статус:** ✅ Завершена *(проверено в QEMU/KVM: Legacy BIOS и UEFI)*

---

## Что проверено и работает

### 1. Ядро Linux 7.3.6
| | |
|---|---|
| Источник | официальный стабильный релис kernel.org, SHA256 сверён |
| Конфигурация | `x86_64_defconfig` + EFI/EFI_STUB, squashfs+xa, loop, tmpfs+ACL, virtio (blk/net/console), ext4+ACL, ISO9660, BLK_DEV_SR, IKCONFIG |
| Сборка | `make -j4` — без ошибок, `bzImage` готов |
| Модули | `make modules_install INSTALL_MOD_PATH=kernel/modroot` (локально, **не** в систему хоста) |

### 2. kidinit (собственная init-система, C)
```
[kidinit] kidinit запущен, PID=1
[kidinit] runlevel: 3
[kidinit] загружено сервисов из /etc/init.d: 5
[kidinit] граф зависимостей: узлов=5 рёбер=6
[kidinit] запуск сервисов (start), параллельность=2
[kidinit] итог: удачно=5, пропущено=0
[kidinit] система работает (runlevel 3); жду сигналов
```
- **PID 1** на реальной загрузке, статическая линковка (иначе ENOENT без ld-linux)
- Парсер `openrc-run`-заголовков; заголовок = блок до первой пустой строки
- Граф зависимостей + топологическая сортировка Кана, **параллельный** запуск
- Retry / fallback / critical (аварийная оболочка) / пропуск зависимых при падении
- Runlevel'ы SysV (0/1/3/5/6), сигналы, `reboot(2)`, сироты (SIGCHLD)
- Сервисы: `mount-proc`, `modules`, `syslog`, `net`, `console`

### 3. Тестовый rootfs (busybox 1.38.0)
- Статичная сборка, **407** апплетов, 406 симлинков, битых нет
- `results/mkrootfs.sh` — воспроизводимо: два запуска дают **одинаковый sha256**
- Файлы `/etc` (hostname=kios, fstab, profile, passwd, os-release)

### 4. Загрузка — оба способа подтверждены

| Способ | Цепочка | Результат |
|---|---|---|
| Legacy BIOS | SeaBIOS → GRUB → initramfs → kidinit → шелл | ✅ 5/5 сервисов |
| UEFI | OVMF → GRUB (EFI) → initramfs → kidinit → шелл | ✅ 5/5 сервисов |
| Прямая (отладка) | ядро → kidinit (init=) → шелл | ✅ |

### 5. initramfs (dracut — заменил mkinitcpio)
- `initramfs/dracut-kios.conf` — свой конфиг: `hostonly=no` (универсальный
  образ), `compress=zstd`, полный `omit` для systemd/plymouth/сети
- `scripts/mkinitramfs.sh` — сборка `dracut --no-hostonly --kmoddir
  kernel/modroot/...` (модули ядра kios, хост не трогаем)
- `results/initramfs.img` — `/init` (dracut), bash, `switch_root`, `blkid`
- *Исторически была версия mkinitcpio (`initramfs/mkinitcpio-kios.conf`) —
  заменена на dracut 28.11.2026, старый конфиг удалён.*
- **Фикс после миграции:** dracut перед `switch_root` восстанавливает
  исходный `PATH` ядра (без `/bin`, `/sbin`) → сервисы kidinit падали
  «command not found». В `kidinit.c` добавлен `setup_path()` — init сам
  задаёт канонический PATH, не доверяя загрузчику.

### 6. Скрипты
```bash
./results/mkrootfs.sh        # rootfs (busybox + kidinit + /etc)
./scripts/mkinitramfs.sh     # initramfs
./scripts/mkiso.sh           # results/kios.iso  (GRUB: BIOS + UEFI)
./scripts/boot-qemu.sh       # загрузка корневого образа в QEMU
```

---

## Известные проблемы и ограничения

1. ~~**`grub-install` не работает без прав на блок-устройства хоста**~~
   — **решено 29.11.2026**: `scripts/mkedisk.sh` сам перезапускается под
   `sudo` (loop-устройства + `losetup -P`), `--boot-directory` указывается
   на **смонтированном целевом диске** — иначе grub-install встраивает в
   `load.cfg` UUID хоста (`/dev/sda2`) и GRUB падает в rescue.
   Тесты: QEMU BIOS ✅ и UEFI ✅ (5/5 сервисов, coreutils, poweroff).
   ISO собирался и раньше (`grub-mkrescue`).
2. **Корень ISO — сам ISO (iso9660, ro)**: на диске видны артефакты El Torito
   (`/boot.catalog`, `/efi.img`, `/mach_kernel`). Настоящий live-слой
   (squashfs + инсталлятор) — Фаза 4.
3. **`kidinit` (ограничения):** нет таймаута зависшего start-скрипта,
   нет `restart`/переключения runlevel'а «на лету», несколько `provide`
   одной метки → первый по алфавиту, демоны после `start()` не отслеживаются.
4. **Шелл на консоли** не имеет job control (`can't access tty`) — т.к.
   запускается kidinit-сервисом с `/dev/console`, а не getty.
   Нужен полноценный getty (логин) — Фаза 4.
5. **Модулей почти нет** (всё встроено в ядро) — dracut собирает образ
   без внешних модулей (это нормально для виртуалки); для реального
   железа `kernel-modules` подтянет нужное из `kernel/modroot`.
6. **Не сделано в Фазе 1:** установка на реальный диск (см. п.1),
   `make install` для GRUB, мультигравчность (single тестируется через пункт меню).

---

## Как повторить тест

```bash
# 1. ядро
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

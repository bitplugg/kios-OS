# HOW_BUILD_ONESELF.md — самостоятельная сборка ОС kios

Руководство: как собрать kios с нуля на своем компьютере, что можно
смело трогать, а что нежелательно менять без понимания последствий.

Для английской версии см. `HOW_BUILD_ONESELF_EN.md`.

---

## 1. Требования к хосту

Разработка ведется на Linux x86_64 (проверено на Arch Linux).
Из пакетов хоста нужны:

```bash
# компиляция
sudo pacman -S base-devel

# сборка ISO и диска (GRUB, файловые системы, утилиты дисков)
sudo pacman -S grub xorriso dosfstools mtools parted

# initramfs
sudo pacman -S dracut

# тестирование в виртуальной машине (KVM желателен)
sudo pacman -S qemu-system-x86
# доступ к /dev/kvm: добавить себя в группу kvm (после чего перелогиниться)

# дополнительное (сжатие, хеши)
sudo pacman -S zstd
```

Источники (ядро, busybox, coreutils, nano) скачиваются в `packages/`
и `kernel/` — при первой сборке загрузка занимает несколько минут.

---

## 2. Быстрый старт

```bash
# 1. ядро (один раз): kernel/linux-7.3.6/ собран, .config лежит рядом
#    Пересборка ядра (если меняли конфиг):
make -C kernel/linux-7.3.6 -j$(nproc)
make -C kernel/linux-7.3.6 modules_install INSTALL_MOD_PATH=kernel/modroot

# 2. kidinit (init-система, статическая сборка)
make -C kidinit STATIC=1

# 3. корневая файловая система (busybox + coreutils + nano + kidinit + /etc)
./results/mkrootfs.sh

# 4. initramfs (dracut)
./scripts/mkinitramfs.sh

# 5. ISO (GRUB: Legacy BIOS + UEFI)
./scripts/mkiso.sh

# 6. тест: BIOS
./scripts/qemu-bios.sh
#    или UEFI:
./scripts/qemu-uefi.sh

# 7. установочный диск (GPT + ESP + ext4, требуется sudo — см. п. 5)
./scripts/mkedisk.sh
```

Готовые артефакты:

| Файл | Что это |
|------|---------|
| `results/kios.iso` | загрузочный ISO (live-режим, корень = сам ISO) |
| `results/kios-disk.img` | загрузочный диск (GPT, корень ext4 на sda3) |
| `results/rootfs.tar.gz` | архив корневой ФС (детерминированный) |
| `results/initramfs.img` | initramfs (dracut, сжатие zstd) |

---

## 3. Карта каталогов: что трогать, что не трогать

### Можно трогать (это твой код и твои конфиги)

| Каталог/файл | Назначение |
|--------------|-----------|
| `kidinit/` | init-система (C). После правок: `make -C kidinit STATIC=1` |
| `kidinit/examples/etc/init.d/` | сервисы (mount-proc, net, console, …) — правь их здесь, mkrootfs копирует в rootfs |
| `kpm/` | пакетный менеджер (C) |
| `results/mkrootfs.sh` | сборка корневой ФС: `/etc`, пользователи, пакеты, права |
| `scripts/*.sh` | сборка initramfs, ISO, диска, запуск QEMU |
| `initramfs/dracut-kios.conf` | конфиг dracut (что входит в initramfs) |
| `kernel/linux-7.3.6/.config` | конфигурация ядра (после правки: пересборка + modules_install) |
| `installer/`, `packages/` | инсталлятор и исходники пакетов (Фаза 4/5) |
| `docs/`, `README*.md`, `ROADMAP.md` | документация и планы |

### Нежелательно трогать без понимания

| Каталог/файл | Почему |
|--------------|--------|
| `kernel/linux-7.3.6/` (кроме `.config`) | гигантское дерево upstream-ядра; свои изменения — только через `.config` или патчи, а не правкой файлов |
| `kernel/modroot/` | генерируется `modules_install`; правки затрутся при следующей установке |
| `packages/*/destdir`, `results/toolchain-root/` | промежуточные DESTDIR из сборок пакетов; восстанавливаются пересборкой |
| `results/rootfs/` | генерируется целиком `mkrootfs.sh` — ручные правки будут потеряны (правь `mkrootfs.sh` или `kidinit/examples/`) |
| `results/iso-root/`, `results/grub-boot/` | временные раскладки ISO/диска, пересоздаются `mkiso.sh`/`mkedisk.sh` |
| `results/kios.iso`, `results/kios-disk.img`, `results/initramfs.img` | собираются из исходников, не редактируются руками |
| `scripts/mkedisk.sh` без понимания порядка | чувствителен к порядку: losetup → mount → grub-install; ошибки дают неработающий загрузчик |

### Правило

> Хочешь изменить поведение системы — меняй **скрипт сборки**
> (`mkrootfs.sh`, `scripts/*`) или **исходники** (`kidinit/`, `kpm/`),
> затем пересобирай. Никогда не правь `results/rootfs/` вручную:
> следующая сборка всё сотрет.

---

## 4. Конфигурация, которую обычно меняют

- **Пароли/пользователи** — `results/mkrootfs.sh`, секция `/etc/passwd`,
  `/etc/shadow`, `/etc/group`. Хеши паролей — литералы с фиксированной
  солью (иначе сломается воспроизводимость rootfs.tar.gz).
  Текущий пароль root и пользователя `kios`: `zxc` (lab-система).
- **Сервисы** — `kidinit/examples/etc/init.d/*` (заголовки в стиле
  openrc-run: `# title:`, `# need:`, `# provide:`, `# retry:`).
- **Состав initramfs** — `initramfs/dracut-kios.conf` (список
  исключённых модулей; формат однострочный через `\` — dracut ищет
  модуль как « имя » с пробелами, многострочная запись не матчится).
- **Ядро** — `kernel/linux-7.3.6/.config`, затем `make olddefconfig`,
  пересборка и `modules_install` в `kernel/modroot`.
- **Пункты меню GRUB** — `scripts/mkiso.sh` (ISO) и генератор
  `grub.cfg` в `scripts/mkedisk.sh` (диск).

---

## 5. Нюансы, о которых важно знать

1. **`scripts/mkedisk.sh` сам перезапускается через sudo** — нужны
   права root: losetup с разделами и `grub-install`. Пароль спросит
   stdin (терминал или `echo <пароль> | ./scripts/mkedisk.sh`).
2. **`--boot-directory` только на целевом диске.** Если grub-install
   получит каталог на хостовом разделе, в `load.cfg` попадет UUID хоста,
   и GRUB в QEMU уйдет в rescue. Скрипт сам монтирует диск через
   `losetup -P` — не убирай этот шаг.
3. **`chown` снимает setuid/setgid.** Поэтому в `mkedisk.sh` после
   `chown -R 0:0` вручную возвращаются биты `sudo` (4755) и
   `unix_chkpwd` (6755). Если добавишь новый setuid-бинарник —
   добавь его и в этот список.
4. **dracut и PATH:** dracut перед `switch_root` восстанавливает
   исходный PATH ядра (без `/bin`). kidinit это компенсирует
   (`setup_path()` в `kidinit/kidinit.c`) — не удаляй эту функцию.
5. **PAM/NSS в минимальной системе:** sudo требует `/etc/pam.d/*`,
   модули `pam_unix` и др., **NSS** (`libnss_files.so.2`,
   `libnss_dns.so.2` — glibc грузит их через dlopen, ldd их не видит)
   и `unix_chkpwd`. Всё это копируется в `mkrootfs.sh`.
6. **Детерминизм:** rootfs.tar.gz собирается с фиксированным
   mtime/owner и заслуживает одинаковый sha256 при повторных сборках
   (проверяется: `./results/mkrootfs.sh && sha256sum results/rootfs.tar.gz`
   дважды). Новые хеши паролей — только с фиксированной солью.
7. **sudo и ISO:** на iso9660 setuid не работает, поэтому sudo
   проверяй на диске (`mkedisk.sh` → `qemu-bios.sh` c disk image),
   а не в live-ISO.

---

## 6. Тестирование

```bash
# ISO в Legacy BIOS (SeaBIOS → GRUB → dracut → kidinit)
./scripts/qemu-bios.sh

# ISO в UEFI (OVMF → GRUB → …)
./scripts/qemu-uefi.sh

# установочный диск (в QEMU: -drive file=results/kios-disk.img,format=raw -boot c)
# примеры команд в конце scripts/mkedisk.sh и в docs/PHASE1_STATUS.md
```

Ожидаемая картина: GRUB → загрузка ядра → dracut монтирует корень →
kidinit поднимает 5 сервисов (`итог: удачно=5, пропущено=0`) →
шелл `kios:/#`. Выключение: `poweroff -f`.

---

## 7. Статус проекта

- Фаза 1 (ядро, kidinit, загрузка BIOS/UEFI, ISO) — **завершена**
  (`docs/PHASE1_STATUS.md`).
- Фаза 2 (busybox, coreutils, nano, гибрид busybox/coreutils) — **завершена**.
- Установочный диск — **работает** (BIOS + UEFI).
- Фаза 3: пользователи + sudo — **работает**; пакетный менеджер kpm —
  в процессе (`kpm/`).
- Дальше: kpm (репозитории, сборка из исходников, kpm-port),
  кросстулчейн, инсталлятор и live-слой (Фаза 4), графика (Фаза 5).

Актуальные планы: `ROADMAP.md`.

# kios

**kios** — собственная Linux-операционная система, созданная в духе Linux-from-scratch.

> Английская версия: [README_EN.md](README_EN.md)

## Что это

Консольная x86_64-система с собственными компонентами:

| Компонент | Описание |
|---|---|
| **kidinit** | Собственная init-система (C) по философии OpenRC: SysV-runlevel'ы, **параллельный** запуск сервисов по графу зависимостей |
| **kpm** | Пакетный менеджер (C): сборка из исходников (в стиле AUR), своё репо, авто-зависимости, команда `kpm-port` для портирования чужих пакетов |
| **Инсталятор** | TUI-инсталлятор (C + ncurses) + live-режим в ISO |

## Ключевые решения

- **Платформа:** x86_64, разработка и тестирование в QEMU/KVM
- **Загрузка:** UEFI + Legacy BIOS, GRUB, initramfs через dracut
- **Ядро:** официальный стабильный релис kernel.org
- **libc:** glibc; **утилиты:** GNU coreutils; **shell:** bash
- **Файловая система:** Ext4, классическая структура каталогов
- **Пользователи:** полная мульти-юзерность + sudo
- **Сеть:** iwctl (iwd)
- **Формат пакета:** tar.zst + JSON-метаданные + .PKGINFO + deb-control
- **CI/CD:** GitHub Actions собирает ядро, пакеты и ISO
- **База:** «богатая» из коробки; графика — в Фазе 5 (лёгкий WM)

## Структура проекта

```
osas/
├── ROADMAP.md            # Общий план (фазы и принятые решения)
├── scripts/              # Скрипты сборки и тестовой загрузки
├── kernel/               # Исходники ядра Linux
├── kidinit/              # Init-система (C)
├── kpm/                  # Пакетный менеджер (C)
├── packages/             # Собранные пакеты (busybox и др.)
├── installer/            # TUI-инсталлятор (C + ncurses)
├── src/                  # Собственный код
├── docs/                 # Документация (рус + _EN)
└── results/              # Rootfs, логи, результаты тестов
```

## Быстрый старт

```bash
# 1. Ядро (собрано; пересборка после смены .config)
make -C kernel/linux-7.3.6 -j$(nproc)

# 2. kidinit (статическая сборка)
make -C kidinit STATIC=1

# 3. Корневая ФС (busybox + coreutils + nano + пользователи + sudo)
./results/mkrootfs.sh

# 4. initramfs (dracut) и ISO (GRUB: BIOS + UEFI)
./scripts/mkinitramfs.sh
./scripts/mkiso.sh

# 5. Загрузка в QEMU
./scripts/qemu-bios.sh        # Legacy BIOS
./scripts/qemu-uefi.sh        # UEFI (OVMF)

# 6. Установочный диск (сам перезапустится через sudo)
./scripts/mkedisk.sh
```

Подробное руководство по самостоятельной сборке (что можно трогать, что
нежелательно) — **[HOW_BUILD_ONESELF.md](HOW_BUILD_ONESELF.md)**
(EN: [HOW_BUILD_ONESELF_EN.md](HOW_BUILD_ONESELF_EN.md)).

## Фазы

1. **Ядро и загрузка** — ядро, kidinit, GRUB, загрузка до шелла ✅
2. **Базовые пакеты** — busybox, GNU coreutils, nano, тулчейн ✅
3. **Пользователи и kpm** — мульти-юзерность, sudo ✅, пакетный менеджер *(текущая)*
4. **Пользовательский опыт** — bash-конфиг, инсталлятор, live-ISO, документация
5. **Будущее** — графика (WM), звук, сеть, брендинг

Подробности — в [ROADMAP.md](ROADMAP.md).

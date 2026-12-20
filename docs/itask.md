# PCI, NVMe и JOSFS в JOS

## Запуск

Выполни `make qemu-nvme`. В мониторе JOS доступны `pci`, `nvme` и `fs help`.
Для нового пустого диска один раз выполни `fs mkfs nvme --erase`.
**Форматирование уничтожает данные.** Если диск уже размечен, сразу выполни `fs mount nvme`.

```
fs mount nvme
fs mkdir /docs
fs touch /docs/hello
fs write /docs/hello hello from JOS
fs cat /docs/hello
fs umount
```

Выход из QEMU - Ctrl+A, затем X. После перезапуска выполни `fs mount nvme` и `fs cat /docs/hello`.
Образ `disks/nvme.raw` сохраняется после `make clean`. Старый `obj/nvme.raw` переносится автоматически. Для другого диска укажи
`NVME_IMAGE` с путём к отдельному raw-образу вне `obj`.

## Устройство

- [PCI](../kern/pci.c) через 0xCF8 и 0xCFC обходит шины сегмента 0. Прошивка назначает BAR и IRQ.
- [Драйвер](../kern/nvme.c) работает с первым NVMe на QEMU q35. IRQ берется из PCI, первый активный NSID из ответа Identify.
  Глубина очередей ограничена 64 записями и возможностями контроллера.
  Ядро отправляет одну команду за раз. Контроллер переносит данные через DMA и вызывает IRQ.
- [JOSFS](../kern/fs/ondisk.h) хранит суперблок, битовые карты, таблицу inode и данные.
  [Блочный слой](../kern/fs/block.c) переводит блоки по 4096 байт в сектора диска
  и вызывает `read`, `write` и `flush` через [BlockDevice](../kern/block.h).

## Проверка

- `make test-fs-nvme` проверяет запись и чтение после перезапуска QEMU для секторов 512 и 4096 байт.
  Вариант `make test-fs-nvme-kasan` включает KASAN и UBSan с Clang 18. Для загрузчика IA32 добавь `ARCHS=IA32`.
- `make test-nvme` проверяет разные адреса PCI, очереди, IRQ и содержимое временных образов.
- `make test-ramdisk-san test-nvme-san` проверяет JOSFS и драйвер под ASan и UBSan в Linux.

![1797795565292](image/itask/1797795565292.png)

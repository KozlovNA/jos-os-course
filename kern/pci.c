#include <inc/assert.h>
#include <inc/mmu.h>
#include <inc/x86.h>
#include <kern/pci.h>

/* OSDev, Configuration Space Access Mechanism #1. Формат адреса и порты 0xCF8 и 0xCFC.
 * https://wiki.osdev.org/PCI */
/* CONFIG_ADDRESS (порт 0xCF8). Выбираем регистр перед обращением к 0xCFC.
 * [31 EN][30:24 нули][23:16 Bus][15:11 Device][10:8 Function][7:2 Register][1:0 00]
 * Пример для BAR0 устройства 00:04.0: 0x80000000 | (4 << 11) | 0x10 = 0x80002010. */
/* Порты PCI на x86. Через первый выбираем регистр, через второй читаем или пишем. */
#define PCI_CONFIG_ADDRESS 0xCF8      /* Порт выбора устройства и регистра PCI. */
#define PCI_CONFIG_DATA    0xCFC      /* Порт чтения и записи выбранного регистра. */
#define PCI_CONFIG_ENABLE  (1U << 31) /* Бит 31 разрешает доступ к конфигурации PCI. */
#define PCI_BUS_SHIFT      16         /* Номер шины занимает биты 23-16. */
#define PCI_DEVICE_SHIFT   11         /* Номер устройства занимает биты 15-11. */
#define PCI_FUNCTION_SHIFT 8          /* Номер функции занимает биты 10-8. */

/* NVMe 1.4b, раздел 2.1. Заголовок PCI, регистр Command, BAR и Interrupt Line.
 * https://nvmexpress.org/wp-content/uploads/NVM-Express-1_4b-2020.09.21-Ratified.pdf#page=21 */
/* Поля конфигурации PCI. Числа слева задают смещение в байтах от начала заголовка.
 * 0x04  [31:16 Status][15:0 Command]
 * 0x08  [31:24 Class][23:16 Subclass][15:8 Prog IF][7:0 Revision]
 * 0x10  [31:4 младшая часть адреса][3 Prefetchable][2:1 Type][0 IO]
 * 0x14  [31:0 старшая часть адреса для 64-битного BAR0]
 * 0x3C  [31:16 ...][15:8 Interrupt Pin][7:0 Interrupt Line]
 * Command (пишем только младшие 16 бит через outw):
 * [15:11 ...][10 INTx Disable][9:3 ...][2 Bus Master][1 Memory Space][0 ...]
 * Для DMA и MMIO ставим биты 2 и 1. Для прерываний сбрасываем бит 10. */
/* Смещения в конфигурационном пространстве PCI, в байтах. */
#define PCI_COMMAND        0x04       /* Регистр управления устройством занимает младшие 16 бит. */
#define PCI_CLASS_REV      0x08       /* Старшие 24 бита задают класс, младшие 8 - ревизию. */
#define PCI_BAR0           0x10       /* Младшая часть адреса регистров NVMe и флаги BAR. */
#define PCI_BAR1           0x14       /* Старшие 32 бита адреса для 64-битного BAR0. */
#define PCI_INTERRUPT_LINE 0x3C       /* Младший байт содержит номер IRQ, назначенный прошивкой. */

#define PCI_CLASS_SHIFT    8          /* Сдвиг вправо на 8 отбрасывает байт ревизии. */
#define PCI_MEMORY_ENABLE  (1U << 1)  /* Бит 1 разрешает доступ к регистрам через память (MMIO). */
#define PCI_BUS_MASTER     (1U << 2)  /* Бит 2 позволяет контроллеру самому обращаться к памяти (DMA). */
#define PCI_INTX_DISABLE   (1U << 10) /* Бит 10 запрещает INTx. Сбрасываем его для приёма IRQ. */
#define PCI_BAR_IO         (1U << 0)  /* Если бит 0 равен 1, BAR указывает на порты ввода-вывода. */
#define PCI_BAR_TYPE_MASK  (3U << 1)  /* Маска выделяет биты 2 и 1 с типом BAR памяти. */
#define PCI_BAR_64         (2U << 1)  /* Значение 0b10 в битах 2 и 1 означает 64-битный BAR. */
#define PCI_BAR_ADDR_MASK  0xFFFFFFF0U /* Маска убирает четыре младших бита с флагами BAR памяти. */

#define PCI_ID             0x00       /* Младшее слово содержит Vendor ID, старшее - Device ID. */
#define PCI_HEADER         0x0C       /* Байт Header Type расположен по смещению 0x0E. */
#define PCI_MULTIFUNCTION  (1U << 23) /* Бит 7 в Header Type разрешает поиск функций 1-7. */
#define PCI_NO_VENDOR      0xFFFFU    /* Пустой слот возвращает все единицы в Vendor ID. */
#define PCI_BUS_COUNT      256        /* 8 бит номера шины. */
#define PCI_SLOT_COUNT     32         /* 5 бит номера устройства. */
#define PCI_FUNCTION_COUNT 8          /* 3 бита номера функции. */

/* Выбираем 32-битный регистр. На одном CPU запрещаем IRQ до обращения к DATA,
 * чтобы обработчик не успел выбрать другой адрес в общем порту 0xCF8. */
static bool
pci_select(struct PciAddress addr, uint8_t offset) {
    assert(addr.slot < PCI_SLOT_COUNT && addr.function < PCI_FUNCTION_COUNT);
    uint32_t address = PCI_CONFIG_ENABLE
                     | ((uint32_t)addr.bus << PCI_BUS_SHIFT)
                     | ((uint32_t)addr.slot << PCI_DEVICE_SHIFT)
                     | ((uint32_t)addr.function << PCI_FUNCTION_SHIFT)
                     | (offset & ~3U);
    bool enabled = read_rflags() & FL_IF;
    asm volatile("cli" ::: "memory");
    outl(PCI_CONFIG_ADDRESS, address);
    return enabled;
}

/* Читаем выровненное слово из конфигурационного пространства функции PCI. */
uint32_t
pci_read32(struct PciAddress addr, uint8_t offset) {
    assert(!(offset & 3));
    bool enabled = pci_select(addr, offset);
    uint32_t value = inl(PCI_CONFIG_DATA);
    if (enabled) asm volatile("sti" ::: "memory");
    return value;
}

/* Бит 1 смещения выбирает младшую или старшую половину 32-битного регистра. */
void
pci_write16(struct PciAddress addr, uint8_t offset, uint16_t value) {
    assert(!(offset & 1));
    bool enabled = pci_select(addr, offset);
    outw(PCI_CONFIG_DATA + (offset & 2), value);
    if (enabled) asm volatile("sti" ::: "memory");
}

/* Проверяем все номера шин, включая шины за мостами, настроенными прошивкой.
 * Счётчик bus шире 8 бит, чтобы после шины 255 цикл завершился. */
void
pci_scan(PciVisitor visit, void *arg) {
    for (unsigned bus = 0; bus < PCI_BUS_COUNT; bus++) {
        for (unsigned slot = 0; slot < PCI_SLOT_COUNT; slot++) {
            unsigned functions = 1;
            for (unsigned fn = 0; fn < functions; fn++) {
                struct PciAddress addr = {(uint8_t)bus, (uint8_t)slot, (uint8_t)fn};
                uint32_t id = pci_read32(addr, PCI_ID);
                if ((uint16_t)id == PCI_NO_VENDOR) continue;

                /* У многофункционального устройства могут быть пропуски между функциями. */
                if (fn == 0 && (pci_read32(addr, PCI_HEADER) & PCI_MULTIFUNCTION))
                    functions = PCI_FUNCTION_COUNT;

                struct PciDevice dev = {
                    .addr = addr,
                    .vendor_id = (uint16_t)id,
                    .device_id = (uint16_t)(id >> 16),
                    .class_code = pci_read32(addr, PCI_CLASS_REV) >> PCI_CLASS_SHIFT,
                    .irq = (uint8_t)pci_read32(addr, PCI_INTERRUPT_LINE),
                };
                if (visit(&dev, arg)) return;
            }
        }
    }
}

/* Сохраняем найденную функцию до выхода из pci_scan(). */
static bool
match_class(const struct PciDevice *dev, void *arg) {
    struct PciDevice *result = arg;
    if (dev->class_code != result->class_code) return false;
    *result = *dev;
    return true;
}

/* Ищем первое совпадение всех трёх байтов кода класса. */
bool
pci_find_class(uint32_t class_code, struct PciDevice *out) {
    *out = (struct PciDevice){.class_code = class_code, .vendor_id = PCI_NO_VENDOR};
    pci_scan(match_class, out);
    return out->vendor_id != PCI_NO_VENDOR;
}

/* Возвращаем физический адрес MMIO или 0, если BAR0 не подходит. */
physaddr_t
pci_memory_bar0(const struct PciDevice *dev) {
    uint32_t low = pci_read32(dev->addr, PCI_BAR0);
    uint32_t type = low & PCI_BAR_TYPE_MASK;
    if ((low & PCI_BAR_IO) || (type && type != PCI_BAR_64)) return 0;
    physaddr_t base = low & PCI_BAR_ADDR_MASK;
    if (type == PCI_BAR_64)
        base |= (uint64_t)pci_read32(dev->addr, PCI_BAR1) << 32;
    return base;
}

/* Разрешаем доступ к памяти и прерывания INTx. Запись 16 бит сохраняет Status. */
void
pci_enable_mmio_dma_intx(const struct PciDevice *dev) {
    uint16_t command = (uint16_t)pci_read32(dev->addr, PCI_COMMAND);
    command |= PCI_MEMORY_ENABLE | PCI_BUS_MASTER;
    command &= (uint16_t)~PCI_INTX_DISABLE;
    pci_write16(dev->addr, PCI_COMMAND, command);
}

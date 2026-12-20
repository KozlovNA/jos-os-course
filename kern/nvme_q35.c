#include <inc/assert.h>
#include <inc/stdio.h>
#include <kern/nvme.h>
#include <kern/pci.h>

#define PCI_CLASS_NVME     0x010802   /* 01 - накопители, 08 - энергонезависимая память, 02 - NVMe. */
#define NVME_NSID 1U /* Первое пространство имён на диске QEMU. */

/* После успешного запуска указывает на интерфейс диска из nvme.c. */
const struct BlockDevice *storage_device;

/* Подключаем первый NVMe, найденный по классу PCI. Адрес слота задаёт QEMU. */
void
storage_init(void) {
    struct PciDevice dev;
    if (!pci_find_class(PCI_CLASS_NVME, &dev)) return;

    physaddr_t bar = pci_memory_bar0(&dev);
    /* Прошивка Q35 направляет INTx диска на одну из этих линий PIC. */
    if (!bar || (dev.irq != 10 && dev.irq != 11)) {
        warn("NVMe invalid Q35 BAR0=%p IRQ=%u", (void *)bar, dev.irq);
        return;
    }
    cprintf("PCI NVMe %02x:%02x.%x IRQ=%u\n",
            dev.addr.bus, dev.addr.slot, dev.addr.function, dev.irq);
    pci_enable_mmio_dma_intx(&dev);
    int rc = nvme_attach(bar, dev.irq, NVME_NSID, &storage_device);
    if (rc < 0)
        warn("NVMe initialization failed (%i)", rc);
    else
        nvme_dump();
}

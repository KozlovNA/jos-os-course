#include <inc/assert.h>
#include <inc/error.h>
#include <inc/x86.h>
#include <kern/nvme.h>

/* Temporary binding for QEMU -device nvme,addr=04.0. OVMF assigns BAR0
 * and routes INTx. Replace this file with the PCI enumerator in task 1. */
#define CONFIG_ADDRESS    0xcf8
#define CONFIG_DATA       0xcfc
#define Q35_NVME          (0x80000000U | (4U << 11))
#define NVME_CLASS        0x010802
#define PCI_COMMAND       0x04
#define PCI_CLASS_REV     0x08
#define PCI_BAR0          0x10
#define PCI_BAR1          0x14
#define PCI_INT_LINE      0x3c
#define PCI_MEMORY_ENABLE (1U << 1)
#define PCI_BUS_MASTER    (1U << 2)
#define PCI_INTX_DISABLE  (1U << 10)
#define PCI_BAR_IO        1U
#define PCI_BAR_TYPE      6U
#define PCI_BAR_64        4U

const struct BlockDevice *storage_device;

static uint32_t
q35_nvme_read(uint8_t offset) {
    outl(CONFIG_ADDRESS, Q35_NVME | offset);
    return inl(CONFIG_DATA);
}

void
storage_init(void) {
    if ((q35_nvme_read(PCI_CLASS_REV) >> 8) != NVME_CLASS) return;

    uint32_t low = q35_nvme_read(PCI_BAR0);
    uint8_t irq = (uint8_t)q35_nvme_read(PCI_INT_LINE);
    if ((low & PCI_BAR_IO) || ((low & PCI_BAR_TYPE) && (low & PCI_BAR_TYPE) != PCI_BAR_64) ||
        (irq != 10 && irq != 11)) {
        warn("NVMe invalid Q35 BAR0=%08x IRQ=%u", low, irq);
        return;
    }
    physaddr_t bar = low & ~0xfU;
    if ((low & PCI_BAR_TYPE) == PCI_BAR_64)
        bar |= (uint64_t)q35_nvme_read(PCI_BAR1) << 32;

    /* Write only the command halfword, preserving PCI status bits. */
    uint16_t command = (uint16_t)q35_nvme_read(PCI_COMMAND);
    outw(CONFIG_DATA, (uint16_t)((command | PCI_MEMORY_ENABLE | PCI_BUS_MASTER) & ~PCI_INTX_DISABLE));
    int rc = nvme_attach(bar, irq, 1, &storage_device);
    if (rc < 0)
        warn("NVMe initialization failed (%i)", rc);
    else
        nvme_dump();
}

#ifndef JOS_KERN_PCI_H
#define JOS_KERN_PCI_H

#include <inc/types.h>

/* Адрес одной функции PCI в сегменте 0. */
struct PciAddress {
    uint8_t bus, slot, function;
};

struct PciDevice {
    struct PciAddress addr;
    uint16_t vendor_id, device_id;
    uint32_t class_code; /* Класс, подкласс и интерфейс занимают по 8 бит. */
    uint8_t irq;
};

/* Обход останавливается, когда обработчик возвращает true.
 * Указатель dev действителен только во время вызова обработчика. */
typedef bool (*PciVisitor)(const struct PciDevice *dev, void *arg);
void pci_scan(PciVisitor visit, void *arg);
bool pci_find_class(uint32_t class_code, struct PciDevice *out);
uint32_t pci_read32(struct PciAddress addr, uint8_t offset);
void pci_write16(struct PciAddress addr, uint8_t offset, uint16_t value);
physaddr_t pci_memory_bar0(const struct PciDevice *dev);
void pci_enable_mmio_dma_intx(const struct PciDevice *dev);

#endif

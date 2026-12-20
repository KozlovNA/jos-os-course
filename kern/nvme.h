#ifndef JOS_KERN_NVME_H
#define JOS_KERN_NVME_H

#include <kern/block.h>

/* Подключаем диск один раз при загрузке, когда PCI уже разрешает MMIO, DMA и INTx. */
int nvme_attach(physaddr_t bar, uint8_t irq, uint32_t nsid, const struct BlockDevice **out);
void nvme_dump(void);
uint32_t nvme_irq_count(void);
uint32_t nvme_io_depth(void);

#endif

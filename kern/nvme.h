#ifndef JOS_KERN_NVME_H
#define JOS_KERN_NVME_H

#include <kern/block.h>

/* One boot-time attachment. The caller enables MMIO, bus mastering
 * and INTx, supplies the full BAR0 address, and selects a namespace. */
int nvme_attach(physaddr_t bar, uint8_t irq, uint32_t nsid, const struct BlockDevice **out);
void nvme_dump(void);
uint32_t nvme_irq_count(void);

#endif

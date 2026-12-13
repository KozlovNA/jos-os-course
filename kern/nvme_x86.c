#include <inc/error.h>
#include <kern/nvme_hw.h>
#include <kern/picirq.h>
#include <kern/pmap.h>
#include <kern/trap.h>

/* The lab 6 kernel image is reserved and physically contiguous. */
static struct NvmeDma dma;
static uint8_t disk_irq;

extern void nvme_thdlr(void);

void
nvme_interrupt(void) {
    nvme_handle_irq();
    pic_send_eoi(disk_irq);
}

int
nvme_wait_ready(volatile struct NvmeRegisters *regs, bool ready, uint64_t ticks) {
    uint64_t start = read_tsc();
    for (;;) {
        uint32_t status = regs->csts;
        if (ready && (status & NVME_CSTS_FATAL)) return -E_IO;
        if (!!(status & NVME_CSTS_READY) == ready) return 0;
        if (read_tsc() - start >= ticks) return -E_TIMEOUT;
        asm volatile("pause");
    }
}

int
nvme_attach(physaddr_t bar, uint8_t irq, uint32_t nsid, const struct BlockDevice **out) {
    if (!out) return -E_INVAL;
    *out = NULL;
    /* Early identity mappings only have the first PML4 slot available. */
    if (!bar || (bar & (PAGE_SIZE - 1)) || bar > (1ULL << PML4_SHIFT) - sizeof(struct NvmeRegisters) ||
        irq >= MAX_IRQS || irq == IRQ_SLAVE || !nsid || nsid == UINT32_MAX)
        return -E_INVAL;
    if ((read_rflags() & FL_IF) || idt[IRQ_OFFSET + irq].gd_p || disk_irq)
        return -E_BUSY;

    volatile struct NvmeRegisters *regs = mmio_map_region(bar, sizeof(*regs));
    if (!regs) return -E_NO_MEM;
#ifdef NVME_KASAN_OFFSET
    extern void nvme_kasan_mmio(uintptr_t va, size_t size);
    nvme_kasan_mmio((uintptr_t)regs, sizeof(*regs));
#endif
    disk_irq = irq;
    idt[IRQ_OFFSET + irq] = GATE(0, GD_KT, (uintptr_t)nvme_thdlr, 0);
    int rc = nvme_start(regs, irq, nsid, &dma, PADDR(&dma), out);
    if (rc < 0) {
        idt[IRQ_OFFSET + irq] = (struct Gatedesc){0};
        disk_irq = 0;
        return rc;
    }
    pic_irq_unmask(irq);
    return 0;
}

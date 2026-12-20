#include <inc/error.h>
#include <kern/nvme_hw.h>
#include <kern/picirq.h>
#include <kern/pmap.h>
#include <kern/trap.h>

/* В lab6 память образа ядра физически непрерывна и зарезервирована. */
static struct NvmeDma dma;
static uint8_t disk_irq;

extern void nvme_thdlr(void);

/* Обрабатывает ответ NVMe и только затем подтверждает прерывание контроллеру PIC. */
void
nvme_interrupt(void) {
    nvme_handle_irq();
    pic_send_eoi(disk_irq);
}

/* Ждёт нужного значения CSTS.RDY до ошибки или истечения таймаута в тактах TSC. */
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

/* Отображает регистры NVMe в память, подключает обработчик IRQ и запускает диск. */
int
nvme_attach(physaddr_t bar, uint8_t irq, uint32_t nsid, const struct BlockDevice **out) {
    if (!out) return -E_INVAL;
    *out = NULL;

    /* Ранние таблицы страниц допускают прямое отображение только в первом слоте PML4. */
    if (!bar || (bar & (PAGE_SIZE - 1)) || bar > (1ULL << PML4_SHIFT) - sizeof(struct NvmeRegisters) ||
        irq >= MAX_IRQS || irq == IRQ_SLAVE || !nsid || nsid == UINT32_MAX)
        return -E_INVAL;
    if ((read_rflags() & FL_IF) || idt[IRQ_OFFSET + irq].gd_p || disk_irq)
        return -E_BUSY;

    volatile struct NvmeRegisters *regs = mmio_map_region(bar, sizeof(*regs));
    if (!regs) return -E_NO_MEM;
#ifdef NVME_KASAN
    extern void nvme_kasan_mmio(uintptr_t va, size_t size);
    nvme_kasan_mmio((uintptr_t)regs, sizeof(*regs));
#endif
    disk_irq = irq;
    /* По этому вектору процессор перейдёт в nvme_thdlr из trapentry.S. */
    idt[IRQ_OFFSET + irq] = GATE(0, GD_KT, (uintptr_t)nvme_thdlr, 0);
    /* Ядру нужен виртуальный адрес dma, контроллеру - физический PADDR(&dma). */
    int rc = nvme_start(regs, irq, nsid, &dma, PADDR(&dma), out);
    if (rc < 0) {
        /* При ошибке запуска освобождаем вектор. */
        idt[IRQ_OFFSET + irq] = (struct Gatedesc){0};
        disk_irq = 0;
        return rc;
    }
    pic_irq_unmask(irq);
    return 0;
}

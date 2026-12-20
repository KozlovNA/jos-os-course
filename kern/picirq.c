/* See COPYRIGHT for copyright information. */

#include <inc/assert.h>
#include <inc/trap.h>
#include <inc/mmu.h>

#include <kern/picirq.h>

/* Current IRQ mask.
 * Initial IRQ mask has interrupt 2 enabled (for slave 8259A) */
static uint16_t irq_mask_8259A = 0xFFFF & ~(1 << IRQ_SLAVE);
static bool pic_initilalized;

static void
set_irq_mask(uint16_t mask) {
    outb(IO_PIC1_DATA, (uint8_t)mask);
    outb(IO_PIC2_DATA, (uint8_t)(mask >> 8));
}

static void
print_irq_mask(uint16_t mask) {
    cprintf("enabled interrupts:");
    for (int i = 0; i < 16; i++) {
        if (~mask & (1 << i))
            cprintf(" %d", i);
    }
    cprintf("\n");
}


/* Initialize the 8259A interrupt controllers. */
void
pic_init(void) {

    /* mask all interrupts */
    set_irq_mask(0xFFFF);

    /* Set up master (8259A-1) */

    /* ICW1: Initialize, wait for icw4 */
    outb(IO_PIC1_CMND, ICW1_INIT | ICW1_ICW4);
    /* ICW2:  Vector offset */
    outb(IO_PIC1_DATA, IRQ_OFFSET);
    /* ICW3:  bit mask of IR lines connected to slave PICs (master PIC),
     *        3-bit No of IR line at which slave connects to master(slave PIC) */
    outb(IO_PIC1_DATA, 1 << IRQ_SLAVE);
    /* ICW4: 8086 mode */
    outb(IO_PIC1_DATA, ICW4_8086);

    /* Set up slave (8259A-2) */

    /* ICW1 */
    outb(IO_PIC2_CMND, ICW1_INIT | ICW1_ICW4);
    /* ICW2 */
    outb(IO_PIC2_DATA, IRQ_OFFSET + 8);
    /* ICW3 */
    outb(IO_PIC2_DATA, IRQ_SLAVE);
    /* ICW4 */
    outb(IO_PIC2_DATA, ICW4_8086);

    /* OCW3 */
    /* Clear specific mask */
    outb(IO_PIC1_CMND, OCW3 | OCW3_SET);
    /* Read IRR by default */
    outb(IO_PIC1_CMND, OCW3 | OCW3_IRR);

    /* OCW3 */
    outb(IO_PIC2_CMND, OCW3 | OCW3_SET);
    outb(IO_PIC2_CMND, OCW3 | OCW3_IRR);

    pic_initilalized = 1;

    if (irq_mask_8259A != 0xFFFF)
        set_irq_mask(irq_mask_8259A);
    print_irq_mask(irq_mask_8259A);
}

void
pic_irq_mask(uint8_t irq) {
    irq_mask_8259A |= (1 << irq);
    if (pic_initilalized) {
        set_irq_mask(irq_mask_8259A);
        print_irq_mask(irq_mask_8259A);
    }
}

void
pic_irq_unmask(uint8_t irq) {
    irq_mask_8259A &= ~(1 << irq);
    if (pic_initilalized) {
        set_irq_mask(irq_mask_8259A);
        print_irq_mask(irq_mask_8259A);
    }
}

void
pic_send_eoi(uint8_t irq) {
    if (irq > 7) outb(IO_PIC2_CMND, PIC_EOI);
    outb(IO_PIC1_CMND, PIC_EOI);
}

/* OSDev, 8259 PIC. Связь двух контроллеров через IRQ 2, маски и подтверждение EOI.
 * https://wiki.osdev.org/8259_PIC */
/* Ждёт флаг от обработчика IRQ до истечения таймаута и восстанавливает маску PIC и IF.
 * Во время загрузки планировщик ещё не готов принять прерывание таймера. */
bool
pic_wait_irq(uint8_t irq, volatile bool *done, uint64_t timeout_ticks) {
    assert(irq < MAX_IRQS);
    bool enable = !(read_rflags() & FL_IF);
    if (enable) {
        uint16_t allowed = (uint16_t)(1U << irq);
        /* IRQ 8-15 идут со второго PIC через вход IRQ 2 первого PIC. */
        if (irq >= 8) allowed |= 1U << IRQ_SLAVE;
        /* В маске PIC единица запрещает линию, поэтому инвертируем набор разрешённых. */
        set_irq_mask((uint16_t)~allowed);
        asm volatile("sti" ::: "memory");
    }

    uint64_t start = read_tsc();
    /* CPU крутится в цикле с pause. Обработчик IRQ может изменить *done между проверками. */
    while (!*done && read_tsc() - start < timeout_ticks)
        asm volatile("pause" ::: "memory");

    if (enable) {
        asm volatile("cli" ::: "memory");
        set_irq_mask(irq_mask_8259A);
    }
    return *done;
}

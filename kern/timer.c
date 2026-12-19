#include <inc/types.h>
#include <inc/assert.h>
#include <inc/string.h>
#include <inc/memlayout.h>
#include <inc/stdio.h>
#include <inc/x86.h>
#include <inc/uefi.h>
#include <kern/timer.h>
#include <kern/kclock.h>
#include <kern/picirq.h>
#include <kern/trap.h>
#include <stdint.h>
#include <kern/pmap.h>

#define kilo      (1000ULL)
#define Mega      (kilo * kilo)
#define Giga      (kilo * Mega)
#define Tera      (kilo * Giga)
#define Peta      (kilo * Tera)
#define ULONG_MAX ~0UL

#if LAB <= 6
/* Early variant of memory mapping that does 1:1 aligned area mapping
 * in 2MB pages. You will need to reimplement this code with proper
 * virtual memory mapping in the future. */
void *
mmio_map_region(physaddr_t pa, size_t size) {
    void map_addr_early_boot(uintptr_t addr, uintptr_t addr_phys, size_t sz);
    const physaddr_t base_2mb = 0x200000;
    uintptr_t org = pa;
    size += pa & (base_2mb - 1);
    size += (base_2mb - 1);
    pa &= ~(base_2mb - 1);
    size &= ~(base_2mb - 1);
    map_addr_early_boot(pa, pa, size);
    return (void *)org;
}
void *
mmio_remap_last_region(physaddr_t pa, void *addr, size_t oldsz, size_t newsz) {
    return mmio_map_region(pa, newsz);
}
#endif

struct Timer timertab[MAX_TIMERS];
struct Timer *timer_for_schedule;

struct Timer timer_hpet0 = {
        .timer_name = "hpet0",
        .timer_init = hpet_init,
        .get_cpu_freq = hpet_cpu_frequency,
        .enable_interrupts = hpet_enable_interrupts_tim0,
        .handle_interrupts = hpet_handle_interrupts_tim0,
};

struct Timer timer_hpet1 = {
        .timer_name = "hpet1",
        .timer_init = hpet_init,
        .get_cpu_freq = hpet_cpu_frequency,
        .enable_interrupts = hpet_enable_interrupts_tim1,
        .handle_interrupts = hpet_handle_interrupts_tim1,
};

struct Timer timer_acpipm = {
        .timer_name = "pm",
        .timer_init = acpi_enable,
        .get_cpu_freq = pmtimer_cpu_frequency,
};

void
acpi_enable(void) {
    FADT *fadt = get_fadt();
    outb(fadt->SMI_CommandPort, fadt->AcpiEnable);
    while ((inw(fadt->PM1aControlBlock) & 1) == 0) /* nothing */ // уюеждаемс, что переключение на acpi произошло, читая какой то там бит какого то регистра
        ;
}

static bool
acpi_checksum_valid(const void *table, size_t length) {
    const uint8_t *bytes = table;
    uint8_t checksum = 0;
    for (size_t i = 0; i < length; i++)
        checksum = (uint8_t)(checksum + bytes[i]); /* ACPI sums modulo 256. */
    return checksum == 0;
}

static void *
acpi_find_table(const char *sign) {
    /*
     * This function performs lookup of ACPI table by its signature
     * and returns valid pointer to the table mapped somewhere.
     *
     * It is a good idea to checksum tables before using them.
     *
     * HINT: Use mmio_map_region/mmio_remap_last_region
     * before accessing table addresses
     * (Why mmio_remap_last_region is requrired?)
     * HINT: RSDP address is stored in uefi_lp->ACPIRoot https://uefi.org/specs/ACPI/6.6/05_ACPI_Software_Programming_Model.html
     * HINT: You may want to distunguish RSDT/XSDT
     */
    // LAB 5: Your code here:
    RSDP *rsdp = get_rsdp();
    if (rsdp == NULL)
        return NULL;

    bool use_xsdt = rsdp->Revision >= 2 && rsdp->XsdtAddress != 0;
    physaddr_t root_pa = use_xsdt ? rsdp->XsdtAddress : rsdp->RsdtAddress;
    if (root_pa == 0)
        return NULL;

    ACPISDTHeader *root = mmio_map_region(root_pa, sizeof(*root));
    const char *root_sign = use_xsdt ? "XSDT" : "RSDT";
    if (memcmp(root->Signature, root_sign, 4) != 0 ||
        root->Length < sizeof(*root))
        return NULL;

    size_t root_length = root->Length;
    root = mmio_remap_last_region(root_pa, root, sizeof(*root), root_length);
    if (!acpi_checksum_valid(root, root_length))
        return NULL;

    size_t entry_size = use_xsdt ? sizeof(uint64_t) : sizeof(uint32_t);
    size_t entries_length = root_length - sizeof(*root);
    if (entries_length % entry_size != 0)
        return NULL;

    const uint8_t *entries = (const uint8_t *)root + sizeof(*root);
    for (size_t i = 0; i < entries_length / entry_size; i++) {
        physaddr_t table_pa;
        if (use_xsdt) {
            uint64_t address;
            memcpy(&address, entries + i * entry_size, sizeof(address));
            table_pa = address;
        } else {
            uint32_t address;
            memcpy(&address, entries + i * entry_size, sizeof(address));
            table_pa = address;
        }
        if (table_pa == 0)
            continue;

        ACPISDTHeader *table = mmio_map_region(table_pa, sizeof(*table));
        if (memcmp(table->Signature, sign, 4) != 0 ||
            table->Length < sizeof(*table))
            continue;

        size_t table_length = table->Length;
        table = mmio_remap_last_region(table_pa, table, sizeof(*table), table_length);
        if (acpi_checksum_valid(table, table_length))
            return table;
    }

    return NULL;
}

RSDP *
get_rsdp(void) {
    // LAB 5: See ACPI 6.6, Table 5.3 (RSDP structure). https://uefi.org/sites/default/files/resources/ACPI_Spec_6.6.pdf#page=174
    EFI_PHYSICAL_ADDRESS acpi_root_ph_addr = uefi_lp->ACPIRoot;
    if (acpi_root_ph_addr == 0)
        return NULL;

    RSDP *rsdp = mmio_map_region(acpi_root_ph_addr, sizeof(RSDP));
    if (memcmp(rsdp->Signature, "RSD PTR ", 8) != 0)
        return NULL;

    if (!acpi_checksum_valid(rsdp, 20))
        return NULL;

    if (rsdp->Revision >= 2) {
        size_t length = rsdp->Length;
        if (length < sizeof(RSDP))
            return NULL;

        rsdp = mmio_remap_last_region(acpi_root_ph_addr, rsdp, sizeof(RSDP), length);
        if (!acpi_checksum_valid(rsdp, length))
            return NULL;
    }

    return rsdp;
}

/* Obtain and map FADT ACPI table address. */
FADT *
get_fadt(void) {
    // LAB 5: Your code here
    // (use acpi_find_table)
    // HINT: ACPI table signatures are
    //       not always as their names
    return acpi_find_table("FACP");
}

/* Obtain and map the HPET ACPI table. */
HPET *
get_hpet(void) {
    // LAB 5: Your code here
    // (use acpi_find_table)
    return acpi_find_table("HPET");
}

/* Getting physical HPET timer address from its table. */
HPETRegister *
hpet_register(void) {
    HPET *hpet_timer = get_hpet();
    if (!hpet_timer->address.address) panic("hpet is unavailable\n");

    uintptr_t paddr = hpet_timer->address.address;
    return mmio_map_region(paddr, sizeof(HPETRegister));
}

/* Debug HPET timer state. */
void
hpet_print_struct(void) {
    HPET *hpet = get_hpet();
    assert(hpet != NULL);
    cprintf("signature = %s\n", (hpet->h).Signature);
    cprintf("length = %08x\n", (hpet->h).Length);
    cprintf("revision = %08x\n", (hpet->h).Revision);
    cprintf("checksum = %08x\n", (hpet->h).Checksum);

    cprintf("oem_revision = %08x\n", (hpet->h).OEMRevision);
    cprintf("creator_id = %08x\n", (hpet->h).CreatorID);
    cprintf("creator_revision = %08x\n", (hpet->h).CreatorRevision);

    cprintf("hardware_rev_id = %08x\n", hpet->hardware_rev_id);
    cprintf("comparator_count = %08x\n", hpet->comparator_count);
    cprintf("counter_size = %08x\n", hpet->counter_size);
    cprintf("reserved = %08x\n", hpet->reserved);
    cprintf("legacy_replacement = %08x\n", hpet->legacy_replacement);
    cprintf("pci_vendor_id = %08x\n", hpet->pci_vendor_id);
    cprintf("hpet_number = %08x\n", hpet->hpet_number);
    cprintf("minimum_tick = %08x\n", hpet->minimum_tick);

    cprintf("address_structure:\n");
    cprintf("address_space_id = %08x\n", (hpet->address).address_space_id);
    cprintf("register_bit_width = %08x\n", (hpet->address).register_bit_width);
    cprintf("register_bit_offset = %08x\n", (hpet->address).register_bit_offset);
    cprintf("address = %08lx\n", (unsigned long)(hpet->address).address);
}

static volatile HPETRegister *hpetReg;
/* HPET timer period (in femtoseconds) */
static uint64_t hpetFemto = 0;
/* HPET timer frequency */
static uint64_t hpetFreq = 0;

/* HPET timer initialisation */
void
hpet_init() {
    if (hpetReg == NULL) {
        nmi_disable();
        hpetReg = hpet_register();
        uint64_t cap = hpetReg->GCAP_ID;
        hpetFemto = (uintptr_t)(cap >> 32);
        if (!(cap & HPET_LEG_RT_CAP)) panic("HPET has no LegacyReplacement mode");

        // cprintf("hpetFemto = %llu\n", hpetFemto);
        hpetFreq = (1 * Peta) / hpetFemto;
        // cprintf("HPET: Frequency = %d.%03dMHz\n", (uintptr_t)(hpetFreq / Mega), (uintptr_t)(hpetFreq % Mega));
        /* Enable ENABLE_CNF bit to enable timer */
        hpetReg->GEN_CONF |= HPET_ENABLE_CNF;
        nmi_enable();
    }
}

/* HPET register contents debugging. */
void
hpet_print_reg(void) {
    cprintf("GCAP_ID = %016lx\n", (unsigned long)hpetReg->GCAP_ID);
    cprintf("GEN_CONF = %016lx\n", (unsigned long)hpetReg->GEN_CONF);
    cprintf("GINTR_STA = %016lx\n", (unsigned long)hpetReg->GINTR_STA);
    cprintf("MAIN_CNT = %016lx\n", (unsigned long)hpetReg->MAIN_CNT);
    cprintf("TIM0_CONF = %016lx\n", (unsigned long)hpetReg->TIM0_CONF);
    cprintf("TIM0_COMP = %016lx\n", (unsigned long)hpetReg->TIM0_COMP);
    cprintf("TIM0_FSB = %016lx\n", (unsigned long)hpetReg->TIM0_FSB);
    cprintf("TIM1_CONF = %016lx\n", (unsigned long)hpetReg->TIM1_CONF);
    cprintf("TIM1_COMP = %016lx\n", (unsigned long)hpetReg->TIM1_COMP);
    cprintf("TIM1_FSB = %016lx\n", (unsigned long)hpetReg->TIM1_FSB);
    cprintf("TIM2_CONF = %016lx\n", (unsigned long)hpetReg->TIM2_CONF);
    cprintf("TIM2_COMP = %016lx\n", (unsigned long)hpetReg->TIM2_COMP);
    cprintf("TIM2_FSB = %016lx\n", (unsigned long)hpetReg->TIM2_FSB);
}

/* HPET main timer counter value. */
uint64_t
hpet_get_main_cnt(void) {
    return hpetReg->MAIN_CNT;
}

/* - Configure HPET timer 0 to trigger every 0.5 seconds on IRQ_TIMER line
 * - Configure HPET timer 1 to trigger every 1.5 seconds on IRQ_CLOCK line
 *
 * HINT To be able to use HPET as PIT replacement consult
 *      LegacyReplacement functionality in HPET spec.
 * HINT Don't forget to unmask interrupt in PIC */
void
hpet_enable_interrupts_tim0(void) {
    // LAB 5: Your code here
    // Timer configuration bits, HPET 1.0a, section 2.3.8:
    // https://www.intel.com/content/dam/www/public/us/en/documents/technical-specifications/software-developers-hpet-spec-1-0a.pdf#page=18
    // Periodic mode programming, section 2.3.9.2.2:
    // https://www.intel.com/content/dam/www/public/us/en/documents/technical-specifications/software-developers-hpet-spec-1-0a.pdf#page=21
    // LegacyReplacement routing, section 2.4.2.1:
    // https://www.intel.com/content/dam/www/public/us/en/documents/technical-specifications/software-developers-hpet-spec-1-0a.pdf#page=24
    if (hpetReg == NULL)                  // Проверяем, что hpet_init() отобразила регистры HPET.
        panic("HPET is not initialized"); // Без адреса регистров продолжать нельзя.

    uint64_t config = hpetReg->TIM0_CONF;                           // Читаем настройки и возможности компаратора 0.
    if (!(config & HPET_TN_PER_INT_CAP))                            // Бит 4: умеет ли он выдавать периодические прерывания?
        panic("HPET timer 0 does not support periodic interrupts"); // Иначе требуемый режим недоступен.

    uint64_t ticks = hpetFreq / 2;            // Частота в тиках/с; половина даёт интервал 0,5 с.
    if (ticks == 0)                           // Нулевой интервал нельзя записывать в компаратор.
        panic("HPET timer 0 period is zero"); // Сообщаем об ошибочной частоте HPET.

    hpetReg->GEN_CONF &= ~HPET_ENABLE_CNF; // Останавливаем общий счётчик на время настройки.
    hpetReg->MAIN_CNT = 0;                 // Начинаем отсчёт с нуля, чтобы первое совпадение было через 0,5 с.

    config &= ~(HPET_TN_INT_TYPE_CNF | HPET_TN_FSB_EN_CNF); // Выбираем фронт IRQ и доставку через PIC.
    config |= HPET_TN_TYPE_CNF | HPET_TN_INT_ENB_CNF;       // Включаем периодический режим и выдачу IRQ.
    hpetReg->TIM0_CONF = config;                            // Применяем режим к компаратору 0.
    hpetReg->TIM0_CONF = config | HPET_TN_VAL_SET_CNF;      // Разрешаем задать начальное значение сравнения.
    hpetReg->TIM0_COMP = ticks;                             // Первое совпадение и последующие интервалы: ticks тиков.

    hpetReg->GEN_CONF |= HPET_LEG_RT_CNF | HPET_ENABLE_CNF; // Направляем HPET 0 на IRQ0 и запускаем счётчик.
    pic_irq_unmask(IRQ_TIMER);                              // Разрешаем линии IRQ0 проходить через PIC к процессору.
}

void
hpet_enable_interrupts_tim1(void) {
    // LAB 5: Your code here
    // Timer configuration bits, HPET 1.0a, section 2.3.8:
    // https://www.intel.com/content/dam/www/public/us/en/documents/technical-specifications/software-developers-hpet-spec-1-0a.pdf#page=18
    // Periodic mode programming, section 2.3.9.2.2:
    // https://www.intel.com/content/dam/www/public/us/en/documents/technical-specifications/software-developers-hpet-spec-1-0a.pdf#page=21
    // LegacyReplacement routing, section 2.4.2.1:
    // https://www.intel.com/content/dam/www/public/us/en/documents/technical-specifications/software-developers-hpet-spec-1-0a.pdf#page=24
    if (hpetReg == NULL)                  // Проверяем, что hpet_init() отобразила регистры HPET.
        panic("HPET is not initialized"); // Без адреса регистров продолжать нельзя.

    uint64_t config = hpetReg->TIM1_CONF;                           // Читаем настройки и возможности компаратора 1.
    if (!(config & HPET_TN_PER_INT_CAP))                            // Бит 4: умеет ли он выдавать периодические прерывания?
        panic("HPET timer 1 does not support periodic interrupts"); // Иначе требуемый режим недоступен.

    uint64_t ticks = hpetFreq + hpetFreq / 2; // Одна секунда и ещё половина: 1,5 с в тиках.
    if (ticks == 0)                           // Нулевой интервал нельзя записывать в компаратор.
        panic("HPET timer 1 period is zero"); // Сообщаем об ошибочной частоте HPET.

    hpetReg->GEN_CONF &= ~HPET_ENABLE_CNF; // Останавливаем общий счётчик на время настройки.
    hpetReg->MAIN_CNT = 0;                 // Начинаем отсчёт с нуля, чтобы первое совпадение было через 1,5 с.

    config &= ~(HPET_TN_INT_TYPE_CNF | HPET_TN_FSB_EN_CNF); // Выбираем фронт IRQ и доставку через PIC.
    config |= HPET_TN_TYPE_CNF | HPET_TN_INT_ENB_CNF;       // Включаем периодический режим и выдачу IRQ.
    hpetReg->TIM1_CONF = config;                            // Применяем режим к компаратору 1.
    hpetReg->TIM1_CONF = config | HPET_TN_VAL_SET_CNF;      // Разрешаем задать начальное значение сравнения.
    hpetReg->TIM1_COMP = ticks;                             // Первое совпадение и последующие интервалы: ticks тиков.

    hpetReg->GEN_CONF |= HPET_LEG_RT_CNF | HPET_ENABLE_CNF; // Направляем HPET 1 на IRQ8 и запускаем счётчик.
    pic_irq_unmask(IRQ_CLOCK);                              // Разрешаем линии IRQ8 проходить через PIC к процессору.
}

void
hpet_handle_interrupts_tim0(void) {
    pic_send_eoi(IRQ_TIMER);
}

void
hpet_handle_interrupts_tim1(void) {
    pic_send_eoi(IRQ_CLOCK);
}

/* Calculate CPU frequency in Hz with the help with HPET timer.
 * HINT Use hpet_get_main_cnt function and do not forget about
 * about pause instruction. */
uint64_t
hpet_cpu_frequency(void) {
    static uint64_t cpu_freq;

    // LAB 5: Your code here
    // HPET 1.0a, sections 2.3.4 and 2.3.7 (counter width and tick period):
    // https://www.intel.com/content/dam/www/public/us/en/documents/technical-specifications/software-developers-hpet-spec-1-0a.pdf#page=11
    if (cpu_freq != 0) // Частоту уже измеряли: повторно ждать секунду не нужно.
        return cpu_freq;

    if (hpetReg == NULL || hpetFreq == 0) // Без работающего HPET время измерить нельзя.
        panic("HPET is not initialized");

    // Бит 13 GCAP_ID выбирает ширину общего счётчика: 64 бита, если он установлен, иначе 32.
    uint64_t counter_mask = (hpetReg->GCAP_ID & HPET_COUNT_SIZE_CAP) ? UINT64_MAX : UINT32_MAX;
    if (hpetFreq > counter_mask) // Секунда должна помещаться в один оборот счётчика.
        panic("HPET counter wraps in less than one second");

    uint64_t hpet_start = hpet_get_main_cnt(); // Запоминаем начало секунды по HPET.
    uint64_t tsc_start = read_tsc();           // Запоминаем, сколько тактов процессора уже прошло.
    while (((hpet_get_main_cnt() - hpet_start) & counter_mask) < hpetFreq)
        asm volatile("pause"); // Ждём секунду; маска учитывает переполнение 32-битного счётчика.

    cpu_freq = read_tsc() - tsc_start; // Тактов TSC за секунду = частота в герцах.

    return cpu_freq;
}

uint32_t
pmtimer_get_timeval(void) {
    FADT *fadt = get_fadt();
    return inl(fadt->PMTimerBlock);
}

/* Calculate CPU frequency in Hz with the help with ACPI PowerManagement timer.
 * HINT Use pmtimer_get_timeval function and do not forget that ACPI PM timer
 *      can be 24-bit or 32-bit. */
uint64_t
pmtimer_cpu_frequency(void) {
    static uint64_t cpu_freq;

    // LAB 5: Your code here
    // ACPI 6.6, FADT Flags (TMR_VAL_EXT) and PM_TMR:
    // https://uefi.org/specs/ACPI/6.6/05_ACPI_Software_Programming_Model.html
    // https://uefi.org/specs/ACPI/6.6/04_ACPI_Hardware_Specification.html
    if (cpu_freq != 0) // Частоту уже измеряли: повторно ждать секунду не нужно.
        return cpu_freq;

    FADT *fadt = get_fadt();                     // Из FADT берём адрес PM-таймера и его разрядность.
    if (fadt == NULL || fadt->PMTimerBlock == 0) // Без порта PM_TMR измерение невозможно.
        panic("ACPI PM timer is unavailable");

    uint32_t counter_mask = (fadt->Flags & (1u << 8)) ? UINT32_MAX : 0x00FFFFFFu; // TMR_VAL_EXT: 32 или 24 бита.
    uint32_t timer_start = pmtimer_get_timeval() & counter_mask;                  // Начальное значение PM-таймера.
    uint64_t tsc_start = read_tsc();                                              // Начальное значение счётчика тактов процессора.
    while (((pmtimer_get_timeval() - timer_start) & counter_mask) < PM_FREQ)
        asm volatile("pause"); // Ждём 3 579 545 тиков; маска учитывает переполнение счётчика.

    cpu_freq = read_tsc() - tsc_start; // За одну секунду TSC прошёл cpu_freq тактов.

    return cpu_freq;
}

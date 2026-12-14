/* Test-only Clang kernel-address runtime for the NVMe translation units.
 * Lab 6 has early page tables and a linker constructor list, but no KASAN
 * runtime. These tests run on the boot stack and use only static storage. */
#include <inc/string.h>
#include <kern/pmap.h>

#define SHADOW(va)          (((uintptr_t)(va) >> 3) + NVME_KASAN_OFFSET)
#define ASAN_GLOBAL_REDZONE 0xf9

/* Clang 18 compiler-rt, asan_interface_internal.h (__asan_global). */
struct AsanGlobal {
    uintptr_t address;
    size_t size, padded;
    uintptr_t metadata[5];
};

static size_t registered;

void
__asan_register_globals(const struct AsanGlobal *globals, size_t count) {
    for (size_t i = 0; i < count; i++) {
        const struct AsanGlobal *g = &globals[i];
        assert(g->size <= g->padded && !(g->address % 8) && !(g->padded % 8));
        uint8_t *shadow = (uint8_t *)SHADOW(g->address);
        size_t full = g->size / 8;
        if (g->size % 8) shadow[full++] = (uint8_t)(g->size % 8);
        memset(shadow + full, ASAN_GLOBAL_REDZONE, g->padded / 8 - full);
    }
    registered += count;
}

void
__asan_unregister_globals(const struct AsanGlobal *globals, size_t count) {
    for (size_t i = 0; i < count; i++)
        memset((void *)SHADOW(globals[i].address), 0, globals[i].padded / 8);
    registered -= count;
}

void
__asan_handle_no_return(void) {
    /* The only non-returning call from these files is panic(). */
    memset((void *)SHADOW(bootstack), 0, KERN_STACK_SIZE / 8);
}

#define ASAN_REPORT(op, width)                                                                     \
    void __asan_report_##op##width##_noabort(uintptr_t address) {                                  \
        panic("KASAN: " #op #width " at %p, pc %p", (void *)address, __builtin_return_address(0)); \
    }

#define ASAN_REPORTS(op)                                                                                    \
    ASAN_REPORT(op, 1)                                                                                      \
    ASAN_REPORT(op, 2)                                                                                      \
    ASAN_REPORT(op, 4)                                                                                      \
    ASAN_REPORT(op, 8)                                                                                      \
    ASAN_REPORT(op, 16)                                                                                     \
    void __asan_report_##op##_n_noabort(uintptr_t address, size_t size) {                                   \
        panic("KASAN: " #op " %zu bytes at %p, pc %p", size, (void *)address, __builtin_return_address(0)); \
    }

ASAN_REPORTS(load)
ASAN_REPORTS(store)

extern void map_addr_early_boot(uintptr_t va, uintptr_t pa, size_t size);

/* BAR0 is identity mapped in lab 6, possibly above 4 GiB. Its shadow
 * is always unpoisoned. Map only the pages covering these registers. */
void
nvme_kasan_mmio(uintptr_t va, size_t size) {
    uintptr_t start = ROUNDDOWN(SHADOW(va), HUGE_PAGE_SIZE);
    for (uintptr_t addr = start; addr <= SHADOW(va + size - 1); addr += HUGE_PAGE_SIZE)
        map_addr_early_boot(addr, PADDR(zero_page_raw), HUGE_PAGE_SIZE);
}

void
nvme_kasan_init(void) {
    extern char __text_start[], end[];
    extern void (*__ctors_start[])(void), (*__ctors_end[])(void);
    static _Alignas(HUGE_PAGE_SIZE) uint8_t shadow[2 * HUGE_PAGE_SIZE];

    /* The kernel image includes bootstack. Each 2 MiB shadow page covers
     * 16 MiB of real memory. Give the image its own writable shadow. */
    uintptr_t base = ROUNDDOWN(SHADOW(__text_start), HUGE_PAGE_SIZE);
    assert(SHADOW(end) <= base + sizeof(shadow));
    map_addr_early_boot(base, PADDR(shadow), sizeof(shadow));

    for (void (**ctor)(void) = __ctors_start; ctor < __ctors_end; ctor++)
        (*ctor)();
    assert(registered);
    cprintf("NVMe KASAN enabled for %zu globals\n", registered);
}

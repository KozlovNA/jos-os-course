/* Минимальная поддержка KASAN для тестов NVMe в JOS.
 * Clang добавляет проверки перед чтением и записью в коде драйвера.
 * Ядро выделяет память для этих проверок и обрабатывает сообщения об ошибках.
 * Сам контроллер переносит данные через DMA без участия CPU, поэтому такие
 * обращения проверки Clang не видят. */
#include <inc/string.h>
#include <kern/pmap.h>
#include <kern/nvme_kasan.h>

/* Документация Linux, Generic KASAN. Как кодируется доступность байтов в shadow memory.
 * https://docs.kernel.org/dev-tools/kasan.html#generic-kasan */
/* В shadow memory KASAN хранит по одному байту на каждые 8 байт памяти.
 * Сдвиг на 3 делит адрес на 8. Например, адреса 0x10-0x17 дают индекс 2.
 * К индексу прибавляем базовый адрес shadow memory. В kern/Makefrag этот адрес
 * передаётся Clang, чтобы его проверки находили именно нашу разметку. */
#define SHADOW(va)          (((uintptr_t)(va) >> 3) + NVME_KASAN_OFFSET)
#define ASAN_GLOBAL_REDZONE 0xf9

/* Интерфейс Clang 18. Формат __asan_global и прототипы функций регистрации.
 * https://github.com/llvm/llvm-project/blob/release/18.x/compiler-rt/lib/asan/asan_interface_internal.h */
/* Clang передаёт массив таких описаний при запуске конструкторов.
 * address - начало объекта, size - его размер, padded - размер вместе с защитной зоной.
 * Остальные поля сохраняем, чтобы шаг по массиву совпадал с форматом Clang 18. */
struct AsanGlobal {
    uintptr_t address;
    size_t size, padded;
    uintptr_t metadata[5];
};

static size_t registered;

/* Для каждого глобального объекта отмечает в shadow memory, какие байты доступны. */
void
__asan_register_globals(const struct AsanGlobal *globals, size_t count) {
    for (size_t i = 0; i < count; i++) {
        const struct AsanGlobal *g = &globals[i];
        /* Начало объекта и конец защитной зоны должны попадать на границы
         * групп по 8 байт. Сам объект может закончиться внутри группы. */
        assert(g->size <= g->padded && !(g->address % 8) && !(g->padded % 8));
        uint8_t *shadow = (uint8_t *)SHADOW(g->address);
        /* Пример для массива из 10 байт при padded = 32:
         * Байты памяти   0-7   8-15   16-23   24-31
         * shadow          00     02      f9      f9
         * 00 - доступны все 8 байт, 02 - только первые два, f9 - вся группа запрещена.
         * В shadow уже стоят нули, поэтому полные группы можно пропустить. */
        size_t full = g->size / 8;
        /* Остаток задаёт число доступных байт в начале неполной группы.
         * В примере это байты 8 и 9. После full++ переходим к следующей группе. */
        if (g->size % 8) shadow[full++] = (uint8_t)(g->size % 8);
        /* Заполняем остаток shadow значением 0xf9, чтобы KASAN заметил выход за границу массива. */
        memset(shadow + full, ASAN_GLOBAL_REDZONE, g->padded / 8 - full);
    }
    registered += count;
}

/* Снимает разметку при отмене регистрации объектов. */
void
__asan_unregister_globals(const struct AsanGlobal *globals, size_t count) {
    /* Берём padded, чтобы обнулить в shadow memory разметку и объекта, и защитной зоны. */
    for (size_t i = 0; i < count; i++)
        memset((void *)SHADOW(globals[i].address), 0, globals[i].padded / 8);
    registered -= count;
}

/* Сбрасывает разметку загрузочного стека в shadow memory перед вызовом panic(). */
void
__asan_handle_no_return(void) {
    /* Обычный выход из функции снял бы разметку её локальных переменных.
     * При вызове panic() такого выхода нет. В тесте используется один загрузочный стек. */
    memset((void *)SHADOW(bootstack), 0, KERN_STACK_SIZE / 8);
}

/* Обработчики Clang сообщают адрес ошибочного чтения или записи и место вызова. */
/* Оператор ## склеивает части имени, а # превращает аргумент в строку.
 * Например, ASAN_REPORT(store, 4) создаёт __asan_report_store4_noabort.
 * address указывает на место записи, а адрес возврата помогает найти вызов в коде. */
#define ASAN_REPORT(op, width)                                                                     \
    void __asan_report_##op##width##_noabort(uintptr_t address) {                                  \
        panic("KASAN: " #op #width " at %p, pc %p", (void *)address, __builtin_return_address(0)); \
    }

/* Для типичных размеров Clang выбирает обработчик по числу байт.
 * Для остальных размеров вызывает вариант с суффиксом _n_noabort и передаёт size. */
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

/* Настраивает shadow memory так, чтобы KASAN разрешал доступ к регистрам BAR0. */
void
nvme_kasan_mmio(uintptr_t va, size_t size) {
    /* Регистры устройства находятся вне образа ядра. Находим в shadow memory
     * байт для первого регистра и округляем его адрес вниз до начала страницы. */
    uintptr_t start = ROUNDDOWN(SHADOW(va), HUGE_PAGE_SIZE);
    /* va + size - 1 указывает на последний байт регистров. Все страницы
     * shadow memory для MMIO отображаем на одну физическую страницу нулей. Так проверка разрешает
     * доступ ко всей покрытой области и не проверяет границы отдельных регистров. */
    for (uintptr_t addr = start; addr <= SHADOW(va + size - 1); addr += HUGE_PAGE_SIZE)
        map_addr_early_boot(addr, PADDR(zero_page_raw), HUGE_PAGE_SIZE);
}

/* Настраивает shadow memory для ядра и запускает регистрацию глобальных объектов. */
void
nvme_kasan_init(void) {
    extern char __text_start[], end[];
    typedef void (*Constructor)(void);
    extern Constructor __ctors_start[];
    extern Constructor __ctors_end[];
    /* Две страницы по 2 МиБ дают 4 МиБ shadow memory. Этого хватает на 32 МиБ памяти ядра.
     * Здесь нужна отдельная память, так как конструкторы будут менять разметку. */
    static _Alignas(HUGE_PAGE_SIZE) uint8_t shadow[2 * HUGE_PAGE_SIZE];

    /* Символы __text_start и end задаёт компоновщик. После округления начала
     * проверяем, что массив shadow вмещает разметку всего ядра. */
    uintptr_t base = ROUNDDOWN(SHADOW(__text_start), HUGE_PAGE_SIZE);
    assert(SHADOW(end) <= base + sizeof(shadow));
    /* По виртуальному адресу base проверки Clang увидят физические страницы shadow. */
    map_addr_early_boot(base, PADDR(shadow), sizeof(shadow));

    /* Компоновщик собрал указатели на конструкторы в один массив.
     * Сначала подключаем shadow memory, затем вызываем конструкторы.
     * Они сразу записывают разметку через __asan_register_globals(). */
    for (Constructor *ctor = __ctors_start;
         ctor < __ctors_end;
         ctor++) {
        (*ctor)();
    }
    /* Если счётчик нулевой, тест мог бы пройти без регистрации глобальных объектов. */
    assert(registered);
    cprintf("NVMe KASAN enabled for %zu globals\n", registered);
}

#ifndef JOS_KERN_NVME_HW_H
#define JOS_KERN_NVME_HW_H

#include <kern/nvme.h>

/* NVMe 1.4b, раздел 3.1. Смещения регистров CAP, CC, CSTS, AQA, ASQ, ACQ и doorbell.
 * https://nvmexpress.org/wp-content/uploads/NVM-Express-1_4b-2020.09.21-Ratified.pdf#page=42 */
/* Раскладка регистров и записей очередей по NVMe 1.4 для x86. */
#define NVME_PAGE_SIZE        4096
/* На каждую очередь выделяем одну страницу. Глубину пары ограничивает SQ,
 * так как команда занимает 64 байта, а ответ только 16. */
#define NVME_QUEUE_DEPTH (NVME_PAGE_SIZE / sizeof(struct NvmeCommand))
#define NVME_ADMIN_QID        0
#define NVME_IO_QID           1
/* Смещения считаем от начала MMIO. Слева старшие биты, справа младшие.
 * Точками отмечены поля, которые драйвер пропускает.
 * CC (Controller Configuration, +0x14). Ядро записывает настройки.
 * [31:24 ...][23:20 IOCQES][19:16 IOSQES][15:11 ...][10:7 MPS][6:4 CSS][3:1 ...][0 EN]
 * IOSQES = 6 и IOCQES = 4 задают размер одной записи SQ и CQ в байтах:
 * 2^6 = 64 и 2^4 = 16. Количество записей задаётся отдельно.
 * MPS = 0 выбирает страницы по 4 КиБ, CSS = 0 выбирает команды NVM.
 * EN = 1 запускает контроллер, EN = 0 отключает. При запуске CC = 0x00460001. */
#define NVME_CC_ENABLE        (1U << 0)
#define NVME_CC_SQ_64         (6U << 16)
#define NVME_CC_CQ_16         (4U << 20)
/* CSTS (Controller Status, +0x1C). Контроллер сообщает своё состояние.
 * [31:2 ...][1 CFS][0 RDY]
 * После изменения CC.EN функция nvme_wait_ready() ждёт такого же значения RDY.
 * CFS = 1 означает критическую ошибку контроллера. */
#define NVME_CSTS_READY       (1U << 0)
#define NVME_CSTS_FATAL       (1U << 1)
/* CAP (Controller Capabilities, +0x00). Только чтение. Один регистр на 64 бита.
 * [63:52 ...][51:48 MPSMIN][47:45 ...][44:37 CSS][36 ...][35:32 DSTRD]
 * [31:24 TO ][23:16 ...   ][15:0 MQES]
 * MQES + 1 даёт максимум записей в очереди. В QEMU 0x07ff + 1 = 2048.
 * TO задаёт время ожидания смены CSTS.RDY в единицах по 500 мс.
 * DSTRD задаёт шаг между doorbell в байтах: 4 << DSTRD.
 * CSS перечисляет наборы команд. Бит 37 означает поддержку команд NVM.
 * MPSMIN задаёт минимальный размер страницы в байтах: 4096 << MPSMIN. */
#define NVME_CAP_NVM          (1ULL << 37)
#define NVME_CAP_MQES(cap)    ((uint16_t)(cap))
#define NVME_CAP_TIMEOUT(cap) ((uint8_t)((cap) >> 24))
#define NVME_CAP_STRIDE(cap)  (((cap) >> 32) & 0xf)
#define NVME_CAP_MPSMIN(cap)  (((cap) >> 48) & 0xf)

#define NVME_ADMIN_CREATE_SQ     0x01
#define NVME_ADMIN_CREATE_CQ     0x05
#define NVME_ADMIN_IDENTIFY      0x06
#define NVME_ADMIN_SET_FEATURES  0x09
#define NVME_FEATURE_QUEUE_COUNT 0x07
#define NVME_QUEUE_CONTIGUOUS    (1U << 0)
#define NVME_CQ_IRQ_ENABLE       (1U << 1)
#define NVME_IDENTIFY_NAMESPACE  0
#define NVME_IDENTIFY_CONTROLLER 1
#define NVME_IDENTIFY_ACTIVE_LIST 2
#define NVME_IO_FLUSH            0x00
#define NVME_IO_WRITE            0x01
#define NVME_IO_READ             0x02
#define NVME_CQE_PHASE           1U
#define NVME_CQE_STATUS_MASK     0x0ffeU

/* INTMS (+0x0C) и INTMC (+0x10) управляют одной маской прерываний.
 * [31:1 ...][0 вектор 0]
 * Для INTx запись 1 в INTMS запрещает прерывания, в INTMC разрешает.
 * Вектор 0 здесь используется даже при IRQ 10 на PIC.
 * AQA (+0x24) задаёт размеры двух административных очередей.
 * [31:28 ...][27:16 ACQS][15:12 ...][11:0 ASQS]
 * ACQS = глубина CQ - 1, ASQS = глубина SQ - 1.
 * Для двух очередей по 64 записи получаем AQA = 0x003f003f.
 * ASQ (+0x28) и ACQ (+0x30) хранят физические адреса начала очередей.
 * [63:12 номер страницы][11:0 нули при выравнивании на 4 КиБ]
 * Doorbell (с +0x1000). Для каждой пары очередей есть два регистра.
 * [31:16 ...][15:0 новый индекс]
 * Для очереди q пишем хвост SQ в doorbells[2*q*stride], а голову CQ
 * в doorbells[(2*q+1)*stride]. Здесь stride измеряется в словах по 4 байта. */
/* Регистры контроллера по адресу BAR0. Массив doorbells начинается со смещения 0x1000. */
struct NvmeRegisters {
    uint64_t cap;
    uint32_t vs, intms, intmc, cc, reserved, csts, nssr, aqa;
    uint64_t asq, acq;
    uint8_t padding[0x1000 - 0x38];
    uint32_t doorbells[NVME_PAGE_SIZE / sizeof(uint32_t)];
};

/* Запись SQ. Поле cid связывает команду с ответом, nsid выбирает пространство имён. */
struct NvmeCommand {
    uint8_t opcode, flags;
    uint16_t cid;
    uint32_t nsid;
    uint64_t reserved, metadata, prp1, prp2;
    uint32_t cdw10, cdw11, cdw12, cdw13, cdw14, cdw15;
};

/* Запись CQ. Младший бит status хранит фазу, следующие биты кодируют результат. */
struct NvmeCompletion {
    uint32_t result, reserved;
    uint16_t sq_head, sq_id, cid, status;
};

struct NvmeNamespace {
    uint64_t size, capacity, used;
    uint8_t features, last_format, format;
    uint8_t reserved[128 - 27];
    struct {
        uint16_t metadata_size;
        uint8_t data_shift, performance;
    } formats[16];
};

struct NvmeControllerInfo {
    uint8_t reserved[512];
    uint8_t sq_entry_size, cq_entry_size;
    uint16_t max_commands;
    uint32_t namespaces;
};

/* NVMe 1.4b, раздел 4.3. Как PRP1 указывает на физическую страницу данных.
 * https://nvmexpress.org/wp-content/uploads/NVM-Express-1_4b-2020.09.21-Ratified.pdf#page=69 */
/* Каждая очередь занимает непрерывную область с выравниванием по странице.
 * Команды используют общую страницу data, поэтому для данных хватает одного адреса PRP1. */
struct NvmeDma {
    _Alignas(NVME_PAGE_SIZE) struct NvmeCommand admin_sq[NVME_QUEUE_DEPTH];
    _Alignas(NVME_PAGE_SIZE) struct NvmeCompletion admin_cq[NVME_QUEUE_DEPTH];
    _Alignas(NVME_PAGE_SIZE) struct NvmeCommand io_sq[NVME_QUEUE_DEPTH];
    _Alignas(NVME_PAGE_SIZE) struct NvmeCompletion io_cq[NVME_QUEUE_DEPTH];
    _Alignas(NVME_PAGE_SIZE) union {
        uint8_t bytes[NVME_PAGE_SIZE];
        struct NvmeNamespace ns;
        uint32_t active_nsids[NVME_PAGE_SIZE / sizeof(uint32_t)];
        struct NvmeControllerInfo controller;
    } data;
};

_Static_assert(offsetof(struct NvmeRegisters, asq) == 0x28, "ASQ offset");
_Static_assert(offsetof(struct NvmeRegisters, doorbells) == 0x1000, "doorbell base");
_Static_assert(sizeof(struct NvmeCommand) == 64, "submission entry");
_Static_assert(sizeof(struct NvmeCompletion) == 16, "completion entry");
_Static_assert(offsetof(struct NvmeNamespace, formats) == 128, "LBAF offset");
_Static_assert(offsetof(struct NvmeControllerInfo, namespaces) == 516, "NN offset");
_Static_assert(sizeof(struct NvmeDma) == 5 * NVME_PAGE_SIZE, "DMA page budget");
_Static_assert(offsetof(struct NvmeDma, data) % NVME_PAGE_SIZE == 0, "DMA data alignment");

int nvme_start(volatile struct NvmeRegisters *regs, uint8_t irq,
               struct NvmeDma *dma, physaddr_t dma_pa, const struct BlockDevice **out);
int nvme_wait_ready(volatile struct NvmeRegisters *regs, bool ready, uint64_t ticks);
void nvme_handle_irq(void);

#endif

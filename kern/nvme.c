#include <inc/error.h>
#include <inc/stdio.h>
#include <inc/string.h>
#include <kern/nvme_hw.h>
#include <kern/picirq.h>
#include <kern/tsc.h>

/* SQ хранит команды ядра, CQ хранит ответы контроллера. */
struct NvmeQueue {
    struct NvmeCommand *sq;
    volatile struct NvmeCompletion *cq;
    volatile uint32_t *sq_tail, *cq_head;
    uint16_t id;
    uint32_t depth, tail, head;
    bool phase;
};

/* Общий буфер DMA допускает только одну активную команду на обе пары очередей. */
static struct {
    volatile struct NvmeRegisters *regs;
    struct NvmeDma *dma;
    physaddr_t dma_pa;
    struct NvmeQueue admin, io;
    struct NvmeQueue *volatile active;
    volatile struct NvmeCompletion last;
    volatile uint32_t interrupts;
    volatile bool done;
    uint16_t cid;
    uint8_t irq;
    uint32_t nsid, busy;
    uint64_t ready_ticks, command_ticks;
    bool online;
} disk;

static struct BlockDevice device;

/* Связывает пару очередей с памятью и регистрами уведомления контроллера. */
static void
init_queue(struct NvmeQueue *q, uint16_t id, struct NvmeCommand *sq,
           struct NvmeCompletion *cq, unsigned stride, uint32_t depth) {
    *q = (struct NvmeQueue){
            .id = id,
            .depth = depth,
            .sq = sq,
            .cq = cq,
            /* На каждую пару идут два регистра doorbell с шагом stride. */
            .sq_tail = &disk.regs->doorbells[(2 * id) * stride],
            .cq_head = &disk.regs->doorbells[(2 * id + 1) * stride],
            .phase = true, /* Изначально CQ заполнена нулями, первую запись ждём с фазой 1. */
    };
}

/* NVMe 1.4b, раздел 4.6. Формат ответа, идентификатор команды и бит фазы.
 * https://nvmexpress.org/wp-content/uploads/NVM-Express-1_4b-2020.09.21-Ratified.pdf#page=77 */
/* Забирает готовый ответ из CQ и сообщает ожидающей функции submit(), что команда завершилась. */
void
nvme_handle_irq(void) {
    struct NvmeQueue *q = disk.active;
    if (!q) return;
    volatile struct NvmeCompletion *entry = &q->cq[q->head];

    /* Линия IRQ может быть общей. Старая фаза означает, что нового ответа пока нет. */
    if ((entry->status & NVME_CQE_PHASE) != q->phase) return;
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    disk.last = *entry;
    if (++q->head == q->depth) {
        q->head = 0;
        /* После полного оборота отличаем новые записи от оставшихся в памяти старых. */
        q->phase = !q->phase;
    }
    disk.active = NULL;

    __atomic_thread_fence(__ATOMIC_RELEASE);
    /* Сообщаем контроллеру, что запись прочитана и её можно использовать снова. */
    *q->cq_head = q->head;
    disk.interrupts++;
    disk.done = true;
}

/* Запрещает новые запросы и ждёт, пока контроллер сбросит бит готовности. */
static int
disable_controller(void) {
    disk.online = false;
    disk.regs->intms = UINT32_MAX;
    disk.regs->cc = 0;
    return nvme_wait_ready(disk.regs, false, disk.ready_ticks);
}

/* NVMe 1.4b, разделы 4.1 и 4.2. Кольцевые очереди SQ и CQ, поля команды.
 * https://nvmexpress.org/wp-content/uploads/NVM-Express-1_4b-2020.09.21-Ratified.pdf#page=63 */
/* Отправляет одну команду в SQ, ждёт прерывания и проверяет результат из CQ. */
static int
submit(struct NvmeQueue *q, struct NvmeCommand cmd) {
    if (disk.regs->csts & NVME_CSTS_FATAL) return -E_IO;
    disk.cid = (uint16_t)(disk.cid + 1U);
    cmd.cid = disk.cid;
    q->sq[q->tail] = cmd;
    q->tail = (uint16_t)((q->tail + 1) % q->depth);
    disk.done = false;
    disk.active = q;

    __atomic_thread_fence(__ATOMIC_RELEASE);
    /* Запись в doorbell уведомляет контроллер, когда команда и данные уже в памяти. */
    *q->sq_tail = q->tail;
    /* На время ожидания обработчик IRQ может прервать этот код и выставить disk.done. */
    if (!pic_wait_irq(disk.irq, &disk.done, disk.command_ticks)) {
        disk.active = NULL;
        return -E_TIMEOUT;
    }
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    /* Сверяем номер очереди, идентификатор команды и статус выполнения. */
    if (disk.last.sq_id != q->id || disk.last.cid != cmd.cid ||
        disk.last.sq_head != q->tail || (disk.last.status & NVME_CQE_STATUS_MASK) ||
        (disk.regs->csts & NVME_CSTS_FATAL))
        return -E_IO;
    return 0;
}

/* NVMe 1.4b, раздел 5.15. Ответы Identify Controller и Identify Namespace.
 * https://nvmexpress.org/wp-content/uploads/NVM-Express-1_4b-2020.09.21-Ratified.pdf#page=161 */
/* Запрашивает описание контроллера или пространства имён в общей странице DMA. */
static int
identify(uint32_t selector, uint32_t nsid) {
    memset(&disk.dma->data, 0, sizeof(disk.dma->data));
    return submit(&disk.admin, (struct NvmeCommand){
                                       .opcode = NVME_ADMIN_IDENTIFY,
                                       .nsid = nsid,
                                       .prp1 = disk.dma_pa + offsetof(struct NvmeDma, data),
                                       .cdw10 = selector,
                               });
}

/* Проверяет формат записей очередей и определяет размер и количество секторов. */
static int
read_geometry(void) {
    int rc = identify(NVME_IDENTIFY_CONTROLLER, 0);
    if (rc < 0) return rc;
    const struct NvmeControllerInfo *info = &disk.dma->data.controller;
    if (!info->namespaces) return -E_NO_ENT;
    /* Размеры заданы степенями двойки. SQ занимает 2^6 байт на запись, CQ - 2^4. */
    if ((info->sq_entry_size & 0xf) != 6 || (info->cq_entry_size & 0xf) != 4)
        return -E_NO_SYS;

    /* CNS=2 возвращает активные NSID после указанного номера.
     * Берём первый из списка до того, как следующий Identify перезапишет data. */
    rc = identify(NVME_IDENTIFY_ACTIVE_LIST, 0);
    if (rc < 0) return rc;
    disk.nsid = disk.dma->data.active_nsids[0];
    if (!disk.nsid) return -E_NO_ENT;
    if (disk.nsid == UINT32_MAX) return -E_INVAL;
    rc = identify(NVME_IDENTIFY_NAMESPACE, disk.nsid);
    if (rc < 0) return rc;
    const struct NvmeNamespace *ns = &disk.dma->data.ns;
    if (!ns->size || !ns->capacity) return -E_NO_ENT;

    /* Поддерживаем первые 16 форматов без дополнительных метаданных. */
    unsigned index = ns->format & 0xf;
    if ((ns->format & 0x60) || index > ns->last_format || ns->formats[index].metadata_size)
        return -E_NO_SYS;
    unsigned shift = ns->formats[index].data_shift;
    if (shift < 9 || shift > 12) return -E_NO_SYS;
    device.sector_size = 1U << shift;
    device.sector_count = ns->size;
    return 0;
}

/* NVMe 1.4b, разделы 5.3 и 5.4. Создание CQ и SQ для ввода-вывода.
 * https://nvmexpress.org/wp-content/uploads/NVM-Express-1_4b-2020.09.21-Ratified.pdf#page=101 */
/* Создаёт очередь ответов CQ, затем очередь команд SQ со ссылкой на эту CQ. */
static int
create_io_queues(void) {
    /* Ноль в каждом поле Number of Queues означает одну очередь. */
    int rc = submit(&disk.admin, (struct NvmeCommand){
                                         .opcode = NVME_ADMIN_SET_FEATURES,
                                         .cdw10 = NVME_FEATURE_QUEUE_COUNT,
                                         .cdw11 = 0,
                                 });
    if (rc < 0) return rc;
    /* Старшие 16 бит хранят глубину минус один, младшие - номер очереди. */
    uint32_t size_and_id = ((disk.io.depth - 1) << 16) | NVME_IO_QID;
    rc = submit(&disk.admin, (struct NvmeCommand){
                                     .opcode = NVME_ADMIN_CREATE_CQ,
                                     .prp1 = disk.dma_pa + offsetof(struct NvmeDma, io_cq),
                                     .cdw10 = size_and_id,
                                     .cdw11 = NVME_QUEUE_CONTIGUOUS | NVME_CQ_IRQ_ENABLE,
                             });
    if (rc < 0) return rc;
    return submit(&disk.admin, (struct NvmeCommand){
                                       .opcode = NVME_ADMIN_CREATE_SQ,
                                       .prp1 = disk.dma_pa + offsetof(struct NvmeDma, io_sq),
                                       .cdw10 = size_and_id,
                                       .cdw11 = NVME_QUEUE_CONTIGUOUS | (NVME_IO_QID << 16),
                               });
}

/* NVMe 1.4b, разделы 6.8, 6.9 и 6.15. Команды Flush, Read и Write.
 * https://nvmexpress.org/wp-content/uploads/NVM-Express-1_4b-2020.09.21-Ratified.pdf#page=260 */
/* Отправляет одну команду чтения, записи или сброса кеша. */
static int
io_command(uint8_t opcode, uint64_t lba, uint32_t count) {
    struct NvmeCommand cmd = {.opcode = opcode, .nsid = disk.nsid};
    if (opcode != NVME_IO_FLUSH) {
        /* PRP1 содержит физический адрес буфера. Номер сектора делим на два слова. */
        cmd.prp1 = disk.dma_pa + offsetof(struct NvmeDma, data);
        cmd.cdw10 = (uint32_t)lba;
        cmd.cdw11 = (uint32_t)(lba >> 32);
        cmd.cdw12 = count - 1; /* Ноль означает передачу одного сектора. */
    }
    int rc = submit(&disk.io, cmd);
    if (rc < 0) {
        cprintf("NVMe opcode=%02x LBA=%lu failed (%i)\n", opcode, lba, rc);
        nvme_dump();

        disable_controller();
    }
    return rc;
}

/* Разбивает запрос на части по одной странице DMA и копирует данные в нужную сторону. */
static int
transfer(uint64_t lba, size_t count, void *dst, const void *src) {
    if ((!dst && !src) || !count || lba >= device.sector_count ||
        count > device.sector_count - lba || count > SIZE_MAX / device.sector_size)
        return -E_INVAL;
    /* Атомарно занимаем диск. Если он занят, сразу возвращаем ошибку. */
    if (xchg(&disk.busy, 1)) return -E_BUSY;

    uint8_t *output = dst;
    const uint8_t *input = src;
    size_t limit = NVME_PAGE_SIZE / device.sector_size;
    int rc = disk.online ? 0 : -E_IO;
    while (count && !rc) {
        uint32_t sectors = (uint32_t)MIN(count, limit);
        size_t bytes = sectors * device.sector_size;
        if (input) memcpy(disk.dma->data.bytes, input, bytes);
        rc = io_command(input ? NVME_IO_WRITE : NVME_IO_READ, lba, sectors);
        if (rc < 0) break;
        if (output) {
            memcpy(output, disk.dma->data.bytes, bytes);
            output += bytes;
        } else {
            input += bytes;
        }
        lba += sectors;
        count -= sectors;
    }
    __atomic_store_n(&disk.busy, 0, __ATOMIC_RELEASE);
    return rc;
}

/* Читает count секторов начиная с номера lba в буфер вызывающего кода. */
static int
nvme_read(uint64_t lba, size_t count, void *buffer) {
    return transfer(lba, count, buffer, NULL);
}

/* Записывает count секторов из буфера начиная с номера lba. */
static int
nvme_write(uint64_t lba, size_t count, const void *buffer) {
    return transfer(lba, count, NULL, buffer);
}

/* Просит контроллер сохранить данные из энергозависимого кеша на носитель. */
static int
nvme_flush(void) {
    /* Атомарно занимаем диск. Если он занят, сразу возвращаем ошибку. */
    if (xchg(&disk.busy, 1)) return -E_BUSY;
    int rc = disk.online ? io_command(NVME_IO_FLUSH, 0, 0) : -E_IO;
    __atomic_store_n(&disk.busy, 0, __ATOMIC_RELEASE);
    return rc;
}

/* NVMe 1.4b, раздел 7.6. Порядок запуска и остановки контроллера.
 * https://nvmexpress.org/wp-content/uploads/NVM-Express-1_4b-2020.09.21-Ratified.pdf#page=297 */
/* Запускает контроллер и при успехе возвращает через out интерфейс блочного устройства. */
int
nvme_start(volatile struct NvmeRegisters *regs, uint8_t irq,
           struct NvmeDma *dma, physaddr_t dma_pa, const struct BlockDevice **out) {
    *out = NULL;
    if (disk.regs) return -E_BUSY;
    if (dma_pa & (NVME_PAGE_SIZE - 1)) return -E_INVAL;
    uint64_t cap = regs->cap;
    if (!(cap & NVME_CAP_NVM) || NVME_CAP_MPSMIN(cap) != 0 ||
        NVME_CAP_MQES(cap) == 0)
        return -E_NO_SYS;

    /* CAP задаёт расстояние между соседними doorbell в степенях двойки по 4 байта. */
    unsigned stride = 1U << NVME_CAP_STRIDE(cap);
    if ((2 * NVME_IO_QID + 1) * stride >= NVME_PAGE_SIZE / sizeof(uint32_t))
        return -E_NO_SYS;

    disk.regs = regs;
    disk.irq = irq;
    disk.dma = dma;
    disk.dma_pa = dma_pa;
    uint64_t ticks = tsc_calibrate();
    disk.ready_ticks = (NVME_CAP_TIMEOUT(cap) + 1ULL) * (ticks / 2);
    disk.command_ticks = 5 * ticks;

    int rc = disable_controller();
    if (rc < 0) return rc;
    memset(dma, 0, sizeof(*dma));
    /* MQES хранит максимум минус один. Для Admin есть ещё предел поля AQA в 12 бит. */
    uint32_t io_depth = NVME_CAP_MQES(cap) + 1U;
    uint32_t admin_depth = MIN(io_depth, NVME_ADMIN_MAX_DEPTH);
    init_queue(&disk.admin, NVME_ADMIN_QID, dma->admin_sq, dma->admin_cq, stride, admin_depth);
    init_queue(&disk.io, NVME_IO_QID, dma->io_sq, dma->io_cq, stride, io_depth);
    /* Размеры и физические адреса административных очередей задаём до включения. */
    regs->aqa = ((admin_depth - 1) << 16) | (admin_depth - 1);
    regs->asq = dma_pa + offsetof(struct NvmeDma, admin_sq);
    regs->acq = dma_pa + offsetof(struct NvmeDma, admin_cq);
    regs->cc = NVME_CC_SQ_64 | NVME_CC_CQ_16 | NVME_CC_ENABLE;
    rc = nvme_wait_ready(regs, true, disk.ready_ticks);
    if (!rc) {
        regs->intmc = 1; /* Обе пары используют вектор 0 для INTx. */
        rc = read_geometry();
    }
    if (!rc) rc = create_io_queues();
    if (rc < 0) {
        nvme_dump();
        disable_controller();
        return rc;
    }
    device.read = nvme_read;
    device.write = nvme_write;
    device.flush = nvme_flush;
    disk.online = true;
    *out = &device; /* Через nvme_attach() этот адрес попадает в storage_device. */
    return 0;
}

/* Возвращает число обработанных завершений команд с момента запуска. */
uint32_t
nvme_irq_count(void) {
    return disk.interrupts;
}

/* Возвращает размер кольца ввода-вывода в записях. */
uint32_t
nvme_io_depth(void) {
    return disk.io.depth;
}

/* Выводит состояние контроллера, регистры и текущие позиции в очередях. */
void
nvme_dump(void) {
    if (!disk.regs) {
        cprintf("NVMe controller not attached\n");
        return;
    }
    cprintf("NVMe %s nsid=%u irq=%u interrupts=%u sectors=%lu sector_size=%u\n",
            disk.online ? "online" : "offline", disk.nsid, disk.irq,
            disk.interrupts, device.sector_count, device.sector_size);
    cprintf("  queue depth: admin=%u io=%u\n", disk.admin.depth, disk.io.depth);
    cprintf("  BAR=%p CAP=%016lx CC=%08x CSTS=%08x INTMS=%08x\n",
            (void *)disk.regs, disk.regs->cap, disk.regs->cc, disk.regs->csts, disk.regs->intms);
    cprintf("  admin SQ/CQ=%u/%u io SQ/CQ=%u/%u phase=%u last SQID=%u CID=%u status=%04x\n",
            disk.admin.tail, disk.admin.head, disk.io.tail, disk.io.head, disk.io.phase,
            disk.last.sq_id, disk.last.cid, disk.last.status);
}

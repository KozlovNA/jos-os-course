#ifndef JOS_KERN_NVME_HW_H
#define JOS_KERN_NVME_HW_H

#include <kern/nvme.h>

/* NVM Express 1.4, controller registers and queue entries on little-endian x86. */
#define NVME_PAGE_SIZE        4096
#define NVME_DEPTH            8
#define NVME_ADMIN_QID        0
#define NVME_IO_QID           1
#define NVME_CC_ENABLE        (1U << 0)
#define NVME_CC_SQ_64         (6U << 16)
#define NVME_CC_CQ_16         (4U << 20)
#define NVME_CSTS_READY       (1U << 0)
#define NVME_CSTS_FATAL       (1U << 1)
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
#define NVME_IO_FLUSH            0x00
#define NVME_IO_WRITE            0x01
#define NVME_IO_READ             0x02
#define NVME_CQE_PHASE           1U
#define NVME_CQE_STATUS_MASK     0x0ffeU

struct NvmeRegisters {
    uint64_t cap;
    uint32_t vs, intms, intmc, cc, reserved, csts, nssr, aqa;
    uint64_t asq, acq;
    uint8_t padding[0x1000 - 0x38];
    uint32_t doorbells[NVME_PAGE_SIZE / sizeof(uint32_t)];
};

struct NvmeCommand {
    uint8_t opcode, flags;
    uint16_t cid;
    uint32_t nsid;
    uint64_t reserved, metadata, prp1, prp2;
    uint32_t cdw10, cdw11, cdw12, cdw13, cdw14, cdw15;
};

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

/* One page per queue and a single bounce page. A command always fits in PRP1. */
struct NvmeDma {
    _Alignas(NVME_PAGE_SIZE) struct NvmeCommand admin_sq[NVME_DEPTH];
    _Alignas(NVME_PAGE_SIZE) struct NvmeCompletion admin_cq[NVME_DEPTH];
    _Alignas(NVME_PAGE_SIZE) struct NvmeCommand io_sq[NVME_DEPTH];
    _Alignas(NVME_PAGE_SIZE) struct NvmeCompletion io_cq[NVME_DEPTH];
    _Alignas(NVME_PAGE_SIZE) union {
        uint8_t bytes[NVME_PAGE_SIZE];
        struct NvmeNamespace ns;
        struct NvmeControllerInfo controller;
    } data;
};

_Static_assert(offsetof(struct NvmeRegisters, asq) == 0x28, "ASQ offset");
_Static_assert(offsetof(struct NvmeRegisters, doorbells) == 0x1000, "doorbell base");
_Static_assert(sizeof(struct NvmeCommand) == 64, "submission entry");
_Static_assert(sizeof(struct NvmeCompletion) == 16, "completion entry");
_Static_assert(offsetof(struct NvmeNamespace, formats) == 128, "LBAF offset");
_Static_assert(offsetof(struct NvmeControllerInfo, namespaces) == 516, "NN offset");
_Static_assert(sizeof(struct NvmeDma) == 5 * NVME_PAGE_SIZE, "queue page layout");

int nvme_start(volatile struct NvmeRegisters *regs, uint8_t irq, uint32_t nsid,
               struct NvmeDma *dma, physaddr_t dma_pa, const struct BlockDevice **out);
int nvme_wait_ready(volatile struct NvmeRegisters *regs, bool ready, uint64_t ticks);
void nvme_handle_irq(void);

#endif

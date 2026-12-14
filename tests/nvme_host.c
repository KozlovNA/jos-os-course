/* Feed the actual driver synthetic NVMe completions. Each scenario is a
 * fresh process, so failure cases never reuse a disabled controller. */
#include <assert.h>
#include <inc/error.h>
#include <inc/string.h>
#include <kern/nvme_hw.h>
#include <kern/picirq.h>
#include <kern/tsc.h>

#define DMA_PA    0x123400000ULL
#define TEST_LBA  0x123456789abcULL
#define TEST_NSID 3
#define STRIDE    2

static struct NvmeRegisters regs;
static struct NvmeDma dma;
static const struct BlockDevice *dev;
static const char *scenario;
static unsigned submitted[2];

uint64_t
tsc_calibrate(void) {
    return 1000000;
}

int
cprintf(const char *fmt, ...) {
    return 0;
}

int
nvme_wait_ready(volatile struct NvmeRegisters *r, bool ready, uint64_t ticks) {
    assert(r == &regs && ticks > 0);
    if (ready) {
        assert(r->cc == 0x460001 && r->aqa == 0x70007);
        assert(r->asq == DMA_PA && r->acq == DMA_PA + 4096);
        if (!strcmp(scenario, "not-ready")) return -E_TIMEOUT;
    } else {
        assert(!r->cc && r->intms == UINT32_MAX);
    }
    r->csts = ready ? NVME_CSTS_READY : 0;
    return 0;
}

static void
admin_command(const struct NvmeCommand *cmd, unsigned pos) {
    switch (pos) {
    case 0:
        assert(cmd->opcode == NVME_ADMIN_IDENTIFY && cmd->cdw10 == 1 && !cmd->nsid);
        assert(cmd->prp1 == DMA_PA + 4 * 4096);
        dma.data.controller.namespaces = TEST_NSID;
        dma.data.controller.sq_entry_size = 0x66;
        dma.data.controller.cq_entry_size = 0x44;
        break;
    case 1:
        assert(cmd->opcode == NVME_ADMIN_IDENTIFY && !cmd->cdw10 && cmd->nsid == TEST_NSID);
        dma.data.ns.size = dma.data.ns.capacity = TEST_LBA + 1;
        dma.data.ns.format = dma.data.ns.last_format = 1;
        dma.data.ns.formats[1].data_shift = 12;
        if (!strcmp(scenario, "metadata")) dma.data.ns.formats[1].metadata_size = 8;
        break;
    case 2:
        assert(cmd->opcode == NVME_ADMIN_SET_FEATURES && cmd->cdw10 == 7 && !cmd->cdw11);
        break;
    case 3:
        assert(cmd->opcode == NVME_ADMIN_CREATE_CQ && cmd->prp1 == DMA_PA + 3 * 4096);
        assert(cmd->cdw10 == 0x70001 && cmd->cdw11 == 3);
        break;
    case 4:
        assert(cmd->opcode == NVME_ADMIN_CREATE_SQ && cmd->prp1 == DMA_PA + 2 * 4096);
        assert(cmd->cdw10 == 0x70001 && cmd->cdw11 == 0x10001);
        break;
    default:
        assert(0);
    }
}

bool
pic_wait_irq(uint8_t irq, volatile bool *done, uint64_t ticks) {
    assert(irq == 10 && !*done && ticks > 0);
    unsigned id = dev ? 1 : 0;
    unsigned sequence = submitted[id]++;
    unsigned index = sequence % NVME_DEPTH;
    unsigned next = (index + 1) % NVME_DEPTH;
    const struct NvmeCommand *cmd = &(id ? dma.io_sq : dma.admin_sq)[index];
    struct NvmeCompletion *entry = &(id ? dma.io_cq : dma.admin_cq)[index];
    assert(regs.doorbells[2 * id * STRIDE] == next);
    assert(cmd->cid == (uint16_t)(submitted[0] + submitted[1]));

    /* An unrelated interrupt leaves the old phase and head unchanged. */
    nvme_handle_irq();
    assert(!*done && regs.doorbells[(2 * id + 1) * STRIDE] == index);
    if (!id) {
        admin_command(cmd, index);
    } else {
        assert(dev->flush() == -E_BUSY);
        assert(cmd->nsid == TEST_NSID && !cmd->prp2);
        if (cmd->opcode == NVME_IO_READ) {
            assert(cmd->cdw10 == 0x56789abc && cmd->cdw11 == 0x1234 && !cmd->cdw12);
            assert(cmd->prp1 == DMA_PA + 4 * 4096);
            memset(dma.data.bytes, 0x5a, sizeof(dma.data.bytes));
        } else {
            assert(cmd->opcode == NVME_IO_FLUSH && !cmd->prp1);
        }
        if (!strcmp(scenario, "timeout")) return false;
    }
    *entry = (struct NvmeCompletion){
            .sq_id = (uint16_t)id,
            .sq_head = (uint16_t)next,
            .cid = cmd->cid,
            .status = (uint16_t)(1U ^ ((sequence / NVME_DEPTH) & 1U)),
    };
    if (id && !strcmp(scenario, "cid")) entry->cid++;
    if (id && !strcmp(scenario, "error")) entry->status |= 2;
    nvme_handle_irq();
    assert(*done && regs.doorbells[(2 * id + 1) * STRIDE] == next);
    return true;
}

int
main(int argc, char **argv) {
    assert(argc == 2);
    scenario = argv[1];
    assert(nvme_start(&regs, 10, TEST_NSID, &dma, DMA_PA, &dev) == -E_NO_SYS);
    regs.cap = NVME_CAP_NVM | (1ULL << 32) | (NVME_DEPTH - 1);
    int rc = nvme_start(&regs, 10, TEST_NSID, &dma, DMA_PA, &dev);
    if (!strcmp(scenario, "metadata") || !strcmp(scenario, "not-ready")) {
        assert(rc == (!strcmp(scenario, "metadata") ? -E_NO_SYS : -E_TIMEOUT));
        assert(!dev && !regs.cc);
        return 0;
    }
    assert(!rc && dev->sector_size == 4096 && dev->sector_count == TEST_LBA + 1);
    uint8_t buffer[4096] = {0};
    rc = dev->read(TEST_LBA, 1, buffer);
    if (!strcmp(scenario, "read")) {
        assert(!rc);
        for (size_t i = 0; i < sizeof(buffer); i++) assert(buffer[i] == 0x5a);
        /* Reuse every CID, including zero, and both completion phases. */
        for (unsigned i = 0; i <= UINT16_MAX; i++) assert(!dev->flush());
        assert(nvme_irq_count() == 65542);
    } else {
        assert(rc == (!strcmp(scenario, "timeout") ? -E_TIMEOUT : -E_IO));
        for (size_t i = 0; i < sizeof(buffer); i++) assert(buffer[i] == 0);
        assert(!regs.cc && dev->read(TEST_LBA, 1, buffer) == -E_IO);
        assert(submitted[1] == 1);
    }
    return 0;
}

#include <inc/assert.h>
#include <inc/error.h>
#include <inc/mmu.h>
#include <inc/string.h>
#include <inc/x86.h>
#include <kern/nvme.h>

/* Only linked by the QEMU test targets. The host checks the entire image
 * independently, including the sectors immediately outside both writes. */
#define TEST_BYTES (16U * 1024 * 1024)
#define TEST_COUNT 11
#define TEST_LBA   17

void
nvme_test(void) {
    const struct BlockDevice *dev = storage_device;
    if (!dev) {
        cprintf("NVMe no data disk\n");
        outl(0xf4, 2);
        return;
    }

    static uint8_t input[TEST_COUNT * 4096 + 1];
    static uint8_t output[sizeof(input)];
    size_t size = dev->sector_size;
    assert(size == 512 || size == 4096);
    assert(dev->sector_count == TEST_BYTES / size);
    uint64_t last = dev->sector_count - 1;
    size_t length = TEST_COUNT * size;
    assert(nvme_irq_count() == 5);
    assert(dev->read(0, 1, output) == 0);
    assert(memcmp(output, "JOS-NVME-TEST", 13) == 0);

    uint32_t before = nvme_irq_count();
    assert(dev->read(0, 0, output) == -E_INVAL);
    assert(dev->read(0, 1, NULL) == -E_INVAL);
    assert(dev->write(last, 2, input) == -E_INVAL);
    assert(dev->read(UINT64_MAX, 1, output) == -E_INVAL);
    assert(dev->write(1, SIZE_MAX, input) == -E_INVAL);
    assert(nvme_irq_count() == before);

    /* Multi-command transfer, deliberately unaligned at both ends. */
    for (size_t i = 0; i < length; i++)
        input[i + 1] = (uint8_t)(i * 37 + i / size);
    assert(dev->write(TEST_LBA, TEST_COUNT, input + 1) == 0);
    assert(dev->flush() == 0);
    assert(dev->read(TEST_LBA, TEST_COUNT, output + 1) == 0);
    assert(!memcmp(input + 1, output + 1, length));
    size_t chunks = CEILDIV(length, 4096);
    assert(nvme_irq_count() == before + 2 * chunks + 1);

    /* Cross at least two CQ wraps, including a return to phase one. */
    for (unsigned i = 0; i < 17; i++) {
        unsigned offset = i % TEST_COUNT;
        assert(dev->read(TEST_LBA + offset, 1, output) == 0);
        assert(!memcmp(input + 1 + offset * size, output, size));
    }
    assert(!(read_rflags() & FL_IF));

    /* Also exercise the normal IF=1 path before scheduling starts. */
    asm volatile("sti" ::: "memory");
    memset(input, 0x5a, size);
    assert(dev->write(last, 1, input) == 0);
    assert(dev->flush() == 0);
    assert(dev->read(last, 1, output) == 0);
    assert(!memcmp(input, output, size));
    assert(read_rflags() & FL_IF);
    asm volatile("cli" ::: "memory");

    nvme_dump();
    cprintf("NVMe guest tests passed\n");
    outl(0xf4, 1);
}

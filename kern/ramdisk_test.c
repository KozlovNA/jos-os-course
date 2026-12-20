#include <inc/error.h>
#include <inc/string.h>
#include <kern/ramdisk.h>

#ifdef JOS_KERNEL
#include <inc/assert.h>
#include <inc/x86.h>
#include <kern/monitor.h>
#else
#include <assert.h>
#endif

/* Keep large buffers off the kernel stack and out of normal builds. */
static uint8_t storage[4 * 4096];
static uint8_t expected[sizeof(storage)];
static uint8_t buffer[sizeof(storage) + 2];

static void
test_geometry(void) {
    const struct BlockDevice *dev = NULL;
    assert(ramdisk_attach(NULL, sizeof(storage), 512, &dev) == -E_INVAL);
    assert(ramdisk_attach(storage, sizeof(storage), 512, NULL) == -E_INVAL);
    assert(ramdisk_attach(storage, 0, 512, &dev) == -E_INVAL);
    assert(ramdisk_attach(storage, 513, 512, &dev) == -E_INVAL);
    assert(ramdisk_attach(storage, SIZE_MAX - 511, 512, &dev) == -E_INVAL);
    assert(ramdisk_attach(storage, sizeof(storage), 0, &dev) == -E_INVAL);
    assert(ramdisk_attach(storage, sizeof(storage), 256, &dev) == -E_INVAL);
    assert(ramdisk_attach(storage, 3072, 1536, &dev) == -E_INVAL);
    assert(ramdisk_attach(storage, sizeof(storage), 8192, &dev) == -E_INVAL);
    assert(!dev);
}

static void
test_errors(const struct BlockDevice *dev) {
    const uint64_t end = dev->sector_count;
    const struct {
        uint64_t lba;
        size_t count;
    } invalid[] = {
            {0, 0},
            {end, 1},
            {end - 1, 2},
            {UINT64_MAX, 2},
            {1, SIZE_MAX},
            {0, SIZE_MAX / dev->sector_size + 1},
    };

    memset(buffer, 0x5a, sizeof(buffer));
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
        assert(dev->read(invalid[i].lba, invalid[i].count, buffer) == -E_INVAL);
        assert(dev->write(invalid[i].lba, invalid[i].count, buffer) == -E_INVAL);
    }
    assert(dev->read(0, 1, NULL) == -E_INVAL);
    assert(dev->write(0, 1, NULL) == -E_INVAL);
    void *wrap = (void *)(UINTPTR_MAX - 1);
    assert(dev->read(0, 1, wrap) == -E_INVAL);
    assert(dev->write(0, 1, wrap) == -E_INVAL);

    ramdisk_fail_next(RAMDISK_FAIL_WRITE);
    assert(dev->flush() == 0);
    assert(dev->write(end, 1, buffer) == -E_INVAL);
    assert(dev->write(0, 1, buffer) == -E_IO);
    assert(memcmp(storage, expected, sizeof(storage)) == 0);

    ramdisk_fail_next(RAMDISK_FAIL_READ);
    assert(dev->read(0, 1, buffer) == -E_IO);
    for (size_t i = 0; i < sizeof(buffer); i++) assert(buffer[i] == 0x5a);
    assert(dev->read(0, 1, buffer) == 0);
    assert(dev->write(0, 1, buffer) == 0);
    ramdisk_fail_next(RAMDISK_FAIL_FLUSH);
    assert(dev->flush() == -E_IO);
    assert(dev->flush() == 0);
}

static void
test_io(uint32_t size) {
    const struct BlockDevice *dev;
    const size_t count = sizeof(storage) / size;
    for (size_t i = 0; i < sizeof(storage); i++)
        storage[i] = expected[i] = (uint8_t)(i + i / size);

    assert(ramdisk_attach(storage, sizeof(storage), size, &dev) == 0);
    assert(dev->sector_size == size && dev->sector_count == count);
    assert(ramdisk_attach(buffer, size, size, &dev) == -E_BUSY);

    /* A misaligned transfer crossing sector boundaries must leave both
     * neighbors intact. Compare with the backing bytes independently. */
    uint8_t *payload = buffer + 1;
    size_t bytes = (count - 2) * size;
    for (size_t i = 0; i < bytes; i++)
        payload[i] = expected[size + i] = (uint8_t)(0xff - i - i / size);
    assert(dev->write(1, count - 2, payload) == 0);
    assert(memcmp(storage, expected, sizeof(storage)) == 0);
    memset(buffer, 0, sizeof(buffer));
    assert(dev->read(1, count - 2, payload) == 0);
    assert(memcmp(payload, expected + size, bytes) == 0);
    assert(dev->read(0, 1, payload) == 0);
    assert(memcmp(payload, expected, size) == 0);
    assert(dev->write(count - 1, 1, payload) == 0);
    memcpy(expected + sizeof(storage) - size, expected, size);
    assert(dev->flush() == 0);
    assert(dev->read(count - 1, 1, payload) == 0);
    assert(memcmp(payload, expected + sizeof(storage) - size, size) == 0);

    memset(buffer, 0x5a, sizeof(buffer));
    assert(dev->read(0, count, payload) == 0);
    assert(memcmp(payload, expected, sizeof(storage)) == 0);
    assert(buffer[0] == 0x5a && buffer[sizeof(buffer) - 1] == 0x5a);
    test_errors(dev);

    ramdisk_detach();
    assert(dev->read(0, 1, buffer) == -E_NO_ENT);
    assert(dev->write(0, 1, buffer) == -E_NO_ENT);
    assert(dev->flush() == -E_NO_ENT);
}

void
ramdisk_test(void) {
    extern void fs_block_test(void);
    extern void fs_layout_test(void);
    extern void fs_mkfs_test(void);
    extern void fs_volume_test(void);
    extern void fs_file_test(void);
    extern void fs_directory_test(void);
    extern void fs_stress_test(void);

    test_geometry();
    for (uint32_t size = 512; size <= 4096; size *= 2)
        test_io(size);
    fs_block_test();
    fs_layout_test();
    fs_mkfs_test();
    fs_volume_test();
    fs_file_test();
    fs_directory_test();
    fs_stress_test();
#ifdef JOS_KERNEL
    cprintf("RAM disk tests passed\n");
#ifdef FS_MONITOR_DEMO
    /* Explicit interactive test boot. All test devices are detached. */
    monitor(NULL);
#endif
    outl(0xf4, 0x10);
#endif
}

#ifndef JOS_KERNEL
int
main(void) {
    ramdisk_test();
    return 0;
}
#endif

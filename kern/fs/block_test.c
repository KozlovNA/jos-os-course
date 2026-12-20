#include <inc/error.h>
#include <inc/string.h>
#include <kern/fs/block.h>
#include <kern/ramdisk.h>

#ifdef JOS_KERNEL
#include <inc/assert.h>
#else
#include <assert.h>
#endif

/* Test-only storage. Keep the image and the unaligned I/O buffer off-stack. */
static uint8_t image[16 * FS_BLOCK_SIZE];
static uint8_t buffer[FS_BLOCK_SIZE + 2];

static void
test_block_io(uint32_t sector_size) {
    const struct BlockDevice *dev;
    /* Leave one sector missing from the last block. */
    size_t bytes = sizeof(image) - sector_size;
    size_t blocks = bytes / FS_BLOCK_SIZE;
    memset(image, 0x5a, sizeof(image));
    assert(ramdisk_attach(image, bytes, sector_size, &dev) == 0);
    assert(fs_block_count(dev) == blocks);

    uint8_t *payload = buffer + 1;
    for (size_t i = 0; i < FS_BLOCK_SIZE; i++) payload[i] = (uint8_t)(i + i / 512);
    assert(fs_block_write(dev, 0, payload) == 0);
    assert(fs_block_write(dev, blocks - 1, payload) == 0);

    /* Check physical offsets independently, including the unused tail. */
    size_t last = (blocks - 1) * FS_BLOCK_SIZE;
    assert(memcmp(image, payload, FS_BLOCK_SIZE) == 0);
    assert(memcmp(image + last, payload, FS_BLOCK_SIZE) == 0);
    for (size_t i = FS_BLOCK_SIZE; i < last; i++) assert(image[i] == 0x5a);
    for (size_t i = last + FS_BLOCK_SIZE; i < sizeof(image); i++) assert(image[i] == 0x5a);

    image[last] = 0xab;
    memset(buffer, 0x33, sizeof(buffer));
    assert(fs_block_read(dev, blocks - 1, payload) == 0);
    assert(memcmp(payload, image + last, FS_BLOCK_SIZE) == 0);
    assert(buffer[0] == 0x33 && buffer[sizeof(buffer) - 1] == 0x33);

    assert(fs_block_read(dev, blocks, payload) == -E_INVAL);
    assert(fs_block_write(dev, blocks, payload) == -E_INVAL);
    assert(fs_block_read(dev, 0, NULL) == -E_INVAL);
    assert(fs_block_write(dev, 0, NULL) == -E_INVAL);

    ramdisk_fail_next(RAMDISK_FAIL_READ);
    assert(fs_block_read(dev, 0, payload) == -E_IO);
    assert(memcmp(payload, image + last, FS_BLOCK_SIZE) == 0);
    ramdisk_fail_next(RAMDISK_FAIL_WRITE);
    assert(fs_block_write(dev, 1, payload) == -E_IO);
    for (size_t i = FS_BLOCK_SIZE; i < 2 * FS_BLOCK_SIZE; i++) assert(image[i] == 0x5a);
    ramdisk_detach();
}

/* A recording device exercises large LBAs without allocating a large image. */
static int
read_last_block(uint64_t lba, size_t count, void *dst) {
    assert(lba == (UINT64_MAX / 8 - 1) * 8 && count == 8 && dst == buffer);
    return -E_TIMEOUT;
}

static void
test_block_geometry(void) {
    struct BlockDevice dev = {
            .sector_count = UINT64_MAX,
            .sector_size = 512,
            .read = read_last_block,
    };
    assert(fs_block_count(&dev) == UINT64_MAX / 8);
    assert(fs_block_read(&dev, UINT64_MAX / 8 - 1, buffer) == -E_TIMEOUT);
    assert(fs_block_read(&dev, UINT64_MAX / 8, buffer) == -E_INVAL);
    assert(fs_block_read(&dev, UINT64_MAX / 8 + 1, buffer) == -E_INVAL);
    assert(fs_block_read(&dev, UINT64_MAX, buffer) == -E_INVAL);
    assert(fs_block_write(&dev, 0, buffer) == -E_INVAL);
    assert(fs_block_count(NULL) == 0);
    assert(fs_block_read(NULL, 0, buffer) == -E_INVAL);
    assert(fs_block_write(NULL, 0, buffer) == -E_INVAL);

    const uint32_t invalid[] = {0, 256, 768, 8192};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
        dev.sector_size = invalid[i];
        assert(fs_block_count(&dev) == 0);
        assert(fs_block_read(&dev, 0, buffer) == -E_INVAL);
    }
    dev.sector_size = 512;
    dev.sector_count = 7;
    assert(fs_block_count(&dev) == 0);
    assert(fs_block_read(&dev, 0, buffer) == -E_INVAL);
    dev.sector_count = 8;
    dev.read = NULL;
    assert(fs_block_count(&dev) == 1);
    assert(fs_block_read(&dev, 0, buffer) == -E_INVAL);
}

void
fs_block_test(void) {
    test_block_geometry();
    for (uint32_t size = 512; size <= 4096; size *= 2)
        test_block_io(size);
}

#include <inc/error.h>
#include <inc/string.h>
#include <kern/fs/fs.h>
#include <kern/fs/ondisk.h>
#include <kern/ramdisk.h>

#ifdef JOS_KERNEL
#include <inc/assert.h>
#else
#include <assert.h>
#endif

static uint8_t image[16 * FS_BLOCK_SIZE];

static void
check_fill(const uint8_t *start, size_t len, uint8_t value) {
    for (size_t i = 0; i < len; i++) assert(start[i] == value);
}

static void
check_bitmap(const uint8_t *map, uint32_t reserved, uint32_t count) {
    for (uint32_t i = 0; i < FS_BITS_PER_BLOCK; i++) {
        bool set = (map[i / 8] >> (i % 8)) & 1;
        assert(set == (i < reserved || i >= count));
    }
}

static void
check_image(uint32_t blocks) {
    struct FsSuperblock sb;
    memcpy(&sb, image, sizeof(sb));
    assert(fs_validate_layout(blocks, &sb) == 0);
    check_fill(image + sizeof(sb), FS_BLOCK_SIZE - sizeof(sb), 0);
    check_bitmap(image + FS_BLOCK_SIZE, 2, 64);
    check_bitmap(image + 2 * FS_BLOCK_SIZE, 4, blocks);

    const uint8_t *table = image + 3 * FS_BLOCK_SIZE;
    const struct FsInode root = {.type = FS_INODE_DIR};
    check_fill(table, sizeof(root), 0);
    assert(memcmp(table + sizeof(root), &root, sizeof(root)) == 0);
    check_fill(table + 2 * sizeof(root), FS_BLOCK_SIZE - 2 * sizeof(root), 0);
    /* No writes to free data, trailing sectors or bytes outside the device. */
    check_fill(image + 4 * FS_BLOCK_SIZE, sizeof(image) - 4 * FS_BLOCK_SIZE, 0xa5);
}

static void
test_format(uint32_t sector_size, size_t bytes) {
    const struct BlockDevice *dev;
    memset(image, 0xa5, sizeof(image));
    assert(ramdisk_attach(image, bytes, sector_size, &dev) == 0);
    assert(fs_format(dev) == 0);
    check_image((uint32_t)(bytes / FS_BLOCK_SIZE));

    /* Reformat a valid volume with dirty bitmaps and inode slots. */
    memset(image + FS_BLOCK_SIZE, 0xff, 3 * FS_BLOCK_SIZE);
    assert(fs_format(dev) == 0);
    check_image((uint32_t)(bytes / FS_BLOCK_SIZE));
    ramdisk_detach();
}

static void
test_invalid_device(void) {
    const struct BlockDevice *dev;
    memset(image, 0xa5, sizeof(image));
    assert(ramdisk_attach(image, sizeof(image), 512, &dev) == 0);
    assert(fs_format(NULL) == -E_INVAL);
    struct BlockDevice bad = *dev;
    bad.flush = NULL;
    assert(fs_format(&bad) == -E_INVAL);
    bad = *dev;
    bad.write = NULL;
    assert(fs_format(&bad) == -E_INVAL);
    bad = *dev;
    bad.read = NULL;
    assert(fs_format(&bad) == -E_INVAL);
    ramdisk_detach();
    assert(ramdisk_attach(image, 5 * FS_BLOCK_SIZE - 512, 512, &dev) == 0);
    assert(fs_format(dev) == -E_INVAL);
    check_fill(image, sizeof(image), 0xa5);
    ramdisk_detach();
}

/* Interpose on the RAM disk to fail each write or flush in turn. */
static const struct BlockDevice *ram;
static const int operations[] = {0, -1, 1, 2, 3, -1, 0, -1}; /* -1 is flush */
static size_t step, fail_at;

static int
test_write(uint64_t lba, size_t count, const void *src) {
    assert(step <= fail_at && count == 1 && operations[step] >= 0);
    assert(lba == (uint64_t)operations[step]);
    if (step++ == fail_at) ramdisk_fail_next(RAMDISK_FAIL_WRITE);
    return ram->write(lba, count, src);
}

static int
test_flush(void) {
    assert(step <= fail_at && operations[step] == -1);
    if (step++ == fail_at) ramdisk_fail_next(RAMDISK_FAIL_FLUSH);
    return ram->flush();
}

static void
test_format_errors(void) {
    assert(ramdisk_attach(image, sizeof(image), FS_BLOCK_SIZE, &ram) == 0);
    struct BlockDevice dev = *ram;
    dev.write = test_write;
    dev.flush = test_flush;
    const size_t total = sizeof(operations) / sizeof(operations[0]);
    for (fail_at = 0; fail_at < total; fail_at++) {
        assert(fs_format(ram) == 0);
        step = 0;
        assert(fs_format(&dev) == -E_IO);
        assert(step == fail_at + 1);
        /* The first failed write leaves the old header. The last failed
         * flush can leave the new one visible despite the error. */
        if (fail_at > 0 && fail_at < total - 1)
            check_fill(image, FS_BLOCK_SIZE, 0);
        else
            assert(memcmp(image, FS_MAGIC, sizeof(FS_MAGIC)) == 0);
    }
    ramdisk_detach();
}

/* Keep only the header, maps and first inode block of a large RAM disk.
 * The remaining 512 inode blocks must all be written as zeroes. */
static uint32_t next_inode_block;

static int
sparse_write(uint64_t lba, size_t count, const void *src) {
    assert(count == 1);
    if (lba < 9) return ram->write(lba, count, src);
    assert(lba == next_inode_block && lba < 521);
    check_fill(src, FS_BLOCK_SIZE, 0);
    next_inode_block++;
    return 0;
}

static void
test_large_format(void) {
    memset(image, 0xa5, sizeof(image));
    assert(ramdisk_attach(image, sizeof(image), FS_BLOCK_SIZE, &ram) == 0);
    struct BlockDevice dev = *ram;
    dev.write = sparse_write;
    dev.sector_count = 131073;
    next_inode_block = 9;
    assert(fs_format(&dev) == 0);
    assert(next_inode_block == 521);
    check_bitmap(image + FS_BLOCK_SIZE, 2, FS_BITS_PER_BLOCK);
    check_bitmap(image + 2 * FS_BLOCK_SIZE, 0, 64);
    check_bitmap(image + 3 * FS_BLOCK_SIZE, 521, FS_BITS_PER_BLOCK);
    check_fill(image + 4 * FS_BLOCK_SIZE, 3 * FS_BLOCK_SIZE, 0);
    check_bitmap(image + 7 * FS_BLOCK_SIZE, 0, 1);
    const struct FsInode root = {.type = FS_INODE_DIR};
    assert(memcmp(image + 8 * FS_BLOCK_SIZE + sizeof(root), &root, sizeof(root)) == 0);
    ramdisk_detach();
}

void
fs_mkfs_test(void) {
    test_invalid_device();
    test_format(FS_BLOCK_SIZE, 5 * FS_BLOCK_SIZE);
    for (uint32_t size = 512; size <= FS_BLOCK_SIZE; size *= 2)
        test_format(size, sizeof(image) - size);
    test_format_errors();
    test_large_format();
}

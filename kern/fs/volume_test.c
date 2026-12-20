#include <inc/error.h>
#include <inc/string.h>
#include <kern/fs/internal.h>
#include <kern/ramdisk.h>

#ifdef JOS_KERNEL
#include <inc/assert.h>
#else
#include <assert.h>
#endif

/* A small v1 image has one page per map and 64 inode slots. */
enum { BLOCKS = 20,
       INODE_MAP = 1,
       BLOCK_MAP = 2,
       TABLE = 3,
       DATA = 4 };
static uint8_t image[BLOCKS][FS_BLOCK_SIZE], before[BLOCKS][FS_BLOCK_SIZE];
static const struct BlockDevice *ram;

static void
expect_rejection(const struct BlockDevice *dev, int error) {
    memcpy(before, image, sizeof(image));
    assert(fs_mount(dev) == error);
    assert(fs_sync() == -E_NO_ENT);
    assert(memcmp(before, image, sizeof(image)) == 0);
}

static void
test_mount(void) {
    uint32_t number = UINT32_MAX;
    assert(fs_sync() == -E_NO_ENT && fs_unmount() == -E_NO_ENT);
    assert(fs_alloc_block(&number) == -E_NO_ENT && fs_free_block(DATA) == -E_NO_ENT);
    assert(fs_alloc_inode(FS_INODE_DIR, &number) == -E_NO_ENT && fs_free_inode(2) == -E_NO_ENT);
    assert(number == UINT32_MAX);

    memset(image, 0, sizeof(image));
    expect_rejection(NULL, -E_INVAL);
    expect_rejection(ram, -E_INVAL);
    assert(fs_format(ram) == 0);
    struct BlockDevice bad = *ram;
    bad.read = NULL;
    expect_rejection(&bad, -E_INVAL);
    bad = *ram;
    bad.write = NULL;
    expect_rejection(&bad, -E_INVAL);
    bad = *ram;
    bad.flush = NULL;
    expect_rejection(&bad, -E_INVAL);
    bad = *ram;
    bad.sector_count = 4 * (FS_BLOCK_SIZE / ram->sector_size);
    expect_rejection(&bad, -E_INVAL);
    bad = *ram;
    bad.sector_count--;
    expect_rejection(&bad, -E_INVAL);
    ramdisk_fail_next(RAMDISK_FAIL_READ);
    expect_rejection(ram, -E_IO);

    memcpy(before, image, sizeof(image));
    assert(fs_mount(ram) == 0);
    assert(fs_mount(ram) == -E_BUSY && fs_format(ram) == -E_BUSY);
    ramdisk_fail_next(RAMDISK_FAIL_FLUSH);
    assert(fs_sync() == -E_IO && fs_sync() == 0);
    ramdisk_fail_next(RAMDISK_FAIL_FLUSH);
    assert(fs_unmount() == -E_IO);
    assert(fs_mount(ram) == -E_BUSY && fs_format(ram) == -E_BUSY);
    assert(fs_unmount() == 0);
    assert(memcmp(before, image, sizeof(image)) == 0);
}

static void
flip_and_reject(uint32_t page, size_t byte, uint8_t mask) {
    image[page][byte] ^= mask;
    expect_rejection(ram, -E_INVAL);
    image[page][byte] ^= mask;
}

static void
test_corruption(void) {
    assert(fs_format(ram) == 0);
    for (size_t i = 0; i < sizeof(struct FsSuperblock); i++)
        flip_and_reject(0, i, 1);
    flip_and_reject(0, FS_BLOCK_SIZE - 1, 1);
    flip_and_reject(INODE_MAP, 0, 1);
    flip_and_reject(INODE_MAP, 0, 2);
    flip_and_reject(INODE_MAP, 0, 4);
    flip_and_reject(INODE_MAP, 8, 1);
    flip_and_reject(BLOCK_MAP, 0, 8);
    flip_and_reject(BLOCK_MAP, BLOCKS / 8, 1U << (BLOCKS % 8));
    flip_and_reject(BLOCK_MAP, FS_BLOCK_SIZE - 1, 128);
    flip_and_reject(TABLE, 0, 1);
    flip_and_reject(TABLE, sizeof(struct FsInode) + offsetof(struct FsInode, type), 3);
    flip_and_reject(TABLE, sizeof(struct FsInode), 1);
    flip_and_reject(TABLE, sizeof(struct FsInode) + offsetof(struct FsInode, direct), DATA);

    /* Construct a file using all direct links and one indirect entry. */
    struct FsInode file = {.type = FS_INODE_FILE, .size_bytes = FS_DIRECT_COUNT * FS_BLOCK_SIZE + 1};
    assert(fs_mount(ram) == 0);
    uint32_t number, last;
    assert(fs_alloc_inode(FS_INODE_FILE, &number) == 0 && number == 2);
    for (uint32_t i = 0; i < FS_DIRECT_COUNT; i++)
        assert(fs_alloc_block(&file.direct[i]) == 0);
    assert(fs_alloc_block(&file.indirect) == 0);
    assert(fs_alloc_block(&last) == 0);
    assert(fs_unmount() == 0);
    size_t offset = number * sizeof(file);
    memcpy(image[TABLE] + offset, &file, sizeof(file));
    memcpy(image[file.indirect], &last, sizeof(last));
    assert(fs_mount(ram) == 0);
    assert(fs_free_inode(number) == -E_BUSY);
    assert(fs_unmount() == 0);

    flip_and_reject(INODE_MAP, 0, 4);
    flip_and_reject(TABLE, offset + offsetof(struct FsInode, type), 8);
    flip_and_reject(TABLE, offset + 7, 128);
    size_t direct = offset + offsetof(struct FsInode, direct);
    flip_and_reject(TABLE, direct, DATA ^ TABLE);
    flip_and_reject(TABLE, direct, DATA ^ BLOCKS);
    flip_and_reject(TABLE, direct, DATA ^ (DATA + 1));
    flip_and_reject(TABLE, offset + offsetof(struct FsInode, indirect), file.indirect);
    flip_and_reject(BLOCK_MAP, 0, 1U << DATA);
    flip_and_reject(BLOCK_MAP, last / 8, 1U << (last % 8));
    flip_and_reject(file.indirect, 0, last ^ file.indirect);
    flip_and_reject(file.indirect, 0, last ^ DATA);
    flip_and_reject(file.indirect, 0, last);
    flip_and_reject(file.indirect, sizeof(last), last);

    /* Третий inode сам по себе корректен, но берет чужой блок.
     * Проверяем прямую ссылку, таблицу адресов и данные из таблицы. */
    image[INODE_MAP][0] |= 1U << 3;
    struct FsInode other = {.type = FS_INODE_FILE, .size_bytes = 1};
    uint32_t shared[] = {file.direct[0], file.indirect, last};
    for (size_t i = 0; i < sizeof(shared) / sizeof(shared[0]); i++) {
        other.direct[0] = shared[i];
        memcpy(image[TABLE] + 3 * sizeof(other), &other, sizeof(other));
        expect_rejection(ram, -E_INVAL);
    }
}

static void
test_exhaustion(void) {
    memset(image, 0xa5, sizeof(image));
    assert(fs_format(ram) == 0 && fs_mount(ram) == 0);
    uint32_t number = UINT32_MAX;
    assert(fs_alloc_block(NULL) == -E_INVAL);
    assert(fs_alloc_inode(FS_INODE_FILE, NULL) == -E_INVAL);
    assert(fs_alloc_inode(FS_INODE_FREE, &number) == -E_INVAL);
    assert(fs_free_inode(0) == -E_INVAL && fs_free_inode(FS_ROOT_INODE) == -E_INVAL);
    assert(fs_free_inode(FS_INODES_PER_BLOCK) == -E_INVAL && fs_free_inode(UINT32_MAX) == -E_INVAL);
    for (uint32_t i = 0; i < DATA; i++) assert(fs_free_block(i) == -E_INVAL);
    assert(fs_free_block(BLOCKS) == -E_INVAL && fs_free_block(UINT32_MAX) == -E_INVAL);
    assert(number == UINT32_MAX);

    for (uint32_t i = DATA; i < BLOCKS; i++) {
        assert(fs_alloc_block(&number) == 0 && number == i);
        for (size_t j = 0; j < FS_BLOCK_SIZE; j++) assert(image[i][j] == 0);
    }
    assert(fs_alloc_block(&number) == -E_NO_MEM && number == BLOCKS - 1);
    for (uint32_t i = 2; i < FS_INODES_PER_BLOCK; i++) {
        assert(fs_alloc_inode(FS_INODE_FILE, &number) == 0 && number == i);
        const struct FsInode file = {.type = FS_INODE_FILE};
        assert(memcmp(image[TABLE] + i * sizeof(file), &file, sizeof(file)) == 0);
    }
    assert(fs_unmount() == 0 && fs_mount(ram) == 0);
    assert(fs_alloc_inode(FS_INODE_DIR, &number) == -E_NO_MEM && number == FS_INODES_PER_BLOCK - 1);
    assert(fs_alloc_block(&number) == -E_NO_MEM);
    memset(before[0], 0x5a, FS_BLOCK_SIZE);
    assert(fs_block_write(ram, 9, before[0]) == 0);
    assert(fs_free_block(9) == 0 && fs_free_block(9) == -E_INVAL);
    assert(fs_free_inode(31) == 0 && fs_free_inode(31) == -E_INVAL);
    assert(fs_unmount() == 0 && fs_mount(ram) == 0);
    assert(fs_alloc_block(&number) == 0 && number == 9);
    for (size_t j = 0; j < FS_BLOCK_SIZE; j++) assert(image[9][j] == 0);
    assert(fs_alloc_inode(FS_INODE_DIR, &number) == 0 && number == 31);
    const struct FsInode dir = {.type = FS_INODE_DIR};
    assert(memcmp(image[TABLE] + number * sizeof(dir), &dir, sizeof(dir)) == 0);
    for (uint32_t i = DATA; i < BLOCKS; i++) assert(fs_free_block(i) == 0);
    for (uint32_t i = 2; i < FS_INODES_PER_BLOCK; i++) assert(fs_free_inode(i) == 0);
    assert(fs_unmount() == 0 && fs_mount(ram) == 0);
    assert(fs_unmount() == 0);
}

/* Simulate a device that reports failure after transferring one sector. */
static uint32_t failed_page, failures;

static int
partial_write(uint64_t lba, size_t count, const void *src) {
    if (failures && lba == failed_page * (FS_BLOCK_SIZE / ram->sector_size)) {
        failures--;
        assert(count > 1 && ram->write(lba, 1, src) == 0);
        return -E_IO;
    }
    return ram->write(lba, count, src);
}

static void
test_errors(void) {
    struct BlockDevice dev = *ram;
    dev.write = partial_write;
    assert(fs_format(ram) == 0 && fs_mount(&dev) == 0);
    uint32_t block = UINT32_MAX, number = UINT32_MAX;
    ramdisk_fail_next(RAMDISK_FAIL_READ);
    assert(fs_alloc_block(&block) == -E_IO);
    ramdisk_fail_next(RAMDISK_FAIL_WRITE);
    assert(fs_alloc_block(&block) == -E_IO);
    failed_page = BLOCK_MAP;
    failures = 1;
    assert(fs_alloc_block(&block) == -E_IO && block == UINT32_MAX);
    assert(fs_alloc_block(&block) == 0 && block == DATA);
    failures = 1;
    assert(fs_free_block(block) == -E_IO);
    assert(fs_free_block(block) == 0);

    const uint32_t pages[] = {TABLE, INODE_MAP};
    for (size_t i = 0; i < sizeof(pages) / sizeof(pages[0]); i++) {
        failed_page = pages[i];
        memcpy(before, image, sizeof(image));
        failures = 1;
        number = UINT32_MAX;
        assert(fs_alloc_inode(FS_INODE_DIR, &number) == -E_IO && number == UINT32_MAX);
        assert(memcmp(before, image, sizeof(image)) == 0);
        assert(fs_alloc_inode(FS_INODE_DIR, &number) == 0 && number == 2);
        memcpy(before, image, sizeof(image));
        failures = 1;
        assert(fs_free_inode(number) == -E_IO);
        assert(memcmp(before, image, sizeof(image)) == 0);
        assert(fs_free_inode(number) == 0);
    }
    /* Fail both the update and its rollback. Only a fresh mount after
     * validation permits further changes. */
    failures = 2;
    assert(fs_alloc_inode(FS_INODE_FILE, &number) == -E_IO && failures == 0);
    assert(fs_alloc_block(&block) == -E_IO);
    assert(fs_unmount() == 0 && fs_mount(ram) == 0);
    assert(fs_unmount() == 0);
}

/* Model a 131073-block volume using only its first nine pages, last
 * inode page and one data block. Synthesize the other full inode pages. */
enum { LARGE_BLOCKS = 131073,
       LAST_TABLE = 520 };

static int
large_read(uint64_t lba, size_t count, void *dst) {
    assert(count == 1);
    if (lba < 9) return ram->read(lba, count, dst);
    if (lba == LAST_TABLE) return ram->read(9, count, dst);
    assert(lba < LAST_TABLE);
    memcpy(dst, image[10], FS_BLOCK_SIZE);
    return 0;
}

static int
large_write(uint64_t lba, size_t count, const void *src) {
    assert(count == 1);
    if (lba < 9) return ram->write(lba, count, src);
    if (lba == LAST_TABLE) return ram->write(9, count, src);
    assert(lba == LARGE_BLOCKS - 1);
    return ram->write(11, count, src);
}

static void
test_large_volume(void) {
    struct BlockDevice dev = *ram;
    dev.sector_count = LARGE_BLOCKS;
    dev.read = large_read;
    dev.write = large_write;
    struct FsSuperblock sb;
    assert(fs_compute_layout(LARGE_BLOCKS, &sb) == 0);
    assert(sb.inode_table.start == 8 && sb.data.start == LAST_TABLE + 1);
    memset(image, 0, sizeof(image));
    memcpy(image[0], &sb, sizeof(sb));
    /* Only the last block and the first inode on the second map are free. */
    for (size_t i = 1; i < 8; i++) memset(image[i], 0xff, FS_BLOCK_SIZE);
    image[2][0] = image[7][0] = 0xfe;
    const struct FsInode file = {.type = FS_INODE_FILE}, root = {.type = FS_INODE_DIR};
    for (size_t i = 0; i < FS_INODES_PER_BLOCK; i++)
        memcpy(image[10] + i * sizeof(file), &file, sizeof(file));
    memcpy(image[8], image[10], FS_BLOCK_SIZE);
    memset(image[8], 0, sizeof(file));
    memcpy(image[8] + sizeof(file), &root, sizeof(root));
    memcpy(image[9], image[10], FS_BLOCK_SIZE);
    memset(image[9], 0, sizeof(file));
    assert(fs_mount(&dev) == 0);
    uint32_t block, number;
    assert(fs_alloc_block(&block) == 0 && block == LARGE_BLOCKS - 1);
    assert(fs_alloc_inode(FS_INODE_DIR, &number) == 0 && number == FS_BITS_PER_BLOCK);
    assert(fs_unmount() == 0 && fs_mount(&dev) == 0);
    assert(fs_alloc_block(&block) == -E_NO_MEM);
    assert(fs_alloc_inode(FS_INODE_FILE, &number) == -E_NO_MEM);
    assert(fs_free_inode(number) == 0 && fs_free_block(block) == 0);
    assert(image[2][0] == 0xfe && image[7][0] == 0xfe);
    assert(fs_unmount() == 0);
    image[7][0] = 0xfc;
    expect_rejection(&dev, -E_INVAL);
}

void
fs_volume_test(void) {
    assert(ramdisk_attach(image, sizeof(image), 512, &ram) == 0);
    test_mount();
    test_corruption();
    test_exhaustion();
    test_errors();
    ramdisk_detach();
    assert(ramdisk_attach(image, sizeof(image), FS_BLOCK_SIZE, &ram) == 0);
    test_large_volume();
    ramdisk_detach();
}

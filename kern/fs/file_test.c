#include <inc/error.h>
#include <inc/string.h>
#include <kern/fs/internal.h>
#include <kern/ramdisk.h>

#ifdef JOS_KERNEL
#include <inc/assert.h>
#else
#include <assert.h>
#endif

#define DIRECT_BYTES (FS_DIRECT_COUNT * FS_BLOCK_SIZE)
#define TEST_BYTES   (DIRECT_BYTES + FS_BLOCK_SIZE + 17)

static uint8_t image[24 * FS_BLOCK_SIZE], saved[sizeof(image)];
static uint8_t data[TEST_BYTES], result[TEST_BYTES + 2];
static const struct BlockDevice *ram;

static void
check_size(const char *name, uint64_t size) {
    struct FsStat info;
    assert(fs_stat(name, &info) == 0);
    assert(info.inode > FS_ROOT_INODE && info.type == FS_INODE_FILE && info.size_bytes == size);
}

static void
check_clean(void) {
    /* The small test image has exactly four metadata blocks. */
    assert(memcmp(image, saved, 4 * FS_BLOCK_SIZE) == 0);
}

static void
test_names(void) {
    assert(fs_create("a") == -E_NO_ENT);
    assert(fs_mount(ram) == 0);
    const char *invalid[] = {NULL, "", "/", ".", "..", "/..", "//a", "a/", "a/b"};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); i++)
        assert(fs_create(invalid[i]) == -E_INVAL);
    char name[FS_NAME_MAX + 2];
    memset(name, 'x', sizeof(name));
    name[FS_NAME_MAX + 1] = 0;
    assert(fs_create(name) == -E_INVAL);
    name[FS_NAME_MAX] = 0;
    assert(fs_create(name) == 0);
    assert(fs_create("/a") == 0 && fs_create("a") == -E_BUSY);
    assert(fs_stat("a", NULL) == -E_INVAL);
    struct FsStat info;
    assert(fs_stat(name, &info) == 0);
    uint32_t first = info.inode;
    assert(fs_remove(name) == 0 && fs_remove(name) == -E_NO_ENT);
    assert(fs_create("b") == 0 && fs_stat("/b", &info) == 0 && info.inode == first);
    assert(fs_read(name, 0, result, 1) == -E_NO_ENT);
    assert(fs_write(name, 0, data, 1) == -E_NO_ENT);
    assert(fs_unmount() == 0 && fs_mount(ram) == 0);
    check_size("a", 0);
    check_size("b", 0);
    assert(fs_remove("/b") == 0 && fs_remove("a") == 0);
    assert(fs_unmount() == 0);
    check_clean();
}

static void
test_io(void) {
    assert(fs_mount(ram) == 0 && fs_create("/file") == 0);
    check_size("file", 0);
    assert(fs_read("file", 0, result, 1) == 0);
    assert(fs_write("file", 0, NULL, 0) == 0 && fs_read("file", 0, NULL, 0) == 0);
    assert(fs_write("file", 0, NULL, 1) == -E_INVAL && fs_read("file", 0, NULL, 1) == -E_INVAL);
    assert(fs_write("file", 1, data, 1) == -E_INVAL);
    assert(fs_write("file", UINT64_MAX, data, 1) == -E_INVAL);
    assert(fs_write("file", 0, data, SIZE_MAX) == -E_INVAL);
    assert(fs_truncate("file", FS_MAX_FILE_SIZE + 1) == -E_INVAL);
    assert(fs_write("file", 0, data, TEST_BYTES) == TEST_BYTES);
    check_size("/file", TEST_BYTES);
    assert(fs_read("file", UINT64_MAX, result, 1) == 0);
    assert(fs_read("file", TEST_BYTES, result, 1) == 0);
    assert(fs_read("file", TEST_BYTES - 1, result, 2) == 1 && result[0] == data[TEST_BYTES - 1]);

    const uint8_t patch[] = {0, 1, 0, 2, 255};
    assert(fs_write("file", DIRECT_BYTES - 2, patch, sizeof(patch)) == sizeof(patch));
    assert(fs_sync() == 0 && fs_unmount() == 0 && fs_mount(ram) == 0);
    memset(result, 0xa5, sizeof(result));
    assert(fs_read("/file", 0, result + 1, TEST_BYTES + 1) == TEST_BYTES);
    assert(result[0] == 0xa5 && result[TEST_BYTES + 1] == 0xa5);
    assert(memcmp(result + 1, data, DIRECT_BYTES - 2) == 0);
    assert(memcmp(result + 1 + DIRECT_BYTES - 2, patch, sizeof(patch)) == 0);
    size_t end = DIRECT_BYTES - 2 + sizeof(patch);
    assert(memcmp(result + 1 + end, data + end, TEST_BYTES - end) == 0);

    assert(fs_truncate("file", DIRECT_BYTES + 1) == 0);
    assert(fs_truncate("file", DIRECT_BYTES) == 0);
    assert(fs_unmount() == 0 && fs_mount(ram) == 0);
    assert(fs_truncate("file", FS_BLOCK_SIZE - 3) == 0);
    assert(fs_truncate("file", FS_BLOCK_SIZE - 2) == 0);
    assert(fs_truncate("file", TEST_BYTES) == 0);
    assert(fs_read("file", 0, result, TEST_BYTES) == TEST_BYTES);
    assert(memcmp(result, data, FS_BLOCK_SIZE - 3) == 0);
    for (size_t i = FS_BLOCK_SIZE - 3; i < TEST_BYTES; i++) assert(result[i] == 0);
    assert(fs_truncate("file", 0) == 0);
    check_size("file", 0);
    assert(fs_remove("file") == 0 && fs_unmount() == 0);
    check_clean();
}

static void
test_full(void) {
    assert(fs_mount(ram) == 0 && fs_create("full") == 0);
    assert(fs_truncate("full", FS_MAX_FILE_SIZE) == -E_NO_MEM);
    check_size("full", 0);
    /* 20 data blocks minus one directory block and one indirect block. */
    assert(fs_write("full", 0, data, DIRECT_BYTES) == DIRECT_BYTES);
    assert(fs_write("full", DIRECT_BYTES, data, TEST_BYTES) == 6 * FS_BLOCK_SIZE);
    assert(fs_write("full", 18 * FS_BLOCK_SIZE, data, 1) == -E_NO_MEM);
    check_size("full", 18 * FS_BLOCK_SIZE);
    assert(fs_unmount() == 0 && fs_mount(ram) == 0);
    assert(fs_read("full", DIRECT_BYTES, result, TEST_BYTES) == 6 * FS_BLOCK_SIZE);
    assert(memcmp(result, data, 6 * FS_BLOCK_SIZE) == 0);
    assert(fs_remove("full") == 0 && fs_unmount() == 0);
    check_clean();
}

/* Fail a single transfer. Failed writes still copy the first sector. */
static size_t operation, fail_at;
static uint64_t fail_read_lba, fail_write_lba;

static int
fault_read(uint64_t lba, size_t count, void *dst) {
    if (++operation == fail_at || lba == fail_read_lba) return -E_IO;
    return ram->read(lba, count, dst);
}

static int
fault_write(uint64_t lba, size_t count, const void *src) {
    if (++operation == fail_at || lba == fail_write_lba) {
        fail_write_lba = UINT64_MAX;
        assert(count > 1 && ram->write(lba, 1, src) == 0);
        return -E_IO;
    }
    return ram->write(lba, count, src);
}

static void
test_short_io(void) {
    assert(fs_create("short") == 0);
    assert(fs_write("short", 0, data, 2 * FS_BLOCK_SIZE) == 2 * FS_BLOCK_SIZE);
    struct FsStat info;
    assert(fs_stat("short", &info) == 0);
    struct FsInode inode;
    memcpy(&inode, image + 3 * FS_BLOCK_SIZE + info.inode * sizeof(inode), sizeof(inode));
    uint64_t second = inode.direct[1] * (FS_BLOCK_SIZE / ram->sector_size);
    fail_read_lba = second;
    assert(fs_read("short", 1, result, 2 * FS_BLOCK_SIZE) == FS_BLOCK_SIZE - 1);
    assert(memcmp(result, data + 1, FS_BLOCK_SIZE - 1) == 0);
    fail_read_lba = UINT64_MAX;
    fail_write_lba = second;
    assert(fs_write("short", FS_BLOCK_SIZE - 2, "abcd", 4) == 2);
    assert(fs_read("short", FS_BLOCK_SIZE - 2, result, 4) == 4);
    assert(memcmp(result, "ab", 2) == 0 && memcmp(result + 2, data + FS_BLOCK_SIZE, 2) == 0);
    assert(fs_remove("short") == 0);
}

enum Edit {
    CREATE,
    APPEND,
    GROW,
    SHRINK,
    REMOVE,
    MKDIR,
    RMDIR,
};

static ssize_t
run_edit(enum Edit edit, const char *path) {
    switch (edit) {
    case CREATE: return fs_create(path);
    case APPEND: return fs_write(path, DIRECT_BYTES, data, 1);
    case GROW: return fs_truncate(path, TEST_BYTES);
    case SHRINK: return fs_truncate(path, DIRECT_BYTES + 1);
    case REMOVE: return fs_remove(path);
    case MKDIR: return fs_mkdir(path);
    case RMDIR: return fs_rmdir(path);
    }
    return -E_INVAL;
}

static void
test_rollback(enum Edit edit, const char *path, const struct BlockDevice *dev) {
    if (edit == RMDIR) {
        assert(fs_mkdir(path) == 0);
    } else if (edit != CREATE && edit != MKDIR) {
        assert(fs_create(path) == 0);
        size_t size = edit == APPEND ? DIRECT_BYTES : TEST_BYTES;
        if (edit == GROW) size = DIRECT_BYTES - 1;
        assert(fs_write(path, 0, data, size) == (ssize_t)size);
    }
    memcpy(saved, image, sizeof(saved));
    /* Retry the same edit, moving the fault one transfer further each
     * time until the complete sequence succeeds. */
    for (size_t step = 1; step <= 256; step++) {
        operation = 0;
        fail_at = step;
        ssize_t rc = run_edit(edit, path);
        fail_at = 0;
        if (rc >= 0) {
            assert(operation < step);
            assert(rc == (edit == APPEND ? 1 : 0));
            if (edit == MKDIR)
                assert(fs_rmdir(path) == 0);
            else if (edit != REMOVE && edit != RMDIR)
                assert(fs_remove(path) == 0);
            return;
        }
        assert(rc == -E_IO && !fs_volume.write_failed);
        assert(fs_unmount() == 0);
        /* Released space need not preserve its contents. Every previously
         * allocated page, including both bitmaps, must be identical. */
        for (size_t i = 0; i < sizeof(image) / FS_BLOCK_SIZE; i++) {
            if (fs_bit_set(saved + 2 * FS_BLOCK_SIZE, i))
                assert(memcmp(saved + i * FS_BLOCK_SIZE, image + i * FS_BLOCK_SIZE, FS_BLOCK_SIZE) == 0);
        }
        assert(fs_mount(dev) == 0);
    }
    assert(false);
}

static void
test_nested_rollback(const struct BlockDevice *dev) {
    assert(fs_mkdir("/a") == 0 && fs_mkdir("/a/b") == 0);
    assert(fs_create("/a/x") == 0 && fs_write("/a/x", 0, "keep", 4) == 4);
    /* Reuse a hole before another live entry. This forces an in-place
     * directory edit instead of resizing the parent on every operation. */
    assert(fs_create("/a/b/x") == 0 && fs_create("/a/b/last") == 0);
    assert(fs_remove("/a/b/x") == 0);
    for (enum Edit edit = CREATE; edit <= RMDIR; edit++)
        test_rollback(edit, "/a/b/x", dev);
    assert(fs_read("/a/x", 0, result, 4) == 4 && !memcmp(result, "keep", 4));
    assert(fs_remove("/a/b/last") == 0 && fs_rmdir("/a/b") == 0);
    assert(fs_remove("/a/x") == 0 && fs_rmdir("/a") == 0);
}

#ifndef JOS_KERNEL
/* Keep the 4 MiB maximum-size test out of the kernel's static data. */
static uint8_t large[1050 * FS_BLOCK_SIZE];

static int
check_listed_file(const char *name, const struct FsStat *info, void *context) {
    unsigned *next = context;
    assert(name[0] == 'f' && name[1] == '0' + (int)(*next / 10));
    assert(name[2] == '0' + (int)(*next % 10) && !name[3]);
    assert(info->type == FS_INODE_FILE && info->size_bytes == 19);
    (*next)++;
    return 0;
}

/* Cross the first inode table and directory page boundaries. Give each
 * file distinct contents, then delete in creation order to leave holes. */
static void
test_many_files(void) {
    for (unsigned i = 0; i < 70; i++) {
        char name[] = {'f', (char)('0' + i / 10), (char)('0' + i % 10), 0};
        assert(fs_create(name) == 0);
        assert(fs_write(name, 0, data + i, 19) == 19);
    }
    assert(fs_unmount() == 0 && fs_mount(ram) == 0);
    unsigned next = 0;
    assert(fs_list("/", check_listed_file, &next) == 0 && next == 70);
    for (unsigned i = 0; i < 70; i++) {
        char name[] = {'f', (char)('0' + i / 10), (char)('0' + i % 10), 0};
        assert(fs_read(name, 0, result, 20) == 19);
        assert(memcmp(result, data + i, 19) == 0);
        assert(fs_remove(name) == 0);
    }
}

static void
test_maximum(void) {
    assert(ramdisk_attach(large, sizeof(large), FS_BLOCK_SIZE, &ram) == 0);
    assert(fs_format(ram) == 0 && fs_mount(ram) == 0);
    /* This geometry has two bitmap pages and five inode table pages. */
    memcpy(saved, large, 8 * FS_BLOCK_SIZE);
    test_many_files();
    assert(memcmp(saved, large, 8 * FS_BLOCK_SIZE) == 0);
    assert(fs_create("max") == 0);
    assert(fs_truncate("max", FS_MAX_FILE_SIZE) == 0);
    assert(fs_write("max", FS_MAX_FILE_SIZE - 1, "z", 2) == -E_INVAL);
    assert(fs_write("max", FS_MAX_FILE_SIZE - 1, "z", 1) == 1);
    assert(fs_unmount() == 0 && fs_mount(ram) == 0);
    check_size("max", FS_MAX_FILE_SIZE);
    assert(fs_read("max", FS_MAX_FILE_SIZE - 2, result, 3) == 2);
    assert(result[0] == 0 && result[1] == 'z');
    assert(fs_remove("max") == 0 && fs_unmount() == 0);
    assert(memcmp(saved, large, 8 * FS_BLOCK_SIZE) == 0);
    ramdisk_detach();
}
#endif

void
fs_file_test(void) {
    for (size_t i = 0; i < sizeof(data); i++) data[i] = (uint8_t)(i * 13 + 7);
    assert(ramdisk_attach(image, sizeof(image), 512, &ram) == 0);
    assert(fs_format(ram) == 0);
    memcpy(saved, image, sizeof(saved));
    test_names();
    test_io();
    test_full();

    struct BlockDevice dev = *ram;
    dev.read = fault_read;
    dev.write = fault_write;
    fail_read_lba = fail_write_lba = UINT64_MAX;
    assert(fs_mount(&dev) == 0);
    test_short_io();
    check_clean();
    for (enum Edit edit = CREATE; edit <= RMDIR; edit++)
        test_rollback(edit, "x", &dev);
    test_nested_rollback(&dev);
    assert(fs_unmount() == 0);
    ramdisk_detach();
#ifndef JOS_KERNEL
    test_maximum();
#endif
}

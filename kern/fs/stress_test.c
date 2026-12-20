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

/* A small, independent byte model. Even if all files reach the limit
 * together, the disk fits their data, index blocks and directories. */
#define FILE_LIMIT ((FS_DIRECT_COUNT + 1) * FS_BLOCK_SIZE + 1)
#define CHUNK      (FS_BLOCK_SIZE + 37)
#define FILES      4

static const char *const paths[FILES] = {"/x", "/a/x", "/a/b/x", "/a/b/y"};
static struct {
    bool exists;
    size_t size;
    uint8_t bytes[FILE_LIMIT];
} model[FILES];

static uint8_t image[72 * FS_BLOCK_SIZE];
static uint8_t clean[4 * FS_BLOCK_SIZE];
static uint8_t payload[CHUNK], actual[CHUNK + 2];
static const struct BlockDevice *ram;
static uint32_t seed;

static size_t
choose(size_t limit) {
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed % limit;
}

static void
check_read(size_t i, size_t offset, size_t request) {
    size_t expected = offset < model[i].size ? MIN(request, model[i].size - offset) : 0;
    actual[0] = actual[expected + 1] = 0xa5;
    assert(fs_read(paths[i], offset, actual + 1, request) == (ssize_t)expected);
    assert(actual[0] == 0xa5 && actual[expected + 1] == 0xa5);
    if (expected) assert(!memcmp(actual + 1, model[i].bytes + offset, expected));
}

static void
check_files(void) {
    for (size_t i = 0; i < FILES; i++) {
        struct FsStat info;
        if (!model[i].exists) {
            assert(fs_stat(paths[i], &info) == -E_NO_ENT);
            continue;
        }
        assert(fs_stat(paths[i], &info) == 0);
        assert(info.type == FS_INODE_FILE && info.size_bytes == model[i].size);
        for (size_t offset = 0; offset < model[i].size; offset += CHUNK)
            check_read(i, offset, CHUNK);
        check_read(i, model[i].size, 1);
    }
}

static void
step(size_t i) {
    const char *path = paths[i];
    if (!model[i].exists) {
        assert(fs_create(path) == 0);
        model[i].exists = true;
        model[i].size = 0;
        return;
    }

    size_t size = model[i].size;
    size_t op = choose(10);
    if (op == 0) {
        assert(fs_remove(path) == 0);
        model[i].exists = false;
    } else if (op <= 2) {
        size_t next = choose(FILE_LIMIT + 1);
        assert(fs_truncate(path, next) == 0);
        if (next > size) memset(model[i].bytes + size, 0, next - size);
        model[i].size = next;
    } else if (op <= 4) {
        size_t offset = choose(size + 2);
        check_read(i, offset, choose(CHUNK + 1));
    } else {
        size_t offset = op <= 6 ? size : choose(size + 1);
        size_t length = MIN(choose(CHUNK + 1), FILE_LIMIT - offset);
        for (size_t j = 0; j < length; j++) payload[j] = (uint8_t)choose(256);
        assert(fs_write(path, offset, payload, length) == (ssize_t)length);
        if (length) memcpy(model[i].bytes + offset, payload, length);
        model[i].size = MAX(size, offset + length);
    }
}

/* The test geometries all have a single block per bitmap and inode table. */
static void
start(size_t blocks, uint32_t sector_size) {
    assert(ramdisk_attach(image, blocks * FS_BLOCK_SIZE, sector_size, &ram) == 0);
    assert(fs_format(ram) == 0);
    memcpy(clean, image, sizeof(clean));
    assert(fs_mount(ram) == 0);
}

static void
finish(void) {
    assert(fs_unmount() == 0);
    /* Detect orphaned allocations, including an unused indirect page. */
    assert(!memcmp(image, clean, sizeof(clean)));
    ramdisk_detach();
}

static void
test_mixed(uint32_t sector_size) {
    start(sizeof(image) / FS_BLOCK_SIZE, sector_size);
    assert(fs_mkdir("/a") == 0 && fs_mkdir("/a/b") == 0);
    seed = 0x4a4f5300U + sector_size;
    for (size_t round = 0; round < 40; round++) {
        for (size_t n = 0; n < 32; n++) step(choose(FILES));
        ramdisk_fail_next(RAMDISK_FAIL_FLUSH);
        if (round % 2)
            assert(fs_sync() == -E_IO);
        else
            assert(fs_unmount() == -E_IO);
        assert(fs_mount(ram) == -E_BUSY);
        assert(fs_sync() == 0 && fs_unmount() == 0);
        ramdisk_detach();
        assert(ramdisk_attach(image, sizeof(image), sector_size, &ram) == 0);
        assert(fs_mount(ram) == 0);
        check_files();
    }
    for (size_t i = 0; i < FILES; i++) {
        if (model[i].exists) assert(fs_remove(paths[i]) == 0);
        model[i].exists = false;
    }
    assert(fs_rmdir("/a/b") == 0 && fs_rmdir("/a") == 0);
    finish();
}

static void
test_last_block(void) {
    /* 15 usable pages. Two directories and 12 direct links leave room
     * for the indirect page alone. Its first data allocation must fail. */
    start(19, 512);
    assert(fs_mkdir("/a") == 0 && fs_create("/a/x") == 0);
    assert(fs_mkdir("/empty") == 0);
    size_t boundary = FS_DIRECT_COUNT * FS_BLOCK_SIZE;
    assert(fs_truncate("/a/x", boundary) == 0);
    assert(fs_write("/a/x", boundary, "x", 1) == -E_NO_MEM);
    assert(fs_create("/empty/y") == 0);
    assert(fs_mkdir("/another") == 0);
    /* This creates an inode, then runs out of space for the directory. */
    assert(fs_create("/another/z") == -E_NO_MEM);
    struct FsStat info;
    assert(fs_unmount() == 0 && fs_mount(ram) == 0);
    assert(fs_stat("/another/z", &info) == -E_NO_ENT);
    assert(fs_stat("/a/x", &info) == 0 && info.size_bytes == boundary);
    assert(fs_remove("/empty/y") == 0);
    assert(fs_create("/another/z") == 0 && fs_remove("/another/z") == 0);
    assert(fs_remove("/a/x") == 0);
    assert(fs_rmdir("/a") == 0 && fs_rmdir("/empty") == 0 && fs_rmdir("/another") == 0);
    finish();
}

void
fs_stress_test(void) {
    for (uint32_t size = 512; size <= FS_BLOCK_SIZE; size *= 2)
        test_mixed(size);
    test_last_block();
}

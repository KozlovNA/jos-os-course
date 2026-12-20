#include <inc/error.h>
#include <inc/string.h>
#include <kern/fs/internal.h>
#include <kern/ramdisk.h>

#ifdef JOS_KERNEL
#include <inc/assert.h>
#else
#include <assert.h>
#endif

static uint8_t image[24 * FS_BLOCK_SIZE], clean[4 * FS_BLOCK_SIZE];
static const struct BlockDevice *ram;

struct Listing {
    unsigned count;
    char names[3][FS_NAME_MAX + 1];
    struct FsStat stats[3];
};

static int
collect(const char *name, const struct FsStat *info, void *context) {
    struct Listing *list = context;
    assert(list->count < 3);
    size_t length = strnlen(name, FS_NAME_MAX + 1);
    assert(length && length <= FS_NAME_MAX);
    memcpy(list->names[list->count], name, length + 1);
    list->stats[list->count++] = *info;
    return 0;
}

static int
stop_after_one(const char *name, const struct FsStat *info, void *context) {
    collect(name, info, context);
    return -E_BUSY;
}

static void
test_paths(void) {
    struct FsStat info;
    struct Listing list = {0};
    assert(fs_stat("/", &info) == 0 && info.type == FS_INODE_DIR && info.inode == FS_ROOT_INODE);
    assert(fs_list("/", collect, &list) == 0 && !list.count);
    assert(fs_list("/", NULL, NULL) == -E_INVAL);
    assert(fs_rmdir("/") == -E_INVAL && fs_remove("/") == -E_INVAL);
    assert(fs_mkdir("/") == -E_INVAL && fs_mkdir(NULL) == -E_INVAL);
    assert(fs_mkdir("/missing/sub") == -E_NO_ENT);
    assert(fs_mkdir("a") == 0 && fs_mkdir("/b") == 0);
    assert(fs_mkdir("/a") == -E_BUSY && fs_create("/b") == -E_BUSY);
    assert(fs_mkdir("/a/deep") == 0);
    const char *invalid[] = {"a/deep", "//a", "/a/", "/a//deep", "/a/.", "/a/../b", "/a/deep/.."};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); i++)
        assert(fs_stat(invalid[i], &info) == -E_INVAL);
    assert(fs_create("/a/deep/f") == 0 && fs_create("/b/f") == 0);
    assert(fs_write("/a/deep/f", 0, "one", 3) == 3 && fs_write("/b/f", 0, "two", 3) == 3);
    assert(fs_mkdir("/b/f") == -E_BUSY && fs_mkdir("/b/f/sub") == -E_INVAL);
    assert(fs_read("/b", 0, &info, 1) == -E_INVAL);
    assert(fs_write("/a/deep", 0, "x", 1) == -E_INVAL);
    assert(fs_truncate("/a", 0) == -E_INVAL && fs_remove("/a") == -E_INVAL);
    assert(fs_list("/b/f", collect, &list) == -E_INVAL);
    assert(fs_rmdir("/b/f") == -E_INVAL && fs_rmdir("/a/deep") == -E_BUSY);
    assert(fs_rmdir("/a") == -E_BUSY);
    assert(fs_unmount() == 0 && fs_mount(ram) == 0);

    char text[3];
    assert(fs_read("/b/f", 0, text, 3) == 3 && !memcmp(text, "two", 3));
    assert(fs_read("/a/deep/f", 0, text, 3) == 3 && !memcmp(text, "one", 3));
    assert(fs_truncate("/a/deep/f", 1) == 0);
    assert(fs_list("/a/deep", collect, &list) == 0 && list.count == 1);
    assert(!strcmp(list.names[0], "f") && list.stats[0].size_bytes == 1);
    assert(fs_stat("/b/f", &info) == 0 && info.size_bytes == 3 && info.inode != list.stats[0].inode);
    assert(fs_remove("/a/deep/f") == 0 && fs_rmdir("/a/deep") == 0);
    assert(fs_rmdir("/a") == 0 && fs_rmdir("/a") == -E_NO_ENT);
    assert(fs_remove("/b/f") == 0 && fs_rmdir("b") == 0);
}

static void
test_listing(void) {
    struct Listing list = {0};
    assert(fs_mkdir("/d") == 0);
    assert(fs_create("/d/first") == 0 && fs_create("/d/gone") == 0);
    assert(fs_mkdir("/d/last") == 0 && fs_remove("/d/gone") == 0);
    assert(fs_list("/d", stop_after_one, &list) == -E_BUSY && list.count == 1);
    list.count = 0;
    assert(fs_list("/d", collect, &list) == 0 && list.count == 2);
    assert(!strcmp(list.names[0], "first") && list.stats[0].type == FS_INODE_FILE);
    assert(!strcmp(list.names[1], "last") && list.stats[1].type == FS_INODE_DIR);

    char path[3 + FS_NAME_MAX + 2] = "/d/";
    memset(path + 3, 'x', FS_NAME_MAX + 1);
    assert(fs_mkdir(path) == -E_INVAL);
    path[3 + FS_NAME_MAX] = 0;
    assert(fs_mkdir(path) == 0);
    list.count = 0;
    assert(fs_list("/d", collect, &list) == 0 && list.count == 3);
    assert(!strcmp(list.names[1], path + 3) && list.stats[1].type == FS_INODE_DIR);
    assert(fs_rmdir(path) == 0 && fs_remove("/d/first") == 0);
    assert(fs_rmdir("/d/last") == 0 && fs_rmdir("/d") == 0);
}

static void
test_long_path(void) {
    char path[FS_PATH_MAX + 2];
    size_t length = 0;
    while (length < FS_PATH_MAX) {
        size_t n = MIN(FS_PATH_MAX - length - 1, FS_NAME_MAX);
        assert(n > 0);
        path[length++] = '/';
        memset(path + length, 'z', n);
        length += n;
        path[length] = 0;
        assert(fs_mkdir(path) == 0);
    }
    struct FsStat info;
    assert(fs_stat(path, &info) == 0 && info.type == FS_INODE_DIR);
    path[length] = 'z';
    path[length + 1] = 0;
    assert(fs_stat(path, &info) == -E_INVAL);
    while (length) {
        path[length] = 0;
        assert(fs_rmdir(path) == 0);
        while (path[--length] != '/') {}
    }
}

static void
test_bad_entries(void) {
    assert(fs_mkdir("/a") == 0 && fs_mkdir("/a/b") == 0 && fs_create("/a/b/c") == 0);
    struct FsStat a, b;
    assert(fs_stat("/a", &a) == 0 && fs_stat("/a/b", &b) == 0);
    assert(fs_unmount() == 0);
    struct FsInode dir;
    memcpy(&dir, image + 3 * FS_BLOCK_SIZE + b.inode * sizeof(dir), sizeof(dir));
    uint8_t *page = image + dir.direct[0] * FS_BLOCK_SIZE;
    struct FsDirEntry original;
    memcpy(&original, page, sizeof(original));
    for (unsigned i = 0; i < 4; i++) {
        struct FsDirEntry bad = original;
        if (i == 0) bad.name_length = FS_NAME_MAX + 1;
        if (i == 1) bad.type = FS_INODE_DIR;
        if (i == 2) bad.inode = fs_block_count(ram) + 100;
        if (i == 3) {
            bad.inode = a.inode;
            bad.type = FS_INODE_DIR;
        }
        memcpy(page, &bad, sizeof(bad));
        assert(fs_mount(ram) == 0);
        struct FsStat info;
        assert(fs_stat("/a/b/c", &info) == -E_INVAL);
        struct Listing list = {0};
        assert(fs_list("/a/b", collect, &list) == -E_INVAL && list.count == 0);
        assert(fs_unmount() == 0 && !memcmp(page, &bad, sizeof(bad)));
    }
    memcpy(page, &original, sizeof(original));
    assert(fs_mount(ram) == 0);
    ramdisk_fail_next(RAMDISK_FAIL_WRITE);
    assert(fs_rmdir("/a/b") == -E_BUSY);
    assert(fs_remove("/a/b/c") == -E_IO);
    assert(fs_remove("/a/b/c") == 0);
    ramdisk_fail_next(RAMDISK_FAIL_WRITE);
    assert(fs_rmdir("/a/b") == -E_IO);
    assert(fs_rmdir("/a/b") == 0 && fs_rmdir("/a") == 0);
}

void
fs_directory_test(void) {
    assert(ramdisk_attach(image, sizeof(image), 512, &ram) == 0);
    assert(fs_format(ram) == 0 && fs_mount(ram) == 0);
    memcpy(clean, image, sizeof(clean));
    test_paths();
    test_listing();
    test_long_path();
    test_bad_entries();
    assert(fs_unmount() == 0 && !memcmp(clean, image, sizeof(clean)));
    ramdisk_detach();
}

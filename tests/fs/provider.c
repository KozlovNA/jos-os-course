/* Host-only test. Publish a RAM disk as a device owned by the platform.
 * No controller, hardware initialization or persistent storage is involved. */
#include <assert.h>
#include <inc/stdio.h>
#include <inc/string.h>
#include <kern/fs/commands.h>
#include <kern/fs/internal.h>
#include <kern/ramdisk.h>

const struct BlockDevice *storage_device;
static uint8_t media[32 * FS_BLOCK_SIZE];

/* Check the actual volume and its contents. QEMU tests check the UI. */
int
cprintf(const char *fmt, ...) {
    (void)fmt;
    return 0;
}

void
cputchar(int c) {
    (void)c;
}

#define COMMAND(...)                                                   \
    do {                                                               \
        char *args[] = {"fs", __VA_ARGS__};                            \
        assert(mon_fs(sizeof(args) / sizeof(*args), args, NULL) == 0); \
    } while (0)

static void
test_provider(unsigned sector) {
    assert(ramdisk_attach(media, sizeof(media), sector, &storage_device) == 0);
    assert(fs_format(storage_device) == 0);

    ramdisk_fail_next(RAMDISK_FAIL_READ);
    COMMAND("mount", "nvme");
    assert(!fs_volume.dev);
    COMMAND("mount", "nvme");
    assert(fs_volume.dev == storage_device);
    COMMAND("mkdir", "/docs");
    COMMAND("touch", "/docs/file");
    COMMAND("write", "/docs/file", "hello");
    COMMAND("sync");

    ramdisk_fail_next(RAMDISK_FAIL_FLUSH);
    COMMAND("umount");
    assert(fs_volume.dev == storage_device);
    COMMAND("mount", "ram");
    assert(fs_volume.dev == storage_device);
    COMMAND("umount");
    assert(!fs_volume.dev);

    /* A successful unmount must leave the provider attached. */
    COMMAND("mount", "nvme");
    assert(fs_volume.dev == storage_device);
    char bytes[8];
    assert(fs_read("/docs/file", 0, bytes, sizeof(bytes)) == 5);
    assert(!memcmp(bytes, "hello", 5));
    COMMAND("umount");
    assert(!fs_volume.dev);
    ramdisk_detach();
    storage_device = NULL;
}

int
main(void) {
    test_provider(512);
    test_provider(4096);
    return 0;
}

#include <inc/error.h>
#include <inc/stdio.h>
#include <inc/string.h>
#include <kern/fs/commands.h>
#include <kern/fs/internal.h>
#include <kern/ramdisk.h>

/* The monitor owns only this volatile test image. In particular, never
 * infer a format target from the mounted volume or the boot device. */
static uint8_t image[24 * FS_BLOCK_SIZE];
static const struct BlockDevice *mounted_ram;

static void
usage(void) {
    cprintf("fs info | fs mkfs ram (erases test RAM disk) | fs mount ram\n"
            "fs ls [path] | fs stat path | fs mkdir path | fs rmdir path\n"
            "fs touch path | fs write path text... | fs cat path | fs rm path\n"
            "fs sync | fs umount\n");
}

static int
open_ram(bool format) {
    if (fs_volume.dev) return -E_BUSY;
    const struct BlockDevice *dev;
    int rc = ramdisk_attach(image, sizeof(image), 512, &dev);
    if (rc < 0) return rc;
    rc = format ? fs_format(dev) : fs_mount(dev);
    if (format || rc < 0)
        ramdisk_detach();
    else
        mounted_ram = dev;
    return rc;
}

static int
print_entry(const char *name, const struct FsStat *info, void *context) {
    (void)context;
    cprintf("%s %s  inode=%u bytes=%lu\n",
            info->type == FS_INODE_DIR ? "dir" : "file", name,
            info->inode, (unsigned long)info->size_bytes);
    return 0;
}

static int
show_file(const char *path) {
    static uint8_t bytes[FS_BLOCK_SIZE];
    uint64_t offset = 0;
    for (;;) {
        ssize_t n = fs_read(path, offset, bytes, sizeof(bytes));
        if (n < 0) return (int)n;
        if (!n) break;
        for (ssize_t i = 0; i < n; i++) cputchar(bytes[i]);
        offset += (size_t)n;
    }
    cputchar('\n');
    return 0;
}

static int
write_text(const char *path, int argc, char **argv) {
    /* The monitor splits words. Rejoin with a single space. */
    char text[1024];
    size_t used = 0;
    for (int i = 0; i < argc; i++) {
        size_t length = strlen(argv[i]);
        if (i) {
            if (used == sizeof(text)) return -E_INVAL;
            text[used++] = ' ';
        }
        if (length > sizeof(text) - used) return -E_INVAL;
        memcpy(text + used, argv[i], length);
        used += length;
    }
    ssize_t n = fs_write(path, 0, text, used);
    if (n < 0) return (int)n;
    if ((size_t)n != used) return -E_IO;
    return fs_truncate(path, used);
}

static int
run_command(int argc, char **argv) {
    const char *op = argv[1];
    if (!strcmp(op, "info") && argc == 2) {
        cprintf("JOSFS v%u test RAM disk, %lu KiB, %s\n", FS_VERSION,
                (unsigned long)(sizeof(image) / 1024), mounted_ram ? "mounted" : "unmounted");
        return 0;
    }
    if (!strcmp(op, "mkfs") || !strcmp(op, "mount")) {
        if (argc != 3 || strcmp(argv[2], "ram")) return -E_INVAL;
        return open_ram(!strcmp(op, "mkfs"));
    }
    if (!mounted_ram || mounted_ram != fs_volume.dev) return -E_NO_ENT;
    if (!strcmp(op, "umount") && argc == 2) {
        int rc = fs_unmount();
        if (rc < 0) return rc;
        mounted_ram = NULL;
        ramdisk_detach();
        return 0;
    }
    if (!strcmp(op, "sync") && argc == 2) return fs_sync();
    if (!strcmp(op, "ls") && argc <= 3)
        return fs_list(argc == 3 ? argv[2] : "/", print_entry, NULL);
    if (!strcmp(op, "write") && argc >= 4) return write_text(argv[2], argc - 3, argv + 3);
    if (argc != 3) return -E_INVAL;
    const char *path = argv[2];
    if (!strcmp(op, "mkdir")) return fs_mkdir(path);
    if (!strcmp(op, "rmdir")) return fs_rmdir(path);
    if (!strcmp(op, "rm")) return fs_remove(path);
    if (!strcmp(op, "cat")) return show_file(path);
    struct FsStat info;
    if (!strcmp(op, "stat")) {
        int rc = fs_stat(path, &info);
        if (rc < 0) return rc;
        return print_entry(path, &info, NULL);
    }
    if (!strcmp(op, "touch")) {
        int rc = fs_stat(path, &info);
        if (rc == -E_NO_ENT) return fs_create(path);
        if (rc < 0) return rc;
        return info.type == FS_INODE_FILE ? 0 : -E_INVAL;
    }
    return -E_INVAL;
}

int
mon_fs(int argc, char **argv, struct Trapframe *tf) {
    (void)tf;
    if (argc < 2 || !strcmp(argv[1], "help")) {
        usage();
        return 0;
    }
    int rc = run_command(argc, argv);
    if (rc == -E_BUSY && !strcmp(argv[1], "rmdir"))
        cprintf("fs rmdir failed (%d) directory not empty\n", rc);
    else if (rc == -E_BUSY && !strcmp(argv[1], "mkdir"))
        cprintf("fs mkdir failed (%d) name already in use\n", rc);
    else if (rc == -E_NO_MEM)
        cprintf("fs %s failed (%d) no space left\n", argv[1], rc);
    else if (rc < 0)
        cprintf("fs %s failed (%d) %i\n", argv[1], rc, rc);
    else
        cprintf("fs %s OK\n", argv[1]);
    return 0; /* A command error must not exit the kernel monitor. */
}

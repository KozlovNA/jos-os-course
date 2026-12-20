#ifndef JOS_KERN_FS_FS_H
#define JOS_KERN_FS_FS_H

#include <kern/block.h>

/* Destructive. The caller must explicitly select an unmounted, exclusively
 * owned test device. A failed format can leave a partially updated image. */
int fs_format(const struct BlockDevice *dev);

/* Serialize all FS calls. Keep dev and its storage exclusively available
 * until a successful unmount. Mount validates the volume without writes.
 * A failed flush leaves the volume mounted so the caller can retry. */
int fs_mount(const struct BlockDevice *dev);
int fs_sync(void);
int fs_unmount(void);

struct FsStat {
    uint32_t inode;
    uint32_t type;
    uint64_t size_bytes;
};

/* Absolute paths, or one name in the root. No empty components, "." or
 * "..". Limits count bytes, excluding the terminating NUL. */
#define FS_PATH_MAX 1023U

int fs_create(const char *path);
int fs_stat(const char *path, struct FsStat *out);
int fs_remove(const char *path);
int fs_mkdir(const char *path);
int fs_rmdir(const char *path);
int fs_truncate(const char *path, uint64_t size);

/* Visit live entries in slot order. Arguments are valid only during the
 * callback. Do not call back into the FS. Return zero or a negative error. */
typedef int (*FsListVisitor)(const char *name, const struct FsStat *info, void *context);
int fs_list(const char *path, FsListVisitor visit, void *context);

/* Return the transferred byte count, or a negative error if no bytes
 * were transferred. Reads stop at EOF. Writes may start at most at EOF.
 * Use truncate to grow a file with zeroes. */
ssize_t fs_read(const char *path, uint64_t offset, void *dst, size_t count);
ssize_t fs_write(const char *path, uint64_t offset, const void *src, size_t count);

#endif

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

/* A single filename in the root, with an optional leading slash. */
int fs_create(const char *name);
int fs_stat(const char *name, struct FsStat *out);
int fs_remove(const char *name);
int fs_truncate(const char *name, uint64_t size);

/* Return the transferred byte count, or a negative error if no bytes
 * were transferred. Reads stop at EOF. Writes may start at most at EOF.
 * Use truncate to grow a file with zeroes. */
ssize_t fs_read(const char *name, uint64_t offset, void *dst, size_t count);
ssize_t fs_write(const char *name, uint64_t offset, const void *src, size_t count);

#endif

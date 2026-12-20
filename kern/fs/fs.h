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

#endif

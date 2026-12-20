#ifndef JOS_KERN_RAMDISK_H
#define JOS_KERN_RAMDISK_H

#include <kern/block.h>

/* One RAM disk, serialized by the caller. The caller supplies initialized
 * storage and keeps it exclusively available until detach. Attaching
 * preserves its contents. The returned device is valid until detach. */
int ramdisk_attach(void *storage, size_t bytes, uint32_t sector_size,
                   const struct BlockDevice **out);
void ramdisk_detach(void);

/* Fail the next valid operation of the selected kind before copying data. */
enum RamdiskFault {
    RAMDISK_NO_FAULT,
    RAMDISK_FAIL_READ,
    RAMDISK_FAIL_WRITE,
    RAMDISK_FAIL_FLUSH,
};
void ramdisk_fail_next(enum RamdiskFault fault);

#endif

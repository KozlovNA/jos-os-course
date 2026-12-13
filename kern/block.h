#ifndef JOS_KERN_BLOCK_H
#define JOS_KERN_BLOCK_H

#include <inc/types.h>

/* Synchronous access in logical sectors. The caller owns the buffer
 * (count * sector_size bytes). Zero means success, negative -E_* means
 * failure. A failed multi-sector write may have written a prefix. */
struct BlockDevice {
    uint64_t sector_count;
    uint32_t sector_size;
    int (*read)(uint64_t lba, size_t count, void *buffer);
    int (*write)(uint64_t lba, size_t count, const void *buffer);
    int (*flush)(void);
};

/* NULL when no data disk was attached. Never the boot volume. */
extern const struct BlockDevice *storage_device;
void storage_init(void);

#endif

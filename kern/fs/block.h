#ifndef JOS_KERN_FS_BLOCK_H
#define JOS_KERN_FS_BLOCK_H

#include <kern/block.h>

#define FS_BLOCK_SIZE 4096U

/* Number of complete blocks, or zero for unsupported geometry. */
uint64_t fs_block_count(const struct BlockDevice *dev);

/* Transfer exactly one block. The caller provides FS_BLOCK_SIZE bytes.
 * Writes are synchronous. The caller chooses when to flush the device. */
int fs_block_read(const struct BlockDevice *dev, uint64_t block, void *buffer);
int fs_block_write(const struct BlockDevice *dev, uint64_t block, const void *buffer);

#endif

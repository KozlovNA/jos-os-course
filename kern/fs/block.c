#include <inc/error.h>
#include <kern/fs/block.h>

uint64_t
fs_block_count(const struct BlockDevice *dev) {
    if (!dev || dev->sector_size < 512 || FS_BLOCK_SIZE % dev->sector_size)
        return 0;

    /* Divide in sectors so even a device larger than UINT64_MAX bytes fits. */
    return dev->sector_count / (FS_BLOCK_SIZE / dev->sector_size);
}

int
fs_block_read(const struct BlockDevice *dev, uint64_t block, void *buffer) {
    if (!dev || !dev->read || !buffer || block >= fs_block_count(dev))
        return -E_INVAL;

    /* The complete-block bound also guarantees that the LBA fits in 64 bits. */
    size_t sectors = FS_BLOCK_SIZE / dev->sector_size;
    return dev->read(block * sectors, sectors, buffer);
}

int
fs_block_write(const struct BlockDevice *dev, uint64_t block, const void *buffer) {
    if (!dev || !dev->write || !buffer || block >= fs_block_count(dev))
        return -E_INVAL;

    size_t sectors = FS_BLOCK_SIZE / dev->sector_size;
    return dev->write(block * sectors, sectors, buffer);
}

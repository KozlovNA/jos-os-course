#include <inc/error.h>
#include <inc/string.h>
#include <kern/fs/internal.h>

/* Bit zero is the least significant bit of the first byte. A set bit
 * marks an allocated, reserved or out-of-range slot. */
static void
mark_bits(uint8_t *map, uint32_t first, uint32_t end) {
    for (uint32_t bit = first; bit < end; bit++)
        map[bit / 8] |= (uint8_t)(1U << (bit % 8));
}

static int
format_bitmap(const struct BlockDevice *dev, struct FsRegion region,
              uint32_t count, uint32_t reserved, uint8_t *block) {
    /* Track remaining slots rather than rounding the total up to 2^32. */
    for (uint32_t i = 0; i < region.blocks; i++) {
        uint32_t valid = MIN(count, FS_BITS_PER_BLOCK);
        uint32_t used = MIN(reserved, valid);
        memset(block, 0, FS_BLOCK_SIZE);
        mark_bits(block, 0, used);
        mark_bits(block, valid, FS_BITS_PER_BLOCK);
        int rc = fs_block_write(dev, region.start + i, block);
        if (rc < 0) return rc;
        count -= valid;
        reserved -= used;
    }
    return 0;
}

int
fs_format(const struct BlockDevice *dev) {
    if (fs_volume.dev) return -E_BUSY;
    if (!dev || !dev->read || !dev->write || !dev->flush) return -E_INVAL;

    struct FsSuperblock sb;
    int rc = fs_compute_layout(fs_block_count(dev), &sb);
    if (rc < 0) return rc;

    /* Invalidate any previous header before replacing its metadata. */
    uint8_t block[FS_BLOCK_SIZE] = {0};
    rc = fs_block_write(dev, 0, block);
    if (rc < 0) return rc;
    rc = dev->flush();
    if (rc < 0) return rc;

    rc = format_bitmap(dev, sb.inode_bitmap, sb.inode_count, sb.root_inode + 1, block);
    if (rc < 0) return rc;
    rc = format_bitmap(dev, sb.block_bitmap, sb.block_count, sb.data.start, block);
    if (rc < 0) return rc;

    /* The empty root occupies slot one and has no data blocks. */
    _Static_assert(FS_ROOT_INODE < FS_INODES_PER_BLOCK, "root must fit in the first inode block");
    const struct FsInode root = {.type = FS_INODE_DIR};
    memset(block, 0, sizeof(block));
    memcpy(block + sb.root_inode * sizeof(root), &root, sizeof(root));
    rc = fs_block_write(dev, sb.inode_table.start, block);
    if (rc < 0) return rc;
    memset(block, 0, sizeof(block));
    for (uint32_t i = 1; i < sb.inode_table.blocks; i++) {
        rc = fs_block_write(dev, sb.inode_table.start + i, block);
        if (rc < 0) return rc;
    }

    /* Publish the header only after all metadata writes have completed. */
    rc = dev->flush();
    if (rc < 0) return rc;
    memcpy(block, &sb, sizeof(sb));
    rc = fs_block_write(dev, 0, block);
    if (rc < 0) return rc;
    return dev->flush();
}

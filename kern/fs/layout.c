#include <inc/error.h>
#include <inc/string.h>
#include <kern/fs/ondisk.h>

/* One inode per four blocks, rounded up to a whole inode table block. */
#define FS_BLOCKS_PER_INODE 4U

int
fs_compute_layout(uint64_t block_count, struct FsSuperblock *out) {
    if (!out || !block_count || block_count > UINT32_MAX) return -E_INVAL;

    /* With at most 2^32 - 1 blocks, all intermediate sizes fit in 64 bits.
     * Only narrow after checking that the regions leave room for data. */
    uint64_t table_blocks = CEILDIV(block_count, FS_BLOCKS_PER_INODE * FS_INODES_PER_BLOCK);
    uint64_t inode_count = table_blocks * FS_INODES_PER_BLOCK;
    uint64_t inode_map_blocks = CEILDIV(inode_count, FS_BITS_PER_BLOCK);
    uint64_t block_map_blocks = CEILDIV(block_count, FS_BITS_PER_BLOCK);
    uint64_t block_map_start = 1 + inode_map_blocks;
    uint64_t table_start = block_map_start + block_map_blocks;
    uint64_t data_start = table_start + table_blocks;
    if (data_start >= block_count || inode_count > UINT32_MAX) return -E_INVAL;

    *out = (struct FsSuperblock){
            .magic = FS_MAGIC,
            .version = FS_VERSION,
            .block_size = FS_BLOCK_SIZE,
            .block_count = (uint32_t)block_count,
            .inode_count = (uint32_t)inode_count,
            .inode_bitmap = {1, (uint32_t)inode_map_blocks},
            .block_bitmap = {(uint32_t)block_map_start, (uint32_t)block_map_blocks},
            .inode_table = {(uint32_t)table_start, (uint32_t)table_blocks},
            .data = {(uint32_t)data_start, (uint32_t)(block_count - data_start)},
            .root_inode = FS_ROOT_INODE,
    };
    return 0;
}

int
fs_validate_layout(uint64_t block_count, const struct FsSuperblock *sb) {
    /* V1 has one canonical, padding-free header for each device size.
     * Never compute offsets from untrusted fields. */
    struct FsSuperblock expected;
    if (!sb || fs_compute_layout(block_count, &expected) < 0) return -E_INVAL;
    return memcmp(sb, &expected, sizeof(expected)) == 0 ? 0 : -E_INVAL;
}

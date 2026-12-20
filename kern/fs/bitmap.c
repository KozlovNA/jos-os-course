#include <inc/error.h>
#include <inc/string.h>
#include <kern/fs/internal.h>

/* A serialized operation retains one bitmap page while initializing a
 * data block or updating one page of the inode table. */
static uint8_t map[FS_BLOCK_SIZE];
static struct FsInode table[FS_INODES_PER_BLOCK];

static int
check_writable(void) {
    if (!fs_volume.dev) return -E_NO_ENT;
    return fs_volume.write_failed ? -E_IO : 0;
}

/* On success map holds the page containing *number. Scan only legal
 * numbers, even if a reserved bit were cleared after mount. */
static int
find_free(struct FsRegion region, uint32_t first, uint32_t limit, uint32_t *number) {
    while (first < limit) {
        uint32_t page = first / FS_BITS_PER_BLOCK;
        int rc = fs_block_read(fs_volume.dev, region.start + page, map);
        if (rc < 0) return rc;
        uint32_t base = page * FS_BITS_PER_BLOCK;
        uint32_t end = base + MIN(limit - base, FS_BITS_PER_BLOCK);
        for (; first < end; first++) {
            if (!fs_bit_set(map, first)) {
                *number = first;
                return 0;
            }
        }
    }
    return -E_NO_MEM;
}

static int
load_used(struct FsRegion region, uint32_t first, uint32_t limit, uint32_t number) {
    if (number < first || number >= limit) return -E_INVAL;
    int rc = fs_block_read(fs_volume.dev, region.start + number / FS_BITS_PER_BLOCK, map);
    if (rc < 0) return rc;
    return fs_bit_set(map, number) ? 0 : -E_INVAL;
}

/* A failed write can have changed a prefix. Restore the original page
 * and stop further mutations if even the restoration fails. */
static void
restore_page(uint32_t page, const void *original) {
    if (fs_block_write(fs_volume.dev, page, original) < 0)
        fs_volume.write_failed = true;
}

static int
flip_bit(struct FsRegion region, uint32_t number) {
    uint32_t page = region.start + number / FS_BITS_PER_BLOCK;
    uint32_t bit = number % FS_BITS_PER_BLOCK;
    uint8_t mask = (uint8_t)(1U << (bit % 8));
    map[bit / 8] ^= mask;
    int rc = fs_block_write(fs_volume.dev, page, map);
    if (rc < 0) {
        map[bit / 8] ^= mask;
        restore_page(page, map);
    }
    return rc;
}

int
fs_alloc_block(uint32_t *out) {
    if (!out) return -E_INVAL;
    int rc = check_writable();
    if (rc < 0) return rc;
    const struct FsSuperblock *sb = &fs_volume.sb;
    uint32_t block;
    rc = find_free(sb->block_bitmap, sb->data.start, sb->block_count, &block);
    if (rc < 0) return rc;

    /* Zero before publishing the allocation. Reuse the table buffer. */
    memset(table, 0, sizeof(table));
    rc = fs_block_write(fs_volume.dev, block, table);
    if (rc < 0) return rc;
    rc = flip_bit(sb->block_bitmap, block);
    if (rc == 0) *out = block;
    return rc;
}

int
fs_free_block(uint32_t block) {
    int rc = check_writable();
    if (rc < 0) return rc;
    const struct FsSuperblock *sb = &fs_volume.sb;
    rc = load_used(sb->block_bitmap, sb->data.start, sb->block_count, block);
    if (rc < 0) return rc;
    return flip_bit(sb->block_bitmap, block);
}

/* Undo a release during a serialized shrink. No other operation could
 * have reused this block. Its previous data must survive the rollback. */
int
fs_reclaim_block(uint32_t block) {
    const struct FsSuperblock *sb = &fs_volume.sb;
    if (block < sb->data.start || block >= sb->block_count) return -E_INVAL;
    uint32_t page = sb->block_bitmap.start + block / FS_BITS_PER_BLOCK;
    int rc = fs_block_read(fs_volume.dev, page, map);
    if (rc < 0) return rc;
    if (fs_bit_set(map, block)) return -E_INVAL;
    return flip_bit(sb->block_bitmap, block);
}

/* Both a free slot and an allocated empty inode have zero size and links.
 * Save the old slot until the table and bitmap have both been written. */
static int
change_inode(uint32_t number, enum FsInodeType type) {
    const struct FsSuperblock *sb = &fs_volume.sb;
    uint32_t page = sb->inode_table.start + number / FS_INODES_PER_BLOCK;
    int rc = fs_block_read(fs_volume.dev, page, table);
    if (rc < 0) return rc;
    struct FsInode *slot = &table[number % FS_INODES_PER_BLOCK];
    struct FsInode original = *slot;
    if (type == FS_INODE_FREE) {
        if (original.type != FS_INODE_FILE && original.type != FS_INODE_DIR) return -E_INVAL;
        if (original.size_bytes || original.indirect) return -E_BUSY;
        for (uint32_t i = 0; i < FS_DIRECT_COUNT; i++)
            if (original.direct[i]) return -E_BUSY;
    } else if (original.type != FS_INODE_FREE) {
        return -E_INVAL;
    }

    *slot = (struct FsInode){.type = type};
    rc = fs_block_write(fs_volume.dev, page, table);
    if (rc == 0) rc = flip_bit(sb->inode_bitmap, number);
    if (rc < 0) {
        *slot = original;
        restore_page(page, table);
    }
    return rc;
}

int
fs_alloc_inode(enum FsInodeType type, uint32_t *out) {
    if (!out || (type != FS_INODE_FILE && type != FS_INODE_DIR)) return -E_INVAL;
    int rc = check_writable();
    if (rc < 0) return rc;
    const struct FsSuperblock *sb = &fs_volume.sb;
    uint32_t number;
    rc = find_free(sb->inode_bitmap, FS_ROOT_INODE + 1, sb->inode_count, &number);
    if (rc < 0) return rc;
    rc = change_inode(number, type);
    if (rc == 0) *out = number;
    return rc;
}

int
fs_free_inode(uint32_t number) {
    int rc = check_writable();
    if (rc < 0) return rc;
    const struct FsSuperblock *sb = &fs_volume.sb;
    rc = load_used(sb->inode_bitmap, FS_ROOT_INODE + 1, sb->inode_count, number);
    if (rc < 0) return rc;
    return change_inode(number, FS_INODE_FREE);
}

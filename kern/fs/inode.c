#include <inc/error.h>
#include <inc/string.h>
#include <kern/fs/internal.h>

/* One edit covers a single write chunk, a resize, or an unlink. Unlink
 * can touch a directory page, its index and two inode table pages, and
 * release both the directory's and the file's blocks. Bitmap operations
 * already restore their own failed writes. Keep only successful changes. */
#define MAX_EDIT_BLOCKS (2 * (FS_DIRECT_COUNT + FS_INDIRECT_COUNT + 1))

static struct {
    struct {
        uint32_t number;
        uint8_t bytes[FS_BLOCK_SIZE];
    } pages[4];
    size_t page_count;
    uint32_t blocks[MAX_EDIT_BLOCKS];
    size_t block_count;
    bool releasing;
} edit;

static uint8_t buffer[FS_BLOCK_SIZE];

int
fs_begin_edit(void) {
    if (!fs_volume.dev) return -E_NO_ENT;
    if (fs_volume.write_failed) return -E_IO;
    edit.page_count = edit.block_count = 0;
    return 0;
}

int
fs_end_edit(int result) {
    if (result >= 0) return result;

    /* Restore even the last attempted page. A device may have written a
     * prefix before reporting an error. Never reuse uncertain blocks. */
    while (edit.page_count) {
        size_t i = --edit.page_count;
        if (fs_block_write(fs_volume.dev, edit.pages[i].number, edit.pages[i].bytes) < 0)
            fs_volume.write_failed = true;
    }
    while (edit.block_count) {
        uint32_t block = edit.blocks[--edit.block_count];
        int rc = edit.releasing ? fs_reclaim_block(block) : fs_free_block(block);
        if (rc < 0) fs_volume.write_failed = true;
    }
    return result;
}

/* Save the original page before changing it. The caller edits buffer. */
static int
prepare_page(uint32_t block) {
    size_t i = edit.page_count;
    if (i == sizeof(edit.pages) / sizeof(edit.pages[0])) return -E_NO_MEM;
    int rc = fs_block_read(fs_volume.dev, block, buffer);
    if (rc < 0) return rc;
    edit.pages[i].number = block;
    memcpy(edit.pages[i].bytes, buffer, sizeof(buffer));
    edit.page_count++;
    return 0;
}

/* No edit mixes allocation and release. A released block must remain
 * untouched until the edit succeeds, so undo only needs its number. */
static int
change_block(uint32_t *link, bool release) {
    if (edit.block_count == MAX_EDIT_BLOCKS) return -E_NO_MEM;
    if (edit.block_count && release != edit.releasing) return -E_INVAL;
    int rc = release ? fs_free_block(*link) : fs_alloc_block(link);
    if (rc < 0) return rc;
    edit.releasing = release;
    edit.blocks[edit.block_count++] = *link;
    if (release) *link = 0;
    return 0;
}

static int
store_inode(const struct FsNode *node) {
    uint32_t page = fs_volume.sb.inode_table.start + node->number / FS_INODES_PER_BLOCK;
    int rc = prepare_page(page);
    if (rc < 0) return rc;
    size_t offset = (node->number % FS_INODES_PER_BLOCK) * sizeof(struct FsInode);
    memcpy(buffer + offset, &node->inode, sizeof(node->inode));
    return fs_block_write(fs_volume.dev, page, buffer);
}

static uint32_t
block_count(uint64_t size) {
    return (uint32_t)CEILDIV(size, FS_BLOCK_SIZE);
}

/* Reserve space without publishing a larger size. */
static int
grow_mapping(struct FsNode *node, uint64_t size) {
    uint32_t old_count = block_count(node->inode.size_bytes);
    uint32_t count = block_count(size);
    if (old_count <= FS_DIRECT_COUNT && count > FS_DIRECT_COUNT) {
        int rc = change_block(&node->inode.indirect, false);
        if (rc < 0) return rc;
    }
    for (uint32_t i = old_count; i < count; i++) {
        int rc = change_block(&node->blocks[i], false);
        if (rc < 0) return rc;
    }
    return 0;
}

/* Data is ready before growth becomes visible. On shrink, detach links
 * before releasing their blocks. Retain the old numbers until then. */
static int
publish_size(struct FsNode *node, uint64_t size) {
    uint32_t old_count = block_count(node->inode.size_bytes);
    uint32_t count = block_count(size);
    uint32_t index = node->inode.indirect;
    if (count > FS_DIRECT_COUNT && count != old_count) {
        int rc = prepare_page(index);
        if (rc < 0) return rc;
        size_t used = (count - FS_DIRECT_COUNT) * sizeof(uint32_t);
        memcpy(buffer, node->blocks + FS_DIRECT_COUNT, used);
        memset(buffer + used, 0, FS_BLOCK_SIZE - used);
        rc = fs_block_write(fs_volume.dev, index, buffer);
        if (rc < 0) return rc;
    }
    if (count <= FS_DIRECT_COUNT) node->inode.indirect = 0;
    for (uint32_t i = 0; i < FS_DIRECT_COUNT; i++)
        node->inode.direct[i] = i < count ? node->blocks[i] : 0;
    node->inode.size_bytes = size;
    int rc = store_inode(node);
    if (rc < 0) return rc;
    for (uint32_t i = count; i < old_count; i++) {
        rc = change_block(&node->blocks[i], true);
        if (rc < 0) return rc;
    }
    if (index && !node->inode.indirect) return change_block(&index, true);
    return 0;
}

int
fs_node_resize(struct FsNode *node, uint64_t size) {
    uint64_t old = node->inode.size_bytes;
    if (size > FS_MAX_FILE_SIZE) return -E_INVAL;
    if (old == size) return 0;
    if (size > old) {
        int rc = grow_mapping(node, size);
        if (rc < 0) return rc;

        /* Growth can expose stale bytes in the last retained block.
         * Newly allocated blocks are already zero. */
        size_t tail = old % FS_BLOCK_SIZE;
        if (tail) {
            uint32_t page = node->blocks[old / FS_BLOCK_SIZE];
            rc = prepare_page(page);
            if (rc < 0) return rc;
            memset(buffer + tail, 0, MIN(size - old, FS_BLOCK_SIZE - tail));
            rc = fs_block_write(fs_volume.dev, page, buffer);
            if (rc < 0) return rc;
        }
    }
    return publish_size(node, size);
}

int
fs_node_write_chunk(struct FsNode *node, uint64_t offset, const void *src, size_t count) {
    size_t within = offset % FS_BLOCK_SIZE;
    if (!count || offset > node->inode.size_bytes || count > FS_BLOCK_SIZE - within)
        return -E_INVAL;
    uint64_t end = offset + count;
    if (end > FS_MAX_FILE_SIZE) return -E_INVAL;
    bool growing = end > node->inode.size_bytes;
    if (growing) {
        int rc = grow_mapping(node, end);
        if (rc < 0) return rc;
    }
    uint32_t block = node->blocks[offset / FS_BLOCK_SIZE];
    int rc = prepare_page(block);
    if (rc < 0) return rc;
    memcpy(buffer + within, src, count);
    rc = fs_block_write(fs_volume.dev, block, buffer);
    if (rc < 0) return rc;
    return growing ? publish_size(node, end) : 0;
}

ssize_t
fs_node_read(const struct FsNode *node, uint64_t offset, void *dst, size_t count) {
    if (offset >= node->inode.size_bytes) return 0;
    count = MIN(count, node->inode.size_bytes - offset);
    size_t done = 0;
    while (done < count) {
        uint32_t block = node->blocks[offset / FS_BLOCK_SIZE];
        int rc = fs_block_read(fs_volume.dev, block, buffer);
        if (rc < 0) return done ? (ssize_t)done : rc;
        size_t within = offset % FS_BLOCK_SIZE;
        size_t n = MIN(count - done, FS_BLOCK_SIZE - within);
        memcpy((uint8_t *)dst + done, buffer + within, n);
        done += n;
        offset += n;
    }
    return (ssize_t)done;
}

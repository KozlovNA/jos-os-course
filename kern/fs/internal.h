#ifndef JOS_KERN_FS_INTERNAL_H
#define JOS_KERN_FS_INTERNAL_H

#include <kern/fs/fs.h>
#include <kern/fs/ondisk.h>

/* One volume. All FS calls, including mount and format, are serialized. */
struct FsVolume {
    const struct BlockDevice *dev;
    struct FsSuperblock sb;
    bool write_failed; /* Could not restore metadata after an I/O error. */
};

extern struct FsVolume fs_volume;

static inline bool
fs_bit_set(const uint8_t *map, uint32_t number) {
    uint32_t bit = number % FS_BITS_PER_BLOCK;
    return (map[bit / 8] & (1U << (bit % 8))) != 0;
}

/* Return -E_NO_MEM on exhaustion. Publish numbers only on success.
 * Callers must remove references before freeing blocks or empty inodes. */
int fs_alloc_block(uint32_t *out);
int fs_free_block(uint32_t block);
int fs_alloc_inode(enum FsInodeType type, uint32_t *out);
int fs_free_inode(uint32_t number);
int fs_reclaim_block(uint32_t block);

/* A checked inode and its logical-to-physical mapping. Keep off the stack. */
struct FsNode {
    uint32_t number;
    struct FsInode inode;
    uint32_t blocks[FS_DIRECT_COUNT + FS_INDIRECT_COUNT];
};

/* The returned node is valid until the next path lookup. */
int fs_open_file(const char *path, struct FsNode **out);
int fs_load_node(uint32_t number, struct FsNode *node);
ssize_t fs_node_read(const struct FsNode *node, uint64_t offset, void *dst, size_t count);

/* Serialized, non-nesting edits. Discard in-memory nodes after rollback. */
int fs_begin_edit(void);
int fs_end_edit(int result);
int fs_node_resize(struct FsNode *node, uint64_t size);
int fs_node_write_chunk(struct FsNode *node, uint64_t offset, const void *src, size_t count);

#endif

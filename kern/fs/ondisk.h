#ifndef JOS_KERN_FS_ONDISK_H
#define JOS_KERN_FS_ONDISK_H

#include <kern/fs/block.h>

/* JOSFS v1. Copy records between byte buffers and aligned objects with
 * memcpy. All integers on disk are little-endian, as on the JOS target. */
#if __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "JOSFS v1 needs little-endian record encoding"
#endif

#define FS_MAGIC          "JOSFS"
#define FS_VERSION        1U
#define FS_ROOT_INODE     1U
#define FS_DIRECT_COUNT   12U
#define FS_INDIRECT_COUNT (FS_BLOCK_SIZE / sizeof(uint32_t))
#define FS_MAX_FILE_SIZE  ((FS_DIRECT_COUNT + FS_INDIRECT_COUNT) * FS_BLOCK_SIZE)
#define FS_NAME_MAX       56U
#define FS_BITS_PER_BLOCK (8U * FS_BLOCK_SIZE)

/* Block numbers are absolute. Each region covers [start, start + blocks). */
struct FsRegion {
    uint32_t start;
    uint32_t blocks;
};

/* First 64 bytes of block zero. The remainder of the block is reserved. */
struct FsSuperblock {
    char magic[8];
    uint32_t version;
    uint32_t block_size;
    uint32_t block_count;
    uint32_t inode_count; /* Includes reserved slot zero and the root. */
    struct FsRegion inode_bitmap;
    struct FsRegion block_bitmap;
    struct FsRegion inode_table;
    struct FsRegion data;
    uint32_t root_inode;
    uint32_t reserved;
};

enum FsInodeType {
    FS_INODE_FREE = 0,
    FS_INODE_FILE = 1,
    FS_INODE_DIR = 2,
};

/* Block zero cannot contain file data, so zero denotes a missing link. */
struct FsInode {
    uint64_t size_bytes;
    uint32_t type;
    uint32_t direct[FS_DIRECT_COUNT];
    uint32_t indirect;
};

struct FsDirEntry {
    uint32_t inode; /* Zero denotes a free entry. */
    uint16_t type;
    uint16_t name_length;
    char name[FS_NAME_MAX]; /* Counted bytes, no terminator required. */
};

#define FS_INODES_PER_BLOCK (FS_BLOCK_SIZE / sizeof(struct FsInode))

_Static_assert(FS_BLOCK_SIZE == 4096, "v1 block size");
_Static_assert(sizeof(struct FsRegion) == 8, "v1 region size");
_Static_assert(sizeof(struct FsSuperblock) == 64, "v1 superblock size");
_Static_assert(offsetof(struct FsSuperblock, inode_bitmap) == 24, "v1 region offset");
_Static_assert(offsetof(struct FsSuperblock, root_inode) == 56, "v1 root offset");
_Static_assert(sizeof(struct FsInode) == 64, "v1 inode size");
_Static_assert(offsetof(struct FsInode, direct) == 12, "v1 direct offset");
_Static_assert(offsetof(struct FsInode, indirect) == 60, "v1 indirect offset");
_Static_assert(sizeof(struct FsDirEntry) == 64, "v1 directory entry size");
_Static_assert(offsetof(struct FsDirEntry, name) == 8, "v1 name offset");

/* Both operations use the number of complete blocks from fs_block_count().
 * Neither performs I/O. On failure fs_compute_layout leaves *out unchanged. */
int fs_compute_layout(uint64_t block_count, struct FsSuperblock *out);
int fs_validate_layout(uint64_t block_count, const struct FsSuperblock *sb);

#endif

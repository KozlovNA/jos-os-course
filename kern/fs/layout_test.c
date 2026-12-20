#include <inc/error.h>
#include <inc/string.h>
#include <kern/fs/ondisk.h>

#ifdef JOS_KERNEL
#include <inc/assert.h>
#else
#include <assert.h>
#endif

static void
test_layout_boundaries(void) {
    /* Values on both sides of each allocation-unit boundary. */
    const struct {
        uint32_t blocks, inode_map, block_map, table;
    } cases[] = {
            {5, 1, 1, 1},
            {256, 1, 1, 1},
            {257, 1, 1, 2},
            {32768, 1, 1, 128},
            {32769, 1, 2, 129},
            {131072, 1, 4, 512},
            {131073, 2, 5, 513},
            {UINT32_MAX, 32768, 131072, 16777216},
    };
    struct FsSuperblock sb;
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        assert(fs_compute_layout(cases[i].blocks, &sb) == 0);
        assert(sb.block_count == cases[i].blocks);
        assert(sb.inode_count == cases[i].table * 64);
        assert(sb.inode_bitmap.start == 1);
        assert(sb.inode_bitmap.blocks == cases[i].inode_map);
        assert(sb.block_bitmap.start == 1 + cases[i].inode_map);
        assert(sb.block_bitmap.blocks == cases[i].block_map);
        assert(sb.inode_table.start == sb.block_bitmap.start + cases[i].block_map);
        assert(sb.inode_table.blocks == cases[i].table);
        assert(sb.data.start == sb.inode_table.start + cases[i].table);
        assert(sb.data.blocks && (uint64_t)sb.data.start + sb.data.blocks == cases[i].blocks);
        assert(fs_validate_layout(cases[i].blocks, &sb) == 0);
    }

    struct FsSuperblock before = sb;
    const uint64_t invalid[] = {0, 1, 2, 3, 4, (uint64_t)UINT32_MAX + 1, UINT64_MAX};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
        assert(fs_compute_layout(invalid[i], &sb) == -E_INVAL);
        assert(memcmp(&sb, &before, sizeof(sb)) == 0);
        assert(fs_validate_layout(invalid[i], &sb) == -E_INVAL);
    }
    assert(fs_compute_layout(16, NULL) == -E_INVAL);
    assert(fs_validate_layout(16, NULL) == -E_INVAL);
}

static void
test_superblock_bytes(void) {
    /* 16 complete blocks plus one unused sector. No device I/O methods. */
    const struct BlockDevice dev = {.sector_count = 129, .sector_size = 512};
    const uint64_t blocks = fs_block_count(&dev);
    const uint8_t expected[64] = {
            'J',
            'O',
            'S',
            'F',
            'S',
            [8] = 1,
            [13] = 0x10,
            [16] = 16,
            [20] = 64,
            [24] = 1,
            [28] = 1,
            [32] = 2,
            [36] = 1,
            [40] = 3,
            [44] = 1,
            [48] = 4,
            [52] = 12,
            [56] = 1,
    };
    struct FsSuperblock sb;
    assert(blocks == 16);
    assert(fs_compute_layout(blocks, &sb) == 0);
    assert(memcmp(&sb, expected, sizeof(expected)) == 0);
    assert(fs_validate_layout(blocks - 1, &sb) == -E_INVAL);
    assert(fs_validate_layout(blocks + 1, &sb) == -E_INVAL);

    /* Decode from an unaligned buffer. Corrupt each byte in isolation,
     * including the magic, region lengths, root number and reserved field. */
    _Alignas(8) uint8_t raw[1 + sizeof(sb)];
    memcpy(raw + 1, expected, sizeof(expected));
    for (size_t i = 1; i < sizeof(raw); i++) {
        raw[i] ^= 0x80;
        memcpy(&sb, raw + 1, sizeof(sb));
        assert(fs_validate_layout(blocks, &sb) == -E_INVAL);
        raw[i] ^= 0x80;
    }
    memcpy(&sb, raw + 1, sizeof(sb));
    assert(fs_validate_layout(blocks, &sb) == 0);
}

static void
test_record_bytes(void) {
    /* Check the file size, type and both ends of the direct pointer array. */
    const struct FsInode inode = {
            .size_bytes = FS_MAX_FILE_SIZE,
            .type = FS_INODE_FILE,
            .direct = {[0] = 4, [11] = 15},
            .indirect = 16,
    };
    const uint8_t inode_bytes[64] = {[1] = 0xc0, [2] = 0x40, [8] = 1, [12] = 4, [56] = 15, [60] = 16};
    assert(memcmp(&inode, inode_bytes, sizeof(inode_bytes)) == 0);

    struct FsDirEntry entry = {.inode = 0x1234, .type = FS_INODE_DIR, .name_length = FS_NAME_MAX};
    memset(entry.name, 'x', sizeof(entry.name));
    const uint8_t header[] = {0x34, 0x12, 0, 0, 2, 0, 56, 0};
    assert(memcmp(&entry, header, sizeof(header)) == 0);
    assert(entry.name[55] == 'x');
}

void
fs_layout_test(void) {
    test_layout_boundaries();
    test_superblock_bytes();
    test_record_bytes();
}

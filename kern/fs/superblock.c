#include <inc/error.h>
#include <inc/string.h>
#include <kern/fs/internal.h>

struct FsVolume fs_volume;

/* Shared by mount and serialized inode lookups. */
static uint8_t inode_map[FS_BLOCK_SIZE], block_map[FS_BLOCK_SIZE];
static struct FsInode inodes[FS_INODES_PER_BLOCK];
static uint32_t links[FS_DIRECT_COUNT + FS_INDIRECT_COUNT];

static int
read_map(const struct BlockDevice *dev, uint32_t page, uint8_t *map,
         uint32_t first, uint32_t end) {
    int rc = fs_block_read(dev, page, map);
    if (rc < 0) return rc;
    for (uint32_t i = 0; i < first; i++)
        if (!fs_bit_set(map, i)) return -E_INVAL;
    for (uint32_t i = end; i < FS_BITS_PER_BLOCK; i++)
        if (!fs_bit_set(map, i)) return -E_INVAL;
    return 0;
}

/* The cached page number belongs to this validation pass only. */
static int
check_link(const struct FsVolume *vol, uint32_t block, uint32_t *cached_page) {
    const struct FsSuperblock *sb = &vol->sb;
    if (block < sb->data.start || block >= sb->block_count) return -E_INVAL;
    uint32_t page = sb->block_bitmap.start + block / FS_BITS_PER_BLOCK;
    if (*cached_page != page) {
        int rc = fs_block_read(vol->dev, page, block_map);
        if (rc < 0) return rc;
        *cached_page = page;
    }
    return fs_bit_set(block_map, block) ? 0 : -E_INVAL;
}

static int
check_inode(const struct FsVolume *vol, const struct FsInode *inode, uint32_t *cached_page, uint32_t *blocks) {
    if (inode->type != FS_INODE_DIR && inode->type != FS_INODE_FILE) return -E_INVAL;
    if (inode->type == FS_INODE_DIR && inode->size_bytes % sizeof(struct FsDirEntry)) return -E_INVAL;
    if (inode->size_bytes > FS_MAX_FILE_SIZE) return -E_INVAL;

    /* V1 stores dense files. Every link past EOF must be zero. */
    uint32_t count = (uint32_t)CEILDIV(inode->size_bytes, FS_BLOCK_SIZE);
    uint32_t capacity = FS_DIRECT_COUNT;
    memcpy(blocks, inode->direct, sizeof(inode->direct));
    if (count > FS_DIRECT_COUNT) {
        int rc = check_link(vol, inode->indirect, cached_page);
        if (rc < 0) return rc;
        rc = fs_block_read(vol->dev, inode->indirect, blocks + FS_DIRECT_COUNT);
        if (rc < 0) return rc;
        capacity += FS_INDIRECT_COUNT;
    } else if (inode->indirect) {
        return -E_INVAL;
    }
    for (uint32_t i = 0; i < count; i++) {
        if (blocks[i] == inode->indirect) return -E_INVAL;
        int rc = check_link(vol, blocks[i], cached_page);
        if (rc < 0) return rc;
        for (uint32_t j = 0; j < i; j++)
            if (blocks[i] == blocks[j]) return -E_INVAL;
    }
    for (uint32_t i = count; i < capacity; i++)
        if (blocks[i]) return -E_INVAL;
    return 0;
}

int
fs_load_node(uint32_t number, struct FsNode *node) {
    const struct FsSuperblock *sb = &fs_volume.sb;
    if (!fs_volume.dev) return -E_NO_ENT;
    if (!number || number >= sb->inode_count) return -E_INVAL;
    uint32_t page = sb->inode_bitmap.start + number / FS_BITS_PER_BLOCK;
    int rc = fs_block_read(fs_volume.dev, page, inode_map);
    if (rc < 0) return rc;
    if (!fs_bit_set(inode_map, number)) return -E_INVAL;
    page = sb->inode_table.start + number / FS_INODES_PER_BLOCK;
    rc = fs_block_read(fs_volume.dev, page, inodes);
    if (rc < 0) return rc;
    node->number = number;
    node->inode = inodes[number % FS_INODES_PER_BLOCK];
    uint32_t cached_page = 0;
    return check_inode(&fs_volume, &node->inode, &cached_page, node->blocks);
}

/* При монтировании один бит соответствует одному блоку в текущем диапазоне.
 * Вторая ссылка на тот же блок означает, что при записи можно испортить другой файл. */
static uint8_t claimed[FS_BLOCK_SIZE];

static bool
claim_block(uint32_t block, uint32_t page_index, uint32_t *next) {
    uint32_t page = block / FS_BITS_PER_BLOCK;
    if (page > page_index && page < *next) *next = page;
    if (page != page_index) return true;
    if (fs_bit_set(claimed, block)) return false;
    uint32_t bit = block % FS_BITS_PER_BLOCK;
    claimed[bit / 8] |= 1U << (bit % 8);
    return true;
}

/* Проверяем владельцев блоков данных и самих таблиц косвенной адресации. */
static int
check_owners(const struct FsVolume *vol, uint32_t *cached_page, uint32_t page_index, uint32_t *next) {
    const struct FsSuperblock *sb = &vol->sb;
    const struct FsInode empty = {0};
    for (uint32_t i = 0; i < sb->inode_table.blocks; i++) {
        uint32_t base = i * FS_INODES_PER_BLOCK;
        if (base % FS_BITS_PER_BLOCK == 0) {
            uint32_t page = sb->inode_bitmap.start + base / FS_BITS_PER_BLOCK;
            int rc = read_map(vol->dev, page, inode_map, base ? 0 : FS_ROOT_INODE + 1,
                              MIN(sb->inode_count - base, FS_BITS_PER_BLOCK));
            if (rc < 0) return rc;
        }
        int rc = fs_block_read(vol->dev, sb->inode_table.start + i, inodes);
        if (rc < 0) return rc;
        for (uint32_t j = 0; j < FS_INODES_PER_BLOCK; j++) {
            uint32_t number = base + j;
            if (!number || !fs_bit_set(inode_map, number)) {
                if (memcmp(&inodes[j], &empty, sizeof(empty))) return -E_INVAL;
                continue;
            }
            if (number == FS_ROOT_INODE && inodes[j].type != FS_INODE_DIR) return -E_INVAL;
            rc = check_inode(vol, &inodes[j], cached_page, links);
            if (rc < 0) return rc;
            if (inodes[j].indirect && !claim_block(inodes[j].indirect, page_index, next))
                return -E_INVAL;
            uint32_t count = CEILDIV(inodes[j].size_bytes, FS_BLOCK_SIZE);
            for (uint32_t k = 0; k < count; k++)
                if (!claim_block(links[k], page_index, next)) return -E_INVAL;
        }
    }
    return 0;
}

static int
check_metadata(const struct FsVolume *vol) {
    const struct FsSuperblock *sb = &vol->sb;
    uint32_t cached_page = 0;
    for (uint32_t i = 0; i < sb->block_bitmap.blocks; i++) {
        uint32_t base = i * FS_BITS_PER_BLOCK;
        uint32_t reserved = base < sb->data.start ? sb->data.start - base : 0;
        cached_page = sb->block_bitmap.start + i;
        int rc = read_map(vol->dev, cached_page, block_map, MIN(reserved, FS_BITS_PER_BLOCK),
                          MIN(sb->block_count - base, FS_BITS_PER_BLOCK));
        if (rc < 0) return rc;
    }

    /* Одна страница покрывает 128 МиБ диска. Повторяем обход только для
     * диапазонов, на которые действительно есть ссылки из inode. */
    uint32_t page_index = sb->data.start / FS_BITS_PER_BLOCK;
    while (page_index < sb->block_bitmap.blocks) {
        uint32_t next = sb->block_bitmap.blocks;
        memset(claimed, 0, sizeof(claimed));
        int rc = check_owners(vol, &cached_page, page_index, &next);
        if (rc < 0) return rc;
        page_index = next;
    }
    return 0;
}

int
fs_mount(const struct BlockDevice *dev) {
    if (fs_volume.dev) return -E_BUSY;
    if (!dev || !dev->read || !dev->write || !dev->flush) return -E_INVAL;

    struct FsVolume candidate = {.dev = dev};
    int rc = fs_block_read(dev, 0, block_map);
    if (rc < 0) return rc;
    memcpy(&candidate.sb, block_map, sizeof(candidate.sb));
    rc = fs_validate_layout(fs_block_count(dev), &candidate.sb);
    if (rc < 0) return rc;
    for (size_t i = sizeof(candidate.sb); i < FS_BLOCK_SIZE; i++)
        if (block_map[i]) return -E_INVAL;

    rc = check_metadata(&candidate);
    if (rc < 0) return rc;
    fs_volume = candidate;
    return 0;
}

int
fs_sync(void) {
    if (!fs_volume.dev) return -E_NO_ENT;
    return fs_volume.dev->flush();
}

int
fs_unmount(void) {
    int rc = fs_sync();
    if (rc < 0) return rc;
    fs_volume = (struct FsVolume){0};
    return 0;
}

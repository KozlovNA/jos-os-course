#include <inc/error.h>
#include <inc/string.h>
#include <kern/fs/internal.h>

/* Alternate two buffers while walking the path. Depth has no effect on
 * stack use. One-byte components require at least two bytes per level. */
static struct FsNode nodes[2];
static uint32_t ancestors[FS_PATH_MAX / 2 + 1];
static struct FsDirEntry entries[FS_BLOCK_SIZE / sizeof(struct FsDirEntry)];

struct Lookup {
    struct FsNode *parent; /* NULL for the root. */
    struct FsNode *target; /* NULL for an absent final component. */
    size_t depth;          /* Number of ancestors of the target. */
    const char *name;
    size_t length;
    uint64_t slot; /* Matching entry, first hole or EOF. */
    uint64_t keep; /* End of the last other live entry. */
};

static bool
valid_name(const char *name, size_t length) {
    if (!length || length > FS_NAME_MAX) return false;
    if (length == 1 && name[0] == '.') return false;
    if (length == 2 && name[0] == '.' && name[1] == '.') return false;
    for (size_t i = 0; i < length; i++)
        if (!name[i] || name[i] == '/') return false;
    return true;
}

/* Return the number of records, including holes, in this directory page. */
static int
read_entries(const struct FsNode *dir, size_t depth, uint64_t pos) {
    ssize_t bytes = fs_node_read(dir, pos, entries, sizeof(entries));
    if (bytes < 0) return (int)bytes;
    int count = (int)((size_t)bytes / sizeof(*entries));
    for (int i = 0; i < count; i++) {
        const struct FsDirEntry *entry = &entries[i];
        if (!entry->inode) continue;
        if (entry->inode <= FS_ROOT_INODE || entry->inode >= fs_volume.sb.inode_count ||
            entry->inode == dir->number || !valid_name(entry->name, entry->name_length) ||
            (entry->type != FS_INODE_FILE && entry->type != FS_INODE_DIR))
            return -E_INVAL;
        for (size_t j = 0; j < depth; j++)
            if (entry->inode == ancestors[j]) return -E_INVAL;
    }
    return count;
}

static int
load_entry(const struct FsDirEntry *entry, struct FsNode *node) {
    int rc = fs_load_node(entry->inode, node);
    if (rc < 0) return rc;
    return node->inode.type == entry->type ? 0 : -E_INVAL;
}

static int
find_child(struct FsNode *dir, struct FsNode *child, struct Lookup *result) {
    uint64_t size = dir->inode.size_bytes;
    result->parent = dir;
    result->target = NULL;
    result->slot = size;
    result->keep = 0;
    for (uint64_t pos = 0; pos < size; pos += FS_BLOCK_SIZE) {
        int count = read_entries(dir, result->depth - 1, pos);
        if (count < 0) return count;
        for (int i = 0; i < count; i++) {
            const struct FsDirEntry *entry = &entries[i];
            uint64_t offset = pos + i * sizeof(*entry);
            if (!entry->inode) {
                if (result->slot == size) result->slot = offset;
                continue;
            }
            if (entry->name_length == result->length && !memcmp(entry->name, result->name, result->length)) {
                if (result->target) return -E_INVAL;
                int rc = load_entry(entry, child);
                if (rc < 0) return rc;
                result->target = child;
                result->slot = offset;
            } else {
                result->keep = offset + sizeof(*entry);
            }
        }
    }
    return 0;
}

static int
lookup(const char *path, struct Lookup *result) {
    if (!path || !*path || strnlen(path, FS_PATH_MAX + 1) > FS_PATH_MAX) return -E_INVAL;
    if (*path != '/' && strchr(path, '/')) return -E_INVAL;
    const char *name = *path == '/' ? path + 1 : path;
    int rc = fs_load_node(FS_ROOT_INODE, &nodes[0]);
    if (rc < 0) return rc;
    if (nodes[0].inode.type != FS_INODE_DIR) return -E_INVAL;
    if (!*name) {
        *result = (struct Lookup){.target = &nodes[0]};
        return 0;
    }

    for (size_t depth = 0;; depth++) {
        const char *end = name;
        while (*end && *end != '/') end++;
        size_t length = (size_t)(end - name);
        if (!valid_name(name, length) || (*end && !end[1])) return -E_INVAL;
        struct FsNode *dir = &nodes[depth % 2];
        ancestors[depth] = dir->number;
        result->depth = depth + 1;
        result->name = name;
        result->length = length;
        rc = find_child(dir, &nodes[(depth + 1) % 2], result);
        if (rc < 0) return rc;
        if (!result->target) return *end ? -E_NO_ENT : 0;
        if (!*end) return 0;
        if (result->target->inode.type != FS_INODE_DIR) return -E_INVAL;
        name = end + 1;
    }
}

int
fs_open_file(const char *path, struct FsNode **out) {
    struct Lookup found;
    int rc = lookup(path, &found);
    if (rc < 0) return rc;
    if (!found.target) return -E_NO_ENT;
    if (found.target->inode.type != FS_INODE_FILE) return -E_INVAL;
    *out = found.target;
    return 0;
}

static struct FsStat
node_stat(const struct FsNode *node) {
    return (struct FsStat){
            .inode = node->number,
            .type = node->inode.type,
            .size_bytes = node->inode.size_bytes,
    };
}

int
fs_stat(const char *path, struct FsStat *out) {
    if (!out) return -E_INVAL;
    struct Lookup found;
    int rc = lookup(path, &found);
    if (rc < 0) return rc;
    if (!found.target) return -E_NO_ENT;
    *out = node_stat(found.target);
    return 0;
}

int
fs_list(const char *path, FsListVisitor visit, void *context) {
    if (!visit) return -E_INVAL;
    struct Lookup found;
    int rc = lookup(path, &found);
    if (rc < 0) return rc;
    const struct FsNode *dir = found.target;
    if (!dir) return -E_NO_ENT;
    if (dir->inode.type != FS_INODE_DIR) return -E_INVAL;
    struct FsNode *child = dir == &nodes[0] ? &nodes[1] : &nodes[0];
    for (uint64_t pos = 0; pos < dir->inode.size_bytes; pos += FS_BLOCK_SIZE) {
        int count = read_entries(dir, found.depth, pos);
        if (count < 0) return count;
        for (int i = 0; i < count; i++) {
            const struct FsDirEntry *entry = &entries[i];
            if (!entry->inode) continue;
            rc = load_entry(entry, child);
            if (rc < 0) return rc;
            char name[FS_NAME_MAX + 1];
            memcpy(name, entry->name, entry->name_length);
            name[entry->name_length] = 0;
            struct FsStat info = node_stat(child);
            rc = visit(name, &info, context);
            if (rc) return rc;
        }
    }
    return 0;
}

static int
create_entry(const char *path, enum FsInodeType type) {
    struct Lookup found;
    int rc = lookup(path, &found);
    if (rc < 0) return rc;
    if (!found.parent) return -E_INVAL;
    if (found.target) return -E_BUSY;
    if (found.slot == FS_MAX_FILE_SIZE) return -E_NO_MEM;

    rc = fs_begin_edit();
    if (rc < 0) return rc;
    struct FsDirEntry entry = {.type = type, .name_length = (uint16_t)found.length};
    memcpy(entry.name, found.name, found.length);
    rc = fs_alloc_inode(type, &entry.inode);
    if (rc < 0) return fs_end_edit(rc);
    rc = fs_end_edit(fs_node_write_chunk(found.parent, found.slot, &entry, sizeof(entry)));
    if (rc < 0 && fs_free_inode(entry.inode) < 0) fs_volume.write_failed = true;
    return rc;
}

static int
remove_entry(const char *path, enum FsInodeType type) {
    struct Lookup found;
    int rc = lookup(path, &found);
    if (rc < 0) return rc;
    if (!found.target) return -E_NO_ENT;
    if (!found.parent || found.target->inode.type != type) return -E_INVAL;
    /* Removing the last live entry always trims a directory to zero. */
    if (type == FS_INODE_DIR && found.target->inode.size_bytes) return -E_BUSY;
    rc = fs_begin_edit();
    if (rc < 0) return rc;

    if (found.slot >= found.keep) {
        rc = fs_node_resize(found.parent, found.keep);
    } else {
        const struct FsDirEntry empty = {0};
        rc = fs_node_write_chunk(found.parent, found.slot, &empty, sizeof(empty));
    }
    if (rc == 0) rc = fs_node_resize(found.target, 0);
    if (rc == 0) rc = fs_free_inode(found.target->number);
    return fs_end_edit(rc);
}

int
fs_create(const char *path) {
    return create_entry(path, FS_INODE_FILE);
}

int
fs_remove(const char *path) {
    return remove_entry(path, FS_INODE_FILE);
}

int
fs_mkdir(const char *path) {
    return create_entry(path, FS_INODE_DIR);
}

int
fs_rmdir(const char *path) {
    return remove_entry(path, FS_INODE_DIR);
}

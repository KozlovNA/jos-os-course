#include <inc/error.h>
#include <inc/string.h>
#include <kern/fs/internal.h>

/* The caller serializes all FS operations. Each lookup reloads both nodes. */
static struct FsNode root, file;
static struct FsDirEntry entries[FS_BLOCK_SIZE / sizeof(struct FsDirEntry)];

struct Lookup {
    const char *name;
    size_t length;
    uint32_t number; /* Zero if absent. */
    uint64_t slot;   /* Matching entry, first hole or EOF. */
    uint64_t keep;   /* End of the last other live entry. */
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

/* Names are counted on disk. A full 56-byte name has no terminator. */
static int
lookup(const char *name, struct Lookup *result) {
    if (!name) return -E_INVAL;
    if (*name == '/') name++;
    size_t length = strnlen(name, FS_NAME_MAX + 1);
    if (!valid_name(name, length)) return -E_INVAL;
    int rc = fs_load_node(FS_ROOT_INODE, &root);
    if (rc < 0) return rc;
    if (root.inode.type != FS_INODE_DIR) return -E_INVAL;

    uint64_t size = root.inode.size_bytes;
    *result = (struct Lookup){.name = name, .length = length, .slot = size};
    for (uint64_t pos = 0; pos < size; pos += FS_BLOCK_SIZE) {
        ssize_t bytes = fs_node_read(&root, pos, entries, sizeof(entries));
        if (bytes < 0) return (int)bytes;
        for (size_t i = 0; i < (size_t)bytes / sizeof(*entries); i++) {
            const struct FsDirEntry *entry = &entries[i];
            uint64_t offset = pos + i * sizeof(*entry);
            if (!entry->inode) {
                if (result->slot == size) result->slot = offset;
                continue;
            }
            if (entry->inode <= FS_ROOT_INODE || entry->inode >= fs_volume.sb.inode_count ||
                entry->type != FS_INODE_FILE || !valid_name(entry->name, entry->name_length))
                return -E_INVAL;
            if (entry->name_length == length && !memcmp(entry->name, name, length)) {
                if (result->number) return -E_INVAL;
                result->number = entry->inode;
                result->slot = offset;
            } else {
                result->keep = offset + sizeof(*entry);
            }
        }
    }
    if (!result->number) return 0;
    rc = fs_load_node(result->number, &file);
    if (rc < 0) return rc;
    return file.inode.type == FS_INODE_FILE ? 0 : -E_INVAL;
}

static int
open_file(const char *name) {
    struct Lookup found;
    int rc = lookup(name, &found);
    if (rc < 0) return rc;
    return found.number ? 0 : -E_NO_ENT;
}

int
fs_create(const char *name) {
    struct Lookup found;
    int rc = lookup(name, &found);
    if (rc < 0) return rc;
    if (found.number) return -E_BUSY;
    if (found.slot == FS_MAX_FILE_SIZE) return -E_NO_MEM;

    rc = fs_begin_edit();
    if (rc < 0) return rc;
    struct FsDirEntry entry = {.type = FS_INODE_FILE, .name_length = (uint16_t)found.length};
    memcpy(entry.name, found.name, found.length);
    rc = fs_alloc_inode(FS_INODE_FILE, &entry.inode);
    if (rc < 0) return fs_end_edit(rc);
    rc = fs_end_edit(fs_node_write_chunk(&root, found.slot, &entry, sizeof(entry)));
    if (rc < 0 && fs_free_inode(entry.inode) < 0) fs_volume.write_failed = true;
    return rc;
}

int
fs_stat(const char *name, struct FsStat *out) {
    if (!out) return -E_INVAL;
    int rc = open_file(name);
    if (rc < 0) return rc;
    *out = (struct FsStat){
            .inode = file.number,
            .type = file.inode.type,
            .size_bytes = file.inode.size_bytes,
    };
    return 0;
}

int
fs_remove(const char *name) {
    struct Lookup found;
    int rc = lookup(name, &found);
    if (rc < 0) return rc;
    if (!found.number) return -E_NO_ENT;
    rc = fs_begin_edit();
    if (rc < 0) return rc;

    /* Keep other entries at stable offsets. Reclaim trailing empty pages. */
    if (found.slot >= found.keep) {
        rc = fs_node_resize(&root, found.keep);
    } else {
        const struct FsDirEntry empty = {0};
        rc = fs_node_write_chunk(&root, found.slot, &empty, sizeof(empty));
    }
    if (rc == 0) rc = fs_node_resize(&file, 0);
    /* Free the inode last. Its allocator handles its own rollback. */
    if (rc == 0) rc = fs_free_inode(file.number);
    return fs_end_edit(rc);
}

int
fs_truncate(const char *name, uint64_t size) {
    if (size > FS_MAX_FILE_SIZE) return -E_INVAL;
    int rc = open_file(name);
    if (rc < 0) return rc;
    rc = fs_begin_edit();
    if (rc < 0) return rc;
    return fs_end_edit(fs_node_resize(&file, size));
}

static bool
valid_buffer(const void *buffer, size_t count) {
    return !count || (buffer && count <= UINTPTR_MAX - (uintptr_t)buffer);
}

ssize_t
fs_read(const char *name, uint64_t offset, void *dst, size_t count) {
    if (!valid_buffer(dst, count)) return -E_INVAL;
    int rc = open_file(name);
    if (rc < 0) return rc;
    return fs_node_read(&file, offset, dst, count);
}

ssize_t
fs_write(const char *name, uint64_t offset, const void *src, size_t count) {
    if (!valid_buffer(src, count) || offset > FS_MAX_FILE_SIZE || count > FS_MAX_FILE_SIZE - offset)
        return -E_INVAL;
    int rc = open_file(name);
    if (rc < 0) return rc;
    if (offset > file.inode.size_bytes) return -E_INVAL;
    size_t done = 0;
    while (done < count) {
        size_t n = MIN(count - done, FS_BLOCK_SIZE - offset % FS_BLOCK_SIZE);
        rc = fs_begin_edit();
        if (rc == 0)
            rc = fs_end_edit(fs_node_write_chunk(&file, offset, (const uint8_t *)src + done, n));
        if (rc < 0) return done ? (ssize_t)done : rc;
        done += n;
        offset += n;
    }
    return (ssize_t)done;
}

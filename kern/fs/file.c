#include <inc/error.h>
#include <kern/fs/internal.h>

int
fs_truncate(const char *path, uint64_t size) {
    if (size > FS_MAX_FILE_SIZE) return -E_INVAL;
    struct FsNode *file;
    int rc = fs_open_file(path, &file);
    if (rc < 0) return rc;
    rc = fs_begin_edit();
    if (rc < 0) return rc;
    return fs_end_edit(fs_node_resize(file, size));
}

static bool
valid_buffer(const void *buffer, size_t count) {
    return !count || (buffer && count <= UINTPTR_MAX - (uintptr_t)buffer);
}

ssize_t
fs_read(const char *path, uint64_t offset, void *dst, size_t count) {
    if (!valid_buffer(dst, count)) return -E_INVAL;
    struct FsNode *file;
    int rc = fs_open_file(path, &file);
    if (rc < 0) return rc;
    return fs_node_read(file, offset, dst, count);
}

ssize_t
fs_write(const char *path, uint64_t offset, const void *src, size_t count) {
    if (!valid_buffer(src, count) || offset > FS_MAX_FILE_SIZE || count > FS_MAX_FILE_SIZE - offset)
        return -E_INVAL;
    struct FsNode *file;
    int rc = fs_open_file(path, &file);
    if (rc < 0) return rc;
    if (offset > file->inode.size_bytes) return -E_INVAL;
    size_t done = 0;
    while (done < count) {
        size_t n = MIN(count - done, FS_BLOCK_SIZE - offset % FS_BLOCK_SIZE);
        rc = fs_begin_edit();
        if (rc == 0)
            rc = fs_end_edit(fs_node_write_chunk(file, offset, (const uint8_t *)src + done, n));
        if (rc < 0) return done ? (ssize_t)done : rc;
        done += n;
        offset += n;
    }
    return (ssize_t)done;
}

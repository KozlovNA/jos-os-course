#include <inc/error.h>
#include <inc/string.h>
#include <kern/ramdisk.h>

static struct BlockDevice device;
static uint8_t *data;
static enum RamdiskFault pending_fault;

void
ramdisk_fail_next(enum RamdiskFault fault) {
    pending_fault = fault;
}

static int
take_fault(enum RamdiskFault fault) {
    if (pending_fault != fault) return 0;

    pending_fault = RAMDISK_NO_FAULT;
    return -E_IO;
}

static int
transfer(uint64_t lba, size_t count, void *dst, const void *src) {
    if (!data) return -E_NO_ENT;
    if ((!dst && !src) || !count || lba >= device.sector_count ||
        count > device.sector_count - lba)
        return -E_INVAL;

    /* Capacity came from a size_t byte length. The range check bounds
     * both products and their sum by that original length. */
    size_t bytes = count * device.sector_size;
    if (bytes > UINTPTR_MAX - (uintptr_t)(src ? src : dst)) return -E_INVAL;

    int rc = take_fault(src ? RAMDISK_FAIL_WRITE : RAMDISK_FAIL_READ);
    if (rc < 0) return rc;

    uint8_t *sector = data + lba * device.sector_size;
    if (src)
        memcpy(sector, src, bytes);
    else
        memcpy(dst, sector, bytes);
    return 0;
}

static int
ramdisk_read(uint64_t lba, size_t count, void *buffer) {
    return transfer(lba, count, buffer, NULL);
}

static int
ramdisk_write(uint64_t lba, size_t count, const void *buffer) {
    return transfer(lba, count, NULL, buffer);
}

static int
ramdisk_flush(void) {
    /* Writes already reached volatile memory. */
    return data ? take_fault(RAMDISK_FAIL_FLUSH) : -E_NO_ENT;
}

int
ramdisk_attach(void *storage, size_t bytes, uint32_t sector_size,
               const struct BlockDevice **out) {
    if (data) return -E_BUSY;
    if (!storage || !out || !bytes || bytes > UINTPTR_MAX - (uintptr_t)storage ||
        sector_size < 512 || sector_size > 4096 ||
        (sector_size & (sector_size - 1)) || bytes % sector_size)
        return -E_INVAL;

    device = (struct BlockDevice){
            .sector_count = bytes / sector_size,
            .sector_size = sector_size,
            .read = ramdisk_read,
            .write = ramdisk_write,
            .flush = ramdisk_flush,
    };
    data = storage;
    pending_fault = RAMDISK_NO_FAULT;
    *out = &device;
    return 0;
}

void
ramdisk_detach(void) {
    data = NULL;
    device.sector_count = 0;
    device.sector_size = 0;
    pending_fault = RAMDISK_NO_FAULT;
}

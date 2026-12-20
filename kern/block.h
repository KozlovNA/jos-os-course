#ifndef JOS_KERN_BLOCK_H
#define JOS_KERN_BLOCK_H

#include <inc/types.h>

/* Синхронный доступ к логическим секторам. Буфер выделяет вызывающий код
 * под count * sector_size байт. Успех возвращает 0, ошибка - отрицательный код.
 * Если запись оборвалась, часть секторов уже могла попасть на диск. */
struct BlockDevice {
    uint64_t sector_count;
    uint32_t sector_size;
    int (*read)(uint64_t lba, size_t count, void *buffer);
    int (*write)(uint64_t lba, size_t count, const void *buffer);
    int (*flush)(void);
};

/* Указатель на диск данных. При его отсутствии остаётся NULL. */
extern const struct BlockDevice *storage_device;
void storage_init(void);

#endif

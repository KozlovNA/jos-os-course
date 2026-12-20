#ifndef JOS_KERN_NVME_KASAN_H
#define JOS_KERN_NVME_KASAN_H

/* Смещение для формулы shadow = (адрес >> 3) + offset.
 * kern/Makefrag читает это же число для флага Clang -asan-mapping-offset. */
#define NVME_KASAN_OFFSET 0x8ff8000000

#endif

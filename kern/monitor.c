/* Simple command-line kernel monitor useful for
 * controlling the kernel and exploring the system interactively. */

#include <inc/stdio.h>
#include <inc/string.h>
#include <inc/memlayout.h>
#include <inc/assert.h>
#include <inc/env.h>
#include <inc/x86.h>

#include <kern/nvme.h>
#include <kern/pci.h>
#include <kern/console.h>
#include <kern/monitor.h>
#include <kern/fs/commands.h>
#include <kern/kclock.h>
#include <kern/kdebug.h>
#include <kern/tsc.h>
#include <kern/timer.h>
#include <kern/env.h>
#include <kern/pmap.h>
#include <kern/trap.h>

#define WHITESPACE "\t\r\n "
#define MAXARGS    16

/* Functions implementing monitor commands */
int mon_help(int argc, char **argv, struct Trapframe *tf);
int mon_example(int argc, char **argv, struct Trapframe *tf);
int mon_kerninfo(int argc, char **argv, struct Trapframe *tf);
int mon_backtrace(int argc, char **argv, struct Trapframe *tf);
int mon_dumpcmos(int argc, char **argv, struct Trapframe *tf);
int mon_start(int argc, char **argv, struct Trapframe *tf);
int mon_stop(int argc, char **argv, struct Trapframe *tf);
int mon_frequency(int argc, char **argv, struct Trapframe *tf);
int mon_memory(int argc, char **argv, struct Trapframe *tf);

/* Выводим адрес функции, производителя, модель, класс и линию прерывания. */
static bool
print_pci_device(const struct PciDevice *dev, void *arg) {
    (void)arg;
    cprintf("%02x:%02x.%x  %04x:%04x  %06x  %u\n",
            dev->addr.bus, dev->addr.slot, dev->addr.function,
            dev->vendor_id, dev->device_id, dev->class_code, dev->irq);
    return false;
}

/* Команда pci только читает конфигурацию устройств. */
static int
mon_pci(int argc, char **argv, struct Trapframe *tf) {
    cprintf("Address  Vendor:ID  Class   IRQ\n");
    pci_scan(print_pci_device, NULL);
    return 0;
}

/* Команда nvme показывает состояние диска, а nvme <LBA> читает сектор по десятичному номеру. */
static int
mon_nvme(int argc, char **argv, struct Trapframe *tf) {
    if (argc == 1) {
        nvme_dump();
        return 0;
    }
    if (!storage_device) {
        cprintf("No data disk attached\n");
        return 0;
    }
    uint64_t lba = 0;
    if (argc != 2 || !*argv[1]) goto usage;
    for (const char *s = argv[1]; *s; s++) {
        if (*s < '0' || *s > '9') goto usage;
        unsigned digit = (unsigned)(*s - '0');
        if (lba > (UINT64_MAX - digit) / 10) goto usage;
        lba = lba * 10 + digit;
    }

    static uint8_t sector[4096];
    if (storage_device->sector_size > sizeof(sector)) {
        cprintf("Sector exceeds monitor buffer\n");
        return 0;
    }
    int rc = storage_device->read(lba, 1, sector);
    if (rc < 0) {
        cprintf("Read LBA %lu failed (%i)\n", lba, rc);
        return 0;
    }
    cprintf("LBA %lu, first 64 bytes\n", lba);
    for (unsigned i = 0; i < 64; i++)
        cprintf("%02x%c", sector[i], (i % 16 == 15) ? '\n' : ' ');
    return 0;

usage:
    cprintf("Usage: nvme [decimal LBA]\n");
    return 0;
}

struct Command {
    const char *name;
    const char *desc;
    /* return -1 to force monitor to exit */
    int (*func)(int argc, char **argv, struct Trapframe *tf);
};

static struct Command commands[] = {
        {"help", "Display this list of commands", mon_help},
        {"example", "Example function", mon_example},
        {"kerninfo", "Display information about the kernel", mon_kerninfo},
        {"backtrace", "Print stack backtrace", mon_backtrace},
        {"dumpcmos", "Display CMOS contents", mon_dumpcmos},
        {"timer_start", "Start timer", mon_start},
        {"timer_stop", "Stop timer", mon_stop},
        {"timer_freq", "Get timer frequency", mon_frequency},
        {"pci", "List PCI functions and their class codes", mon_pci},
        {"nvme", "Show controller status or read a sector with nvme <LBA>", mon_nvme},
        {"memory", "Display free physical memory by class", mon_memory},
        {"fs", "JOSFS commands on RAM disk or NVMe (fs help)", mon_fs},
};
#define NCOMMANDS (sizeof(commands) / sizeof(commands[0]))

/* Implementations of basic kernel monitor commands */

int
mon_help(int argc, char **argv, struct Trapframe *tf) {
    for (size_t i = 0; i < NCOMMANDS; i++)
        cprintf("%s - %s\n", commands[i].name, commands[i].desc);
    return 0;
}

int
mon_example(int argc, char **argv, struct Trapframe *tf) {
    cprintf("HELLO FROM EXAMPLE\n");
    
    return 0;
}

int
mon_kerninfo(int argc, char **argv, struct Trapframe *tf) {
    extern char _head64[], entry[], etext[], edata[], end[];

    cprintf("Special kernel symbols:\n");
    cprintf("  _head64 %16lx (virt)  %16lx (phys)\n", (unsigned long)_head64, (unsigned long)_head64);
    cprintf("  entry   %16lx (virt)  %16lx (phys)\n", (unsigned long)entry, (unsigned long)entry - KERN_BASE_ADDR);
    cprintf("  etext   %16lx (virt)  %16lx (phys)\n", (unsigned long)etext, (unsigned long)etext - KERN_BASE_ADDR);
    cprintf("  edata   %16lx (virt)  %16lx (phys)\n", (unsigned long)edata, (unsigned long)edata - KERN_BASE_ADDR);
    cprintf("  end     %16lx (virt)  %16lx (phys)\n", (unsigned long)end, (unsigned long)end - KERN_BASE_ADDR);
    cprintf("Kernel executable memory footprint: %luKB\n", (unsigned long)ROUNDUP(end - entry, 1024) / 1024);
    return 0;
}

int
mon_backtrace(int argc, char **argv, struct Trapframe *tf) {
    // LAB 2: Your code here
    uint64_t rbp = read_rbp();
    cprintf("Stack backtrace:\n");
    while (rbp != 0) {
        uint64_t *p_rbp = (uint64_t*) rbp;
        cprintf("  rbp %016lx  rip %016lx\n", rbp, p_rbp[1]);
        rbp = p_rbp[0];
        struct Ripdebuginfo info;
        debuginfo_rip(p_rbp[1], &info);
        cprintf("    %s:%d: %.*s+%ld\n", info.rip_file, info.rip_line, info.rip_fn_namelen, info.rip_fn_name, p_rbp[1] - info.rip_fn_addr);
    }


    return 0;
}

/* Implement timer_start (mon_start), timer_stop (mon_stop), timer_freq (mon_frequency) commands. */
// LAB 5: Your code here:

int
mon_start(int argc, char **argv, struct Trapframe *tf) {
    if (argc != 2) { // Команде нужен ровно один аргумент: имя таймера.
        cprintf("Usage: timer_start <pit|hpet0|hpet1|pm>\n");
        return 0;
    }

    timer_start(argv[1]); // Запускаем секундомер с выбранным источником частоты.
    return 0;
}

int
mon_stop(int argc, char **argv, struct Trapframe *tf) {
    if (argc != 1) { // У остановки секундомера нет аргументов.
        cprintf("Usage: timer_stop\n");
        return 0;
    }

    timer_stop(); // Печатаем прошедшие секунды или Timer Error.
    return 0;
}

int
mon_frequency(int argc, char **argv, struct Trapframe *tf) {
    if (argc != 2) { // Для измерения частоты нужно имя таймера.
        cprintf("Usage: timer_freq <pit|hpet0|hpet1|pm>\n");
        return 0;
    }

    timer_cpu_frequency(argv[1]); // Печатаем частоту TSC в герцах.
    return 0;
}

/* Implement memory (mon_memory) commands. */
int
mon_memory(int argc, char **argv, struct Trapframe *tf) {
    // LAB 6: Inspect the physical allocator's free lists.
    if (argc != 1) {
        cprintf("Usage: memory\n");
        return 0;
    }

    dump_memory_lists();
    return 0;
}

// LAB 4: Your code here
int
mon_dumpcmos(int argc, char **argv, struct Trapframe *tf) {
    // Dump CMOS memory in the following format:
    // 00: 00 11 22 33 44 55 66 77 88 99 AA BB CC DD EE FF
    // 10: 00 ..
    // Make sure you understand the values read.
    // Hint: Use cmos_read8()/cmos_write8() functions.
    // LAB 4: Your code here
    for (int i = 0; i < 128; i++) {
        if (i % 16 == 0) cprintf("%02X:", i);
        cprintf(" %02X", cmos_read8(i));
        if (i % 16 == 15) cprintf("\n");
    }

    return 0;
}

/* Kernel monitor command interpreter */

static int
runcmd(char *buf, struct Trapframe *tf) {
    int argc = 0;
    char *argv[MAXARGS];

    argv[0] = NULL;

    /* Parse the command buffer into whitespace-separated arguments */
    for (;;) {
        /* gobble whitespace */
        while (*buf && strchr(WHITESPACE, *buf)) *buf++ = 0;
        if (!*buf) break;

        /* save and scan past next arg */
        if (argc == MAXARGS - 1) {
            cprintf("Too many arguments (max %d)\n", MAXARGS);
            return 0;
        }
        argv[argc++] = buf;
        while (*buf && !strchr(WHITESPACE, *buf)) buf++;
    }
    argv[argc] = NULL;

    /* Lookup and invoke the command */
    if (!argc) return 0;
    for (size_t i = 0; i < NCOMMANDS; i++) {
        if (strcmp(argv[0], commands[i].name) == 0)
            return commands[i].func(argc, argv, tf);
    }

    cprintf("Unknown command '%s'\n", argv[0]);
    return 0;
}

void
monitor(struct Trapframe *tf) {

    cprintf("Welcome to the JOS kernel monitor!\n");
    cprintf("Type 'help' for a list of commands.\n");

    if (tf) print_trapframe(tf);

    char *buf;
    do buf = readline("K> ");
    while (!buf || runcmd(buf, tf) >= 0);
}

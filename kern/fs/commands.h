#ifndef JOS_KERN_FS_COMMANDS_H
#define JOS_KERN_FS_COMMANDS_H

struct Trapframe;
int mon_fs(int argc, char **argv, struct Trapframe *tf);

#endif

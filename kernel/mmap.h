#ifndef MMAP_H
#define MMAP_H

#include "../libc/stdint.h"

#define MAP_SHARED    0x01
#define MAP_PRIVATE   0x02
#define MAP_FIXED     0x10
#define MAP_ANONYMOUS 0x20

#define MAP_FAILED ((void *)(uint64_t)-1)

void *sys_mmap(void *addr, uint64_t length, int prot, int flags, int fd, uint64_t offset);
int sys_munmap(void *addr, uint64_t length);
int sys_mprotect(void *addr, uint64_t len, int prot);

#endif
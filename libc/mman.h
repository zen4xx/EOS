#ifndef MMAN_H
#define MMAN_H

#include "../libc/stdint.h"

#define PROT_NONE   0x0
#define PROT_READ   0x1
#define PROT_WRITE  0x2
#define PROT_EXEC   0x4

#define MAP_SHARED    0x01
#define MAP_PRIVATE   0x02
#define MAP_FIXED     0x10
#define MAP_ANONYMOUS 0x20

#define MAP_FAILED ((void *)(uint64_t)-1)

static inline long eos_syscall6(long n, long a1, long a2, long a3,
                                long a4, long a5, long a6) {
    long ret;
    register long r8 __asm__("r8") = a5;
    register long r9 __asm__("r9") = a6;
    __asm__ volatile("int $0x80"
        : "=a"(ret)
        : "a"(n), "D"(a1), "S"(a2), "d"(a3), "c"(a4), "r"(r8), "r"(r9)
        : "memory");
    return ret;
}

static inline void *mmap(void *addr, size_t len, int prot, int flags,
                         int fd, uint64_t off) {
    return (void *)eos_syscall6(16, (long)addr, (long)len, prot, flags, fd, (long)off);
}
static inline int munmap(void *addr, size_t len) {
    return (int)eos_syscall6(17, (long)addr, (long)len, 0, 0, 0, 0);
}

static inline int mprotect(void *addr, uint64_t len, int prot)
{
    return (int)eos_syscall6(20, (long)addr, (long)len, (long)prot, 0, 0, 0);
}

#endif
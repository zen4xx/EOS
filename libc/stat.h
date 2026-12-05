#ifndef STAT_H
#define STAT_H

#include "stdint.h"

#define S_IFMT  0170000
#define S_IFREG 0100000
#define S_IFDIR 0040000
#define S_IFCHR 0020000
#define S_IFBLK 0060000
#define S_IFIFO 0010000
#define S_IFLNK 0120000

#define S_ISREG(m) (((m) & S_IFMT) == S_IFREG)
#define S_ISDIR(m) (((m) & S_IFMT) == S_IFDIR)
#define S_ISCHR(m) (((m) & S_IFMT) == S_IFCHR)
#define S_ISLNK(m) (((m) & S_IFMT) == S_IFLNK)

struct stat {
    uint64_t st_dev;
    uint64_t st_ino;
    uint32_t st_mode;
    uint32_t st_nlink;
    uint32_t st_uid;
    uint32_t st_gid;
    uint64_t st_rdev;
    uint64_t st_size;
    uint64_t st_atime;
    uint64_t st_mtime;
    uint64_t st_ctime;
    uint64_t st_blksize;
    uint64_t st_blocks;
};

static inline long eos_syscall2(long n, long a1, long a2) {
    long ret;
    __asm__ volatile("int $0x80"
        : "=a"(ret)
        : "a"(n), "D"(a1), "S"(a2)
        : "memory");
    return ret;
}

static inline int fstat(int fd, struct stat *st) {
    return (int)eos_syscall2(18, fd, (long)st);
}
static inline int stat(const char *path, struct stat *st) {
    return (int)eos_syscall2(19, (long)path, (long)st);
}

#endif
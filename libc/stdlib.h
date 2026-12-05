#ifndef STDLIB_H
#define STDLIB_H

#include "stddef.h"
#include "stdint.h"

#define VFS_MAX_NAME 256

#define O_RDONLY     0
#define O_WRONLY     1
#define O_RDWR       2
#define O_ACCMODE    0x3

#define O_CREAT      0x0100
#define O_TRUNC      0x0200
#define O_APPEND     0x0400
#define O_EXCL       0x0800
#define O_DIRECTORY  0x1000

typedef struct 
{
    char name[VFS_MAX_NAME];
    uint32_t inode;
    uint32_t flags;
}dirent_t;

void* malloc(uint64_t size);
void free(void* ptr);
uint64_t malloc_info(void); // return a total allocated size in bytes

int open(const char *path, uint32_t flags);
int close(int fd);
int read(int fd, void *buffer, size_t size);
int write(int fd, const void *buffer, size_t size);
int mkdir(const char *path);
int readdir(const char *path, uint32_t index, dirent_t *entry);
int get_cwd(char *buffer, uint32_t size);
int change_cwd(const char *path);

#endif

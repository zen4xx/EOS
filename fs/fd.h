#ifndef FD_H
#define FD_H

#include "vfs.h"
#include "../libc/stdint.h"
#include "../libc/stdlib.h"
#include "../kernel/alloc.h"

typedef struct 
{
    vfs_file_t* file;
    char is_free;
} fd_file;

typedef struct 
{
    fd_file *files;
    int max_fd;
    int last_free_fd; // fd_close must install it on own rn freed fd
} fd_table_t;

fd_table_t* fd_table_alloc(int max_fd);
static inline void fd_table_free(fd_table_t* table) { kfree(table->files); kfree(table); };

int fd_open(fd_table_t* table, const char* path, uint32_t flags);    // returns int fd decriptor and negative number if failed
int fd_close(fd_table_t* table, int fd);                             // return 0 if success and negative number if failed

int fd_read(fd_table_t* table, int fd, void* buffer, size_t size);
int fd_write(fd_table_t* table, int fd, const void* buffer, size_t size);

int fd_install(fd_table_t *t, vfs_file_t *file);
vfs_file_t* fd_get(fd_table_t *table, int fd);

#endif

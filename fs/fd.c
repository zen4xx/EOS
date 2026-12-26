#include "fd.h"
#include "vfs.h"

static int get_free_fd(fd_table_t* table)
{

    if (table->last_free_fd != -1) // attemping to get fd with O(1)
    {
        int tmp = table->last_free_fd;
        table->last_free_fd = -1;
        return tmp;
    }

    for (int i = 0; i < table->max_fd; ++i)
    {
        if (table->files[i].is_free == 1)
            return i;
    }
    return -1;
}

fd_table_t* fd_table_alloc(int max_fd)
{
    if (max_fd <= 0)
        return NULL;

    fd_table_t* res = kmalloc(sizeof(fd_table_t));
    fd_file* files = kmalloc(sizeof(fd_file) * max_fd);
    
    if (!files || !res)
    {   
        kfree(res);
        kfree(files);
        return NULL;
    }

    res->max_fd = max_fd;
    
    for (int i = 0; i < max_fd; ++i)
    {
        files[i].file = NULL;
        files[i].is_free = 1;
    }

    res->files = files;
    res->last_free_fd = -1;
    
    return res;
}

int fd_open(fd_table_t* table, const char* path, uint32_t flags)
{
    if (!table || !path)
        return -1;

    int fd = get_free_fd(table);

    if (fd < 0)
        return -2;

    vfs_file_t *file = vfs_open(path, flags);

    if (!file)
        return -3;

    table->files[fd].file = file;
    table->files[fd].is_free = 0;

    return fd;
}

int fd_close(fd_table_t *table, int fd)
{
    if (!table)
        return -1;

    if (fd < 0 || fd >= table->max_fd)
        return -2;

    if (table->files[fd].is_free == 0)
    {
        vfs_close(table->files[fd].file);
        table->files[fd].is_free = 1;
        table->last_free_fd = fd;
    }

    return 0;
}

int fd_read(fd_table_t *table, int fd, void *buffer, size_t size)
{
    if (!table)
        return -1;

    if (fd < 0 || fd >= table->max_fd)
        return -2;

    if (table->files[fd].is_free == 1) 
        return -3;

    return vfs_read(table->files[fd].file, buffer, size);
}

int fd_write(fd_table_t *table, int fd, const void *buffer, size_t size)
{
    if (!table)
        return -1;

    if (fd < 0 || fd >= table->max_fd)
        return -2;

    if (table->files[fd].is_free == 1) 
        return -3;

    return vfs_write(table->files[fd].file, buffer, size);
}

int fd_install(fd_table_t *t, vfs_file_t *file)
{
    int fd = get_free_fd(t);
    if (fd < 0) return -1;
    t->files[fd].file = file;
    t->files[fd].is_free = 0;
    return fd;
}

vfs_file_t* fd_get(fd_table_t* table, int fd)
{
    if (!table)
        return NULL;

    if (fd < 0 || fd >= table->max_fd)
        return NULL;

    return table->files[fd].file;
}
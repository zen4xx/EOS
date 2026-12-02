#include "vfs.h"
#include "fd.h"
#include "../libc/memory.h"
#include "../multitasking/mt.h"
#include "../libc/stat.h"

int vfs_stat_node(vfs_node_t *node, struct stat *st)
{
    if (!node || !st) return -1;

    if (node->ops && node->ops->stat)
        return node->ops->stat(node, st);

    memset(st, 0, sizeof(*st));
    st->st_ino     = node->inode;
    st->st_mode    = (node->flags & VFS_FLAG_DIRECTORY)
                     ? (S_IFDIR | 0755) : (S_IFREG | 0644);
    st->st_nlink   = 1;
    st->st_size    = node->size;
    st->st_blksize = 4096;
    st->st_blocks  = (node->size + 511) / 512;
    return 0;
}

int sys_fstat(int fd, struct stat *ub)
{
    if (!ub) return -1;
    fd_table_t *t = get_current_fd_table();
    if (!t || fd < 0 || fd >= t->max_fd || t->files[fd].is_free) return -1;
    vfs_file_t *f = t->files[fd].file;
    if (!f || !f->node) return -1;

    struct stat st;
    if (vfs_stat_node(f->node, &st) != 0) return -1;
    *ub = st;
    return 0;
}

int sys_stat(const char *path, struct stat *ub)
{
    if (!path || !ub) return -1;
    vfs_node_t *n = vfs_namei(path);
    if (!n) return -1;

    struct stat st;
    int r = vfs_stat_node(n, &st);
    vfs_node_release(n);
    if (r == 0) *ub = st;
    return r;
}
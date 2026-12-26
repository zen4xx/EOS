#ifndef ASS_H
#define ASS_H

#include "../libc/stdint.h"
#include "../fs/vfs.h"

#define MMAP_ARENA_BASE 0x0000200000000000ULL   /* 32 TiB */
#define MMAP_ARENA_SIZE 0x0000000100000000ULL   /* 4 GiB */
#define MMAP_MAX_AREAS  64
typedef struct {
    uint64_t    base;       /* page-aligned VA */
    uint64_t    pages;
    int         prot, flags;
    uint64_t    offset;
    vfs_node_t *node;       /* held reference; NULL for anonymous */
    char        used;
} mmap_area_t;

typedef struct addr_space {
    uint64_t cr3;
    mmap_area_t areas[MMAP_MAX_AREAS];
} addr_space_t;

addr_space_t *as_create(void);
void as_destroy(addr_space_t*);

mmap_area_t *as_area_alloc(addr_space_t *as);
void as_area_free(mmap_area_t *a);

#endif
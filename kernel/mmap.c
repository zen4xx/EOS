#include "mmap.h"
#include "paging.h"
#include "pmm.h"
#include "irqflags.h"
#include "../fs/fd.h"
#include "../fs/vfs.h"
#include "../multitasking/mt.h"
#include "../libc/error.h"

#define PROT_NONE   0x0
#define PROT_READ   0x1
#define PROT_WRITE  0x2
#define PROT_EXEC   0x4

#define MAP_SHARED    0x01
#define MAP_PRIVATE   0x02
#define MAP_FIXED     0x10
#define MAP_ANONYMOUS 0x20

#define MAP_FAILED ((void *)(uint64_t)-1)

/* User-canonical VA, far above the identity map and the kernel heap. */
#define MMAP_ARENA_BASE 0x0000200000000000ULL   /* 32 TiB */
#define MMAP_ARENA_SIZE 0x0000000100000000ULL   /* 4 GiB of VA space */
#define MMAP_MAX_AREAS  64

typedef struct {
    uint64_t    base;       /* page-aligned VA */
    uint64_t    pages;
    int         prot, flags;
    uint64_t    offset;
    vfs_node_t *node;       /* held reference; NULL for anonymous */
    char        used;
} mmap_area_t;

static mmap_area_t areas[MMAP_MAX_AREAS];

static uint64_t find_gap(uint64_t bytes) {
    uint64_t cand = MMAP_ARENA_BASE;
    int moved;
    do {
        moved = 0;
        for (int i = 0; i < MMAP_MAX_AREAS; i++) {
            mmap_area_t *a = &areas[i];
            if (!a->used) continue;
            uint64_t ab = a->base, ae = ab + a->pages * PMM_PAGE_SIZE;
            if (cand < ae && ab < cand + bytes) {
                cand = ae;              /* push past this area, rescan */
                moved = 1;
            }
        }
    } while (moved);
    if (cand + bytes > MMAP_ARENA_BASE + MMAP_ARENA_SIZE) return 0;
    return cand;
}

void *sys_mmap(void *addr, uint64_t length, int prot, int flags,
               int fd, uint64_t offset) {
    (void)addr;
    if (!length || length > MMAP_ARENA_SIZE)     return MAP_FAILED;
    if (offset & (PMM_PAGE_SIZE - 1))            return MAP_FAILED;
    if (!(flags & (MAP_PRIVATE | MAP_SHARED)))   return MAP_FAILED;
    if (prot == PROT_NONE)                       return MAP_FAILED; /* needs #PF */
    if (flags & MAP_FIXED)                       return MAP_FAILED; /* TODO */
    if ((flags & MAP_SHARED) && (prot & PROT_WRITE)) {
        err("mmap: shared writable mappings need writeback, not yet\n");
        return MAP_FAILED;
    }

    uint64_t pages = (length + PMM_PAGE_SIZE - 1) / PMM_PAGE_SIZE;

    vfs_node_t *node = 0;
    if (!(flags & MAP_ANONYMOUS)) {
        fd_table_t *t = get_current_fd_table();
        if (!t || fd < 0 || fd >= t->max_fd || t->files[fd].is_free)
            return MAP_FAILED;
        vfs_file_t *f = t->files[fd].file;
        if (!f || !f->node || !f->node->ops || !f->node->ops->read)
            return MAP_FAILED;
        node = f->node;
    }

    /* Reserve the slot + VA range under irq lock; I/O runs unlocked. */
    uint64_t ir = irq_save();
    mmap_area_t *a = 0;
    for (int i = 0; i < MMAP_MAX_AREAS; i++)
        if (!areas[i].used) { a = &areas[i]; break; }
    uint64_t base = a ? find_gap(pages * PMM_PAGE_SIZE) : 0;
    if (a && base) {
        a->used = 1; a->base = base; a->pages = pages;
        a->prot = prot; a->flags = flags; a->offset = offset;
        a->node = node;
        if (node) vfs_node_hold(node);   /* mapping survives close(fd) */
    }
    irq_restore(ir);
    if (!a || !base) return MAP_FAILED;

    uint64_t pf = PAGE_USER;                     /* ring 3 must see it */
    if (prot & PROT_WRITE)  pf |= PAGE_WRITE;
    if (!(prot & PROT_EXEC)) pf |= PAGE_NX;

    uint64_t i = 0;
    for (; i < pages; i++) {
        uint64_t phys = pmm_alloc_page_zero();   /* tail past EOF stays 0 */
        if (!phys) goto fail;

        if (node) {
            uint64_t foff = offset + i * PMM_PAGE_SIZE;
            if (foff < node->size) {
                uint64_t chunk = node->size - foff;
                if (chunk > PMM_PAGE_SIZE) chunk = PMM_PAGE_SIZE;
                /* PMM pool is identity-mapped: phys == virt */
                int r = node->ops->read(node, foff, (uint32_t)chunk, (void *)phys);
                if (r < 0) { pmm_free_page(phys); goto fail; }
            }
        }
        if (paging_map_page(base + i * PMM_PAGE_SIZE, phys, pf) != 0) {
            pmm_free_page(phys);
            goto fail;
        }
    }
    return (void *)base;

fail:
    paging_free_unmap(base, i);
    ir = irq_save();
    if (node) vfs_node_release(node);
    a->used = 0;
    irq_restore(ir);
    return MAP_FAILED;
}

int sys_munmap(void *addr, uint64_t length) {
    uint64_t base = (uint64_t)addr;
    if (!length || (base & (PMM_PAGE_SIZE - 1))) return -1;
    uint64_t pages = (length + PMM_PAGE_SIZE - 1) / PMM_PAGE_SIZE;

    uint64_t ir = irq_save();
    for (int i = 0; i < MMAP_MAX_AREAS; i++) {
        mmap_area_t *a = &areas[i];
        if (a->used && a->base == base && a->pages == pages) {
            vfs_node_t *node = a->node;
            a->used = 0;
            irq_restore(ir);
            paging_free_unmap(base, pages);
            if (node) vfs_node_release(node);
            return 0;
        }
    }
    irq_restore(ir);
    return -1;
}
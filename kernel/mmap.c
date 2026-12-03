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

#define MMAP_ARENA_BASE 0x0000200000000000ULL   /* 32 TiB */
#define MMAP_ARENA_SIZE 0x0000000100000000ULL   /* 4 GiB */
#define MMAP_MAX_AREAS  64

#define GUARD_LOW_END    0x00100000ULL
#define GUARD_POOL_BASE  0x00800000ULL
#define GUARD_HEAP_BASE  0x40000000ULL
#define GUARD_HEAP_LIMIT 0x80000000ULL

typedef struct {
    uint64_t    base;       /* page-aligned VA */
    uint64_t    pages;
    int         prot, flags;
    uint64_t    offset;
    vfs_node_t *node;       /* held reference; NULL for anonymous */
    char        used;
} mmap_area_t;

static mmap_area_t areas[MMAP_MAX_AREAS];

static vfs_node_t *pending_release[MMAP_MAX_AREAS];

static uint64_t area_end(const mmap_area_t *a) {
    return a->base + a->pages * PMM_PAGE_SIZE;
}

static int overlaps(uint64_t b1, uint64_t e1, uint64_t b2, uint64_t e2) {
    return b1 < e2 && b2 < e1;
}

static mmap_area_t *free_area(void) {
    for (int i = 0; i < MMAP_MAX_AREAS; i++)
        if (!areas[i].used) return &areas[i];
    return 0;
}

static int fixed_addr_ok(uint64_t base, uint64_t pages) {
    uint64_t end = base + pages * PMM_PAGE_SIZE;
    if (!base || (base & (PMM_PAGE_SIZE - 1))) return 0;
    if (end <= base || end > 0x0000800000000000ULL) return 0;   /* overflow / kernel half */
    if (base < GUARD_LOW_END) return 0;
    uint64_t pool_end = GUARD_POOL_BASE + pmm_total_pages() * PMM_PAGE_SIZE;
    if (overlaps(base, end, GUARD_POOL_BASE, pool_end)) return 0;
    if (overlaps(base, end, GUARD_HEAP_BASE, GUARD_HEAP_LIMIT)) return 0;
    return 1;
}

static uint64_t find_gap(uint64_t bytes) {
    uint64_t cand = MMAP_ARENA_BASE;
    int moved;
    do {
        moved = 0;
        for (int i = 0; i < MMAP_MAX_AREAS; i++) {
            mmap_area_t *a = &areas[i];
            if (!a->used) continue;
            uint64_t ab = a->base, ae = area_end(a);
            if (cand < ae && ab < cand + bytes) {
                cand = ae;
                moved = 1;
            }
        }
    } while (moved);
    if (cand + bytes > MMAP_ARENA_BASE + MMAP_ARENA_SIZE) return 0;
    return cand;
}

void *sys_mmap(void *addr, uint64_t length, int prot, int flags,
               int fd, uint64_t offset) {
    if (!length || length > MMAP_ARENA_SIZE)          return MAP_FAILED;
    if (offset & (PMM_PAGE_SIZE - 1))                 return MAP_FAILED;
    if (!(flags & (MAP_PRIVATE | MAP_SHARED)))        return MAP_FAILED;
    if (prot & ~(PROT_READ | PROT_WRITE | PROT_EXEC)) return MAP_FAILED;
    if (prot == PROT_NONE && !(flags & MAP_ANONYMOUS)) return MAP_FAILED;
    if ((flags & MAP_SHARED) && (prot & PROT_WRITE)) {
        err("mmap: shared writable mappings need writeback, not yet\n");
        return MAP_FAILED;
    }

    uint64_t pages = (length + PMM_PAGE_SIZE - 1) / PMM_PAGE_SIZE;
    uint64_t hint  = (uint64_t)addr;
    int      fixed = (flags & MAP_FIXED) != 0;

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

    uint64_t ir = irq_save();

    uint64_t base = 0;

    if (fixed || hint) {
        if (fixed_addr_ok(hint, pages)) {
            uint64_t end = hint + pages * PMM_PAGE_SIZE;
            mmap_area_t *res = 0;
            int busy = 0;

            for (int i = 0; i < MMAP_MAX_AREAS; i++) {
                mmap_area_t *o = &areas[i];
                if (!o->used || !overlaps(hint, end, o->base, area_end(o)))
                    continue;
                if (o->prot != PROT_NONE || res) { busy = 1; break; }
                res = o;
            }

            if (!busy) {
                int ok = 1;
                if (res) {
                    uint64_t rb = res->base, re = area_end(res);
                    uint64_t lp = hint > rb ? (hint - rb) / PMM_PAGE_SIZE : 0;
                    uint64_t rp = re > end  ? (re - end)  / PMM_PAGE_SIZE : 0;

                    int free_slots = 0;
                    for (int i = 0; i < MMAP_MAX_AREAS; i++)
                        if (!areas[i].used) free_slots++;
                    int need = 1 + (lp && rp) - (!lp && !rp);
                    if (free_slots < need) ok = 0;

                    if (ok) {
                        if (rp) {
                            mmap_area_t *r = free_area();
                            *r = *res;
                            r->base  = end;
                            r->pages = rp;
                        }
                        if (lp) res->pages = lp;
                        else    res->used  = 0;
                    }
                }
                if (ok) base = hint;
            }
        }
        if (!base && fixed) {
            irq_restore(ir);
            return MAP_FAILED;
        }
    }

    if (!base) {
        base = find_gap(pages * PMM_PAGE_SIZE);
        if (!base) { irq_restore(ir); return MAP_FAILED; }
    }

    mmap_area_t *a = free_area();
    if (!a) { irq_restore(ir); return MAP_FAILED; }

    a->used = 1; a->base = base; a->pages = pages;
    a->prot = prot; a->flags = flags; a->offset = offset;
    a->node = node;
    if (node) vfs_node_hold(node);
    irq_restore(ir);

    if (prot == PROT_NONE)
        return (void *)base;

    uint64_t pf = PAGE_USER;
    if (prot & PROT_WRITE)   pf |= PAGE_WRITE;
    if (!(prot & PROT_EXEC)) pf |= PAGE_NX;

    uint64_t i = 0;
    for (; i < pages; i++) {
        uint64_t phys = pmm_alloc_page_zero();
        if (!phys) goto fail;

        if (node) {
            uint64_t foff = offset + i * PMM_PAGE_SIZE;
            if (foff < node->size) {
                uint64_t chunk = node->size - foff;
                if (chunk > PMM_PAGE_SIZE) chunk = PMM_PAGE_SIZE;
                /* PMM pool identity-mapped: phys == virt */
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
    uint64_t end   = base + pages * PMM_PAGE_SIZE;

    int nrel = 0, ret = 0;

    uint64_t ir = irq_save();
    for (int i = 0; i < MMAP_MAX_AREAS; i++) {
        mmap_area_t *a = &areas[i];
        if (!a->used) continue;
        uint64_t ab = a->base, ae = area_end(a);
        if (!overlaps(base, end, ab, ae)) continue;

        uint64_t ub = base > ab ? base : ab;
        uint64_t ue = end  < ae ? end  : ae;

        if (a->prot != PROT_NONE)
            paging_free_unmap(ub, (ue - ub) / PMM_PAGE_SIZE);

        if (ub == ab && ue == ae) {
            if (a->node) pending_release[nrel++] = a->node;
            a->used = 0;
            continue;
        }

        uint64_t lp = (ub - ab) / PMM_PAGE_SIZE;
        uint64_t rp = (ae - ue) / PMM_PAGE_SIZE;
        if (lp && rp) {
            mmap_area_t *r = free_area();
            if (!r) { ret = -1; continue; }
            *r = *a;
            r->base  = ue;
            r->pages = rp;
            if (r->node) vfs_node_hold(r->node);
            a->pages = lp;
        } else if (lp) {
            a->pages = lp;
        } else {
            a->base  = ue;
            a->pages = rp;
        }
    }
    irq_restore(ir);

    for (int i = 0; i < nrel; i++)
        vfs_node_release(pending_release[i]);
    return ret;
}

int sys_mprotect(void *addr, uint64_t len, int prot) {
    uint64_t base = (uint64_t)addr;
    if (!base || (base & (PMM_PAGE_SIZE - 1)) || !len) return -1;
    uint64_t pages = (len + PMM_PAGE_SIZE - 1) / PMM_PAGE_SIZE;
    uint64_t pf = PAGE_USER;
    if (prot & PROT_WRITE)   pf |= PAGE_WRITE;
    if (!(prot & PROT_EXEC)) pf |= PAGE_NX;

    for (uint64_t i = 0; i < pages; i++) {
        uint64_t va = base + i * PMM_PAGE_SIZE;
        uint64_t phys = paging_virt_to_phys(va);
        if (!phys) return -1;
        if (paging_map_page(va, phys, pf) != 0) return -1;
    }
    return 0;
}
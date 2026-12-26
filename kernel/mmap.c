#include "mmap.h"
#include "paging.h"
#include "pmm.h"
#include "irqflags.h"
#include "as.h"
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

#define MMAP_ARENA_BASE 0x0000200000000000ULL   /* 32 TiB, PML4[64] */
#define MMAP_ARENA_SIZE 0x0000000100000000ULL   /* 4 GiB */

#define MMAP_PRIVATE_FLOOR 0x0000008000000000ULL
#define MMAP_KERNEL_CEIL   0x0000800000000000ULL

static addr_space_t kernel_as;

static addr_space_t *cur_as(void)
{
    addr_space_t *as = get_current_as();
    if (as) return as;
    if (!kernel_as.cr3) kernel_as.cr3 = paging_kernel_cr3();
    return &kernel_as;
}

static uint64_t area_end(const mmap_area_t *a)
{
    return a->base + a->pages * PMM_PAGE_SIZE;
}

static int overlaps(uint64_t b1, uint64_t e1, uint64_t b2, uint64_t e2)
{
    return b1 < e2 && b2 < e1;
}

static int fixed_addr_ok(uint64_t base, uint64_t pages)
{
    uint64_t end = base + pages * PMM_PAGE_SIZE;
    if (!base || (base & (PMM_PAGE_SIZE - 1))) return 0;
    if (end <= base || end > MMAP_KERNEL_CEIL) return 0;   /* overflow / kernel half */
    if (base < MMAP_PRIVATE_FLOOR) return 0;               /* private slots only */
    return 1;
}

static uint64_t find_gap(addr_space_t *as, uint64_t bytes)
{
    uint64_t cand = MMAP_ARENA_BASE;
    int moved;
    do {
        moved = 0;
        for (int i = 0; i < MMAP_MAX_AREAS; i++) {
            mmap_area_t *a = &as->areas[i];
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

static uint64_t prot_to_flags(int prot)
{
    uint64_t pf = PAGE_USER;
    if (prot & PROT_WRITE)   pf |= PAGE_WRITE;
    if (!(prot & PROT_EXEC)) pf |= PAGE_NX;
    return pf;
}

void *mmap_into(addr_space_t *as, void *addr, uint64_t length, int prot, int flags, int fd, uint64_t offset)
{
    if (!as || !length) return MAP_FAILED;
    if (offset & (PMM_PAGE_SIZE - 1)) return MAP_FAILED;

    uint64_t pages = (length + PMM_PAGE_SIZE - 1) / PMM_PAGE_SIZE;
    uint64_t hint  = (uint64_t)addr;
    int fixed = (flags & MAP_FIXED) != 0;

    vfs_node_t *node = NULL;
    if (!(flags & MAP_ANONYMOUS)) {
        fd_table_t *t = get_current_fd_table();
        vfs_file_t *f = fd_get(t, fd);
        if (!f || !f->node) return MAP_FAILED;
        node = f->node;
    }

    uint64_t ir = irq_save();
    uint64_t base = 0;

    if (fixed || hint) {
        if (fixed_addr_ok(hint, pages)) {
            int busy = 0;
            for (int i = 0; i < MMAP_MAX_AREAS; i++) {
                mmap_area_t *a = &as->areas[i];
                if (!a->used) continue;
                if (overlaps(hint, hint + pages * PMM_PAGE_SIZE, a->base, area_end(a))) {
                    busy = 1; break;
                }
            }
            if (!busy) base = hint;
        }
        if (!base && fixed) {
            irq_restore(ir);
            return MAP_FAILED;
        }
    }

    if (!base) {
        base = find_gap(as, pages * PMM_PAGE_SIZE);
        if (!base) { irq_restore(ir); return MAP_FAILED; }
    }

    mmap_area_t *a = as_area_alloc(as);
    if (!a) { irq_restore(ir); return MAP_FAILED; }

    a->used = 1; a->base = base; a->pages = pages;
    a->prot = prot; a->flags = flags; a->offset = offset;
    a->node = node;
    if (node) vfs_node_hold(node);
    irq_restore(ir);

    if (prot == PROT_NONE)
        return (void *)base;

    uint64_t pf = prot_to_flags(prot);
    uint64_t i = 0;
    for (; i < pages; i++) {
        uint64_t phys = pmm_alloc_page_zero();
        if (!phys) goto fail;

        if (node) {
            uint64_t foff = offset + i * PMM_PAGE_SIZE;
            uint32_t chunk = PMM_PAGE_SIZE;
            int r = node->ops->read(node, foff, chunk, (void *)phys);
            if (r < 0) { pmm_free_page(phys); goto fail; }
        }
        if (paging_map_page_in(as->cr3, base + i * PMM_PAGE_SIZE, phys, pf) != 0) {
            pmm_free_page(phys);
            goto fail;
        }
    }
    return (void *)base;

fail:
    paging_free_unmap_in(as->cr3, base, i);
    ir = irq_save();
    if (node) vfs_node_release(node);
    a->used = 0; a->node = NULL;
    irq_restore(ir);
    return MAP_FAILED;
}

int munmap_in(addr_space_t *as, void *addr, uint64_t length)
{
    if (!as) return -1;
    uint64_t base = (uint64_t)addr;
    if (base & (PMM_PAGE_SIZE - 1)) return -1;
    uint64_t pages = (length + PMM_PAGE_SIZE - 1) / PMM_PAGE_SIZE;
    if (!pages) return -1;
    uint64_t end = base + pages * PMM_PAGE_SIZE;

    uint64_t ir = irq_save();

    for (int i = 0; i < MMAP_MAX_AREAS; i++) {
        mmap_area_t *a = &as->areas[i];
        if (!a->used) continue;
        uint64_t ab = a->base, ae = area_end(a);
        if (!overlaps(base, end, ab, ae)) continue;

        uint64_t ub = base > ab ? base : ab;
        uint64_t ue = end  < ae ? end  : ae;

        if (a->prot != PROT_NONE)
            paging_free_unmap_in(as->cr3, ub, (ue - ub) / PMM_PAGE_SIZE);

        if (ub == ab && ue == ae) {
            if (a->node) vfs_node_release(a->node);
            a->used = 0; a->node = NULL;
        } else if (ub == ab) {
            uint64_t cut = (ue - ab) / PMM_PAGE_SIZE;
            a->base = ue;
            a->pages -= cut;
            a->offset += (ue - ab);
        } else if (ue == ae) {
            a->pages -= (ae - ub) / PMM_PAGE_SIZE;
        } else {
            mmap_area_t *tail = as_area_alloc(as);
            if (!tail) { irq_restore(ir); return -1; }
            tail->used = 1;
            tail->base = ue;
            tail->pages = (ae - ue) / PMM_PAGE_SIZE;
            tail->prot = a->prot;
            tail->flags = a->flags;
            tail->offset = a->offset + (ue - ab);
            tail->node = a->node;
            if (tail->node) vfs_node_hold(tail->node);
            a->pages = (ub - ab) / PMM_PAGE_SIZE;
        }
    }

    irq_restore(ir);
    return 0;
}

int mprotect_in(addr_space_t *as, void *addr, uint64_t length, int prot)
{
    if (!as) return -1;
    uint64_t base = (uint64_t)addr;
    if (base & (PMM_PAGE_SIZE - 1)) return -1;
    uint64_t pages = (length + PMM_PAGE_SIZE - 1) / PMM_PAGE_SIZE;
    if (!pages) return -1;
    uint64_t end = base + pages * PMM_PAGE_SIZE;

    uint64_t pf = prot_to_flags(prot);
    uint64_t ir = irq_save();

    for (uint64_t i = 0; i < pages; i++) {
        uint64_t va = base + i * PMM_PAGE_SIZE;
        uint64_t phys = paging_virt_to_phys_in(as->cr3, va);
        if (!phys) { irq_restore(ir); return -1; }
        if (paging_map_page_in(as->cr3, va, phys, pf) != 0) { irq_restore(ir); return -1; }
    }

    for (int i = 0; i < MMAP_MAX_AREAS; i++) {
        mmap_area_t *a = &as->areas[i];
        if (a->used && a->base == base && area_end(a) == end)
            a->prot = prot;
    }

    irq_restore(ir);
    return 0;
}

void *sys_mmap(void *addr, uint64_t length, int prot, int flags,
               int fd, uint64_t offset)
{
    return mmap_into(cur_as(), addr, length, prot, flags, fd, offset);
}

int sys_munmap(void *addr, uint64_t length)
{
    return munmap_in(cur_as(), addr, length);
}

int sys_mprotect(void *addr, uint64_t length, int prot)
{
    return mprotect_in(cur_as(), addr, length, prot);
}
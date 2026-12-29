#include "as.h"
#include "paging.h"
#include "alloc.h"
#include "../libc/memory.h"
#include "../kernel/irqflags.h"

addr_space_t *as_create(void) {
    addr_space_t *as = kmalloc(sizeof(addr_space_t));
    if (!as) return 0;
    memset(as, 0, sizeof(addr_space_t));

    as->cr3 = pml4_create();
    if (!as->cr3) {
        kfree(as);
        return 0;
    }
    return as;
}

mmap_area_t *as_area_alloc(addr_space_t *as) {
    for (int i = 0; i < MMAP_MAX_AREAS; i++) {
        if (!as->areas[i].used)
            return &as->areas[i];
    }
    return 0;
}

void as_area_free(mmap_area_t *a) {
    if (!a->used) return;
    if (a->node) {
        vfs_node_release(a->node);
        a->node = 0;
    }
    a->used = 0;
}

void as_destroy(addr_space_t *as) {
    if (!as) return;

    for (int i = 0; i < MMAP_MAX_AREAS; i++)
        as_area_free(&as->areas[i]);

    pml4_destroy(as->cr3);

    kfree(as);
}
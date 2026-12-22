#include "uheap.h"
#include "alloc.h"
#include "pmm.h"
#include "paging.h"
#include "irqflags.h"

#define NULL_PTR ((void*)0)

#define UALIGN       16
#define UALIGN_UP(x) (((x) + UALIGN - 1) & ~(UALIGN - 1))
#define UMIN_BLOCK   UALIGN

#define HEAP_BASE  0x45000000ULL
#define HEAP_LIMIT 0x85000000ULL
#define HEAP_FLAGS (PAGE_PRESENT | PAGE_WRITE | PAGE_USER | PAGE_NX)

#define CHUNK_PAGES 64
#define CHUNK_SIZE  ((u64)CHUNK_PAGES * PMM_PAGE_SIZE)

typedef struct UBlock {
    u64    addr;
    size_t size;
    int    is_free;
    struct UBlock* phys_prev;
    struct UBlock* phys_next;
    struct UBlock* free_prev;
    struct UBlock* free_next;
    struct UChunk* chunk;
} UBlock;

typedef struct UChunk {
    u64 base;
    u64 pages;
    u32 used_blocks;
    struct UChunk* prev;
    struct UChunk* next;
    UBlock* blocks;
} UChunk;

static UChunk* uchunks    = NULL_PTR;
static UBlock* ufree_head = NULL_PTR;
static u64     uheap_top  = HEAP_BASE;
static u8      uinit      = 0;
static size_t  uallocated = 0;

static void ufree_insert(UBlock* b) {
    b->is_free = 1;
    b->free_prev = NULL_PTR;
    b->free_next = ufree_head;
    if (ufree_head) ufree_head->free_prev = b;
    ufree_head = b;
}

static void ufree_remove(UBlock* b) {
    if (b->free_prev) b->free_prev->free_next = b->free_next;
    else              ufree_head = b->free_next;
    if (b->free_next) b->free_next->free_prev = b->free_prev;
    b->free_prev = NULL_PTR;
    b->free_next = NULL_PTR;
}

static UChunk* ugrow(size_t min_bytes) {
    u64 pages = CHUNK_PAGES;
    if (min_bytes > CHUNK_SIZE)
        pages = (min_bytes + PMM_PAGE_SIZE - 1) / PMM_PAGE_SIZE;
    u64 bytes = pages * PMM_PAGE_SIZE;

    if (uheap_top + bytes > HEAP_LIMIT) {
        err("User heap limit reached\n");
        return NULL_PTR;
    }

    UChunk* c = kmalloc(sizeof(UChunk));
    UBlock* b = kmalloc(sizeof(UBlock));
    if (!c || !b) { kfree(c); kfree(b); return NULL_PTR; }

    u64 i = 0;
    for (; i < pages; i++) {
        u64 p = pmm_alloc_page_zero();
        if (!p) goto fail;
        if (paging_map_page(uheap_top + i * PMM_PAGE_SIZE, p, HEAP_FLAGS) != 0) {
            pmm_free_page(p);
            goto fail;
        }
    }

    c->base = uheap_top;
    c->pages = pages;
    c->used_blocks = 0;
    c->prev = NULL_PTR;
    c->next = uchunks;
    if (uchunks) uchunks->prev = c;
    uchunks = c;

    b->addr = c->base;
    b->size = (size_t)bytes;
    b->phys_prev = NULL_PTR;
    b->phys_next = NULL_PTR;
    b->chunk = c;
    c->blocks = b;
    ufree_insert(b);

    uheap_top += bytes;
    return c;

fail:
    paging_free_unmap(uheap_top, i);
    kfree(c);
    kfree(b);
    return NULL_PTR;
}

static UBlock* ufind(u64 p) {
    if (p & (UALIGN - 1)) return NULL_PTR;
    for (UChunk* c = uchunks; c; c = c->next) {
        if (p < c->base || p >= c->base + c->pages * PMM_PAGE_SIZE) continue;
        for (UBlock* b = c->blocks; b; b = b->phys_next)
            if (b->addr == p) return b;
        return NULL_PTR;
    }
    return NULL_PTR;
}

int uheap_init(void) {
    if (uinit) return 1;
    u64 f = irq_save();
    if (!uinit && ugrow(0)) uinit = 1;
    irq_restore(f);
    return uinit;
}

void* allocate_user(size_t size) {
    if (size == 0) return NULL_PTR;
    if (size > (size_t)(HEAP_LIMIT - HEAP_BASE) - UALIGN) return NULL_PTR;
    size = UALIGN_UP(size);

    u64 f = irq_save();
    if (!uinit && !uheap_init()) { irq_restore(f); return NULL_PTR; }

    for (;;) {
        for (UBlock* b = ufree_head; b; b = b->free_next) {
            if (b->size < size) continue;

            ufree_remove(b);
            b->is_free = 0;

            if (b->size >= size + UMIN_BLOCK) {
                UBlock* n = kmalloc(sizeof(UBlock));
                if (n) {
                    n->addr = b->addr + size;
                    n->size = b->size - size;
                    n->chunk = b->chunk;
                    n->phys_prev = b;
                    n->phys_next = b->phys_next;
                    if (b->phys_next) b->phys_next->phys_prev = n;
                    b->phys_next = n;
                    b->size = size;
                    ufree_insert(n);
                }
            }

            b->chunk->used_blocks++;
            uallocated += b->size;
            irq_restore(f);
            return (void*)b->addr;
        }

        if (!ugrow(size)) {
            err("Failed to allocate user memory: out of heap space\n");
            irq_restore(f);
            return NULL_PTR;
        }
    }
}

void release_user(void* ptr) {
    if (!ptr) return;
    u64 f = irq_save();

    UBlock* b = ufind((u64)ptr);
    if (!b)         { err("ufree: bad pointer\n");  irq_restore(f); return; }
    if (b->is_free) { err("ufree: double free\n");  irq_restore(f); return; }

    UChunk* c = b->chunk;
    uallocated -= b->size;
    b->is_free = 1;
    c->used_blocks--;

    UBlock* n = b->phys_next;
    if (n && n->is_free) {
        ufree_remove(n);
        b->size += n->size;
        b->phys_next = n->phys_next;
        if (n->phys_next) n->phys_next->phys_prev = b;
        kfree(n);
    }

    UBlock* pr = b->phys_prev;
    if (pr && pr->is_free) {
        ufree_remove(pr);
        pr->size += b->size;
        pr->phys_next = b->phys_next;
        if (b->phys_next) b->phys_next->phys_prev = pr;
        kfree(b);
        b = pr;
    }

    ufree_insert(b);

    if (c->used_blocks == 0 &&
        c->base + c->pages * PMM_PAGE_SIZE == uheap_top) {
        ufree_remove(b);
        kfree(b);
        if (c->prev) c->prev->next = c->next; else uchunks = c->next;
        if (c->next) c->next->prev = c->prev;
        uheap_top = c->base;
        paging_free_unmap(c->base, c->pages);
        kfree(c);
    }

    irq_restore(f);
}

size_t uheap_block_size(u64 p) {
    u64 f = irq_save();
    UBlock* b = ufind(p);
    size_t s = (b && !b->is_free) ? b->size : 0;
    irq_restore(f);
    return s;
}

size_t uheap_allocated(void) {
    return uallocated;
}
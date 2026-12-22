#include "alloc.h"
#include "uheap.h"
#include "pmm.h"
#include "paging.h"
#include "irqflags.h"

#define NULL_PTR ((void*)0)
#define ALIGNMENT 16
#define ALIGN(size) (((size) + ALIGNMENT - 1) & ~(ALIGNMENT - 1))

#define KERNEL_HEAP_BASE  0x40000000ULL       /* 1 GiB,     virtual */
#define KERNEL_HEAP_LIMIT 0x45000000ULL       /* 1,080 GiB, virtual */
#define KERNEL_HEAP_FLAGS (PAGE_PRESENT | PAGE_WRITE | PAGE_NX)

#define CHUNK_PAGES 64                        /* 256 KiB default chunk */
#define CHUNK_SIZE  ((u64)CHUNK_PAGES * PMM_PAGE_SIZE)

#define MIN_BLOCK_SIZE (sizeof(Block) + ALIGNMENT)
#define MAGIC_1 0x200325 // echobreak
#define MAGIC_2 0x240125
#define MAGIC_3 0x151225
#define CHUNK_MAGIC 0x454F5343u               /* "EOSC" */

static const u32 magic = MAGIC_1 ^ MAGIC_2 ^ MAGIC_3;

typedef struct Chunk {
    u32 magic;
    u32 pages;
    u32 used_blocks;
    u32 pad;
    struct Chunk* prev;
    struct Chunk* next;
    size_t arena_size;
} __attribute__((aligned(16))) Chunk;

static Block* kfree_list_head = NULL_PTR;
static Chunk* kchunk_list     = NULL_PTR;
static u64    kheap_top       = KERNEL_HEAP_BASE;
static u8     is_init         = 0;
static size_t total_allocated = 0;
static size_t knum_of_pages   = 0;

static void insert_into_free_list(Block* block) {
    block->is_free = 1;
    block->is_kernel = 1;
    block->free_prev = NULL_PTR;
    block->free_next = kfree_list_head;
    if (kfree_list_head) kfree_list_head->free_prev = block;
    kfree_list_head = block;
}

static void remove_from_free_list(Block* block) {
    if (block->free_prev) block->free_prev->free_next = block->free_next;
    else                  kfree_list_head = block->free_next;
    if (block->free_next) block->free_next->free_prev = block->free_prev;
    block->free_prev = NULL_PTR;
    block->free_next = NULL_PTR;
}

static Chunk* grow_heap(size_t min_bytes) {
    size_t need = ALIGN(sizeof(Chunk)) + min_bytes;
    u64 pages = CHUNK_PAGES;
    if (need > CHUNK_SIZE)
        pages = (u64)((need + PMM_PAGE_SIZE - 1) / PMM_PAGE_SIZE);
    u64 bytes = pages * PMM_PAGE_SIZE;

    if (kheap_top + bytes > KERNEL_HEAP_LIMIT) {
        err("Kernel heap limit reached\n");
        return NULL_PTR;
    }
    if (paging_alloc_map(kheap_top, pages, KERNEL_HEAP_FLAGS) != 0) {
        err("Kernel heap grow failed: out of physical memory\n");
        return NULL_PTR;
    }

    Chunk* c = (Chunk*)kheap_top;
    c->magic = CHUNK_MAGIC;
    c->pages = (u32)pages;
    c->used_blocks = 0;
    c->pad = 0;
    c->arena_size = (size_t)(bytes - ALIGN(sizeof(Chunk)));
    c->prev = NULL_PTR;
    c->next = kchunk_list;
    if (kchunk_list) kchunk_list->prev = c;
    kchunk_list = c;

    Block* b = (Block*)((char*)c + ALIGN(sizeof(Chunk)));
    b->size = c->arena_size;
    b->magic = magic;
    b->phys_prev = NULL_PTR;
    b->phys_next = NULL_PTR;
    b->chunk = c;
    insert_into_free_list(b);

    kheap_top += bytes;
    knum_of_pages += (size_t)pages;
    return c;
}

static void free_chunk(Chunk* c) {
    if (c->prev) c->prev->next = c->next;
    else         kchunk_list = c->next;
    if (c->next) c->next->prev = c->prev;

    if ((u64)c + (u64)c->pages * PMM_PAGE_SIZE == kheap_top)
        kheap_top = (u64)c;

    knum_of_pages -= c->pages;
    paging_free_unmap((u64)c, c->pages);
}

static void split_block(Block* block, size_t needed_size) {
    if (block->size < needed_size + MIN_BLOCK_SIZE) return;

    Block* new_block = (Block*)((char*)block + needed_size);
    new_block->size  = block->size - needed_size;
    new_block->magic = magic;
    new_block->chunk = block->chunk;
    new_block->phys_prev = block;
    new_block->phys_next = block->phys_next;
    if (new_block->phys_next) new_block->phys_next->phys_prev = new_block;
    block->phys_next = new_block;
    block->size = needed_size;
    insert_into_free_list(new_block);
}

static Block* merge_with_next(Block* block) {
    Block* nxt = block->phys_next;
    if (nxt && nxt->is_free) {
        remove_from_free_list(nxt);
        block->size += nxt->size;
        block->phys_next = nxt->phys_next;
        if (nxt->phys_next) nxt->phys_next->phys_prev = block;
    }
    return block;
}

static int in_heap(u64 p) {
    return p >= KERNEL_HEAP_BASE + ALIGN(sizeof(Chunk)) + sizeof(Block)
        && p < kheap_top;
}

void init_allocator(void) {
    u64 f = irq_save();
    if (!is_init) {
        if (grow_heap(0)) {
            is_init = 1;
            uheap_init();
        }
    }
    irq_restore(f);
}

static void* allocate_kernel(size_t size) {
    if (size > (size_t)(KERNEL_HEAP_LIMIT - KERNEL_HEAP_BASE)
               - sizeof(Block) - ALIGN(sizeof(Chunk)))
        return NULL_PTR;

    u64 f = irq_save();
    const size_t needed_size = ALIGN(size) + sizeof(Block);

    for (;;) {
        Block* curr = kfree_list_head;
        while (curr) {
            if (curr->size >= needed_size) {
                remove_from_free_list(curr);
                curr->is_free = 0;
                curr->is_kernel = 1;
                curr->magic = magic;

                if (curr->size > needed_size + MIN_BLOCK_SIZE)
                    split_block(curr, needed_size);

                curr->chunk->used_blocks++;
                total_allocated += curr->size;
                irq_restore(f);
                return (void*)(curr + 1);
            }
            curr = curr->free_next;
        }

        if (!grow_heap(needed_size)) {
            err("Failed to allocate kernel memory: out of heap space\n");
            irq_restore(f);
            return NULL_PTR;
        }
    }
}

static void release_kernel(void* ptr) {
    u64 f = irq_save();
    u64 p = (u64)ptr;

    if ((p & (ALIGNMENT - 1)) || !in_heap(p)) {
        err("kfree: bad pointer\n");
        irq_restore(f);
        return;
    }

    Block* block = (Block*)p - 1;

    if (block->magic != magic) {
        err("kfree: invalid magic\n");
        irq_restore(f);
        return;
    }
    if (block->is_free) {
        err("kfree: double free detected\n");
        irq_restore(f);
        return;
    }
    Chunk* c = block->chunk;
    if (!c || c->magic != CHUNK_MAGIC) {
        err("kfree: heap corruption (bad chunk)\n");
        irq_restore(f);
        return;
    }

    total_allocated -= block->size;
    block->is_free = 1;

    block = merge_with_next(block);

    if (block->phys_prev && block->phys_prev->is_free) {
        Block* prev = block->phys_prev;
        remove_from_free_list(prev);
        prev->size += block->size;
        prev->phys_next = block->phys_next;
        if (block->phys_next) block->phys_next->phys_prev = prev;
        block = prev;
    }

    insert_into_free_list(block);

    if (--c->used_blocks == 0) {
        u64 end = (u64)c + (u64)c->pages * PMM_PAGE_SIZE;
        if (end == kheap_top) {
            remove_from_free_list(block);
            free_chunk(c);
        }
    }

    irq_restore(f);
}

void* allocate(size_t size, char is_kernel) {
    if (size == 0) return NULL_PTR;

    if (!is_init) {
        u64 f = irq_save();
        if (!is_init) init_allocator();
        irq_restore(f);
        if (!is_init) return NULL_PTR;
    }

    return is_kernel ? allocate_kernel(size) : allocate_user(size);
}

void release(void* ptr, char is_kernel) {
    if (!ptr) return;
    if (is_kernel) release_kernel(ptr);
    else           release_user(ptr);
}

size_t get_total_allocated_size(void) {
    return total_allocated + uheap_allocated();
}

size_t allocation_size(void* ptr) {
    if (!ptr) return 0;
    u64 p = (u64)ptr;

    if ((p & (ALIGNMENT - 1)) == 0 && in_heap(p)) {
        u64 f = irq_save();
        Block* b = (Block*)p - 1;
        size_t s = 0;
        if (b->magic == magic && !b->is_free && b->size >= sizeof(Block))
            s = b->size - sizeof(Block);
        irq_restore(f);
        return s;
    }

    return uheap_block_size(p);
}

//hello from k1lya
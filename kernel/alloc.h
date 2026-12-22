#ifndef ALLOC_H
#define ALLOC_H

#include "../cpu/types.h"
#include "../libc/memory.h"
#include "../libc/error.h"

#define kmalloc(s) allocate((s), 1)
#define kfree(p)   release((p), 1)

struct Chunk;

typedef struct Block {
    size_t size;                 // payload + sizeof(Block)
    int is_free   : 16; // 16 bits for "is_free" and other 16 bits for "is_kernel", so size of block stil 64 bytes
    int is_kernel : 16;
    u32 magic;
    struct Block* phys_prev;
    struct Block* phys_next;
    struct Block* free_prev;
    struct Block* free_next;
    struct Chunk* chunk;
} __attribute__((aligned(16))) Block;

void   init_allocator(void);
void*  allocate(size_t size, char is_kernel);
void   release(void* ptr, char is_kernel);
size_t get_total_allocated_size(void);

size_t allocation_size(void* ptr);

#endif /* ALLOC_H */

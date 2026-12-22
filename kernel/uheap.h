#ifndef UHEAP_H
#define UHEAP_H

#include "../cpu/types.h"

int    uheap_init(void);
void*  allocate_user(size_t size);
void   release_user(void* ptr);
size_t uheap_block_size(u64 p);
size_t uheap_allocated(void);

#endif
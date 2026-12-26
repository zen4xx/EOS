#ifndef PAGING_H
#define PAGING_H

#include "../libc/stdint.h"

#define PAGE_PRESENT (1ULL << 0)
#define PAGE_WRITE   (1ULL << 1)
#define PAGE_USER    (1ULL << 2)
#define PAGE_PWT     (1ULL << 3)
#define PAGE_PCD     (1ULL << 4)
#define PAGE_GLOBAL  (1ULL << 8)
#define PAGE_NX      (1ULL << 63)

void     paging_init(void);

uint64_t pml4_create(void);
void     pml4_destroy(uint64_t root);
void     paging_switch(uint64_t root);

uint64_t paging_kernel_cr3(void);
uint64_t paging_active_cr3(void);
uint64_t paging_cr3(void);  // legacy

int      paging_map_page_in(uint64_t root, uint64_t virt, uint64_t phys, uint64_t flags);
void     paging_unmap_page_in(uint64_t root, uint64_t virt);
uint64_t paging_virt_to_phys_in(uint64_t root, uint64_t virt);
int      paging_alloc_map_in(uint64_t root, uint64_t virt, uint64_t pages, uint64_t flags);
void     paging_free_unmap_in(uint64_t root, uint64_t virt, uint64_t pages);


int      paging_map_page(uint64_t virt, uint64_t phys, uint64_t flags);
void     paging_unmap_page(uint64_t virt);

uint64_t paging_virt_to_phys(uint64_t virt);

int      paging_alloc_map(uint64_t virt, uint64_t pages, uint64_t flags);
void     paging_free_unmap(uint64_t virt, uint64_t pages);

int      paging_identity_extend(uint64_t phys_end);

#endif
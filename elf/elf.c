#include "elf.h"
#include "../libc/memory.h"
#include "../libc/stdlib.h"
#include "../libc/mman.h"
#include "../libc/stat.h"
#include "../kernel/pmm.h"
#include "../multitasking/mt.h"

#define	ELFMAG		"\177ELF"
#define	SELFMAG		4
#define	EI_CLASS	4
#define	EI_DATA		5
#define	ELFCLASS64	2
#define ELFDATA2LSB	1
#define ET_EXEC     2
#define ET_DYN      3
#define EM_X86_64	62	/* AMD x86-64 */

#define PT_LOAD    1
#define PT_DYNAMIC 2
#define DT_RELA	   7
#define DT_RELASZ  8

#define ELF64_R_TYPE(i) ((i) & 0xffffffff)
#define ELF64_R_SYM(i)  ((i) >> 32)
#define ELF64_R_INFO(sym, type) \
    ((((Elf64_Xword)(sym)) << 32) + (type))


#define R_X86_64_RELATIVE 8

typedef struct {
  signed long long d_tag;		/* entry tag value */
  union {
    uint64_t d_val;
    uint64_t d_ptr;
  } d_un;
} Elf64_Dyn;

typedef struct elf64_rela {
  uint64_t r_offset;	/* Location at which to apply the action */
  uint64_t r_info;	/* index and type of relocation */
  signed long long r_addend;	/* Constant addend used to compute value */
} Elf64_Rela;

char validate_elf(void *p, size_t sz) 
{
    if (sz < sizeof(Elf64_Ehdr)) 
        return -1; // too small

    Elf64_Ehdr *eh = (Elf64_Ehdr *)p;

    if (memcmp(eh->e_ident, ELFMAG, SELFMAG) != 0)
        return -2; // invalid magic

    if (eh->e_ident[EI_CLASS] != ELFCLASS64)
        return -3; // not a 64 bit elf

    if (eh->e_ident[EI_DATA] != ELFDATA2LSB) 
        return -4; // unsupported endians

    if (eh->e_type != ET_EXEC && eh->e_type != ET_DYN)
        return -5; // not a valid ELF

    if (eh->e_machine != EM_X86_64)
        return -6; // invalid architecture

    return 0;
}

static void *map_elf(const char *path, size_t *sz)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return MAP_FAILED;

    struct stat s;
    if (fstat(fd, &s) != 0) { close(fd); return MAP_FAILED; }

    void *p = mmap(NULL, s.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    if (p == MAP_FAILED) { close(fd); return MAP_FAILED; }

    close(fd);
    *sz = s.st_size;
    return p;
}

char elf_load(const char *path, elf_image_t *image)
{
    if (!image)
        return -7;

    image->entry = 0;
    image->base = 0;
    image->size = 0;

    size_t sz;
    char *elf = map_elf(path, &sz);
    if (elf == MAP_FAILED) return -8;

    Elf64_Ehdr *eh = (Elf64_Ehdr*)elf;

    char is_valid = validate_elf(eh, sz);

    if (is_valid != 0)
    {
        munmap(elf, sz);
        return is_valid;
    }

    uint32_t e_phoff = eh->e_phoff;
    uint16_t e_phnum = eh->e_phnum;
    //uint16_t e_phentsize = eh->e_phentsize;

    Elf64_Phdr *phdrs = (Elf64_Phdr *)(elf + e_phoff);

	size_t mask = PMM_PAGE_SIZE - 1;

    int is_pie = (eh->e_type == ET_DYN);

	uint64_t min_vaddr = -1;
	uint64_t max_vaddr =  0;

    for (int i = 0; i < e_phnum; i++) {
       Elf64_Phdr *ph = &phdrs[i];

        if (ph->p_type != PT_LOAD)
            continue;

        if (ph->p_vaddr < min_vaddr)
            min_vaddr = ph->p_vaddr;

        if (ph->p_vaddr + ph->p_memsz > max_vaddr)
            max_vaddr = ph->p_vaddr + ph->p_memsz;
    }

	uint64_t aligned_min = min_vaddr & ~mask;
	size_t total_size = (max_vaddr - aligned_min + mask) & ~mask;

	uintptr_t load_base = 0;
	void *reserved = NULL;

    if (is_pie) {
        reserved = mmap(NULL, total_size,
                        PROT_NONE,
                        MAP_PRIVATE | MAP_ANONYMOUS,
                        -1, 0);
        if (reserved == MAP_FAILED)
        {
            munmap(elf, sz);
            return -8;
        }

        load_base = (uintptr_t)reserved - aligned_min;
    }

    for (uint16_t i = 0; i < e_phnum; i++) {
	    Elf64_Phdr *ph = &phdrs[i];

		if (ph->p_type != PT_LOAD)
			continue;

        uint64_t seg_page_vaddr = ph->p_vaddr & ~mask;
        size_t seg_page_offset = ph->p_vaddr - seg_page_vaddr;
        size_t map_size = (seg_page_offset + ph->p_memsz + mask) & ~mask;

        void *target = (void *)(load_base + seg_page_vaddr);
        void *seg = mmap(target, map_size,
                 PROT_READ | PROT_WRITE,
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED,
                 -1, 0);

        if (seg == MAP_FAILED)
        {
            munmap(elf, sz);
            if (is_pie)
                munmap(reserved, total_size);
            return -8;
        }
        
        if (ph->p_filesz > 0) {
            memcpy((uint8_t *)seg + seg_page_offset,
                   (uint8_t *)elf + ph->p_offset,
                   ph->p_filesz);
        }

    	int mem_protect = 0;

		if (ph->p_flags & 4) // PF_R
			mem_protect = mem_protect | PROT_READ;
		if (ph->p_flags & 2) // PF_W
			mem_protect = mem_protect | PROT_WRITE;
		if (ph->p_flags & 1) // PF_X
			mem_protect = mem_protect | PROT_EXEC;

        if (mprotect(seg, map_size, mem_protect) != 0) {
            munmap(elf, sz);
            munmap(reserved, total_size);
            return -11; // mprotect failed
        }
	}

    //relocation logic
    if (is_pie) {
        Elf64_Dyn *dyn = NULL;
        for (int i = 0; i < e_phnum; i++) {
            if (phdrs[i].p_type == PT_DYNAMIC) {
                dyn = (Elf64_Dyn *)(load_base + phdrs[i].p_vaddr);
                break;
            }
        }
        if (!dyn)
        {
            munmap(elf, sz);
            if (is_pie)
                munmap(reserved, total_size);
            return -9; //pt without dynamic
        }

        Elf64_Rela *rela = NULL;
        size_t rela_sz = 0;

        for (Elf64_Dyn *d = dyn; d->d_tag != 0; d++) {
            if (d->d_tag == DT_RELA)
                rela = (Elf64_Rela *)(load_base + d->d_un.d_ptr);
            else if (d->d_tag == DT_RELASZ)
                rela_sz = d->d_un.d_val;
        }

        for (size_t i = 0; i < rela_sz / sizeof(Elf64_Rela); i++) {
            Elf64_Rela *r = &rela[i];
            if (ELF64_R_TYPE(r->r_info) == R_X86_64_RELATIVE) {
                *(uint64_t*)(load_base + r->r_offset) = load_base + r->r_addend;
            } else {
                munmap(elf, sz);
                if (is_pie)
                    munmap(reserved, total_size);
                return -10; //unsupported relocation
            }
        }
    }

    uint64_t entry = load_base + eh->e_entry;
    image->entry = entry;
    image->base = load_base + aligned_min;
    image->size = total_size;

    munmap(elf, sz);
    if (is_pie)
        image->base = (uint64_t)reserved;

    return 0;
}

void elf_resolve_err(char code, char *str, size_t len)
{
    switch (code)
    {
        case -1:
            memcpy(str, "too small", len);
            return;
        case -2:
            memcpy(str, "invalid magic", len);
            return;
        case -3:
            memcpy(str, "not a 64 bit elf", len);
            return;
        case -4:
            memcpy(str, "unsupported endian", len);
            return;
        case -5:
            memcpy(str, "not a valid elf", len);
            return;
        case -6:
            memcpy(str, "invalid architecture", len);
            return;
        case -7:
            memcpy(str, "image ptr cant be null", len);
            return;
        case -8:
            memcpy(str, "map failed", len);
            return;
        case -9:
            memcpy(str, "pt without dynamic", len);
            return;
        case -10:
            memcpy(str, "unsupported relocation", len);
            return;
        case -11:
            memcpy(str, "mprotect failed", len);
            return;
        case 0:
            memcpy(str, "elf loaded successfully", len);
            return;
    }
}

// thanks to realcathode

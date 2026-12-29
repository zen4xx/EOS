#include "elf.h"
#include "../libc/memory.h"
#include "../libc/stdlib.h"
#include "../libc/mman.h"
#include "../libc/stat.h"
#include "../kernel/pmm.h"
#include "../kernel/paging.h"
#include "../multitasking/mt.h"
#include "../kernel/mmap.h"

#define ELFMAG      "\177ELF"
#define SELFMAG     4
#define EI_CLASS    4
#define EI_DATA     5
#define ELFCLASS64  2
#define ELFDATA2LSB 1
#define ET_EXEC     2
#define ET_DYN      3
#define EM_X86_64   62  /* AMD x86_64 */

#define PT_LOAD    1
#define PT_DYNAMIC 2
#define DT_RELA    7
#define DT_RELASZ  8

#define ELF64_R_TYPE(i) ((i) & 0xffffffff)
#define ELF64_R_SYM(i)  ((i) >> 32)
#define ELF64_R_INFO(sym, type) \
    ((((Elf64_Xword)(sym)) << 32) + (type))

#define R_X86_64_RELATIVE 8

typedef struct {
    signed long long d_tag;         /* entry tag value */
    union {
        uint64_t d_val;
        uint64_t d_ptr;
    } d_un;
} Elf64_Dyn;

typedef struct elf64_rela {
    uint64_t r_offset;              /* location at which to apply the action */
    uint64_t r_info;                /* index and type of relocation */
    signed long long r_addend;      /* constant addend used to compute value */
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
        return -5; // not a valid elf

    if (eh->e_machine != EM_X86_64)
        return -6; // invalid architecture

    if (eh->e_phnum == 0 ||
        eh->e_phoff > sz ||
        (uint64_t)eh->e_phnum * sizeof(Elf64_Phdr) > sz - eh->e_phoff)
        return -12; // bad program headers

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

static int rd64(addr_space_t *as, uint64_t va, uint64_t *out)
{
    uint64_t pa = paging_virt_to_phys_in(as->cr3, va);
    if (!pa) return -1;
    *out = *(uint64_t *)pa;
    return 0;
}

static int wr64(addr_space_t *as, uint64_t va, uint64_t val)
{
    uint64_t pa = paging_virt_to_phys_in(as->cr3, va);
    if (!pa) return -1;
    *(uint64_t *)pa = val;
    return 0;
}

char elf_load(const char *path, elf_image_t *image, addr_space_t *as)
{
    if (!image || !as) return -7;
    image->entry = 0; image->base = 0; image->size = 0;

    size_t sz;
    char *elf = map_elf(path, &sz);
    if (elf == MAP_FAILED) return -8;

    Elf64_Ehdr *eh = (Elf64_Ehdr *)elf;
    char is_valid = validate_elf(eh, sz);
    if (is_valid != 0) { munmap(elf, sz); return is_valid; }

    uint64_t e_phoff = eh->e_phoff;
    uint16_t e_phnum = eh->e_phnum;
    Elf64_Phdr *phdrs = (Elf64_Phdr *)(elf + e_phoff);
    size_t mask = PMM_PAGE_SIZE - 1;
    int is_pie = (eh->e_type == ET_DYN);

    uint64_t min_vaddr = (uint64_t)-1, max_vaddr = 0;
    for (int i = 0; i < e_phnum; i++) {
        Elf64_Phdr *ph = &phdrs[i];
        if (ph->p_type != PT_LOAD) continue;

        if (ph->p_filesz > ph->p_memsz ||
            ph->p_offset > sz || ph->p_filesz > sz - ph->p_offset ||
            ph->p_memsz > (uint64_t)-1 - ph->p_vaddr) {
            munmap(elf, sz);
            return -12;
        }

        if (ph->p_vaddr < min_vaddr) min_vaddr = ph->p_vaddr;
        if (ph->p_vaddr + ph->p_memsz > max_vaddr) max_vaddr = ph->p_vaddr + ph->p_memsz;
    }
    if (max_vaddr == 0) { munmap(elf, sz); return -12; } // no PT_LOAD at all

    uint64_t aligned_min = min_vaddr & ~mask;
    size_t total_size = (max_vaddr - aligned_min + mask) & ~mask;

    uintptr_t load_base = 0;
    void *reserved = NULL;
    char err = 0;

    if (is_pie) {
        reserved = mmap_into(as, NULL, total_size, PROT_NONE,
                             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (reserved == MAP_FAILED) { munmap(elf, sz); return -8; }
        load_base = (uintptr_t)reserved - aligned_min;
    }

    for (uint16_t i = 0; i < e_phnum; i++) {
        Elf64_Phdr *ph = &phdrs[i];
        if (ph->p_type != PT_LOAD) continue;

        uint64_t seg_page_vaddr = ph->p_vaddr & ~mask;
        size_t seg_page_offset  = ph->p_vaddr - seg_page_vaddr;
        size_t map_size = (seg_page_offset + ph->p_memsz + mask) & ~mask;
        void *target = (void *)(load_base + seg_page_vaddr);

        if (is_pie && munmap_in(as, target, map_size) != 0) {
            err = -8; goto fail_image;
        }

        void *seg = mmap_into(as, target, map_size, PROT_READ | PROT_WRITE,
                              MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
        if (seg == MAP_FAILED) { err = -8; goto fail_image; }

        for (uint64_t off = 0; off < ph->p_filesz; ) {
            uint64_t va = (uint64_t)seg + seg_page_offset + off;
            uint64_t pa = paging_virt_to_phys_in(as->cr3, va);
            if (!pa) { err = -8; goto fail_image; }
            uint64_t n = PMM_PAGE_SIZE - (va & (PMM_PAGE_SIZE - 1));
            if (n > ph->p_filesz - off) n = ph->p_filesz - off;
            memcpy((void *)pa, (uint8_t *)elf + ph->p_offset + off, n);
            off += n;
        }

        int mem_protect = 0;
        if (ph->p_flags & 4) mem_protect |= PROT_READ;
        if (ph->p_flags & 2) mem_protect |= PROT_WRITE;
        if (ph->p_flags & 1) mem_protect |= PROT_EXEC;
        if (mprotect_in(as, seg, map_size, mem_protect) != 0) {
            err = -11; goto fail_image;
        }
    }

    if (is_pie) {
        uint64_t dyn_va = 0;
        for (int i = 0; i < e_phnum; i++) {
            if (phdrs[i].p_type == PT_DYNAMIC) {
                dyn_va = load_base + phdrs[i].p_vaddr;
                break;
            }
        }
        if (!dyn_va) { err = -9; goto fail_image; }

        uint64_t rela_va = 0, rela_sz = 0;
        for (uint64_t va = dyn_va; ; va += sizeof(Elf64_Dyn)) {
            uint64_t tag, val;
            if (rd64(as, va, &tag) || rd64(as, va + 8, &val)) {
                err = -10; goto fail_image;
            }
            if (tag == 0) break;                    /* DT_NULL */
            if (tag == DT_RELA)   rela_va = load_base + val;
            if (tag == DT_RELASZ) rela_sz = val;
        }
        if (rela_sz && !rela_va) { err = -10; goto fail_image; }

        for (uint64_t i = 0; i < rela_sz / sizeof(Elf64_Rela); i++) {
            uint64_t rva = rela_va + i * sizeof(Elf64_Rela);
            uint64_t off, info, add;
            if (rd64(as, rva, &off) ||
                rd64(as, rva + 8, &info) ||
                rd64(as, rva + 16, &add)) {
                err = -10; goto fail_image;
            }
            if (ELF64_R_TYPE(info) != R_X86_64_RELATIVE) {
                err = -10; goto fail_image;
            }
            if (wr64(as, load_base + off, load_base + add) != 0) {
                err = -10; goto fail_image;
            }
        }
    }

    image->entry = load_base + eh->e_entry;
    image->base  = load_base + aligned_min;
    image->size  = total_size;
    munmap(elf, sz);
    return 0;

fail_image:
    // drop everything that just mapped
    munmap_in(as, (void *)(load_base + aligned_min), total_size);
    munmap(elf, sz);
    return err;
}

static void err_str(char *dst, const char *src, size_t len)
{
    if (!dst || !len) return;
    size_t i = 0;
    while (i + 1 < len && src[i]) { dst[i] = src[i]; i++; }
    dst[i] = 0;
}

void elf_resolve_err(char code, char *str, size_t len)
{
    switch (code)
    {
        case -1:  err_str(str, "too small", len); return;
        case -2:  err_str(str, "invalid magic", len); return;
        case -3:  err_str(str, "not a 64 bit elf", len); return;
        case -4:  err_str(str, "unsupported endian", len); return;
        case -5:  err_str(str, "not a valid elf", len); return;
        case -6:  err_str(str, "invalid architecture", len); return;
        case -7:  err_str(str, "image ptr cant be null", len); return;
        case -8:  err_str(str, "map failed", len); return;
        case -9:  err_str(str, "pt without dynamic", len); return;
        case -10: err_str(str, "unsupported relocation", len); return;
        case -11: err_str(str, "mprotect failed", len); return;
        case -12: err_str(str, "bad program headers", len); return;
        case 0:   err_str(str, "elf loaded successfully", len); return;
        default:  err_str(str, "unknown error", len); return;
    }
}

// thanks to realcathode
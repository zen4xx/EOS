#ifndef ELF_H
#define ELF_H

#include "../libc/stdint.h"
#include "../kernel/as.h"

typedef struct
{
    unsigned char e_ident[16];
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uint64_t e_entry;
    uint64_t e_phoff;
    uint64_t e_shof;
    uint32_t e_flags;
    uint16_t e_ehsize;
    uint16_t e_phentsize;
    uint16_t e_phnum;
    uint16_t e_shentsize;
    uint16_t e_shnum;
    uint16_t e_shstrndx;
} Elf64_Ehdr; // exectuable header

typedef struct
{
    uint32_t p_type;
    uint32_t p_flags;
    uint64_t p_offset;
    uint64_t p_vaddr;
    uint64_t p_paddr;
    uint64_t p_filesz;
    uint64_t p_memsz;
    uint64_t p_align;
} Elf64_Phdr; // program header

typedef struct
{
    uint32_t sh_name;
    uint32_t sh_type;
    uint64_t sh_flags;
    uint64_t sh_addr;
    uint64_t sh_offset;
    uint64_t sh_size;
    uint32_t sh_link;
    uint32_t sh_info;
    uint64_t sh_addralign;
    uint64_t sh_entsize;
} Elf64_Shdr; // Section header

typedef struct {
    uint64_t entry;
    uint64_t base;
    uint64_t size;
} elf_image_t;

char elf_load(const char *path, elf_image_t *image, addr_space_t *as);
void elf_resolve_err(char code, char* str, size_t len);

#endif
// P.S thanks to https://gist.github.com/x0nu11byt3/bcb35c3de461e5fb66173071a2379779
#include "elf.h"
#include "../libc/memory.h"
#include "../libc/stdlib.h"
#include "../libc/mman.h"
#include "../libc/stat.h"

#define	ELFMAG		"\177ELF"
#define	SELFMAG		4
#define	EI_CLASS	4
#define	EI_DATA		5
#define	ELFCLASS64	2
#define ELFDATA2LSB	1
#define ET_EXEC     2
#define ET_DYN      3
#define EM_X86_64	62	/* AMD x86-64 */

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

static void *map_elf(const char* path, size_t *sz)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return MAP_FAILED;

    struct stat s;
    if (fstat(fd, &s) != 0) return MAP_FAILED;

    void *p = mmap(NULL, s.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    if (p == MAP_FAILED) return MAP_FAILED;

    close(fd);
    *sz = s.st_size;
    return p;
}
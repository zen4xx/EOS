#include "stdio.h"
#include "stdint.h"
#include "stdlib.h"
#include "string.h"

void print(const char* msg) {
    write(1, msg, strlen(msg)); // write to stdout
}

int getchar(void) {
    int buf;
    read(0, &buf, 1);
    return buf;
}

void clear()
{
    register uint64_t rax __asm__("rax") = 31;

    __asm__ volatile (
        "int $0x80"
        : "+a"(rax)
    );
}
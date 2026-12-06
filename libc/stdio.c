#include "stdio.h"
#include "stdint.h"
#include "stdlib.h"
#include "string.h"

void print(const char* msg) {
    write(1, msg, strlen(msg)); // write to stdout
}

int getchar(void) {
    unsigned char c;
    int n = read(0, &c, 1);
    if (n <= 0) return EOF;
    return c;
}

void clear()
{
    register uint64_t rax __asm__("rax") = 31;

    __asm__ volatile (
        "int $0x80"
        : "+a"(rax)
    );
}
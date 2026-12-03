static long sc3(long n, long a, long b, long c) {
    long r;
    __asm__ volatile("int $0x80" : "=a"(r)
        : "a"(n), "D"(a), "S"(b), "d"(c) : "memory");
    return r;
}
void _start(int argc, char **argv) {
    (void)argc; (void)argv;
    sc3(7, 1, (long)"hello from ELF\n", 15);
}
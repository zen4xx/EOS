// x86_64-elf-gcc -nostdlib -ffreestanding -m64 -fno-stack-protector -mno-red-zone -mcmodel=large -fno-pie -fno-pic -c hello.c -o hello.o
// x86_64-elf-ld -e _start -Ttext-segment=0x8000000000 -z max-page-size=0x1000 -o hello.elf hello.o

static long sc3(long n, long a, long b, long c) {
    long r;
    __asm__ volatile("int $0x80" : "=a"(r)
        : "a"(n), "D"(a), "S"(b), "d"(c) : "memory");
    return r;
}
void _start(int argc, char **argv) {
    sc3(7, 1, (long)"hello from ELF\n", 15);
}
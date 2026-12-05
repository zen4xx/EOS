#include "../libc/stdlib.h"
#include "../libc/stdio.h"
#include "../libc/stat.h"
#include "ete.h"

void ete(int argc, char **argv)
{
    if (argc < 2)
    {
        print("usage: ete <file>\n");
        return;
    }

    int fd = open(argv[1], O_RDWR | O_CREAT);
    if (fd < 0)
    {
        print("failed to open ");
        print(argv[1]);
        print("\n");
    }

    struct stat st;
    if (fstat(fd, &st) != 0)
    {
        print("fstat failed\n");
        close(fd);
        return;
    }

    char* buf = malloc(st.st_size);

    if (buf == NULL)
    {
        print("malloc failed\n");
        close(fd);
        return;
    }

    int bytes = read(fd, buf, st.st_size);
    if (bytes < 0)
    {
        print("failed to read\n");
        close(fd);
        free(buf);
        return;
    }

    clear();

    print(buf);

    free(buf);
    close(fd);
}
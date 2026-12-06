#include "../libc/stdlib.h"
#include "../libc/stdio.h"
#include "../libc/stat.h"
#include "../libc/vect.h"
#include "../libc/string.h"
#include "ete.h"

void ete(int argc, char **argv)
{
    if (argc < 2)
    {
        print("usage: ete <file>\n");
        return;
    }

    int fd = open(argv[1], O_RDONLY | O_CREAT);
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


    vect_t buf;
    vect_init(&buf, sizeof(char)); //vect with chars is just a dynamic string
    vect_realloc(&buf, st.st_size);

    if (buf.arr == NULL)
    {
        print("malloc failed\n");
        close(fd);
        return;
    }

    int bytes = read(fd, buf.arr, st.st_size);
    if (bytes < 0)
    {
        print("failed to read\n");
        close(fd);
        vect_delete(&buf);
        return;
    }

    close(fd);

    vect_set_size(&buf, bytes);

    clear();

    print(buf.arr);

    int c = 0;
    while ((c = getchar()) != EOF)
    {
        if (c == '\b' && buf.size > 0)
        {
            ((char*)(buf.arr))[buf.size - 1] = '\0';
            --buf.size;
        }
        else
            vect_push(&buf, (void*)&c);
        clear();
        print(buf.arr);
    }

    fd = open(argv[1], O_WRONLY | O_TRUNC);
    bytes = write(fd, buf.arr, vect_get_size(&buf));
    clear();
    
    if (bytes < 0)
    {
        print("failed to write\n");
    }
    else 
    {
        print("writed: ");
        char str[10];
        itoa(bytes, str);
        print(str);
        print(" bytes\n");
    }

    vect_delete(&buf);
    close(fd);
}
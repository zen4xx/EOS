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
        return;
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
    if (st.st_size > 0)
        vect_realloc(&buf, st.st_size);

    if (buf.arr == NULL)
    {
        print("vect realloc failed\n");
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
    char is_redacted = 0;

    int c = 0;
    while ((c = getchar()) != EOF)
    {
        is_redacted = 1;
        if (c == '\b' && buf.size > 0)
        {
            ((char*)(buf.arr))[buf.size - 1] = '\0';
            --buf.size;
        }
        else
            vect_push(&buf, (void*)&c);
        clear();
         // cant do this with print because print is printing characters up '\0' and there is no '\0'
         // so instead of adding this character it is be better if it's printed by number of characters
        write(1, buf.arr, buf.size);
    }

    if (is_redacted == 0)
    {
        clear();
        vect_delete(&buf);
        close(fd);
        return;
    }

    fd = open(argv[1], O_WRONLY | O_TRUNC);
    if (fd < 0)
    {
        print("failed to open file for write\n");
        vect_delete(&buf);
        close(fd);
        return;
    }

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
/* CHELLO -- cc65 C program for maux (sdk/maux): prints its arguments,
 * reads one line from stdin when given -r, exits with argc as status. */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

int main(int argc, char *argv[])
{
    int i;
    char line[40];

    printf("HELLO FROM CC65 ON MAUX\n");
    printf("ARGC=%d\n", argc);
    for (i = 0; i < argc; i++)
        printf("ARGV[%d]=%s\n", i, argv[i]);
    if (argc > 1 && strcmp(argv[1], "-r") == 0) {
        printf("TYPE A LINE: ");
        fflush(stdout);
        if (fgets(line, sizeof line, stdin))
            printf("GOT %u BYTES: %s", (unsigned)strlen(line), line);
    }
    printf("SUM 1..100 = %u\n", (unsigned)(100u * 101u / 2u));
    return argc;
}

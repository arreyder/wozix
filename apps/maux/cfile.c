/* CFILE -- file I/O through the maux SDK: create/write, read back,
 * seek, append, remove; prints each failed step and a final verdict. */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#ifndef __CC65__
extern unsigned char __oserror;
#define _oserror __oserror
#endif

static int fails;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("FAIL %s\n", what);
        ++fails;
    }
}

int main(void)
{
    static const char name[] = "/tmp/cfile.txt";
    char line[48], last[48];
    FILE *f;
    int i;

    f = fopen(name, "w");
    check("fopen w", f != NULL);
    if (!f)
        printf("  oserror $%02X errno %d\n", _oserror, errno);
    if (!f)
        return 1;
    for (i = 1; i <= 3; i++)
        fprintf(f, "LINE %d OF 3\n", i);
    check("fclose w", fclose(f) == 0);

    f = fopen(name, "r");
    check("fopen r", f != NULL);
    if (!f)
        return 1;
    check("read 1", fgets(line, sizeof line, f) && strcmp(line, "LINE 1 OF 3\n") == 0);
    check("fseek", fseek(f, 24, SEEK_SET) == 0);
    check("read 3", fgets(line, sizeof line, f) && strcmp(line, "LINE 3 OF 3\n") == 0);
    check("eof", fgets(line, sizeof line, f) == NULL);
    fclose(f);

    f = fopen(name, "a");
    check("fopen a", f != NULL && fputs("TAIL\n", f) >= 0 && fclose(f) == 0);
    f = fopen(name, "r");
    i = 0;
    last[0] = 0;
    while (f && fgets(line, sizeof line, f)) {
        ++i;
        strcpy(last, line);
    }
    check("4 lines after append", i == 4 && strcmp(last, "TAIL\n") == 0);
    if (f)
        fclose(f);

    check("remove", remove(name) == 0);
    f = fopen(name, "r");
    check("gone (ENOENT)", f == NULL && errno == ENOENT);
    printf("CFILE %s\n", fails ? "FAILED" : "OK");
    return fails;
}

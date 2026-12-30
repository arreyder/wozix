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

    /* Multi-block round trip: 40 lines x 14 B = 560 B spans two 512-byte
     * blocks (line 37 straddles the boundary at byte 512). Same verdict
     * machinery: any mismatch flips CFILE to FAILED. */
    f = fopen(name, "w");
    check("reopen w", f != NULL);
    if (f) {
        for (i = 1; i <= 40; i++)
            fprintf(f, "LINE %02d OF 40\n", i);
        check("fclose w2", fclose(f) == 0);
    }
    f = fopen(name, "r");
    check("reopen r", f != NULL);
    if (f) {
        i = 0;
        last[0] = 0;
        while (fgets(line, sizeof line, f)) {
            ++i;
            if (i == 1)
                check("mb first", strcmp(line, "LINE 01 OF 40\n") == 0);
            if (i == 37)
                check("mb boundary", strcmp(line, "LINE 37 OF 40\n") == 0);
            if (i == 40)
                check("mb last", strcmp(line, "LINE 40 OF 40\n") == 0);
            strcpy(last, line);
        }
        check("mb 40 lines", i == 40 && strcmp(last, "LINE 40 OF 40\n") == 0);
        check("mb eof", fgets(line, sizeof line, f) == NULL);
        fclose(f);
    }

    check("remove", remove(name) == 0);
    f = fopen(name, "r");
    check("gone (ENOENT)", f == NULL && errno == ENOENT);
    printf("CFILE %s\n", fails ? "FAILED" : "OK");
    return fails;
}

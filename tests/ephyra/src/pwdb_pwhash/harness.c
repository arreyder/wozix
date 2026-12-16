/* harness.c -- pwdb.h/pwhash.h op-script driver (A2-1285, ROCK-47).
 *
 * The pinned apps/maux/pwdb.h and apps/maux/pwhash.h compile here
 * verbatim (no transcription): the script drives their static functions
 * and every record prints the state an independent Rust model must
 * reproduce. The file lives in a scratch directory (argv[1]) and the
 * three paths are the header's own PWDB_FILE/PWDB_LOCK/PWDB_NEW
 * overrides, exactly as apps/maux/pwdb_host_test.c does it.
 *
 * Script records (one per line, tokens space separated):
 *   L <filehex>            write the file, pwdb_load()
 *   Z                      unlink the file, pwdb_load()
 *   K <0|1>                unlink/create the lock file
 *   N <0|1>                rmdir/unlink then mkdir PWDB_NEW
 *   E <off>                pwdb_line(off, &e, &ok)
 *   F <namehex>            pwdb_find(name, &e)
 *   H <pwhex> <salthex>    pw_hash(pw, salt, out[PW_FIELD])
 *   V <storedhex> <pwhex>  pw_check(stored, pw)
 *   W <namehex> <fieldhex> pwdb_set_hash(name, field)
 *
 * `-` is an empty hex string, `N` in a one-token string field is not
 * needed here: these fields are NUL-terminated buffers, so an embedded
 * 00 truncates the C string and the model sees the same bytes.
 *
 * L/Z/W print the whole 2064-byte pwdb_buf; the reader (the Rust model)
 * seeds it with 0x5A first, so the records pin the terminator the load
 * writes and the bytes the update leaves behind.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef PWDB_BUILD_TAG
#define PWDB_BUILD_TAG "?"
#endif

#define sleep(n) ((void)(n))            /* the lock is tried 5 times; no waiting */
static char pwfile[256], pwlock[260], pwnew[260];
#define PWDB_FILE pwfile
#define PWDB_LOCK pwlock
#define PWDB_NEW  pwnew
#include "pwdb.h"

static char line[1 << 16];
static char filebuf[1 << 14];

static int hexval(int c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

/* "-" is empty; returns the length, or -1 on bad hex/overflow. */
static int hex_decode(const char *s, unsigned char *out, int cap)
{
    int n = 0;

    if (!strcmp(s, "-"))
        return 0;
    while (s[0] && s[1]) {
        int hi = hexval(s[0]), lo = hexval(s[1]);

        if (hi < 0 || lo < 0 || n >= cap)
            return -1;
        out[n++] = (unsigned char)(hi << 4 | lo);
        s += 2;
    }
    return s[0] ? -1 : n;
}

static void hex_print(const unsigned char *p, int n)
{
    int i;

    for (i = 0; i < n; i++)
        printf("%02x", p[i]);
}

/* A NUL-terminated field as the C string it is (the copy wrote the NUL). */
static void hex_cstr(const char *p)
{
    hex_print((const unsigned char *)p, (int)strlen(p));
}

static void put_file(const unsigned char *p, int n)
{
    FILE *f = fopen(pwfile, "wb");

    if (!f) {
        perror("fopen");
        exit(3);
    }
    if (n && fwrite(p, 1, (size_t)n, f) != (size_t)n) {
        perror("fwrite");
        exit(3);
    }
    fclose(f);
}

/* the whole file, or "-" when there is none: 0 when it fit, -1 otherwise */
static int get_file(void)
{
    FILE *f = fopen(pwfile, "rb");
    size_t n;

    if (!f)
        return -1;
    n = fread(filebuf, 1, sizeof filebuf, f);
    fclose(f);
    hex_print((const unsigned char *)filebuf, (int)n);
    return 0;
}

static int new_kind(void)
{
    struct stat st;

    if (stat(pwnew, &st))
        return 0;
    return S_ISDIR(st.st_mode) ? 2 : 1;
}

static void print_ent(const struct pwdb_ent *e)
{
    printf(" name=");
    hex_cstr(e->name);
    printf(" hash=");
    hex_cstr(e->hash);
    printf(" uid=%u gid=%u dir=", e->uid, e->gid);
    hex_cstr(e->dir);
    printf(" shell=");
    hex_cstr(e->shell);
    printf(" ha=%d hl=%d", e->hash_at, e->hash_len);
}

static void print_buf(void)
{
    printf(" buflen=%d buf=", pwdb_len);
    hex_print((const unsigned char *)pwdb_buf, (int)sizeof pwdb_buf);
}

int main(int argc, char **argv)
{
    struct pwdb_ent e;
    unsigned char in1[1 << 12], in2[1 << 12];
    char name[1 << 12], field[1 << 12];

    if (argc != 2)
        return 2;
    snprintf(pwfile, sizeof pwfile, "%s/passwd", argv[1]);
    snprintf(pwlock, sizeof pwlock, "%s/passwd.lock", argv[1]);
    snprintf(pwnew, sizeof pwnew, "%s/passwd.new", argv[1]);
    memset(pwdb_buf, 0x5A, sizeof pwdb_buf);   /* the model's start state */
    printf("T tag=%s\n", PWDB_BUILD_TAG);
    fflush(stdout);

    while (fgets(line, sizeof line, stdin)) {
        char *op = strtok(line, " \t\r\n");
        char *a = strtok(NULL, " \t\r\n");
        char *b = strtok(NULL, " \t\r\n");
        int n;

        if (!op)
            continue;
        switch (op[0]) {
        case 'L':
        case 'Z':
            if (op[0] == 'Z')
                unlink(pwfile);
            else {
                n = hex_decode(a ? a : "-", in1, (int)sizeof in1);
                if (n < 0)
                    return 4;
                put_file(in1, n);
            }
            memset(pwdb_buf, 0x5A, sizeof pwdb_buf);
            pwdb_len = 0;
            n = pwdb_load();
            printf("L rc=%d len=%d", n, pwdb_len);
            print_buf();
            printf("\n");
            break;
        case 'K': {
            int held = a && a[0] == '1';

            if (held) {
                FILE *f = fopen(pwlock, "w");

                if (!f)
                    return 5;
                fclose(f);
            } else
                unlink(pwlock);
            printf("K held=%d\n", held);
            break;
        }
        case 'N': {
            int dir = a && a[0] == '1';

            if (dir) {
                unlink(pwnew);
                rmdir(pwnew);
                if (mkdir(pwnew, 0755))
                    return 6;
            } else {
                rmdir(pwnew);
                unlink(pwnew);
            }
            printf("N kind=%d\n", new_kind());
            break;
        }
        case 'E': {
            int off = a ? atoi(a) : 0, ok = 0;

            memset(&e, 0, sizeof e);
            if (off < 0 || off >= (int)sizeof pwdb_buf) {
                printf("E off=%d bad=1\n", off);
                break;
            }
            n = pwdb_line(off, &e, &ok);
            printf("E off=%d rc=%d ok=%d", off, n, ok);
            print_ent(&e);
            printf("\n");
            break;
        }
        case 'F': {
            n = hex_decode(a ? a : "-", in1, (int)sizeof in1);
            if (n < 0)
                return 7;
            memcpy(name, in1, (size_t)n);
            name[n] = 0;
            memset(&e, 0, sizeof e);
            n = pwdb_find(name, &e);
            printf("F rc=%d", n);
            print_ent(&e);
            printf("\n");
            break;
        }
        case 'H': {
            char out[PW_FIELD];

            n = hex_decode(a ? a : "-", in1, (int)sizeof in1 - 1);
            if (n < 0)
                return 8;
            memcpy(name, in1, (size_t)n);
            name[n] = 0;
            memset(in2, 0, 8);
            n = hex_decode(b ? b : "-", in2, 8);
            if (n < 0)
                return 8;
            pw_hash(name, (char *)in2, out);
            printf("H out=");
            hex_print((const unsigned char *)out, PW_FIELD);
            printf("\n");
            break;
        }
        case 'V': {
            n = hex_decode(a ? a : "-", in1, (int)sizeof in1 - 1);
            if (n < 0)
                return 9;
            memset(name, 0, sizeof name);
            memcpy(name, in1, (size_t)n);
            n = hex_decode(b ? b : "-", in2, (int)sizeof in2 - 1);
            if (n < 0)
                return 9;
            memset(field, 0, sizeof field);
            memcpy(field, in2, (size_t)n);
            n = pw_check(name, field);
            printf("V rc=%d\n", n);
            break;
        }
        case 'W': {
            n = hex_decode(a ? a : "-", in1, (int)sizeof in1 - 1);
            if (n < 0)
                return 10;
            memcpy(name, in1, (size_t)n);
            name[n] = 0;
            n = hex_decode(b ? b : "-", in2, (int)sizeof in2 - 1);
            if (n < 0)
                return 10;
            memcpy(field, in2, (size_t)n);
            field[n] = 0;
            memset(pwdb_buf, 0x5A, sizeof pwdb_buf);
            pwdb_len = 0;
            n = pwdb_set_hash(name, field);
            printf("W rc=%d file=", n);
            if (get_file())
                printf("-");
            printf(" lock=%d kind=%d", access(pwlock, F_OK) == 0, new_kind());
            print_buf();
            printf("\n");
            break;
        }
        default:
            printf("? op=%s\n", op);
            break;
        }
        fflush(stdout);
    }
    return 0;
}

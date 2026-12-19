/* vjhc_trace.c -- line-oriented driver for the C VJHC core (A2-661, HOST ONLY).
 *
 * internal/vjhc/differential_c_test.go runs this and compares every reply with
 * the Go oracle in internal/vjhc, so the two implementations are proved to
 * agree byte-for-byte. It is not part of the target build.
 *
 *   C <hex packet>        -> "T <typehex> <hex link packet>" | "X"
 *   D <typehex> <hexbody> -> "H <hex datagram>" | "E"
 *   L                     -> "OK"   (link error: the decompressor tosses)
 *   R                     -> "OK"   (reinit both sides)
 *   Q                     -> exit
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vjhc.h"

#define MAXBUF 2048
static vjhc_comp comp;
static vjhc_decomp decomp;

static int unhex(const char *s, unsigned char *out, int cap)
{
    int n = 0, hi = -1;

    for (; *s; s++) {
        int v;
        if (*s == ' ' || *s == '\t')
            continue;
        if (*s >= '0' && *s <= '9') v = *s - '0';
        else if (*s >= 'a' && *s <= 'f') v = *s - 'a' + 10;
        else if (*s >= 'A' && *s <= 'F') v = *s - 'A' + 10;
        else return -1;
        if (hi < 0) {
            hi = v;
        } else {
            if (n >= cap) return -1;
            out[n++] = (unsigned char)((hi << 4) | v);
            hi = -1;
        }
    }
    return hi < 0 ? n : -1;
}

static void puthex(const unsigned char *p, int len)
{
    int i;
    for (i = 0; i < len; i++)
        printf("%02x", p[i]);
}

int main(void)
{
    static char line[MAXBUF];
    static unsigned char in[MAXBUF], out[MAXBUF];

    setbuf(stdout, NULL);   /* every reply must be visible immediately */
    vjhc_comp_init(&comp);
    vjhc_decomp_init(&decomp);
    while (fgets(line, sizeof line, stdin)) {
        char *nl = strchr(line, '\n');
        int len, rc;
        if (nl) *nl = '\0';
        if (line[0] == 'C' && line[1] == ' ') {
            unsigned char type = 0;
            len = unhex(line + 2, in, sizeof in);
            if (len < 0) { printf("X\n"); continue; }
            rc = vjhc_compress(&comp, in, len, &type, out, sizeof out);
            if (rc < 0) { printf("X\n"); continue; }
            printf("T %02x ", type);
            puthex(out, rc);
            printf("\n");
        } else if (line[0] == 'D' && line[1] == ' ') {
            char *sp = strchr(line + 2, ' ');
            unsigned char type;
            if (!sp) { printf("E\n"); continue; }
            *sp = '\0';
            if (unhex(line + 2, in, 2) != 1) { printf("E\n"); continue; }
            type = in[0];
            len = unhex(sp + 1, in, sizeof in);
            if (len < 0) { printf("E\n"); continue; }
            rc = vjhc_decompress(&decomp, type, in, len, out, sizeof out);
            if (rc < 0) { printf("E\n"); continue; }
            printf("H ");
            puthex(out, rc);
            printf("\n");
        } else if (line[0] == 'L' && line[1] == '\0') {
            vjhc_link_error(&decomp);
            printf("OK\n");
        } else if (line[0] == 'R' && line[1] == '\0') {
            vjhc_comp_init(&comp);
            vjhc_decomp_init(&decomp);
            printf("OK\n");
        } else if (line[0] == 'Q' && line[1] == '\0') {
            break;
        } else if (line[0] == '\0') {
            continue;
        } else {
            printf("?\n");
        }
        fflush(stdout);
    }
    return 0;
}

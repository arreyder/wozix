/* A2-4076: 65C02 guest driver for httpget_sha.h. Built flat with the same
 * -Oz LLVM-MOS flags as httpget and run under cmdsim (vrEmu6502): reads
 * stdin in 512-byte chunks (httpget's BUF_MAX), hashes as it goes and
 * prints the lowercase digest; with a 64-hex argument it also prints
 * "match"/"mismatch" via the same strict parser httpget uses. */
#include <stdio.h>
#include <unistd.h>
#include "../httpget_sha.h"

static hg_sha256 s;
static unsigned char buf[512];

int main(int argc, char *argv[])
{
    static const char hx[] = "0123456789abcdef";
    unsigned char md[32], want[32];
    char out[66];
    int n, i;

    hg_sha_init(&s);
    while ((n = read(0, buf, sizeof buf)) > 0)
        hg_sha_update(&s, buf, (unsigned)n);
    hg_sha_final(&s, md);
    for (i = 0; i < 32; i++) {
        out[2 * i] = hx[md[i] >> 4];
        out[2 * i + 1] = hx[md[i] & 15];
    }
    out[64] = '\n';
    out[65] = 0;
    fputs(out, stdout);
    if (argc > 1) {
        if (hg_hex_digest(argv[1], want) != 0) {
            fputs("badhex\n", stdout);
            return 2;
        }
        for (i = 0; i < 32 && md[i] == want[i]; i++)
            ;
        fputs(i == 32 ? "match\n" : "mismatch\n", stdout);
        return i == 32 ? 0 : 1;
    }
    return 0;
}

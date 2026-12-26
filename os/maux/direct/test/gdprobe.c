/* gdprobe -- A2-3756 guest probe for PD_GETDENTS (0xDC). Runs under
 * sim.c --getdents, which turns a READ of 0x130|flags bytes into the MLI
 * call; see scripts/check-direct-getdents.py.
 *
 *   gdprobe DIR FLAGS [UNLINK]
 *
 * Lists DIR one call at a time, one line per record. Between calls it reads
 * one legacy 512-byte block of the same directory on a second descriptor and
 * at the end compares those blocks with an undisturbed legacy read. UNLINK
 * is removed after the first call. */
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static unsigned char buf[0x134], mixed[8][512], plain[512];

static unsigned long le(const unsigned char *p, unsigned n)
{
    unsigned long v = 0;

    while (n--)
        v = v << 8 | p[n];
    return v;
}

int main(int argc, char **argv)
{
    unsigned flags, hdr, calls = 0, blocks = 0, i;
    int a, b, c, n, off;

    if (argc < 3)
        return 2;
    flags = argv[2][0] - '0';
    hdr = flags & 2 ? 21 : 4;
    a = open(argv[1], O_RDONLY);
    b = open(argv[1], O_RDONLY);
    if (a < 0 || b < 0)
        return 1;
    while ((n = read(a, buf, 0x130 | flags)) > 0) {
        calls++;
        for (off = 0; off < n; ) {
            const unsigned char *r = buf + off;
            unsigned nl = r[hdr - 1];

            if (hdr == 4)
                printf("R %lu %u ", le(r, 2), r[2]);
            else
                printf("R %lu %lo %lu %lu %lu %lu %lu %lu ", le(r, 2),
                       le(r + 2, 2), le(r + 4, 2), le(r + 6, 2), le(r + 8, 2),
                       le(r + 10, 4), le(r + 14, 2), le(r + 16, 4));
            printf("%.*s\n", (int)nl, (const char *)r + hdr);
            off += hdr + nl;
        }
        if (calls == 1 && argc > 3 && unlink(argv[3]))
            printf("UNLINK FAILED\n");
        if (blocks < 8 && read(b, mixed[blocks], 512) == 512)
            blocks++;
    }
    printf("END rc=%d calls=%u\n", n, calls);
    c = open(argv[1], O_RDONLY);
    for (i = 0; i < blocks; i++)
        if (read(c, plain, 512) != 512 || (argc < 4 && memcmp(plain, mixed[i], 512)))
            break;
    printf("LEGACY blocks=%u same=%u\n", blocks, i == blocks);
    return n != 0;
}

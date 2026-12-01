/* sim65 decompression harness (benchmarks/zbench, docs/research/compression-6502.md).
 * Reads the compressed file argv[1], latches the cycle counter around one
 * call of the decoder linked in (dec_run), writes the output to stdout and
 * "cycles=N out=M" to stderr. Only the decoder call is timed. */
#include <stdio.h>
#include <stdlib.h>

extern unsigned char *dec_src;      /* set before dec_run */
extern unsigned char *dec_dst;
extern unsigned char *dec_end;      /* bounded decoders: first byte past the output limit */
extern unsigned char *dec_out;      /* decoder's end pointer on return */
extern unsigned char dec_status;    /* nonzero: decoder refused (bounded decoders) */
void dec_run(void);

#define PERIPH ((volatile unsigned char *)0xFFC0)

static unsigned char comp[0x5000];
/* Output with canaries: 256 bytes before the destination and everything
 * past the page that holds the last output byte must stay untouched (a
 * bounded decoder may only write up to the end of that page). */
#define GUARD 256
static unsigned char outbuf[GUARD + 0x4800 + 512];
#define out (outbuf + GUARD)

static unsigned long counter(void)
{
    unsigned long v;
    PERIPH[0] = 0;   /* latch */
    PERIPH[1] = 0;   /* select clock cycles */
    v = PERIPH[2] | ((unsigned long)PERIPH[3] << 8) | ((unsigned long)PERIPH[4] << 16) | ((unsigned long)PERIPH[5] << 24);
    return v;
}

int main(int argc, char **argv)
{
    FILE *f;
    unsigned n, olen;
    unsigned long a, b;
    if (argc < 3) return 2;
    f = fopen(argv[1], "rb");
    if (!f) return 3;
    n = fread(comp, 1, sizeof comp, f);
    fclose(f);
    olen = (unsigned)atoi(argv[2]);   /* expected output length: the bound */
    {
        unsigned i;
        for (i = 0; i < sizeof outbuf; ++i) outbuf[i] = 0xA5;
    }
    dec_src = comp;
    dec_dst = out;
    dec_end = out + olen;
    a = counter();
    dec_run();
    b = counter();
    {
        /* first byte past the allowed area: end rounded up to a page */
        unsigned long endaddr = (unsigned long)(unsigned)(out + olen);
        unsigned long limit = (endaddr + 255) & ~255UL;
        unsigned i;
        for (i = 0; i < GUARD; ++i)
            if (outbuf[i] != 0xA5) { fprintf(stderr, "canary-low broken status=%u\n", dec_status); return 5; }
        for (i = (unsigned)(limit - (unsigned long)(unsigned)outbuf); i < sizeof outbuf; ++i)
            if (outbuf[i] != 0xA5) { fprintf(stderr, "canary-high broken status=%u\n", dec_status); return 5; }
    }
    if (dec_status) {
        fprintf(stderr, "status=%u cycles=%lu\n", dec_status, b - a);
        return 4;
    }
    olen = (unsigned)(dec_out - out);
    fwrite(out, 1, olen, stdout);
    fprintf(stderr, "cycles=%lu out=%u in=%u\n", b - a, olen, n);
    return 0;
}

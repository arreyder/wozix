/* A2-2202 recycled-bank, repeated-exec and cross-process dirty-memory
 * fixture for the direct-minix host simulator.
 *
 * .noinit is deliberately NOT initialised; .bss is ordinary zeroed memory.
 * Modes (all check the full 512-byte .bss probe is zero before acting):
 *
 *   expect <hh>       require .noinit to be entirely <hh> and .bss clean
 *   fill <old> <new>  require .noinit == <old>, then write <new> over all
 *                     .noinit and dirty .bss before exiting (the next
 *                     process in the recycled bank must see clean .bss and
 *                     the retained .noinit value)
 *   iso <hh>          child: fill .noinit with <hh> and .bss with ~<hh>,
 *                     then validate both over many iterations (catches a
 *                     shared/aliased process bank)
 *   iso2 <hh>         parent: require own .noinit == <hh>, spawn two
 *                     concurrent iso children (0xAA and 0x55), wait both,
 *                     and require both succeeded and the parent bank was
 *                     not touched
 *
 * Output is deliberately tiny; exit codes distinguish failures:
 *   2 .bss not cleared, 3 .noinit mismatch, 4/5 isolation corruption,
 *   6/7 spawn/wait failure, 8 parent bank corrupted, 9 usage error.
 */
#include <maux.h>
#include <unistd.h>

#define NLEN 256
#define BLEN 512
#define ISO_LOOPS 128

static volatile unsigned char bss_probe[BLEN];
static volatile unsigned char noinit_probe[NLEN]
    __attribute__((section(".noinit")));

static void say(int fd, const char *s, unsigned n)
{
    (void)write(fd, s, n);
}

#define SAY(fd, lit) say((fd), (lit), (unsigned)(sizeof(lit) - 1))

static int streq(const char *a, const char *b)
{
    while (*a && *a == *b) {
        ++a;
        ++b;
    }
    return *a == *b;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static int parse_byte(const char *s, unsigned char *out)
{
    int hi = hexval(s[0]);
    int lo = hi < 0 ? -1 : hexval(s[1]);

    if (hi < 0 || lo < 0 || s[2] != 0)
        return 0;
    *out = (unsigned char)((hi << 4) | lo);
    return 1;
}

static int bss_clean(void)
{
    unsigned i;

    for (i = 0; i < BLEN; i++)
        if (bss_probe[i] != 0)
            return 0;
    return 1;
}

static int noinit_is(unsigned char v)
{
    unsigned i;

    for (i = 0; i < NLEN; i++)
        if (noinit_probe[i] != v)
            return 0;
    return 1;
}

static int bss_is(unsigned char v)
{
    unsigned i;

    for (i = 0; i < BLEN; i++)
        if (bss_probe[i] != v)
            return 0;
    return 1;
}

static void fill_noinit(unsigned char v)
{
    unsigned i;

    for (i = 0; i < NLEN; i++)
        noinit_probe[i] = v;
}

static void fill_bss(unsigned char v)
{
    unsigned i;

    for (i = 0; i < BLEN; i++)
        bss_probe[i] = v;
}

static int do_iso(unsigned char v)
{
    unsigned loop;

    if (!bss_clean())
        return 2;
    fill_noinit(v);
    fill_bss((unsigned char)~v);
    for (loop = 0; loop < ISO_LOOPS; loop++) {
        if (!noinit_is(v))
            return 4;
        if (!bss_is((unsigned char)~v))
            return 5;
    }
    return 0;
}

static int do_iso2(unsigned char parent_v)
{
    static char arg_aa[] = "AA";
    static char arg_55[] = "55";
    char *a_aa[] = { (char *)"/dp", (char *)"iso", arg_aa, 0 };
    char *a_55[] = { (char *)"/dp", (char *)"iso", arg_55, 0 };
    int p1, p2, seen = 0, bad = 0, i;

    if (!bss_clean())
        return 2;
    if (!noinit_is(parent_v))
        return 3;
    p1 = maux_spawn("/dp", a_aa, 0, maux_environ);
    if (p1 < 0)
        return 6;
    p2 = maux_spawn("/dp", a_55, 0, maux_environ);
    if (p2 < 0)
        return 6;
    for (i = 0; i < 2; i++) {
        unsigned char st = 0;
        int p = maux_wait(&st);

        if (p < 0 || st != 0)
            bad = 1;
        else if (p == p1 || p == p2)
            seen++;
        else
            bad = 1;
    }
    if (bad || seen != 2)
        return 7;
    if (!bss_clean() || !noinit_is(parent_v))
        return 8;
    SAY(1, "DIRTYPROC ISO2 PASS\n");
    return 0;
}

int main(int argc, char **argv)
{
    unsigned char v, oldv;

    if (argc == 3 && streq(argv[1], "expect") && parse_byte(argv[2], &v)) {
        if (!bss_clean()) {
            SAY(2, "DIRTYPROC FAIL bss\n");
            return 2;
        }
        if (!noinit_is(v)) {
            SAY(2, "DIRTYPROC FAIL noinit\n");
            return 3;
        }
        SAY(1, "DIRTYPROC OK\n");
        return 0;
    }
    if (argc == 4 && streq(argv[1], "fill") &&
        parse_byte(argv[2], &oldv) && parse_byte(argv[3], &v)) {
        if (!bss_clean()) {
            SAY(2, "DIRTYPROC FAIL bss\n");
            return 2;
        }
        if (!noinit_is(oldv)) {
            SAY(2, "DIRTYPROC FAIL noinit\n");
            return 3;
        }
        fill_noinit(v);
        fill_bss(0xA5);
        SAY(1, "DIRTYPROC FILL\n");
        return 0;
    }
    if (argc == 3 && streq(argv[1], "iso") && parse_byte(argv[2], &v))
        return do_iso(v);
    if (argc == 3 && streq(argv[1], "iso2") && parse_byte(argv[2], &v))
        return do_iso2(v);
    SAY(2, "DIRTYPROC usage\n");
    return 9;
}

/* A2-2120 red negative control for the dirty-memory target harness.
 *
 * bug_counter is in NOLOAD .noinit and is deliberately read before it is
 * written: a program that wrongly assumes .noinit is zeroed passes under
 * the clean 0x00 fill and fails loudly under non-zero poison fills.
 *
 * bss_probe is ordinary zero-initialised .bss.  Its tail lies beyond the
 * 256 bytes maux zeroes after a loaded image (BC_ZPAGE), so only crt0's
 * __do_zero_bss can clear it.  Under poison fills it must still read 0;
 * otherwise this fixture reports a .bss failure (exit 2) instead of a
 * .noinit failure (exit 1).
 */
#include <unistd.h>

static volatile unsigned char bss_probe[512];
static volatile unsigned int bug_counter __attribute__((section(".noinit")));

static void say(int fd, const char *s, unsigned n)
{
    (void)write(fd, s, n);
}

#define SAY(fd, lit) say((fd), (lit), (unsigned)(sizeof(lit) - 1))

static void hex16(int fd, unsigned int v)
{
    static const char hx[] = "0123456789ABCDEF";
    char b[7] = "0x0000\n";

    b[2] = hx[(v >> 12) & 15];
    b[3] = hx[(v >> 8) & 15];
    b[4] = hx[(v >> 4) & 15];
    b[5] = hx[v & 15];
    say(fd, b, sizeof(b));
}

int main(void)
{
    if (bss_probe[0] != 0 || bss_probe[256] != 0 || bss_probe[511] != 0) {
        SAY(2, "NOINIT-NEG FAIL: .bss not cleared\n");
        return 2;
    }
    if (bug_counter != 0) {
        SAY(2, "NOINIT-NEG FAIL: .noinit dirty ");
        hex16(2, bug_counter);
        return 1;
    }
    SAY(1, "NOINIT-NEG PASS\n");
    return 0;
}

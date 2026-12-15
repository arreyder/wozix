/* Host test for the A2-1103 SYS_KSTAT op-2 wrapper and mask helpers
 * (sdk/maux/common/kstat.c with <kstat.h>), and for the bit-order
 * contract the kernel's KSEG scan and the SDK share.
 *
 *   cc -std=c99 -Wall -Wextra -O0 -I sdk/maux/include -I sdk/maux/common \
 *     -o /tmp/kstat_host sdk/maux/common/kstat_host_test.c \
 *     sdk/maux/common/kstat.c && /tmp/kstat_host
 *
 * The a2emu65 gate (scripts/check-direct-kstat-mask.py) proves the real
 * kernel bytes; this test proves the wrapper's parm encoding, the live()
 * macro's bit layout, and that the kernel's shift loop, transcribed
 * here, produces the documented mask order. No MAME, no emulator.
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <maux.h>              /* __fastcall__ on/off CC65 */
#include <kstat.h>

unsigned char __oserror;   /* internal.h's non-CC65 OSERROR */
int _errno;                /* the SDK errno.h maps errno to _errno off-CC65 */

/* --- mock kernel entry point ---------------------------------------- */
static unsigned char g_parm[4];
static unsigned char g_reply[8];
static int g_fail;
static unsigned g_calls;
static void *g_dst;     /* the host object behind the 16-bit parm pointer */

unsigned char __fastcall__ maux_syscall(unsigned char call, void *parm);
unsigned __fastcall__ maux_syscall_a(unsigned char call, void *parm);

unsigned char __fastcall__ maux_syscall(unsigned char call, void *parm)
{
    g_calls++;
    if (call != 29) {
        g_fail = 0x01;
        return 0x01;                     /* not SYS_KSTAT */
    }
    memcpy(g_parm, parm, 4);
    if (g_fail)
        return (unsigned char)g_fail;
    if (g_dst)
        memcpy(g_dst, g_reply, sizeof g_reply);
    return 0;
}

unsigned __fastcall__ maux_syscall_a(unsigned char call, void *parm)
{
    (void)call;
    (void)parm;
    return 0;
}

int maux_fail(unsigned char code)
{
    errno = (int)code;
    return -1;
}

/* --- checks ---------------------------------------------------------- */
static int checks, failures;

static void check(int cond, const char *what)
{
    ++checks;
    if (cond) {
        printf("ok: %s\n", what);
    } else {
        printf("FAIL: %s\n", what);
        ++failures;
    }
}

/* kstmask.s's loop, transcribed: six groups of eight slots, shifting
 * right so the first slot of a group lands on bit 0. */
static void kernel_scan(const unsigned char *state, unsigned char bits[6],
                        unsigned char *count)
{
    int g, j;

    memset(bits, 0, 6);
    *count = 0;
    for (g = 0; g < 6; g++) {
        unsigned char acc = 0;
        for (j = 0; j < 8; j++) {
            if (state[8 * g + j] != MAUX_PCB_UNUSED) {
                acc = (unsigned char)((acc >> 1) | 0x80u);
                (*count)++;
            } else {
                acc = (unsigned char)(acc >> 1);
            }
        }
        bits[g] = acc;
    }
}

static unsigned long rng_state = 0x12345678UL;

static unsigned lcg(void)
{
    rng_state = rng_state * 1103515245UL + 12345UL;
    return (unsigned)(rng_state >> 16);
}

int main(void)
{
    struct maux_kstat_mask m;
    unsigned char state[MAUX_PCB_MAX];
    int i, t;

    memset(g_reply, 0, sizeof g_reply);
    g_reply[0] = 0x55;
    g_reply[5] = 0x80;
    g_reply[6] = 24;
    g_reply[7] = 0;

    /* 1: the wrapper sends op 2 and copies all eight bytes */
    memset(&m, 0xAA, sizeof m);
    g_calls = 0;
    g_dst = &m;
    check(maux_kstat_mask(&m) == 0, "maux_kstat_mask returns 0");
    check(g_calls == 1, "one syscall");
    check(g_parm[0] == 2, "op byte is KSTAT_MASK");
    check(g_parm[1] == 0, "slot byte is 0");
    check((unsigned long)(g_parm[2] | (g_parm[3] << 8)) ==
          ((unsigned long)(void *)&m & 0xFFFFul),
          "parm pointer is the out buffer");
    check(memcmp(&m, g_reply, 8) == 0, "8 bytes copied");

    /* 2: the live() macro reads the documented bit order */
    memset(&m, 0, sizeof m);
    m.bits[0] = 0x81;                  /* slots 0 and 7 */
    m.bits[5] = 0x80;                  /* slot 47 */
    check(maux_kstat_live(&m, 0) == 1, "slot 0 live");
    check(maux_kstat_live(&m, 7) == 1, "slot 7 live");
    check(maux_kstat_live(&m, 47) == 1, "slot 47 live");
    check(maux_kstat_live(&m, 1) == 0, "slot 1 not live");
    check(maux_kstat_live(&m, 46) == 0, "slot 46 not live");
    check(maux_kstat_live(&m, 48) == 0, "slot 48 out of range");
    check(maux_kstat_live(&m, 255) == 0, "slot 255 out of range");

    /* 3: an error from the kernel comes back as -1 with errno set */
    g_fail = 0x06;                     /* ENOSYS */
    errno = 0;
    check(maux_kstat_mask(&m) == -1, "error -> -1");
    check(errno == 0x06, "errno set");
    g_fail = 0;

    /* 4: op 1 keeps its encoding (byte-for-byte backward compatible) */
    {
        struct maux_kstat_proc p;
        g_calls = 0;
        (void)maux_kstat_proc(7, &p);
        check(g_parm[0] == 1 && g_parm[1] == 7, "op 1 keeps op/slot");
    }

    /* 5: the kernel's shift loop agrees with the SDK layout over random
     * tables -- bit (slot & 7) of byte (slot >> 3), count popcount. */
    {
        int bad = 0;
        for (t = 0; t < 200; t++) {
            unsigned char bits[6], count;
            int live = 0;
            for (i = 0; i < MAUX_PCB_MAX; i++) {
                state[i] = (unsigned char)((lcg() % 7) == 0
                                               ? MAUX_PCB_UNUSED
                                               : 1 + (lcg() % 5));
                if (state[i] != MAUX_PCB_UNUSED)
                    live++;
            }
            kernel_scan(state, bits, &count);
            memset(&m, 0, sizeof m);
            memcpy(m.bits, bits, 6);
            m.count = count;
            if (count != live)
                bad++;
            for (i = 0; i < MAUX_PCB_MAX; i++)
                if (maux_kstat_live(&m, (unsigned char)i) !=
                    (state[i] != MAUX_PCB_UNUSED))
                    bad++;
        }
        check(bad == 0, "200 random tables match the shift loop + live()");
    }

    printf("kstat_host_test: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}

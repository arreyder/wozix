/* apple2-lab benchmark/correctness driver.
 *
 * Output (one line per measurement, parsed by tests/ and cmd/a2bench):
 *   A2LAB <toolchain> <cycle-source>
 *   <kernel> <impl> <cksum:hex4> <cycles|-> <hw-stack> <sw-stack>
 *   END <fails>
 */
#include <stdint.h>
#include "kernels.h"
#include "platform.h"

#if defined(__CC65__)
#define TOOLCHAIN "cc65"
#define TOOLCHAIN_ID 2
#elif defined(__mos__)
#define TOOLCHAIN "llvm-mos"
#define TOOLCHAIN_ID 3
#else
#define TOOLCHAIN "host"
#define TOOLCHAIN_ID 0
#endif

typedef uint16_t (*kfn)(void);
struct kern {
    const char *name;
    uint8_t id;
    uint8_t impl; /* 0 = C, 1 = asm */
    kfn fn;
};

/* "null" measures the probe floor (call overhead, timer reads, stack
 * bytes used by the instrumentation itself); compare kernels against it. */
static uint16_t k_null(void) { return 0; }

static const struct kern kerns[] = {
    {"null", 0, 0, k_null},
    {"arith", 1, 0, k_arith_c},
    {"sieve", 2, 0, k_sieve_c},
    {"str", 3, 0, k_str_c},
    {"copy", 4, 0, k_copy_c},
#ifdef HAVE_ASM_KERNELS
    {"arith", 1, 1, k_arith_asm},
    {"sieve", 2, 1, k_sieve_asm},
    {"str", 3, 1, k_str_asm},
    {"copy", 4, 1, k_copy_asm},
#endif
};
#define NKERNS (sizeof(kerns) / sizeof(kerns[0]))

static void out_s(const char *s)
{
    while (*s)
        plat_putc(*s++);
}

static void out_hex4(uint16_t v)
{
    static const char hx[] = "0123456789ABCDEF";
    plat_putc(hx[(v >> 12) & 15]);
    plat_putc(hx[(v >> 8) & 15]);
    plat_putc(hx[(v >> 4) & 15]);
    plat_putc(hx[v & 15]);
}

static void out_u32(uint32_t v)
{
    char b[11];
    uint8_t i = 10;
    b[10] = 0;
    do {
        b[--i] = (char)('0' + (uint8_t)(v % 10u));
        v /= 10u;
    } while (v);
    out_s(&b[i]);
}

#define PAINT 0x5Au
#define SW_PAINT_LEN 512u
/* hw_sp() is a real (noinline) call, so S inside it is main's S - 2. */
#define HW_SP_ADJ 2u

/* All probe state is static so painting/scanning never touches the C soft
 * stack (cc65 would otherwise push loop temporaries below c_sp). */
static uint16_t pi;
static uint8_t s_main;
static uint8_t *sw_top;

/* Paint $0110..$0100+S (page 1 below main's frame) and the 512 bytes below
 * the soft-stack pointer. A kernel's JSR writes $100+S and $100+S-1, so
 * the minimum reported hardware depth is 2. */
#define PAINT_STACKS()                                              \
    do {                                                            \
        s_main = (uint8_t)(hw_sp() + HW_SP_ADJ);                    \
        sw_top = sw_sp();                                           \
        for (pi = 0x110; pi <= 0x100u + s_main; pi++)               \
            *(volatile uint8_t *)pi = PAINT;                        \
        for (pi = 1; pi <= SW_PAINT_LEN; pi++)                      \
            *(sw_top - pi) = PAINT;                                 \
    } while (0)

static uint8_t hw_used(void)
{
    for (pi = 0x110; pi <= 0x100u + s_main; pi++)
        if (*(volatile uint8_t *)pi != PAINT)
            return (uint8_t)(0x100u + s_main - pi + 1);
    return 0;
}

static uint16_t sw_used(void)
{
    for (pi = SW_PAINT_LEN; pi >= 1; pi--)
        if (*(sw_top - pi) != PAINT)
            return pi;
    return 0;
}

int main(void)
{
    uint8_t k, fails = 0;
    uint32_t base;
    uint16_t c_ck[5] = {0, 0, 0, 0, 0};

    plat_init();
    out_s("A2LAB " TOOLCHAIN " ");
    out_s(cyc_source());
    plat_nl();
    mbox_begin(TOOLCHAIN_ID);

    cyc_start();
    base = cyc_stop(); /* probe overhead */

    for (k = 0; k < NKERNS; k++) {
        const struct kern *kp = &kerns[k];
        uint16_t ck;
        uint32_t cyc;
        uint8_t hs = 0;
        uint16_t ss = 0;

        if (plat_can_paint)
            PAINT_STACKS();
        mbox_mark((uint8_t)(2 * k + 1));
        cyc_start();
        ck = kp->fn();
        cyc = cyc_stop();
        mbox_mark((uint8_t)(2 * k + 2));
        if (cyc < CYC_OVF)
            cyc -= base;
        if (plat_can_paint) {
            hs = hw_used();
            ss = sw_used();
        }

        if (kp->impl == 0)
            c_ck[kp->id] = ck;
        else if (c_ck[kp->id] != ck)
            fails++; /* asm and C disagree */
        if (kp->id == 2 && ck != SIEVE_EXPECT)
            fails++;

        out_s(kp->name);
        out_s(kp->impl ? " asm " : " c ");
        out_hex4(ck);
        plat_putc(' ');
        if (cyc == CYC_NA)
            plat_putc('-');
        else if (cyc == CYC_OVF)
            out_s("ovf");
        else
            out_u32(cyc);
        plat_putc(' ');
        out_u32(hs);
        plat_putc(' ');
        out_u32(ss);
        plat_nl();
        mbox_result(kp->id, kp->impl, ck, cyc, hs, ss);
    }
    out_s("END ");
    out_u32(fails);
    plat_nl();
    mbox_end(fails);
    plat_exit(fails);
    return fails;
}

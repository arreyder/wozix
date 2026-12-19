/* Opt-in runtime memory profiler for LLVM-MOS maux programs.
 * Link ONLY in diagnostic builds with:
 *   -Wl,--wrap=malloc -Wl,--wrap=calloc -Wl,--wrap=realloc -Wl,--wrap=free
 *
 * Does NOT link stdio (uses raw write() + tiny decimal formatter) so it works
 * identically with MAUX_NOSTDIO=1 apps like msh.bin and awk.bin without
 * inflating binary size or pulling stdio-full.
 */
#include <kstat.h>
#include <stddef.h>
#include <stdint.h>
#include <unistd.h>
#include "maux_memprof.h"

extern unsigned char maux_syscall(unsigned char call, void *parm);
static int raw_kstat_sys(struct maux_kstat_sys *out)
{
    unsigned char p[4];
    p[0] = 0;
    p[1] = 0;
    p[2] = (unsigned char)(unsigned)out;
    p[3] = (unsigned)out >> 8;
    return maux_syscall(29, p) == 0 ? 0 : -1;
}

extern char __heap_start[];
extern char __stack[];

extern void *__real_malloc(size_t n);
extern void *__real_calloc(size_t nm, size_t sz);
extern void *__real_realloc(void *p, size_t n);
extern void __real_free(void *p);

#define SW_RESERVE 2048u
#define SW_SENT    0xA5u
#define HW_SENT    0x5Au
#define MAX_SLOTS  64

static struct {
    uintptr_t ptr;
    unsigned  sz;
} slots[MAX_SLOTS];

static struct maux_memprof_stats st;
static uintptr_t max_end;
static unsigned char in_wrap;
static unsigned char initialized;

static unsigned read_sw_sp(void)
{
    /* LLVM-MOS soft stack pointer lives in __rc0/__rc1 ($0000/$0001). */
    volatile unsigned char *zp = (volatile unsigned char *)0x0000;
    return (unsigned)zp[0] | ((unsigned)zp[1] << 8);
}

static unsigned char read_hw_sp(void)
{
    unsigned char sp;
    __asm__ volatile("tsx\n\tstx %0" : "=r"(sp) : : "x");
    return sp;
}

static void paint_stacks(void)
{
    unsigned sw_lo = (unsigned)(uintptr_t)__stack - SW_RESERVE;
    unsigned sw_sp = read_sw_sp();
    unsigned sw_hi = sw_sp > 48u ? sw_sp - 48u : sw_lo;
    volatile unsigned char *p;
    unsigned i;

    if (sw_hi > sw_lo) {
        p = (volatile unsigned char *)(uintptr_t)sw_lo;
        for (i = 0; i < sw_hi - sw_lo; ++i)
            p[i] = SW_SENT;
    }

    /* Paint hardware stack $0100 .. (SP - 24) under SEI so an IRQ cannot
     * push a trapframe over our paint loop. */
    __asm__ volatile("php\n\tsei" ::: "memory");
    {
        unsigned char hw_sp = read_hw_sp();
        unsigned char lim = hw_sp > 24u ? (unsigned char)(hw_sp - 24u) : 0u;
        volatile unsigned char *hw = (volatile unsigned char *)0x0100;
        unsigned char j;
        for (j = 0; j < lim; ++j)
            hw[j] = HW_SENT;
    }
    __asm__ volatile("plp" ::: "memory");
}

static void record_alloc(void *ptr, size_t n)
{
    int i;
    uintptr_t p = (uintptr_t)ptr;
    uintptr_t e = p + (uintptr_t)n;
    if (e > max_end)
        max_end = e;
    st.heap_live += (unsigned)n;
    if (st.heap_live > st.heap_peak_live)
        st.heap_peak_live = st.heap_live;
    if (max_end > st.heap_start) {
        unsigned span = (unsigned)(max_end - st.heap_start);
        if (span > st.heap_peak_span)
            st.heap_peak_span = span;
    }
    for (i = 0; i < MAX_SLOTS; ++i) {
        if (!slots[i].ptr) {
            slots[i].ptr = p;
            slots[i].sz = (unsigned)n;
            return;
        }
    }
    ++st.slot_overflows;
}

static void record_free(void *ptr)
{
    int i;
    uintptr_t p = (uintptr_t)ptr;
    for (i = 0; i < MAX_SLOTS; ++i) {
        if (slots[i].ptr == p) {
            if (st.heap_live >= slots[i].sz)
                st.heap_live -= slots[i].sz;
            else
                st.heap_live = 0;
            slots[i].ptr = 0;
            slots[i].sz = 0;
            return;
        }
    }
}

void *__wrap_malloc(size_t n)
{
    void *r;
    if (in_wrap)
        return __real_malloc(n);
    in_wrap = 1;
    ++st.alloc_calls;
    r = __real_malloc(n);
    if (r)
        record_alloc(r, n);
    else if (n)
        ++st.alloc_fails;
    in_wrap = 0;
    return r;
}

#ifndef MEMPROF_MALLOC_ONLY
void *__wrap_calloc(size_t nm, size_t sz)
{
    void *r;
    if (in_wrap)
        return __real_calloc(nm, sz);
    in_wrap = 1;
    ++st.alloc_calls;
    r = __real_calloc(nm, sz);
    if (r)
        record_alloc(r, nm * sz);
    else if (nm && sz)
        ++st.alloc_fails;
    in_wrap = 0;
    return r;
}

void *__wrap_realloc(void *ptr, size_t n)
{
    void *r;
    if (in_wrap)
        return __real_realloc(ptr, n);
    in_wrap = 1;
    ++st.alloc_calls;
    if (ptr && n == 0) {
        record_free(ptr);
        __real_free(ptr);
        in_wrap = 0;
        return 0;
    }
    r = __real_realloc(ptr, n);
    if (r) {
        if (ptr)
            record_free(ptr);
        record_alloc(r, n);
    } else if (n) {
        ++st.alloc_fails;
    }
    in_wrap = 0;
    return r;
}
#endif

void __wrap_free(void *ptr)
{
    if (!ptr)
        return;
    if (in_wrap) {
        __real_free(ptr);
        return;
    }
    in_wrap = 1;
    ++st.free_calls;
    record_free(ptr);
    __real_free(ptr);
    in_wrap = 0;
}

void maux_memprof_snapshot(struct maux_memprof_stats *out)
{
    unsigned sw_top = (unsigned)(uintptr_t)__stack;
    unsigned sw_lo = sw_top - SW_RESERVE;
    const volatile unsigned char *p = (const volatile unsigned char *)(uintptr_t)sw_lo;
    unsigned i;
    const volatile unsigned char *hw = (const volatile unsigned char *)0x0100;
    unsigned j;

    for (i = 0; i < SW_RESERVE; ++i)
        if (p[i] != SW_SENT)
            break;
    st.sw_stack_hwm = SW_RESERVE - i;

    for (j = 0; j < 256u; ++j)
        if (hw[j] != HW_SENT)
            break;
    st.hw_stack_hwm = 256u - j;

    if (out)
        *out = st;
}

static void wr_str(int fd, const char *s)
{
    unsigned n = 0;
    while (s[n])
        ++n;
    (void)write(fd, s, n);
}

static void wr_uint(int fd, unsigned v)
{
    static const unsigned p10[4] = { 10000u, 1000u, 100u, 10u };
    char buf[6];
    unsigned char i, n = 0, started = 0;
    for (i = 0; i < 4; ++i) {
        unsigned d = p10[i];
        char c = '0';
        while (v >= d) {
            v -= d;
            ++c;
        }
        if (c != '0' || started) {
            buf[n++] = c;
            started = 1;
        }
    }
    buf[n++] = (char)('0' + v);
    (void)write(fd, buf, n);
}

void maux_memprof_report(int fd)
{
    static const char *const keys[12] = {
        "MEMPROF sw=", "/", " hw=", " hpeak=", " hspan=", " hmax=",
        " a=", "/", " fail=", " bf=", "/", " pf="
    };
    unsigned vals[12];
    struct maux_memprof_stats s;
    struct maux_kstat_sys ks;
    unsigned char i, n = 9;
    maux_memprof_snapshot(&s);
    vals[0] = s.sw_stack_hwm;
    vals[1] = s.sw_stack_reserve;
    vals[2] = s.hw_stack_hwm;
    vals[3] = s.heap_peak_live;
    vals[4] = s.heap_peak_span;
    vals[5] = s.heap_usable;
    vals[6] = s.alloc_calls;
    vals[7] = s.free_calls;
    vals[8] = s.alloc_fails;
    if (raw_kstat_sys(&ks) == 0) {
        vals[9] = ks.banks_free;
        vals[10] = ks.banks_total;
        vals[11] = ks.pool_free;
        n = 12;
    }
    for (i = 0; i < n; ++i) {
        wr_str(fd, keys[i]);
        wr_uint(fd, vals[i]);
    }
    (void)write(fd, "\n", 1);
}

__attribute__((constructor(101)))
static void memprof_init(void)
{
    if (initialized)
        return;
    initialized = 1;
    st.sw_stack_reserve = SW_RESERVE;
    st.heap_start = (unsigned)(uintptr_t)__heap_start;
    st.heap_usable = (unsigned)(uintptr_t)__stack - SW_RESERVE - st.heap_start;
    max_end = st.heap_start;
    paint_stacks();
}

void memprof_fini(void)
{
    maux_memprof_report(2);
}

/* Run BEFORE libc's _stdio_closeall (which closes fd 2 in .fini) and before
 * __do_fini_array so MEMPROF prints cleanly on both stdio and NOSTDIO apps. */
__asm__(".section .fini.010,\"ax\",@progbits\n\tjsr memprof_fini\n");

/* b59stub_sim_test.c -- A2-579 mos-sim unit harness for the Bank-59 stubs.
 *
 * Links the REAL os/maux/vfs/b59stub.s (assembled with
 * -Wa,--defsym,P1_MAINCALL=0x0300 and -Wa,--defsym,SP_BOUNCE=0x0A00) against
 * the fakes in os/maux/vfs/sim/b59stub_sim_fake.s, and drives it directly
 * through the llvm-mos C ABI. The fakes record every page-1 call and stand in
 * for COPYIN_ENTRY/COPYOUT_ENTRY (flat copy) and up_sp_read/up_sp_write (they
 * read the block from $08-$0A exactly as vfsp1_asm.s's up_args does).
 *
 * Covers the A2-578 F1 finding (b59_read_blk512 must hand SmartPort the exact
 * 24-bit block) plus the guards, the <=32 B chunking with the closing
 * zero-length gap, and the K_CPY_* / rc20-rc31 clobber contract.
 *
 * mos-sim only: stdout is memory-mapped at $FFF9. Zero MAME/Docker.
 */
#include <stdint.h>

/* The real stubs (os/maux/vfs/b59stub.s). */
extern int b59_copy_in(void *ctx, void *dst, uint16_t guest_src, uint16_t len);
extern int b59_copy_out(void *ctx, uint16_t guest_dst, const void *src, uint16_t len);
extern int b59_read_blk512(void *ctx, uint32_t blk, uint8_t *buf);
extern int b59_write_blk512(void *ctx, uint32_t blk, const uint8_t *buf);

/* The sim fakes (os/maux/vfs/sim/b59stub_sim_fake.s). */
extern uint8_t b59_sim_log_n;
extern uint8_t b59_sim_fault;
extern uint8_t b59_sim_ret;
extern uint8_t b59_sim_dbg;
extern uint8_t b59_sim_obs[2];
extern uint8_t b59_sim_arg[];
extern uint8_t b59_sim_probe(uint8_t sel);
extern uint8_t b59_sim_l_vec[];
extern uint8_t b59_sim_l_proc_lo[];
extern uint8_t b59_sim_l_proc_hi[];
extern uint8_t b59_sim_l_main_lo[];
extern uint8_t b59_sim_l_main_hi[];
extern uint8_t b59_sim_l_len[];
extern uint8_t b59_sim_l_blk_lo[];
extern uint8_t b59_sim_l_blk_mid[];
extern uint8_t b59_sim_l_blk_hi[];
extern uint8_t b59_sim_l_err[];

#define V_COPYIN   0
#define V_COPYOUT  2
#define V_SPREAD   4
#define V_SPWRITE  6

#define BUFSZ 1200

static uint8_t src[BUFSZ];
static uint8_t dst[BUFSZ];
static uint8_t blk_buf[512];

static int g_checks;
static int g_fails;

/* --- recorded-call accessors ----------------------------------------- */
static uint8_t vec_at(uint8_t i) { return b59_sim_l_vec[i]; }
static uint16_t proc_at(uint8_t i)
{
    return (uint16_t)((uint16_t)b59_sim_l_proc_lo[i] | ((uint16_t)b59_sim_l_proc_hi[i] << 8));
}
static uint16_t main_at(uint8_t i)
{
    return (uint16_t)((uint16_t)b59_sim_l_main_lo[i] | ((uint16_t)b59_sim_l_main_hi[i] << 8));
}
static uint8_t len_at(uint8_t i) { return b59_sim_l_len[i]; }
static uint32_t blk_at(uint8_t i)
{
    return (uint32_t)b59_sim_l_blk_lo[i] | ((uint32_t)b59_sim_l_blk_mid[i] << 8) |
           ((uint32_t)b59_sim_l_blk_hi[i] << 16);
}
static void log_reset(void) { b59_sim_log_n = 0; b59_sim_fault = 0; }
static int find_vec(uint8_t v)
{
    uint8_t i;
    for (i = 0; i < b59_sim_log_n; i++)
        if (vec_at(i) == v)
            return (int)i;
    return -1;
}

/* --- output ---------------------------------------------------------- */
#define SIM_OUT (*(volatile uint8_t *)0xFFF9)
static void outc(int c) { SIM_OUT = (uint8_t)c; }
static void emit(const char *s) { while (*s) outc(*s++); }
static void emit_hex8(uint8_t v)
{
    static const char h[] = "0123456789ABCDEF";
    outc(h[(v >> 4) & 0xF]);
    outc(h[v & 0xF]);
}
static void emit_u16(uint16_t v) { emit_hex8((uint8_t)(v >> 8)); emit_hex8((uint8_t)v); }
static void emit_u32(uint32_t v)
{
    emit_hex8((uint8_t)(v >> 16));
    emit_hex8((uint8_t)(v >> 8));
    emit_hex8((uint8_t)v);
}

static void ok(int cond, const char *what)
{
    ++g_checks;
    if (!cond)
        ++g_fails;
    emit(cond ? "ok   " : "FAIL ");
    emit(what);
    outc('\n');
}

/* --- 1. block propagation (A2-578 F1) -------------------------------- */
static void blk_line(const char *what, uint32_t blk, uint32_t got)
{
    uint32_t want = blk & 0x00FFFFFFUL;
    int good = (got == want);
    ++g_checks;
    if (!good)
        ++g_fails;
    emit(good ? "ok   " : "FAIL ");
    emit(what);
    emit(" blk=$");
    emit_u32(blk);
    emit(" -> $");
    emit_u32(got);
    emit(" want $");
    emit_u32(want);
    outc('\n');
}

static void test_blocks(void)
{
    static const uint32_t blocks[4] = { 0x000123UL, 0x00FFFFUL, 0x010000UL, 0x123456UL };
    uint8_t k;
    for (k = 0; k < 4; k++) {
        uint32_t b = blocks[k];
        int rc, i;
        log_reset();
        rc = b59_read_blk512((void *)0, b, blk_buf);
        i = find_vec(V_SPREAD);
        if (i < 0 || rc != 0) {
            ++g_checks;
            ++g_fails;
            emit("FAIL read  blk=$");
            emit_u32(b);
            emit(": no SPREAD upcall (rc=");
            emit_hex8((uint8_t)rc);
            emit(")\n");
        } else {
            blk_line("read ", b, blk_at((uint8_t)i));
        }
        log_reset();
        rc = b59_write_blk512((void *)0, b, blk_buf);
        i = find_vec(V_SPWRITE);
        if (i < 0 || rc != 0) {
            ++g_checks;
            ++g_fails;
            emit("FAIL write blk=$");
            emit_u32(b);
            emit(": no SPWRITE upcall (rc=");
            emit_hex8((uint8_t)rc);
            emit(")\n");
        } else {
            blk_line("write", b, blk_at((uint8_t)i));
        }
    }
}

/* --- 2. guards rejected before any upcall ---------------------------- */
static void test_guards(void)
{
    int rc;
    log_reset();
    rc = b59_read_blk512((void *)0, 0x1000000UL, blk_buf);
    ok(rc != 0 && b59_sim_log_n == 0, "guard read  blk >= 2^24 rejected before any upcall");
    log_reset();
    rc = b59_read_blk512((void *)0, 0x123UL, (uint8_t *)0x0100);
    ok(rc != 0 && b59_sim_log_n == 0, "guard read  buf < $0200 rejected before any upcall");
    log_reset();
    rc = b59_read_blk512((void *)0, 0x123UL, (uint8_t *)0xC000);
    ok(rc != 0 && b59_sim_log_n == 0, "guard read  buf >= $C000 rejected before any upcall");
    log_reset();
    rc = b59_read_blk512((void *)0, 0x123UL, (uint8_t *)0xBF00);
    ok(rc != 0 && b59_sim_log_n == 0, "guard read  buf $BF00 + 512 overrun rejected");
    log_reset();
    rc = b59_read_blk512((void *)0, 0x123UL, (uint8_t *)0xBE00);
    ok(rc == 0 && b59_sim_log_n > 0, "guard read  buf $BE00 (ends exactly $C000) accepted");
    log_reset();
    rc = b59_write_blk512((void *)0, 0x1000000UL, blk_buf);
    ok(rc != 0 && b59_sim_log_n == 0, "guard write blk >= 2^24 rejected before any upcall");
    log_reset();
    rc = b59_write_blk512((void *)0, 0x123UL, (uint8_t *)0xBF00);
    ok(rc != 0 && b59_sim_log_n == 0, "guard write buf $BF00 + 512 overrun rejected");
    log_reset();
    rc = b59_copy_in((void *)0, dst, (uint16_t)0x0100, 16);
    ok(rc != 0 && b59_sim_log_n == 0, "guard copy_in guest < $0200 rejected");
    log_reset();
    rc = b59_copy_in((void *)0, dst, (uint16_t)0xBFF8, 16);
    ok(rc != 0 && b59_sim_log_n == 0, "guard copy_in guest end > $C000 rejected");
    log_reset();
    rc = b59_copy_in((void *)0, (void *)0x0100, (uint16_t)src, 16);
    ok(rc != 0 && b59_sim_log_n == 0, "guard copy_in dst < $0200 rejected");
    log_reset();
    rc = b59_copy_in((void *)0, dst, (uint16_t)0xBF00, (uint16_t)0xFFFF);
    ok(rc != 0 && b59_sim_log_n == 0, "guard copy_in 16-bit pointer wrap rejected");
}

/* --- 3. <=32 B chunking + closing gap -------------------------------- */
static void copy_line(const char *what, uint16_t len, uint16_t chunks, uint16_t want, int good)
{
    ++g_checks;
    if (!good)
        ++g_fails;
    emit(good ? "ok   " : "FAIL ");
    emit(what);
    emit(" len=");
    emit_u16(len);
    emit(" chunks=");
    emit_u16(chunks);
    emit(" want=");
    emit_u16(want);
    outc('\n');
}

static void check_split(const char *what, uint16_t len, int out)
{
    uint16_t i, want_chunks, chunks = 0;
    int good = 1, rc;

    for (i = 0; i < len; i++)
        src[i] = (uint8_t)(i * 7 + 1);
    for (i = 0; i < len; i++)
        dst[i] = 0xEE;

    log_reset();
    if (out)
        rc = b59_copy_out((void *)0, (uint16_t)dst, src, len);
    else
        rc = b59_copy_in((void *)0, dst, (uint16_t)src, len);
    if (rc != 0)
        good = 0;

    want_chunks = (uint16_t)((len + 31) / 32);
    /* len 0 short-circuits: no page-1 call at all. Otherwise one chunk entry
       per 32 B plus the closing zero-length gap. */
    if (len == 0) {
        if (b59_sim_log_n != 0)
            good = 0;
    } else {
        if (b59_sim_log_n != (uint8_t)(want_chunks + 1))
            good = 0;
        for (i = 0; i < want_chunks && i < b59_sim_log_n; i++) {
            uint16_t rem = (uint16_t)(len - i * 32);
            uint8_t want_len = (uint8_t)(rem >= 32 ? 32 : rem);
            uint16_t wm = (uint16_t)((uint16_t)(out ? dst : src) + i * 32);
            uint16_t wp = (uint16_t)((uint16_t)(out ? src : dst) + i * 32);
            ++chunks;
            if (vec_at((uint8_t)i) != (out ? V_COPYIN : V_COPYOUT))
                good = 0;
            if (len_at((uint8_t)i) != want_len)
                good = 0;
            if (main_at((uint8_t)i) != wm)
                good = 0;
            if (proc_at((uint8_t)i) != wp)
                good = 0;
        }
        if (vec_at((uint8_t)want_chunks) != V_COPYIN || len_at((uint8_t)want_chunks) != 0)
            good = 0; /* closing zero-length gap */
    }
    /* byte-exactness */
    if (len != 0) {
        for (i = 0; i < len; i++)
            if (dst[i] != src[i])
                good = 0;
    }
    copy_line(what, len, chunks, want_chunks, good);
}

static void test_chunking(void)
{
    static const uint16_t lens[6] = { 0, 1, 31, 32, 33, 513 };
    uint8_t k;
    for (k = 0; k < 6; k++)
        check_split("copy_in ", lens[k], 0);
    check_split("copy_in ", 1024, 0);
    for (k = 0; k < 6; k++)
        check_split("copy_out", lens[k], 1);
    check_split("copy_out", 1024, 1);
}

/* --- 4. K_CPY_* and rc20-rc31 preservation ---------------------------- */
static void set_arg16(uint8_t off, uint16_t v)
{
    b59_sim_arg[off] = (uint8_t)v;
    b59_sim_arg[off + 1] = (uint8_t)(v >> 8);
}

static void probe_line(const char *what, uint8_t r)
{
    ++g_checks;
    if (r != 0)
        ++g_fails;
    emit(r == 0 ? "ok   " : "FAIL ");
    emit("preserve ");
    emit(what);
    if (r != 0) {
        emit(" rc=");
        emit_hex8(r);
        emit(" (1=rc20-rc31 changed, 2=K_CPY_* changed) at=");
        emit_hex8(b59_sim_dbg);
        emit(" got=$"); emit_hex8(b59_sim_obs[0]);
        emit(" want=$"); emit_hex8(b59_sim_obs[1]);
    }
    outc('\n');
}

static void test_preserve(void)
{
    uint8_t r;
    uint32_t blk = 0x123456UL;

    /* copy_in(ctx=0, dst, src, 48) */
    set_arg16(0, 0);
    set_arg16(2, (uint16_t)dst);
    set_arg16(4, 48);
    b59_sim_arg[6] = (uint8_t)(uint16_t)src;
    b59_sim_arg[7] = (uint8_t)((uint16_t)src >> 8);
    log_reset();
    r = b59_sim_probe(0);
    probe_line("copy_in ", r);

    /* copy_out(ctx=0, dst, src, 48) */
    set_arg16(0, 0);
    set_arg16(2, (uint16_t)src);
    set_arg16(4, 48);
    b59_sim_arg[6] = (uint8_t)(uint16_t)dst;
    b59_sim_arg[7] = (uint8_t)((uint16_t)dst >> 8);
    log_reset();
    r = b59_sim_probe(1);
    probe_line("copy_out", r);

    /* read_blk512(ctx=0, $123456, blk_buf) */
    set_arg16(0, 0);
    set_arg16(2, (uint16_t)(blk >> 16));
    set_arg16(4, (uint16_t)blk_buf);
    b59_sim_arg[6] = (uint8_t)blk;
    b59_sim_arg[7] = (uint8_t)(blk >> 8);
    log_reset();
    r = b59_sim_probe(2);
    probe_line("read    ", r);
    ok(b59_sim_ret == 0, "preserve read return 0");

    /* write_blk512(ctx=0, $123456, blk_buf) */
    set_arg16(0, 0);
    set_arg16(2, (uint16_t)(blk >> 16));
    set_arg16(4, (uint16_t)blk_buf);
    b59_sim_arg[6] = (uint8_t)blk;
    b59_sim_arg[7] = (uint8_t)(blk >> 8);
    log_reset();
    r = b59_sim_probe(3);
    probe_line("write   ", r);
    ok(b59_sim_ret == 0, "preserve write return 0");
}

/* --- 5. fault propagation -------------------------------------------- */
static void test_fault(void)
{
    int rc;
    log_reset();
    b59_sim_fault = 1;
    rc = b59_copy_in((void *)0, dst, (uint16_t)src, 48);
    ok(rc == 1, "fault copy_in reports 1 when the window sets K_CPY_ERR");
    ok(find_vec(V_COPYOUT) >= 0, "fault copy_in still issued a window");
    ok(b59_sim_log_n >= 2 && vec_at((uint8_t)(b59_sim_log_n - 1)) == V_COPYIN &&
           len_at((uint8_t)(b59_sim_log_n - 1)) == 0,
       "fault copy_in still issues the closing gap");
    log_reset();
    b59_sim_fault = 1;
    rc = b59_read_blk512((void *)0, 0x123UL, blk_buf);
    ok(rc == 1, "fault read_blk512 reports 1 on a driver error");
    b59_sim_fault = 0;
}

int main(void)
{
    emit("b59stub sim (mos-sim, 65C02)\n");
    test_blocks();
    test_guards();
    test_chunking();
    test_preserve();
    test_fault();
    emit("checks=");
    emit_u16((uint16_t)g_checks);
    emit(" fails=");
    emit_u16((uint16_t)g_fails);
    outc('\n');
    emit(g_fails ? "sim: FAIL\n" : "sim: PASS\n");
    return g_fails != 0;
}

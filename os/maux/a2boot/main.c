/* main.c -- a2boot stage 2 (A2-878): look at the machine, offer a kernel,
 * load it from the Minix volume and hand over. The kernel overwrites nothing
 * here until it is running. */
#include "core.h"

#define IO(a)       (*(volatile u8 *)(a))
#define KBD         IO(0xC000)
#define KBDSTRB     IO(0xC010)
#define RDVBL       IO(0xC019)
#define COL80OFF    IO(0xC00C)
#define COL80ON     IO(0xC00D)
#define STORE80OFF  IO(0xC000)
#define ALTCHARON   IO(0xC00F)
#define TEXTON      IO(0xC051)
#define PAGE1ON     IO(0xC054)
#define RWBANK      IO(0xC073)

#define BI          ((u8 *)BI_ADDR)
#define DATA_BUF    ((u8 *)0x0800)      /* stage 1 is finished with these */
#define META_BUF    ((u8 *)0x0A00)

/* arguments of the routines in stage2.S */
__attribute__((used)) u16 g_addr, g_src, g_len, sp_lba, sp_buf, sp_vec;
__attribute__((used)) u8 g_val, sp_unit, sp_err;

void sp_call(void);
void aux_put(void);
void aux_get(void);
void aux_copy(void);
void test_page(void);
void page1_install(void);
__attribute__((noreturn)) void jump_kernel(void);
__attribute__((noreturn)) void disk2_boot(void);

u8 a2b_read(u16 sector, u8 *buf)
{
    sp_lba = sector;
    sp_buf = (u16)buf;
    sp_call();
    return sp_err;
}

void a2b_copy(u8 bank, u16 dst, const u8 *src, u16 len)
{
    g_val = bank;
    g_addr = dst;
    g_src = (u16)src;
    g_len = len;
    aux_copy();
}

/* ---- the screen --------------------------------------------------------- */

static u8 cols, cx, cy;

static u16 row_base(u8 row)
{
    u16 base = 0x0400 + ((u16)(row & 7) << 7);

    for (row >>= 3; row; row--)
        base += 40;
    return base;
}

static void put_cell(u8 x, u8 y, u8 ch)
{
    u16 at = row_base(y);

    if (cols == 80) {
        at += x >> 1;
        if (!(x & 1)) {                 /* even columns are in aux */
            g_addr = at;
            g_val = ch;
            aux_put();
            return;
        }
    } else {
        at += x;
    }
    *(u8 *)at = ch;
}

static void at(u8 x, u8 y)
{
    cx = x;
    cy = y;
}

static void putch(char c)
{
    if (c == '\n') {
        cx = 0;
        cy++;
        return;
    }
    if (cy < 24)
        put_cell(cx, cy, (u8)((u8)c | 0x80));
    if (++cx >= cols) {
        cx = 0;
        cy++;
    }
}

static void print(const char *s)
{
    while (*s)
        putch(*s++);
}

static void print_num(u16 v)
{
    static const u16 tens[4] = { 10000, 1000, 100, 10 };
    u8 i, shown = 0;

    for (i = 0; i < 4; i++) {
        char d = '0';

        while (v >= tens[i]) {
            v -= tens[i];
            d++;
        }
        if (d != '0' || shown) {
            putch(d);
            shown = 1;
        }
    }
    putch((char)('0' + (u8)v));
}

static void clear_line(u8 y)
{
    u8 x;

    for (x = 0; x < cols; x++)
        put_cell(x, y, 0xA0);
    at(0, y);
}

static void clear(void)
{
    u8 y;

    for (y = 0; y < 24; y++)
        clear_line(y);          /* visible cells only: the screen holes */
    at(0, 0);                   /* belong to the cards' firmware */
}

static void set_cols(u8 n)
{
    cols = n;
    TEXTON = 0;
    PAGE1ON = 0;
    STORE80OFF = 0;
    if (n == 80) {
        COL80ON = 0;
        ALTCHARON = 0;
    } else {
        COL80OFF = 0;
    }
    clear();
}

/* ---- the machine -------------------------------------------------------- */

static u8 is_65c02(void)
{
    u8 r;

    /* $1A is INC A on a 65C02 and a NOP on a 6502 */
    __asm__ volatile("lda #0\n\t.byte $1a" : "=a"(r));
    return r;
}

static void set_aux(u16 addr, u8 v)
{
    g_addr = addr;
    g_val = v;
    aux_put();
}

static u8 get_aux(u16 addr)
{
    g_addr = addr;
    aux_get();
    return g_val;
}

#define PROBE_AT 0x2000

static u8 has_aux(void)
{
    volatile u8 *m = (volatile u8 *)PROBE_AT;
    u8 old_main = *m, old_aux, ok;

    RWBANK = 0;
    old_aux = get_aux(PROBE_AT);
    *m = 0x5A;
    set_aux(PROBE_AT, 0xA5);
    ok = *m == 0x5A && get_aux(PROBE_AT) == 0xA5;
    set_aux(PROBE_AT, old_aux);
    *m = old_main;
    return ok;
}

/* RamWorks: write each bank number into its own bank, highest first, so a
 * missing bank ends up holding a lower bank's number. Restores every byte. */
static u8 count_banks(void)
{
    /* Staging in DATA_BUF (dead until the cmdline read); saves 128 B of
     * Stage-2 BSS (A2-1155). C accesses stay in the main-RAM view. */
    u8 *saved = DATA_BUF;
    u8 b, n = 0;

    b = 128;
    do {
        b--;
        RWBANK = b;
        saved[b] = get_aux(PROBE_AT);
        set_aux(PROBE_AT, b);
    } while (b);
    for (b = 0; b < 128; b++) {
        RWBANK = b;
        if (get_aux(PROBE_AT) == b)
            n++;
    }
    for (b = 0; b < 128; b++) {         /* undo in the reverse order */
        RWBANK = b;
        set_aux(PROBE_AT, saved[b]);
    }
    RWBANK = 0;
    return n;
}

static u8 has_lc(void)
{
    volatile u8 *c = (volatile u8 *)0xD000;
    u8 old, ok;

    (void)IO(0xC08B);                   /* bank 1, read and write RAM */
    (void)IO(0xC08B);
    old = *c;
    *c = 0x5A;
    ok = *c == 0x5A;
    *c = 0xA5;
    ok &= *c == 0xA5;
    *c = old;
    (void)IO(0xC082);                   /* back to ROM */
    return ok;
}

static u8 page_bad(u8 aux, u8 page)
{
    g_addr = (u16)page << 8;
    g_val = aux;
    test_page();
    return g_val;
}

/* A quick, non-destructive look: every 16th page of main memory and one page
 * of each RamWorks bank. 0, or the failing bank + 1 (main is 255). */
static u8 memtest(u8 banks)
{
    u8 p, b;

    for (p = 0x08; p < 0xC0; p += 0x10)
        if (page_bad(0, p))
            return 255;
    for (b = 0; b < banks; b++) {
        RWBANK = b;
        if (page_bad(1, 0x40)) {
            RWBANK = 0;
            return (u8)(b + 1);
        }
    }
    RWBANK = 0;
    return 0;
}

static u8 slot_kind(u8 s)
{
    volatile u8 *rom = (volatile u8 *)(0xC000u + ((u16)s << 8));

    if (rom[0x01] == 0x20 && rom[0x03] == 0x00 && rom[0x05] == 0x03)
        return rom[0x07] ? BIS_BLOCK : BIS_SMARTPORT;
    if (rom[0x05] == 0x38 && rom[0x07] == 0x18 && rom[0x0B] == 0x01 &&
        rom[0x0C] == 0x31)
        return BIS_SERIAL;
    if (rom[0x0C] == 0x20 && rom[0xFB] == 0xD6)
        return BIS_MOUSE;
    return BIS_EMPTY;
}

/* ---- keys and time ------------------------------------------------------ */

static u8 key(void)
{
    u8 k = KBD;

    if (!(k & 0x80))
        return 0;
    KBDSTRB = 0;
    return k & 0x7F;
}

/* One video frame, by the blanking signal; a bounded wait stands in for it
 * where it does not toggle. */
static void frame(void)
{
    u8 now = RDVBL & 0x80;
    u16 n;

    for (n = 800; n && (RDVBL & 0x80) == now; n--)
        ;
    for (n = 800; n && (RDVBL & 0x80) != now; n--)
        ;
}

/* ---- the kernel --------------------------------------------------------- */

static const char *const paths[3] = {
    "/boot/maux", "/boot/maux.old", A2B_WOZIX128_PATH
};
static struct bootopts opts;
/* A2-1335: the command line lives in its final boot-info slot from the
 * first read.  boot() used to copy it there after a2k_load(), which is the
 * only reason it also needed 64 B of stage-2 BSS; the pre-clear below needs
 * those bytes for stack margin.  Nothing writes BI_CMDLINE before the jump. */
#define cmdline ((char *)(BI + BI_CMDLINE))
static struct mxfile file;
static u8 wozix;                /* /boot/wozix128 is on the card (P6.10) */

static void read_cmdline(void)
{
    u8 i = 0;

    if (!mx_open("/boot/cmdline", &file, META_BUF) && file.sectors &&
        !mx_sector(&file, 0, DATA_BUF, META_BUF)) {
        u16 end = file.sectors == 1 ? file.last : 512;

        for (; i < BI_CMDMAX - 1 && i < end && DATA_BUF[i] >= ' '; i++)
            cmdline[i] = (char)DATA_BUF[i];
    }
    cmdline[i] = 0;
}

static void parse(void)
{
    opts.flags = 0;
    opts.cols = 0;
    opts.unknown = 0;
    opts.baud = 9600;
    opts.baud_code = 14;
    opts_parse(cmdline, &opts);
}

static u8 want_cols(void)
{
    if (!(BI[BI_HW] & BIH_80COL) || opts.cols == 40)
        return 40;
    return 80;
}

static void boot(u8 which)
{
    u16 entry;
    u8 e, i;
    const u8 *baud = (const u8 *)&opts.baud;     /* little-endian */

    which = a2b_select(BI[BI_BANKS], which, wozix);
    print("loading ");
    print(paths[which]);
    print("... ");
    if (which != A2B_WOZIX128 && BI[BI_BANKS] < A2K_MIN_BANKS) {
        print("4 banks\n");
        return;
    }
    e = mx_open(paths[which], &file, META_BUF);
    if (!e)
        e = a2k_load(&file, BI[BI_BANKS], &entry,
                     (struct a2k_move *)MOVES_ADDR, DATA_BUF, META_BUF,
                     (u8)((BI[BI_HW] & BIH_LC) != 0));
    if (e) {
        print(e == MX_ENOENT ? "not found\n" :
              e == MX_EBADK ? "not a kernel image\n" : "read error\n");
        return;
    }
    BI[BI_COLS] = cols;
    BI[BI_FLAGS] = opts.flags;
    BI[BI_BAUDCODE] = opts.baud_code;
    for (i = 0; i < 4; i++)
        BI[BI_BAUD + i] = baud[i];
    BI[BI_KERNEL] = which;
    BI[BI_MAGIC] = 'A';
    BI[BI_MAGIC + 1] = '2';
    BI[BI_MAGIC + 2] = 'B';
    BI[BI_MAGIC + 3] = 'I';
    BI[BI_VERSION] = 1;
    BI[BI_LENGTH] = BI_SIZE;
    print("ok\n");
    /* A2-1108: jump_kernel publishes the placement plane in zero page. */
    g_addr = entry;
    g_val = A2K_PARK_BANK(BI[BI_BANKS]);         /* the parking bank */
    jump_kernel();
}

/* ---- the menu ----------------------------------------------------------- */

#define MENU_ROW 9

static void show_menu(void)
{
    u8 y;

    for (y = MENU_ROW; y < 24; y++)
        clear_line(y);
    at(0, MENU_ROW);
    print(" 1  /boot/maux (default)\n 2  /boot/maux.old\n 6  Disk II slot 6\n opts: ");
    print(cmdline);
}

/* Edit the options line in place. Return accepts, Esc leaves it. */
static void edit_cmdline(void)
{
    /* Esc-restore copy in DATA_BUF (dead in the menu loop); saves 64 B of
     * Stage-2 BSS (A2-1155). */
    char *old = (char *)DATA_BUF;
    u8 n = 0, i;

    for (i = 0; i < BI_CMDMAX; i++)
        old[i] = cmdline[i];
    while (cmdline[n])
        n++;
    for (;;) {
        u8 k;

        clear_line(16);
        clear_line(17);
        at(0, 16);
        print("opts> ");
        print(cmdline);
        putch('_');
        while (!(k = key()))
            ;
        if (k == 13)
            return;
        if (k == 27) {
            for (i = 0; i < BI_CMDMAX; i++)
                cmdline[i] = old[i];
            return;
        }
        if (k == 8 || k == 127) {
            if (n)
                cmdline[--n] = 0;
        } else if (k >= ' ' && n < BI_CMDMAX - 1) {
            cmdline[n++] = (char)k;
            cmdline[n] = 0;
        }
    }
}

/* Count down; returns 0/1 for a kernel, 2 for menu, 3 for Disk II. */
static u8 countdown(void)
{
    u8 s, f, k;

    at(0, 15);
    print("booting 1 in 3 s: 1/2 boot, other menu");
    for (s = 3; s; s--) {
        at(13, 15);
        putch((char)('0' + s));
        for (f = 0; f < 60; f++) {
            frame();
            k = key();
            if (k)
                return k == '2' ? 1 : (k == '1' || k == 13) ? 0 : k == '6' ? 3 : 2;
        }
    }
    return 0;
}

static void menu(void)
{
    for (;;) {
        u8 k, which;

        show_menu();
        at(0, 15);
        print("1/2/6 boot  o options  r reboot");
        while (!(k = key()))
            ;
        if (k == 'o' || k == 'O') {
            edit_cmdline();
            parse();
            if (want_cols() != cols) {
                set_cols(want_cols());
                print("a2boot 1.0\n");
            }
            continue;
        }
        if (k == 'r' || k == 'R') {
            (void)IO(0xC082);
            __asm__ volatile("jmp ($fffc)");
        }
        if (k == '6') disk2_boot();
        if (k != '1' && k != '2' && k != 13)
            continue;
        which = k == '2';
        clear_line(18);
        boot(which);
        while (!key())                  /* it failed: let that be read */
            ;
    }
}

/* ---- main --------------------------------------------------------------- */

static void identify(void)
{
    BI[BI_CPU] = 1;
    BI[BI_MACHINE] = BIM_UNKNOWN;
    if (IO(0xFBB3) == 0x06) {
        if (IO(0xFBC0) == 0xE0)
            BI[BI_MACHINE] = BIM_IIE_ENH;
        else if (IO(0xFBC0) == 0xEA)
            BI[BI_MACHINE] = BIM_IIE;
    }
}

int main(void)
{
    u8 hw = 0, banks = 0, bad, s, which, mounted;

    if (!(BI[BI_SP_ENTRY] | BI[BI_SP_ENTRY + 1])) {     /* A2-932: a Disk II loaded us */
        set_cols(40);
        print("a2boot 1.0\nDisk II boot: slot ");
        print_num(BI[BI_SLOT]);
        print(" drive ");
        print_num(BI[BI_UNIT]);
        print("\nno file system reader yet\n");
        return 0;
    }
    sp_unit = BI[BI_UNIT];
    sp_vec = (u16)(BI[BI_SP_ENTRY] | ((u16)BI[BI_SP_ENTRY + 1] << 8));
    page1_install();
    if (has_aux())
        hw |= BIH_AUX | BIH_80COL;

    mounted = !mx_mount(META_BUF);
    cmdline[0] = 0;
    if (mounted)
        read_cmdline();
    parse();
    BI[BI_HW] = hw;
    set_cols(want_cols());

    print("a2boot 1.0\n");
    if (!is_65c02()) {
        print("maux needs a 65C02 (enhanced //e)\n");
        return 0;
    }
    identify();
    print(BI[BI_MACHINE] == BIM_IIE_ENH ? "//e enhanced" :
          BI[BI_MACHINE] == BIM_IIE ? "//e" : "unknown machine");
    print(", 65C02, ");
    print_num(cols);
    print(" col\n");

    if (hw & BIH_AUX)
        banks = count_banks();
    if (has_lc())
        hw |= BIH_LC;
    print("RAM ");
    print_num((u16)banks << 6);
    print(" KiB aux (");
    print_num(banks);
    print(" banks), LC ");
    print(hw & BIH_LC ? "ok\n" : "BAD\n");

    print("memtest ");
    bad = memtest(banks);
    if (!bad) {
        hw |= BIH_MEMOK;
        print("ok\n");
    } else {
        print("FAILED in ");
        if (bad == 255) {
            print("main memory\n");
        } else {
            print("bank ");
            print_num((u16)(bad - 1));
            putch('\n');
        }
    }
    BI[BI_BADBANK] = bad == 255 ? 0 : bad;
    BI[BI_HW] = hw;
    BI[BI_BANKS] = banks;
    /* P6.10: one aux bank prefers the slim image at boot (boot() asks). */
    if (BI[BI_BANKS] == 1 &&
        !mx_open(A2B_WOZIX128_PATH, &file, META_BUF) &&
        (file.mode & 0xF000) == 0x8000)
        wozix = 1;

    print("slots:");
    BI[BI_SLOTS] = BIS_EMPTY;
    for (s = 1; s < 8; s++) {
        u8 kind = s == 3 ? BIS_80COL : slot_kind(s);

        BI[BI_SLOTS + s] = kind;
        if (kind == BIS_EMPTY || kind == BIS_80COL)
            continue;
        putch(' ');
        print_num(s);
        print(kind == BIS_SMARTPORT ? ":smartport" :
              kind == BIS_BLOCK ? ":block" :
              kind == BIS_SERIAL ? ":serial" : ":mouse");
        if (s == BI[BI_SLOT])
            putch('*');
    }
    print("\nroot: ");
    if (!mounted) {
        print("no Minix v2 file system\n");
        return 0;
    }
    print("minix v2, slot ");
    print_num(BI[BI_SLOT]);
    print(" unit ");
    print_num(sp_unit);
    putch('\n');
    if (opts.unknown) {
        print("unknown words in /boot/cmdline: ");
        print_num(opts.unknown);
        putch('\n');
    }

    show_menu();
    /* A2-1335: clear a stale $C000 latch left by A2Pico2's menu before the
     * countdown polls the keyboard, so an unattended boot is not diverted
     * into menu() forever.  A fresh press after this still wins. */
    KBDSTRB = 0;
    which = countdown();
    if (which == 3) disk2_boot();
    if (which < 2) {
        clear_line(18);
        boot(which);
        while (!key())
            ;
    }
    menu();
    return 0;
}

/* mem, peek, poke -- look at memory, and change a little of it (A2-876).
 *
 *   mem  [-b bank] [--io] ADDR [LEN]            hex dump (LEN decimal, 64)
 *   peek [-b bank] [--io] ADDR
 *   poke -w [-b bank] [--io] ADDR BYTE [BYTE...]
 *
 * ADDR and BYTE are hex. Without -b the address is in MAIN memory, the
 * kernel's, as a monitor would see it; -b names a RamWorks bank (a process's
 * bank is its pid). $D000-$FFFF shows whatever is banked in at the time.
 * The rules for what may be touched are in mem_core.h. */

#include "cli_help.h"
#include <unistd.h>

#include <kstat.h>
#include <tinyfmt.h>

#include "mem_core.h"

extern volatile unsigned mx_addr;
extern volatile unsigned char mx_bank, mx_own, mx_main, mx_write, mx_value;
unsigned char mx_access(void);

static unsigned own_bank;

/* One byte, by whichever way reaches it. */
static unsigned char touch(const struct mem_req *r, unsigned addr, int writing,
                           unsigned char value)
{
    int io = addr >= 0xC000u && addr <= 0xCFFFu;

    /* our own bank is simply addressable */
    if (!io && r->bank != MEM_MAIN && (unsigned)r->bank == own_bank) {
        volatile unsigned char *p = (volatile unsigned char *)addr;

        if (writing)
            *p = value;
        return *p;
    }
    /* I/O and ROM are the same in every bank; they go through the stub so a
     * store is a plain absolute one (an indexed store reads first) */
    mx_addr = addr;
    mx_main = io || r->bank == MEM_MAIN;
    mx_bank = (unsigned char)(mx_main ? own_bank : r->bank);
    mx_own = (unsigned char)own_bank;
    mx_write = (unsigned char)writing;
    mx_value = value;
    return mx_access();
}

static void hex(unsigned v, int digits)
{
    while (digits--)
        tf_putc(1, "0123456789ABCDEF"[(v >> (4 * digits)) & 15]);
}

static void dump(const struct mem_req *r)
{
    struct maux_ttygeo g;
    unsigned per = !maux_ttygeo(1, &g) && g.cols < 64 ? 8 : 16;
    unsigned done, i, n;
    unsigned char b[16];
    char text[18];

    for (done = 0; done < r->len; done += n) {
        unsigned addr = (unsigned)r->addr + done;

        n = r->len - done < per ? r->len - done : per;
        for (i = 0; i < n; i++)
            b[i] = touch(r, addr + i, 0, 0);
        hex(addr, 4);
        tf_putc(1, ':');
        for (i = 0; i < per; i++) {
            if (i < n) {
                tf_putc(1, ' ');
                hex(b[i], 2);
                text[i] = (b[i] & 0x7F) >= 32 && (b[i] & 0x7F) < 127
                          ? (char)(b[i] & 0x7F) : '.';
            } else {
                tf_puts(1, "   ");
            }
        }
        text[n] = '\n';
        text[n + 1] = 0;
        tf_putc(1, ' ');
        tf_puts(1, text);
    }
}

/* The process table gives our bank; the kernel counters the number there. */
static int probe_slot(unsigned char slot, unsigned char pid, unsigned *banks)
{
    struct maux_kstat_sys sys;
    struct maux_pstat s;

    if (!maux_pstat(slot, &s) && s.pid == pid &&
        s.state != MAUX_PCB_UNUSED && s.state != MAUX_PCB_ZOMBIE) {
        own_bank = s.bank;
        *banks = maux_kstat_sys(&sys) ? own_bank + 1u : sys.banks_total;
        return 0;
    }
    return -1;
}

static int machine(unsigned *banks)
{
    struct maux_kstat_mask m;
    unsigned char slot, pid = (unsigned char)getpid();

    /* A2-1103: the op-2 mask skips the free slots; a full scan still
     * runs when the op is unavailable or when the pid is somehow not
     * among its bits (it never should be -- the running process is
     * never UNUSED), so correctness never depends on the fast path. */
    if (maux_kstat_mask(&m) == 0) {
        for (slot = 0; slot < MAUX_PCB_MAX; slot++)
            if (maux_kstat_live(&m, slot) && probe_slot(slot, pid, banks) == 0)
                return 0;
    }
    for (slot = 0; slot < MAUX_PCB_MAX; slot++)
        if (probe_slot(slot, pid, banks) == 0)
            return 0;
    return -1;
}

int main(int argc, char **argv)
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        tf_puts(2, "\nusage: mem [-b bank] [--io] ADDR [LEN] | "
                   "peek ... ADDR | poke -w ... ADDR BYTE...\n");
        return 0;
    }
    static struct mem_req r;
    unsigned banks, i;
    const char *bad = mem_parse(argc, argv, &r);

    if (!bad && machine(&banks))
        bad = "cannot find this process's bank";
    if (!bad)
        bad = mem_check(&r, own_bank, banks);
    if (bad) {
        tf_puts(2, "mem: ");
        tf_puts(2, bad);
        tf_puts(2, "\nusage: mem [-b bank] [--io] ADDR [LEN] | "
                   "peek ... ADDR | poke -w ... ADDR BYTE...\n");
        return 1;
    }
    if (r.cmd == MEM_POKE) {
        for (i = 0; i < r.nvals; i++)
            touch(&r, (unsigned)r.addr + i, 1, r.vals[i]);
        return 0;
    }
    dump(&r);
    return 0;
}

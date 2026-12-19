/* mem_core.h -- mem/peek/poke arguments and guard rules (A2-876), pure so
 * they run in host tests.
 *
 * The rules exist so that looking around cannot take the machine down.
 *
 *   reads   $C000-$C0FF and $CFFF need --io: on a //e a READ there flips
 *           switches, consumes serial bytes or unmaps card ROM.
 *   writes  need -w. Then: the I/O addresses above need --io too; card and
 *           internal ROM ($C100-$CFFE) is refused; main memory is refused
 *           except the text screen ($0400-$07FF), because the rest is the
 *           running kernel; so is RamWorks bank 0, which holds its tables.
 *   never   no flag allows the switches that remap memory: writes to
 *           $C000-$C00F (80STORE, RAMRD, RAMWRT, ALTZP, slot ROM) and
 *           $C070-$C07F (RamWorks bank), and any access to $C080-$C08F
 *           (Language Card; a read switches it).
 *   banks   of another bank only $0200-$BFFF is reachable. */
#ifndef MAUX_MEM_CORE_H
#define MAUX_MEM_CORE_H

#define MEM_MAIN    (-1)        /* the default space */
#define MEM_MAXLEN  4096U
#define MEM_MAXVALS 16

enum { MEM_DUMP, MEM_PEEK, MEM_POKE };

struct mem_req {
    int bank;                   /* MEM_MAIN, or a RamWorks bank */
    unsigned char cmd, io, write;
    unsigned long addr;
    unsigned len;
    unsigned char nvals;
    unsigned char vals[MEM_MAXVALS];
};

static int mem_streq(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return *a == *b;
}

/* A number in `base` (16 or 10), "$" or "0x" forcing hex. -1 if bad or over
 * `max`. */
static long mem_number(const char *s, unsigned base, unsigned long max)
{
    unsigned long v = 0;

    if (s[0] == '$') {
        s++;
        base = 16;
    } else if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2;
        base = 16;
    }
    if (!*s)
        return -1;
    for (; *s; s++) {
        char c = *s;
        unsigned d;

        if (c >= '0' && c <= '9')
            d = (unsigned)(c - '0');
        else if ((c | 0x20) >= 'a' && (c | 0x20) <= 'f')
            d = (unsigned)((c | 0x20) - 'a' + 10);
        else
            return -1;
        if (d >= base)
            return -1;
        v = v * base + d;
        if (v > max)
            return -1;
    }
    return (long)v;
}

/* argv[0]'s last component, lower-cased, against a lower-case name. */
static int mem_called(const char *argv0, const char *name)
{
    const char *base = argv0, *p;

    for (p = argv0; *p; p++)
        if (*p == '/')
            base = p + 1;
    for (; *base && *name; base++, name++)
        if ((*base | 0x20) != *name)
            return 0;
    return !*base && !*name;
}

/* NULL on success, else what is wrong. Addresses and values are hex (as in
 * the monitor); lengths and bank numbers decimal. */
static const char *mem_parse(int argc, char **argv, struct mem_req *r)
{
    int i = 1, positional = 0;
    long v;

    r->bank = MEM_MAIN;
    r->cmd = MEM_DUMP;
    r->io = r->write = r->nvals = 0;
    r->addr = 0;
    r->len = 64;
    if (argc > 0 && mem_called(argv[0], "peek"))
        r->cmd = MEM_PEEK;
    else if (argc > 0 && mem_called(argv[0], "poke"))
        r->cmd = MEM_POKE;
    else if (argc > 1 && mem_streq(argv[1], "peek"))
        r->cmd = MEM_PEEK, i = 2;
    else if (argc > 1 && mem_streq(argv[1], "poke"))
        r->cmd = MEM_POKE, i = 2;

    for (; i < argc; i++) {
        const char *a = argv[i];

        if (mem_streq(a, "--io")) {
            r->io = 1;
        } else if (mem_streq(a, "-w")) {
            r->write = 1;
        } else if (mem_streq(a, "-b")) {
            if (++i >= argc || (v = mem_number(argv[i], 10, 255)) < 0)
                return "-b takes a bank number";
            r->bank = (int)v;
        } else if (a[0] == '-') {
            return "unknown option";
        } else if (!positional++) {
            if ((v = mem_number(a, 16, 0xFFFFUL)) < 0)
                return "bad address";
            r->addr = (unsigned long)v;
        } else if (r->cmd == MEM_DUMP && positional == 2) {
            if ((v = mem_number(a, 10, MEM_MAXLEN)) <= 0)
                return "length is 1 to 4096";
            r->len = (unsigned)v;
        } else if (r->cmd == MEM_POKE) {
            if (r->nvals >= MEM_MAXVALS)
                return "too many values";
            if ((v = mem_number(a, 16, 0xFFUL)) < 0)
                return "values are bytes, 00 to FF";
            r->vals[r->nvals++] = (unsigned char)v;
        } else {
            return "too many arguments";
        }
    }
    if (!positional)
        return "no address";
    if (r->cmd == MEM_PEEK)
        r->len = 1;
    if (r->cmd == MEM_POKE) {
        if (!r->write)
            return "poke writes memory: give -w to mean it";
        if (!r->nvals)
            return "no value";
        r->len = r->nvals;
    }
    if (r->addr + r->len > 0x10000UL)
        return "range runs past $FFFF";
    return 0;
}

/* Switching these moves the memory that code is running in. */
static int mem_remaps(unsigned long addr, int writing)
{
    if (addr >= 0xC080UL && addr <= 0xC08FUL)
        return 1;
    return writing && ((addr >= 0xC000UL && addr <= 0xC00FUL) ||
                       (addr >= 0xC070UL && addr <= 0xC07FUL));
}

/* May one byte be touched? NULL if so, else why not. `own` is the caller's
 * bank; `banks` the number the machine has. */
static const char *mem_allowed(const struct mem_req *r, unsigned long addr,
                               int writing, unsigned own, unsigned banks)
{
    int io = (addr >= 0xC000UL && addr <= 0xC0FFUL) || addr == 0xCFFFUL;
    int other = r->bank != MEM_MAIN && (unsigned)r->bank != own;

    if (r->bank != MEM_MAIN && (unsigned)r->bank >= banks)
        return "no such bank";
    if (writing && !r->write)
        return "writes need -w";
    if (mem_remaps(addr, writing))
        return "that switch remaps memory under the running system: never";
    if (io && !r->io)
        return writing ? "I/O addresses need --io"
                       : "reading I/O has side effects: --io to do it";
    if (addr >= 0xC000UL && addr <= 0xCFFFUL)       /* the same in any bank */
        return writing && !io ? "that is ROM" : 0;
    if (other && (addr < 0x0200UL || addr >= 0xC000UL))
        return "of another bank only $0200-$BFFF is reachable";
    if (!writing)
        return 0;
    if (r->bank == MEM_MAIN && (addr < 0x0400UL || addr > 0x07FFUL))
        return "main memory is the running kernel: only the text screen "
               "($0400-$07FF) is writable";
    if (r->bank == 0 && own != 0)
        return "bank 0 holds the kernel's tables";
    return 0;
}

/* The whole range, before anything is touched. */
static const char *mem_check(const struct mem_req *r, unsigned own,
                             unsigned banks)
{
    unsigned i;

    for (i = 0; i < r->len; i++) {
        const char *why = mem_allowed(r, r->addr + i, r->cmd == MEM_POKE,
                                      own, banks);

        if (why)
            return why;
    }
    return 0;
}

#endif

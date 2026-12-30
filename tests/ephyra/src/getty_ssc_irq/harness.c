/* A2-1271 getty_ssc_irq harness (ROCK Slice 40): drives the pinned
 * A2-1252 SSC ownership and 6551 interrupt-mode contracts:
 *
 *   * the real `ssc_slot.h` `ssc_net_holder()` (extracted verbatim at
 *     build time into ssc_holder.extract.h) over a scripted process
 *     table and the real `pg_name()`;
 *   * the `getty.c` main-line gate: the argument loop, the 7-bit floor,
 *     the slot resolution, the `-F`/self-holder gate and the
 *     `SSC_CMD_IRQ_ON` ($09) programming call;
 *   * the `stty.c` main-line gate: `stty_parse()`, the `-F` gate, the
 *     6551 command/control read-modify-write and the no-line-change
 *     report path;
 *   * the verbatim pinned `ssc_core.h`/`stty_core.h` arithmetic behind
 *     both, over the stty/getty argv pools (parity-checked against the
 *     Rust case model).
 *
 * Input, one line per case:
 *   S <shape>                              stty_parse
 *   G <shape> <holder> <presence> 0        getty main
 *   T <shape> <holder> <cmd> <ctl> <presence>   stty main
 *   H <r0> <r1> <r2> <r3>                  ssc_net_holder
 * Output: Z/K/D/A header lines, then per case (X marker first)
 *   P <serial> <force> <slot> <set> <clr> <have_code> <code> <have_frame>
 *     <bits> <parity> <stop> <err>
 *   Y <rc> <slot> <decision> <prog> <wctl> <wcmd>
 *   U <rc> <slot> <decision> <prog> <wctl> <wcmd> <report>
 *   n <row> <name> / c <row> <cmd> / H <pid>
 * decision: 1 no-card, 2 refused-holder, 3 parse-error, 4 programmed.
 * holder: 0 none, 1 other pid, 2 the getty/stty process itself.
 * row kind: 0 no PCB, 1 UNUSED, 2 live, 3 live but maux_pstat_cmd fails.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "kstat.h"

/* The pinned production headers, verbatim (mutations patch the copies). */
#include "ssc_core.h"
#include "stty_core.h"
#include "pgrep_core.h"

#ifndef GIR_BUILD_TAG
#define GIR_BUILD_TAG "?"
#endif
#ifndef GIR_SELF_PID
#define GIR_SELF_PID 104
#endif

/* ---- the argv pools (the Rust case model mirrors these) ---- */
static const char *const stty_pool[32][8] = {
    { "stty", 0 },
    { "stty", "raw", 0 },
    { "stty", "cooked", 0 },
    { "stty", "echo", 0 },
    { "stty", "-echo", 0 },
    { "stty", "opost", 0 },
    { "stty", "-opost", 0 },
    { "stty", "sane", 0 },
    { "stty", "9600", 0 },
    { "stty", "19200", "8n1", 0 },
    { "stty", "-f", "/dev/ttya0", 0 },
    { "stty", "-f", "/dev/ttya0", "19200", "7e1", 0 },
    { "stty", "-f", "/dev/ttya0", "raw", 0 },
    { "stty", "-f", "/dev/ttya0", "raw", "echo", 0 },
    { "stty", "-F", "9600", 0 },
    { "stty", "-s", "2", "9600", "8n1", 0 },
    { "stty", "-s", "0", "9600", 0 },
    { "stty", "-s", "9", "9600", 0 },
    { "stty", "110", "7o2", 0 },
    { "stty", "135", "5s1", 0 },
    { "stty", "115200", "8n1", 0 },
    { "stty", "9600x", 0 },
    { "stty", "8n3", 0 },
    { "stty", "unknown", 0 },
    { "stty", "-s", 0 },
    { "stty", "-f", 0 },
    { "stty", "-f", "/dev/ttya1", 0 },
    { "stty", "--", "9600", 0 },
    { "stty", "9600", "7e1", "8n1", 0 },
    { "stty", "-F", "-s", "2", "300", "8N1", 0 },
    { "stty", "-raw", 0 },
    { "stty", "sane", "-echo", "opost", 0 },
};

static const char *const getty_pool[24][12] = {
    { "getty", 0 },
    { "getty", "9600", "8n1", 0 },
    { "getty", "-1", 0 },
    { "getty", "-F", 0 },
    { "getty", "-l", 0 },
    { "getty", "-h", 0 },
    { "getty", "-s", "2", 0 },
    { "getty", "-s", "5", "19200", "7e1", 0 },
    { "getty", "-s", "9", 0 },
    { "getty", "2400", 0 },
    { "getty", "300", "7o2", 0 },
    { "getty", "-F", "-1", "-l", "-h", "-s", "2", "1200", "7e1", 0 },
    { "getty", "9600", "7n1", "8n1", 0 },
    { "getty", "-x", 0 },
    { "getty", "50", "5n1", 0 },
    { "getty", "-s", 0 },
    { "getty", "8n1", 0 },
    { "getty", "115200", "8n1", 0 },
    { "getty", "-F", "9600", "8n1", 0 },
    { "getty", "9600", "8n1", 0 },
    { "getty", "9600", "8n1", "extra", 0 },
    { "getty", "50", "8n1", 0 },
    { "getty", "-F", "-s", "5", 0 },
    { "getty", "19200", "7e2", 0 },
};

/* the process-command pool shared with the Rust reference */
static const char *const cmd_pool[16] = {
    "/bin/netd -t",       "/bin/pppnetd",       "/bin/networkd",     "netd",
    "/bin/netd\t-t",      "/bin/dir/netd",      "/bin/pppnetd x",    "/bin/netd2",
    "",                   "/bin/ne",            "/usr/bin/netd",     "/bin/pppd",
    "/bin/pppnetd/extra", "  /bin/netd",        "/bin/netd ",        "/bin/NETD",
};

/* ---- the process table behind the extracted ssc_net_holder() ---- */
#define GIR_ROWS 5
static unsigned char g_row_kind[GIR_ROWS];
static char g_row_cmd[GIR_ROWS][64];

int maux_pstat(unsigned char slot, struct maux_pstat *out)
{
    if (slot >= GIR_ROWS || g_row_kind[slot] == 0)
        return -1;
    memset(out, 0, sizeof *out);
    out->state = g_row_kind[slot] == 1 ? MAUX_PCB_UNUSED : 2;
    out->pid = (unsigned char)(100 + slot);
    return 0;
}

int maux_pstat_cmd(unsigned char slot, char *buf, unsigned bl)
{
    if (slot >= GIR_ROWS || g_row_kind[slot] == 0 || g_row_kind[slot] == 3)
        return -1;
    if (!bl)
        return -1;
    {
        unsigned k;
        for (k = 0; k + 1 < bl && g_row_cmd[slot][k]; ++k)
            buf[k] = g_row_cmd[slot][k];
        buf[k] = 0;
    }
    return 0;
}

/* the verbatim ssc_slot.h ssc_net_holder(), renamed for the shim below */
static int gir_getpid(void)
{
    return GIR_SELF_PID;
}
#define getpid gir_getpid
#define ssc_net_holder gir_holder_scan
#include "ssc_holder.extract.h"
#undef ssc_net_holder

/* ---- the caller-side shims (the real ssc_slot.h is I/O and asm) ---- */
static unsigned g_presence;
static int g_holder_spec;
static unsigned char g_regs[4];          /* [2] command, [3] control */
static unsigned char g_w_ctl, g_w_cmd;
static unsigned g_prog;
static unsigned g_rc, g_slot, g_decision, g_report;

static int ssc_present(int slot)
{
    if (slot < 1 || slot > 7 || slot == 3)
        return 0;
    return (int)((g_presence >> slot) & 1);
}

static int ssc_find(void)
{
    static const unsigned char order[6] = { 2, 1, 4, 5, 6, 7 };
    unsigned char i;

    for (i = 0; i < 6; i++)
        if (ssc_present(order[i]))
            return order[i];
    return 0;
}

static volatile unsigned char *ssc_registers(int slot)
{
    (void)slot;
    return g_regs;
}

static void ssc_write(int slot, unsigned char control, unsigned char command)
{
    (void)slot;
    g_regs[3] = control;
    g_regs[2] = command;
    g_w_ctl = control;
    g_w_cmd = command;
    g_prog = 1;
}

static int ssc_net_holder(void)
{
    if (g_holder_spec == 1)
        return 101;
    if (g_holder_spec == 2)
        return GIR_SELF_PID;
    return 0;
}

/* ---- getty.c main(), transcribed (anchor-checked at build time) ---- */
static void getty_case(unsigned shape, unsigned holder, unsigned presence)
{
    const char *const *src = getty_pool[shape];
    char *argv[12];
    int argc = 0, i, code, slot = 0, force = 0, once = 0;
    unsigned char use_login = 0, watch_carrier = 0;
    struct ssc_line line;
    volatile unsigned char *reg = 0;

    while (src[argc]) {
        argv[argc] = (char *)src[argc];
        argc++;
    }
    argv[argc] = 0;
    g_presence = presence;
    g_holder_spec = (int)holder;
    g_rc = 0;
    g_slot = 0;
    g_decision = 0;
    g_prog = 0;
    g_w_ctl = 0;
    g_w_cmd = 0;
    line.baud = 9600;
    line.bits = 8;
    line.parity = 'n';
    line.stop = 1;
    for (i = 1; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        if (!strcmp(argv[i], "-1")) {
            once = 1;
        } else if (!strcmp(argv[i], "-F")) {
            force = 1;
        } else if (!strcmp(argv[i], "-l")) {
            use_login = 1;
        } else if (!strcmp(argv[i], "-h")) {
            watch_carrier = 1;
        } else if (!strcmp(argv[i], "-s") && i + 1 < argc &&
                   argv[i + 1][0] >= '1' && argv[i + 1][0] <= '7' &&
                   !argv[i + 1][1]) {
            slot = argv[++i][0] - '0';
        } else {
            g_rc = 2;
            g_decision = 3;
            return;
        }
    }
    code = ssc_baud_code("9600");
    if (i < argc && (code = ssc_baud_code(argv[i++])) < 0) {
        g_rc = 2;
        g_decision = 3;
        return;
    }
    if (i < argc && ssc_framing(argv[i++], &line)) {
        g_rc = 2;
        g_decision = 3;
        return;
    }
    if (i < argc || line.bits < 7) {
        g_rc = 2;
        g_decision = 3;
        return;
    }
    (void)once;
    (void)use_login;
    (void)watch_carrier;

    slot = slot ? (ssc_present(slot) ? slot : 0) : ssc_find();
    if (!slot) {
        g_rc = 1;
        g_decision = 1;
        return;
    }
    reg = ssc_registers(slot);
    {
        int holder = ssc_net_holder();
        if (!force && holder && holder != (int)getpid()) {
            g_rc = 1;
            g_decision = 2;
            return;
        }
    }
    ssc_write(slot, ssc_control(&line, (unsigned char)code),
              ssc_command(&line, SSC_CMD_IRQ_ON));
    (void)reg;
    g_slot = (unsigned)slot;
    g_decision = 4;
}

/* ---- stty.c main(), transcribed (anchor-checked at build time) ---- */
static void stty_case(unsigned shape, unsigned holder, unsigned cmd, unsigned ctl,
                      unsigned presence)
{
    const char *const *src = stty_pool[shape];
    char *argv[8];
    int argc = 0, slot, line_change;
    struct stty_req r;
    volatile unsigned char *reg = 0;
    unsigned char command = (unsigned char)cmd, control = (unsigned char)ctl;
    unsigned char nc = 0, nt = 0;
    const char *bad;

    while (src[argc]) {
        argv[argc] = (char *)src[argc];
        argc++;
    }
    argv[argc] = 0;
    g_presence = presence;
    g_holder_spec = (int)holder;
    g_regs[2] = (unsigned char)cmd;
    g_regs[3] = (unsigned char)ctl;
    g_rc = 0;
    g_slot = 0;
    g_decision = 0;
    g_prog = 0;
    g_report = 0;
    g_w_ctl = 0;
    g_w_cmd = 0;
    bad = stty_parse(argc, argv, &r);
    if (bad) {
        g_rc = 2;
        g_decision = 3;
        return;
    }
    line_change = r.have_code || r.have_frame;
    slot = r.slot ? (ssc_present(r.slot) ? r.slot : 0) : ssc_find();
    if (slot)
        reg = ssc_registers(slot);

    if (line_change) {
        if (!reg) {
            g_rc = 1;
            g_decision = 1;
            return;
        }
        command = reg[SSC_REG_COMMAND];
        control = reg[SSC_REG_CONTROL];
        if (!r.force && ssc_net_holder()) {
            g_rc = 1;
            g_decision = 2;
            return;
        }
        stty_registers(&r, command, control, &nc, &nt);
        ssc_write(slot, nt, nc);
        g_slot = (unsigned)slot;
        g_decision = 4;
    } else {
        g_slot = (unsigned)slot;
        if (argc == 1 || (r.serial && !line_change && !r.set && !r.clr))
            g_report = 1;
    }
}

static void parse_case(unsigned shape)
{
    const char *const *src = stty_pool[shape];
    char *argv[8];
    int argc = 0;
    struct stty_req r;
    const char *bad;

    while (src[argc]) {
        argv[argc] = (char *)src[argc];
        argc++;
    }
    argv[argc] = 0;
    bad = stty_parse(argc, argv, &r);
    printf("P %d %d %d %d %d %d %d %d %d %d %d %s\n", (int)r.serial, (int)r.force,
           (int)r.slot, (int)r.set, (int)r.clr, (int)r.have_code, (int)r.code,
           (int)r.have_frame, (int)r.frame.bits, (int)r.frame.parity,
           (int)r.frame.stop, bad ? bad : "-");
}

static void holder_case(unsigned r0, unsigned r1, unsigned r2, unsigned r3)
{
    unsigned spec[4];
    int i, holder;

    spec[0] = r0;
    spec[1] = r1;
    spec[2] = r2;
    spec[3] = r3;
    for (i = 0; i < 4; ++i) {
        unsigned kind = (spec[i] >> 6) & 3;
        unsigned idx = spec[i] & 0x3F;
        g_row_kind[i] = (unsigned char)kind;
        g_row_cmd[i][0] = 0;
        if (idx < 16)
            strncpy(g_row_cmd[i], cmd_pool[idx], sizeof g_row_cmd[i] - 1);
    }
    g_row_kind[4] = 2;
    strncpy(g_row_cmd[4], "/bin/netd", sizeof g_row_cmd[4] - 1);
    for (i = 0; i < GIR_ROWS; ++i) {
        char name[16];
        pg_name(g_row_cmd[i], name, sizeof name);
        printf("n %d %s\n", i, name);
        printf("c %d %s\n", i, g_row_cmd[i]);
    }
    holder = gir_holder_scan();
    printf("H %d\n", holder);
}

int main(int argc, char **argv)
{
    char line[4096];
    unsigned i, n;

    if (argc < 0 || !argv) {
        /* keep the pinned helpers this slice does not drive referenced */
        (void)ssc_rom_matches;
        return 2;
    }
    printf("Z %s\n", GIR_BUILD_TAG);
    printf("K %d\n", SSC_CMD_IRQ_ON);
    for (i = 0; i < 16; ++i)
        printf("D %u %s\n", i, cmd_pool[i]);
    for (i = 0; i < 32; ++i) {
        for (n = 0; stty_pool[i][n]; ++n)
            ;
        printf("A S %u %u", i, n);
        for (n = 0; stty_pool[i][n]; ++n)
            printf(" %s", stty_pool[i][n]);
        printf("\n");
    }
    for (i = 0; i < 24; ++i) {
        for (n = 0; getty_pool[i][n]; ++n)
            ;
        printf("A G %u %u", i, n);
        for (n = 0; getty_pool[i][n]; ++n)
            printf(" %s", getty_pool[i][n]);
        printf("\n");
    }

    while (fgets(line, (int)sizeof line, stdin)) {
        if (line[0] == 'S') {
            unsigned shape;
            printf("X 0\n");
            if (sscanf(line, "S %u", &shape) != 1 || shape >= 32) {
                printf("E bad-parse\n");
                continue;
            }
            parse_case(shape);
        } else if (line[0] == 'G') {
            unsigned shape, holder, presence, d;
            printf("X 1\n");
            if (sscanf(line, "G %u %u %u %u", &shape, &holder, &presence, &d) != 4 ||
                shape >= 24 || holder > 2 || presence > 0x7F) {
                printf("E bad-getty\n");
                continue;
            }
            getty_case(shape, holder, presence);
            printf("Y %u %u %u %u %u %u\n", g_rc, g_slot, g_decision, g_prog, g_w_ctl,
                   g_w_cmd);
        } else if (line[0] == 'T') {
            unsigned shape, holder, cmd, ctl, presence;
            printf("X 2\n");
            if (sscanf(line, "T %u %u %u %u %u", &shape, &holder, &cmd, &ctl,
                       &presence) != 5 ||
                shape >= 32 || holder > 2 || presence > 0x7F) {
                printf("E bad-stty\n");
                continue;
            }
            stty_case(shape, holder, cmd, ctl, presence);
            printf("U %u %u %u %u %u %u %u\n", g_rc, g_slot, g_decision, g_prog, g_w_ctl,
                   g_w_cmd, g_report);
        } else if (line[0] == 'H') {
            unsigned r0, r1, r2, r3;
            printf("X 3\n");
            if (sscanf(line, "H %u %u %u %u", &r0, &r1, &r2, &r3) != 4) {
                printf("E bad-holder\n");
                continue;
            }
            holder_case(r0, r1, r2, r3);
        }
        fflush(stdout);
    }
    return 0;
}

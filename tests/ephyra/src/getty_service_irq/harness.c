/* A2-1261 getty_service_irq harness (ROCK Slice 34): drives the pinned
 * A2-1247/A2-1252 guest code -- apps/maux/service.c's getty boot gate
 * (rc_getty_should_boot), the ssc_net_holder() process-name scan over the
 * real pgrep_core.h pg_name(), and the SSC_CMD_IRQ_ON ($09) programming in
 * ssc_core.h/stty_core.h -- over a script of cases.
 *
 * Input, one line per case:
 *   B <banks> <ssc> <rc.conf-hex> <cmdline-hex>
 *   H <row0> <row1> <row2> <row3>     (row = state_kind<<6 | cmd_index)
 *   I <command> <control> <linebyte> <reqbyte>
 * Output per case:
 *   K <SSC_CMD_IRQ_ON>
 *   R <read_conf rc>            (boot)
 *   L <effective runlevel>      (boot)
 *   P <rc_getty_should_boot>    (boot)
 *   B <nspawns> / S <argv...>   (boot)
 *   A <name> <nargs> <argv...>  (boot; one per service, getty included)
 *   n <row> <pg_name result>    (holder)
 *   c <row> <cmd>               (holder)
 *   H <holder pid or 0>         (holder)
 *   I <ssc_command(line,IRQ_ON)> <ssc_control(line,9600)>  (irq)
 *   T <stty_registers cmd> <ctl>                            (irq)
 *
 * state_kind: 0 = no PCB (maux_pstat fails), 1 = MAUX_PCB_UNUSED,
 *             2 = live, 3 = live but maux_pstat_cmd fails.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "kstat.h"
#include "ssc_slot.h"
#include "pgrep_core.h"
#include "ssc_core.h"
#include "stty_core.h"
#include "holder_model.h"

#ifndef SIA_BUILD_TAG
#define SIA_BUILD_TAG "?"
#endif

static int g_banks;
static char g_dir[64];

/* The maux calls the guest branch needs; the process table is the case. */
char **maux_environ = 0;
int maux_poll(unsigned char mask, unsigned long deadline)
{
    (void)mask;
    (void)deadline;
    return -1;
}
int maux_kstat_sys(struct maux_kstat_sys *st)
{
    st->banks_total = (unsigned short)g_banks;
    return 0;
}

#define GIA_ROWS 4
static unsigned char g_row_kind[GIA_ROWS];
static char g_row_cmd[GIA_ROWS][64];

int maux_pstat(unsigned char slot, struct maux_pstat *out)
{
    if (slot >= GIA_ROWS || g_row_kind[slot] == 0)
        return -1;
    memset(out, 0, sizeof *out);
    out->state = g_row_kind[slot] == 1 ? MAUX_PCB_UNUSED : 2;
    out->pid = (unsigned char)(100 + slot);
    return 0;
}
int maux_pstat_cmd(unsigned char slot, char *buf, unsigned bl)
{
    if (slot >= GIA_ROWS || g_row_kind[slot] == 0 || g_row_kind[slot] == 3)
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

/* The launch recorder (the boot decision as the spawn sequence). */
#define REC_MAX 32
#define REC_ARGS 12
static char rec[REC_MAX][REC_ARGS][64];
static int rec_argc[REC_MAX];
static int rec_n, pid_seq;

pid_t maux_spawn(const char *path, char *const argv[], const unsigned char *act,
                 char *const envp[])
{
    int i, n = 0;
    (void)act;
    (void)envp;
    if (argv)
        while (argv[n] && n < REC_ARGS)
            ++n;
    if (strcmp(path, "/bin/logger") != 0 && rec_n < REC_MAX) {
        rec_argc[rec_n] = n;
        for (i = 0; i < n; ++i) {
            strncpy(rec[rec_n][i], argv[i], sizeof rec[rec_n][i] - 1);
            rec[rec_n][i][sizeof rec[rec_n][i] - 1] = 0;
        }
        ++rec_n;
    }
    return 2147483000 + (++pid_seq);
}

pid_t sia_waitpid(pid_t pid, int *st, int opt)
{
    (void)opt;
    if (st)
        *st = 0;
    return pid;
}
#define waitpid sia_waitpid
#define main service_main_unused
#include "service.c"
#undef main
#undef waitpid

static int hx(int c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static int unhex(const char *s, unsigned char *out, int cap)
{
    int n = 0, hi, lo;
    while (s[0] && s[1] && n < cap - 1) {
        hi = hx(s[0]);
        lo = hx(s[1]);
        if (hi < 0 || lo < 0)
            return -1;
        out[n++] = (unsigned char)((hi << 4) | lo);
        s += 2;
    }
    if (s[0])
        return -1;
    out[n] = 0;
    return n;
}

/* command pool shared with the Rust case model (16 entries) */
static const char *const cmd_pool[16] = {
    "/bin/netd -t",      "/bin/pppnetd",      "/bin/networkd",    "netd",
    "/bin/netd\t-t",     "/bin/dir/netd",     "/bin/pppnetd x",   "/bin/netd2",
    "",                  "/bin/ne",           "/usr/bin/netd",    "/bin/pppd",
    "/bin/pppnetd/extra","  /bin/netd",       "/bin/netd ",       "/bin/NETD",
};

static void boot_case(unsigned banks, unsigned ssc, unsigned char *rcb,
                      unsigned char *cmb)
{
    char path[160];
    struct rc_conf c;
    int rrc, i, j;

    g_banks = (int)banks;
    g_ssc2_present = (int)ssc;
    snprintf(path, sizeof path, "%s/rc.conf", g_dir);
    {
        FILE *f = fopen(path, "w");
        if (!f)
            return;
        fwrite(rcb, 1, strlen((char *)rcb), f);
        fclose(f);
    }
    snprintf(path, sizeof path, "%s/cmdline", g_dir);
    {
        FILE *f = fopen(path, "w");
        if (!f)
            return;
        fwrite(cmb, 1, strlen((char *)cmb), f);
        fclose(f);
    }
    if (rc_set_run_dir(g_dir) != 0) {
        printf("E bad-run-dir\n");
        return;
    }
    {
        static char cp[160];
        snprintf(cp, sizeof cp, "%s/cmdline", g_dir);
        boot_cmdline_path = cp;
    }
    snprintf(path, sizeof path, "%s/rc.conf", g_dir);
    rrc = read_conf_file(path, &c);
    printf("R %d\n", rrc);
    if (rrc != 0)
        return;
    printf("L %d\n", boot_runlevel(&c));
    printf("P %d\n", rc_getty_should_boot(&c, g_banks, g_ssc2_present));
    rec_n = 0;
    cmd_boot(&c);
    printf("B %d\n", rec_n);
    for (i = 0; i < rec_n; ++i) {
        printf("S");
        for (j = 0; j < rec_argc[i]; ++j)
            printf(" %s", rec[i][j]);
        printf("\n");
    }
    for (i = 0; i < NSERVICES; ++i) {
        const struct rc_service *s = rc_service_lookup(service_names[i]);
        char *av[20];
        int ac = build_argv(s, &c, av, 20);
        if (ac > 0) {
            printf("A %s %d", s->name, ac);
            for (j = 0; j < ac; ++j)
                printf(" %s", av[j]);
            printf("\n");
        }
    }
}

static void holder_case(unsigned r0, unsigned r1, unsigned r2, unsigned r3)
{
    unsigned spec[GIA_ROWS];
    int i, holder;
    spec[0] = r0;
    spec[1] = r1;
    spec[2] = r2;
    spec[3] = r3;
    for (i = 0; i < GIA_ROWS; ++i) {
        unsigned kind = (spec[i] >> 6) & 3;
        unsigned idx = spec[i] & 0x3F;
        g_row_kind[i] = (unsigned char)kind;
        g_row_cmd[i][0] = 0;
        if (idx < 16)
            strncpy(g_row_cmd[i], cmd_pool[idx], sizeof g_row_cmd[i] - 1);
    }
    for (i = 0; i < GIA_ROWS; ++i) {
        char name[16];
        pg_name(g_row_cmd[i], name, sizeof name);
        printf("n %d %s\n", i, name);
        printf("c %d %s\n", i, g_row_cmd[i]);
    }
    holder = ssc_net_holder();
    printf("H %d\n", holder);
}

static void irq_case(unsigned a, unsigned b, unsigned c, unsigned d)
{
    struct ssc_line l;
    struct stty_req r;
    unsigned char nc, nctl;

    memset(&l, 0, sizeof l);
    l.baud = 9600UL;
    l.bits = (unsigned char)(5 + (c & 3));
    l.parity = "noems"[(c >> 2) % 5];
    l.stop = (c & 0x20) ? 2 : 1;
    printf("K %d\n", SSC_CMD_IRQ_ON);
    printf("I %d %d\n", ssc_command(&l, SSC_CMD_IRQ_ON), ssc_control(&l, 14));

    memset(&r, 0, sizeof r);
    r.slot = 2;
    r.have_code = (unsigned char)((c >> 6) & 1);
    r.code = (unsigned char)(d & 0x0F);
    r.have_frame = (unsigned char)((c >> 7) & 1);
    r.frame.bits = (unsigned char)(5 + ((d >> 4) & 3));
    r.frame.parity = ((d >> 6) & 1) ? 'o' : 'n';
    r.frame.stop = (d & 0x80) ? 2 : 1;
    stty_registers(&r, (unsigned char)a, (unsigned char)b, &nc, &nctl);
    printf("T %d %d\n", nc, nctl);
}

int main(int argc, char **argv)
{
    char line[4096];
    unsigned char rcb[4096], cmb[1024];

    if (argc < 0 || !argv) {
        /* keep the real helpers this slice does not drive referenced */
        (void)stty_parse;
        (void)ssc_rom_matches;
    }
    printf("Z %s\n", SIA_BUILD_TAG);
    snprintf(g_dir, sizeof g_dir, "/tmp/a2giaXXXXXX");
    if (!mkdtemp(g_dir))
        return 2;

    while (fgets(line, (int)sizeof line, stdin)) {
        if (line[0] == 'B') {
            unsigned banks, ssc;
            printf("X 0\n");
            char rch[8192], cmh[2048];
            if (sscanf(line, "B %u %u %8191s %2047s", &banks, &ssc, rch, cmh) != 4) {
                printf("E bad-boot\n");
                continue;
            }
            if (unhex(rch, rcb, sizeof rcb) < 0 || unhex(cmh, cmb, sizeof cmb) < 0) {
                printf("E bad-hex\n");
                continue;
            }
            boot_case(banks, ssc, rcb, cmb);
        } else if (line[0] == 'H') {
            unsigned r0, r1, r2, r3;
            printf("X 1\n");
            if (sscanf(line, "H %u %u %u %u", &r0, &r1, &r2, &r3) != 4) {
                printf("E bad-holder\n");
                continue;
            }
            holder_case(r0, r1, r2, r3);
        } else if (line[0] == 'I') {
            unsigned a, b, c, d;
            printf("X 2\n");
            if (sscanf(line, "I %u %u %u %u", &a, &b, &c, &d) != 4) {
                printf("E bad-irq\n");
                continue;
            }
            irq_case(a, b, c, d);
        }
        fflush(stdout);
    }
    return 0;
}

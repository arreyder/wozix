/* A2-1259 svc_inetd_auto harness (ROCK Slice 33): drives the pinned A2-1246
 * guest code -- apps/maux/service.c (ENABLE_INETD=AUTO boot rule, the
 * SVC_INETD_PROBE_PORT ksock_listen probe, and the service argv contract),
 * apps/maux/inetd_conf.h (the high-bit/CR parser) and a transcription of the
 * W5100 ls_listen port-0 guard -- over a script of hex cases.
 *
 * Input, one line per case:
 *   C <banks> <chip> <rc.conf-hex> <cmdline-hex> <inetd.conf-hex>
 * Output per case:
 *   C <banks> <chip>
 *   R <rc_conf_parse rc>
 *   L <effective boot runlevel>
 *   D <probe rc> <probe armed port> <probe closed> <probe errno>
 *   G <ksock_listen(0) rc> <errno> <armed>
 *   I <inetd_parse rc> <error text or ->
 *   i <n>            (success only)
 *   t <port> <prog> <nargs> <args...>
 *   B <nspawns>      (the boot spawn sequence, best-effort /bin/logger hidden)
 *   S <argv...>
 *   A <name> <nargs> <argv...>   (one per service_names entry)
 */
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "kstat.h"
#include "inetd_conf.h"
#include "w5100.h"

static int g_banks;
static char g_dir[64];

/* The guest branch's maux calls this harness has to supply. */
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
int ksock_listen(unsigned port)
{
    return w5_listen(port);
}

/* Launch recorder: the boot decision is observed as the argv list of the
 * spawned services; a non-zero return is the "pid" the pid file records.
 * Fake pids are far above any real one, so a stale pid file never reads as
 * alive and every start spawns again. */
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
int sia_close(int fd);
#define waitpid sia_waitpid
#define close sia_close
#define main service_main_unused
#include "service.c"
#undef main
#undef close
#undef waitpid

static int g_probe_closed;

int sia_close(int fd)
{
    if (w5_armed && fd == w5_last_fd)
        g_probe_closed = 1;
    return close(fd);
}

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

#ifndef SIA_BUILD_TAG
#define SIA_BUILD_TAG "?"
#endif

int main(void)
{
    char line[16384];
    unsigned char rcb[4096], cmb[1024], icb[8192];

    printf("K %s\n", SIA_BUILD_TAG);

    snprintf(g_dir, sizeof g_dir, "/tmp/a2siaXXXXXX");
    if (!mkdtemp(g_dir))
        return 2;

    while (fgets(line, (int)sizeof line, stdin)) {
        unsigned banks, chip;
        char rch[8192], cmh[2048], ich[16384];
        char path[160], err_buf[64];
        struct rc_conf c;
        struct inetd_conf ic;
        const char *err = 0;
        int rrc, prc, perr, irc, i, j, g, ge;

        if (line[0] != 'C')
            continue;
        if (sscanf(line, "C %u %u %8191s %2047s %16383s", &banks, &chip, rch, cmh, ich) != 5) {
            printf("E bad-case\n");
            continue;
        }
        if (unhex(rch, rcb, sizeof rcb) < 0 || unhex(cmh, cmb, sizeof cmb) < 0 ||
            unhex(ich, icb, sizeof icb) < 0) {
            printf("E bad-hex\n");
            continue;
        }
        g_banks = (int)banks;
        w5_chip = (int)chip;

        snprintf(path, sizeof path, "%s/rc.conf", g_dir);
        { FILE *f = fopen(path, "w"); if (!f) return 2; fwrite(rcb, 1, strlen((char *)rcb), f); fclose(f); }
        snprintf(path, sizeof path, "%s/cmdline", g_dir);
        { FILE *f = fopen(path, "w"); if (!f) return 2; fwrite(cmb, 1, strlen((char *)cmb), f); fclose(f); }
        if (rc_set_run_dir(g_dir) != 0) {
            printf("E bad-run-dir\n");
            continue;
        }
        snprintf(err_buf, sizeof err_buf, "%s/cmdline", g_dir);
        boot_cmdline_path = err_buf;

        snprintf(path, sizeof path, "%s/rc.conf", g_dir);
        rrc = read_conf_file(path, &c);
        printf("C %u %u\nR %d\n", banks, chip, rrc);
        if (rrc != 0)
            continue;
        printf("L %d\n", boot_runlevel(&c));

        w5_reset();
        perr = 0;
        g_probe_closed = 0;
        prc = svc_boot_chip();
        if (prc < 0)
            perr = errno;
        printf("D %d %u %d %d\n", prc, w5_armed_port, g_probe_closed, prc < 0 ? perr : 0);

        w5_reset();
        g_probe_closed = 0;
        g = ksock_listen(0);
        ge = (g < 0) ? errno : 0;
        printf("G %d %d %u %d\n", g, ge, w5_armed_port, g_probe_closed);

        w5_reset();
        g = ksock_listen((unsigned)SVC_INETD_PROBE_PORT);
        ge = (g < 0) ? errno : 0;
        printf("Q %d %d %u\n", g, ge, w5_armed_port);
        if (g >= 0)
            close(g);

        irc = inetd_parse((const char *)icb, &ic, &err);
        printf("I %d %s\n", irc, err ? err : "-");
        if (irc == 0) {
            printf("i %d\n", ic.n);
            for (i = 0; i < ic.n; ++i) {
                printf("t %u %s %d", ic.svc[i].port, ic.svc[i].prog, ic.svc[i].nargs);
                for (j = 0; j < ic.svc[i].nargs; ++j)
                    printf(" %s", ic.svc[i].args[j]);
                printf("\n");
            }
        }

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
        fflush(stdout);
    }
    return 0;
}

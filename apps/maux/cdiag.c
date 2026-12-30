/* cdiag -- standalone native maux physical commissioning diagnostic utility.
 *
 * Covers hardware/runtime checks complementary to bankprobe/ramtest/cbank/
 * cpipeleak/filestress/polltest/ctrunc:
 *   1. CPU & processor flags (reusing Agent 1's secondary-emulator probe.s
 *      RMW abs,X page-crossing + CMOS BCD ADC/SBC + 65C02 opcodes).
 *   2. Language Card switching & retention under maux (Bank 1 vs Bank 2
 *      $C083/$C08B isolation + $D000/$E000/$FE00 retention across syscalls
 *      and scheduler preemption + child-bank LC isolation across fork()).
 *   3. Software & hardware stack integrity (TSX + __rc0/__rc1 depth, canary
 *      preservation across recursion + usleep, exact SP restoration).
 *   4. Preemptive timer tick progress (requires mode 1 Mouse or mode 2 MB VIA;
 *      cooperative mode 3 fails by default; --allow-coop-timer withholds
 *      acceptance with exit code 2).
 *   5. Serial / 6551 ACIA readiness:
 *      - Default (no -s): strictly read-only optional observation.
 *      - Active (-s): requires SYS_NET present, acquires NET_LOCK (refuses
 *        to touch ACIA if owned by another process), skips NET_INIT if an
 *        active/preconfigured session is already present (preserving baud &
 *        command registers and not dropping a DATA byte), initializes 9600 8N1
 *        only when idle & unconfigured, verifies readback, and releases lock.
 *
 * Usage: cdiag [-s] [--allow-coop-timer] [--pool]
 */

#include "cli_help.h"
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include "kstat.h"
#include "maux.h"

extern uint8_t cdiag_cpu_probe(void);
extern uint8_t cdiag_lc_bank_probe(uint8_t b2_val, uint8_t b1_val);
extern uint8_t cdiag_hw_sp(void);
extern uint16_t cdiag_sw_sp(void);
extern uint8_t cdiag_flags[16];
extern uint8_t cdiag_vals[16];

static unsigned checks, fails, withheld;
static unsigned g_timer_mode, g_banks_free, g_banks_total, g_pool_total;
static int g_serial_slot = -1; /* -1=ro, 0=missing/busy, 1..7=SSC slot */
static const char *g_serial_mode = "ro";

static void chk(int ok, const char *name)
{
    ++checks;
    if (!ok) {
        ++fails;
        printf("FAIL:%s\n", name);
    }
}

/* ---- 1. CPU & processor flags (reusing Agent 1 probe.s expectations) ---- */
static void check_cpu(void)
{
    static const uint8_t exp_val[11] = {
        0x02, 0x40, 0x02, 0x40,
        0x02, 0x40, 0x02, 0x40,
        0x82, 0x80, 0x81
    };
    static const uint8_t exp_flg[11] = {
        0x01, 0x01, 0x01, 0x01,
        0x01, 0x01, 0x01, 0x01,
        0x80, 0x80, 0x80
    };
    uint8_t rc = cdiag_cpu_probe();
    unsigned i;
    int rmw_ok = 1;

    chk(rc == 0, "cpu-65c02-ops");
    for (i = 0; i < 11; ++i) {
        if (cdiag_vals[i] != exp_val[i] || cdiag_flags[i] != exp_flg[i])
            rmw_ok = 0;
    }
    chk(rmw_ok, "cpu-rmw-absx");
    /* CMOS BCD ADC: $49 + $51 = $00, D=1($08), Z=1($02), C=1($01), N=0($00) */
    chk(cdiag_vals[11] == 0x00 && (cdiag_flags[11] & 0x8B) == 0x0B, "cpu-bcd-adc");
    /* CMOS BCD SBC: $50 - $25 = $25, D=1($08), C=1($01), Z=0, N=0 */
    chk(cdiag_vals[12] == 0x25 && (cdiag_flags[12] & 0x8B) == 0x09, "cpu-bcd-sbc");
    printf("CPU: ops=%u rmw=%s bcd_adc=%02X/%02X bcd_sbc=%02X/%02X\n",
           (unsigned)rc, rmw_ok ? "OK" : "BAD",
           (unsigned)cdiag_vals[11], (unsigned)cdiag_flags[11],
           (unsigned)cdiag_vals[12], (unsigned)cdiag_flags[12]);
}

/* ---- 2. Language Card switching & retention under maux ---- */
static void check_lc(void)
{
    volatile uint8_t *p_d0 = (volatile uint8_t *)0xD000;
    volatile uint8_t *p_e0 = (volatile uint8_t *)0xE000;
    volatile uint8_t *p_fe = (volatile uint8_t *)0xFE00;
    uint8_t rc, i;
    int ret_ok = 1, fork_ok = 1;
    pid_t pid;
    int st = 0;

    rc = cdiag_lc_bank_probe(0xA5, 0x5A);
    chk(rc == 0, "lc-bank1-bank2");

    for (i = 0; i < 64; ++i) {
        p_d0[i] = (uint8_t)(0xA0 ^ i);
        p_e0[i] = (uint8_t)(0x55 ^ i);
        p_fe[i] = (uint8_t)(0xC3 ^ i);
    }

    usleep(60000UL);

    for (i = 0; i < 64; ++i) {
        if (p_d0[i] != (uint8_t)(0xA0 ^ i) ||
            p_e0[i] != (uint8_t)(0x55 ^ i) ||
            p_fe[i] != (uint8_t)(0xC3 ^ i))
            ret_ok = 0;
    }
    chk(ret_ok, "lc-sleep-retain");

    pid = fork();
    if (pid == 0) {
        for (i = 0; i < 64; ++i) {
            p_d0[i] = 0xEE;
            p_e0[i] = 0xDD;
            p_fe[i] = 0xCC;
        }
        _exit(0);
    } else if (pid > 0) {
        waitpid(pid, &st, 0);
        for (i = 0; i < 64; ++i) {
            if (p_d0[i] != (uint8_t)(0xA0 ^ i) ||
                p_e0[i] != (uint8_t)(0x55 ^ i) ||
                p_fe[i] != (uint8_t)(0xC3 ^ i))
                fork_ok = 0;
        }
        chk(fork_ok && WIFEXITED(st) && WEXITSTATUS(st) == 0, "lc-fork-isolate");
    } else {
        fork_ok = 0;
        chk(0, "lc-fork-spawn");
    }
    printf("LC: bank12=%u retain=%s fork_iso=%s\n",
           (unsigned)rc, ret_ok ? "OK" : "BAD", fork_ok ? "OK" : "BAD");
}

/* ---- 3. Software & hardware stack integrity ---- */
static uint8_t min_hw_sp;
static uint16_t min_sw_sp;

__attribute__((noinline))
static unsigned recurse_stack(unsigned depth)
{
    volatile uint8_t guard[32];
    uint8_t hsp = cdiag_hw_sp();
    uint16_t ssp = cdiag_sw_sp();
    unsigned i, sum = 0;

    if (hsp < min_hw_sp)
        min_hw_sp = hsp;
    if (ssp < min_sw_sp)
        min_sw_sp = ssp;

    for (i = 0; i < 32; ++i)
        guard[i] = (uint8_t)(depth * 17u + i);

    if (depth == 4)
        usleep(20000UL);

    if (depth > 0)
        sum = recurse_stack(depth - 1);

    for (i = 0; i < 32; ++i) {
        if (guard[i] != (uint8_t)(depth * 17u + i))
            return 0xFFFFu;
        sum += guard[i];
    }
    return sum;
}

static void check_stacks(void)
{
    uint8_t h0 = cdiag_hw_sp(), h1;
    uint16_t s0 = cdiag_sw_sp(), s1;
    unsigned res;

    min_hw_sp = h0;
    min_sw_sp = s0;
    res = recurse_stack(10);
    h1 = cdiag_hw_sp();
    s1 = cdiag_sw_sp();

    chk(res != 0xFFFFu, "stack-canary");
    chk(h1 == h0, "stack-hw-restore");
    chk(s1 == s0, "stack-sw-restore");
    chk(min_hw_sp < h0 && (unsigned)(h0 - min_hw_sp) >= 20u, "stack-hw-depth");
    chk(min_sw_sp < s0 && (unsigned)(s0 - min_sw_sp) >= 320u, "stack-sw-depth");

    printf("STACK: hw=%02X->%02X(used=%uB) sw=%04X->%04X(used=%uB)\n",
           (unsigned)h0, (unsigned)min_hw_sp, (unsigned)(h0 - min_hw_sp),
           (unsigned)s0, (unsigned)min_sw_sp, (unsigned)(s0 - min_sw_sp));
}

/* ---- 4. Preemptive timer & interrupt progress (A2-006 Finding 5) ---- */
static void check_timer(int allow_coop)
{
    struct maux_tickinfo t0, t1;
    struct maux_kstat_sys k0, k1;
    unsigned long dt;
    int r0 = maux_tick(&t0);
    int ks = maux_kstat_sys(&k0);
    int preemptive;

    usleep(100000UL); /* ~6 ticks at 60 Hz */
    if (r0 == 0)
        r0 = maux_tick(&t1);
    if (ks == 0)
        ks = maux_kstat_sys(&k1);

    dt = (r0 == 0) ? (t1.ticks - t0.ticks) : 0;
    preemptive = (t0.mode == 1 || t0.mode == 2);

    chk(r0 == 0, "tick-syscall");
    if (preemptive) {
        chk(1, "timer-preemptive");
        chk(dt >= 3UL && dt <= 60UL, "tick-progress");
    } else if (t0.mode == 3 && allow_coop) {
        ++withheld;
        printf("WITHHELD:timer-cooperative (mode=3; preemptive timer required for acceptance)\n");
    } else {
        chk(0, "timer-preemptive");
        chk(0, "tick-progress");
    }

    g_timer_mode = (unsigned)t0.mode;
    g_banks_free = (ks == 0) ? (unsigned)k1.banks_free : 0u;
    g_banks_total = (ks == 0) ? (unsigned)k1.banks_total : 0u;
    g_pool_total = (ks == 0) ? (unsigned)k1.pool_total : 0u;
    printf("TIMER: mode=%u(%s) dt=%lu sw_delta=%lu banks=%u/%u pool=%u\n",
           g_timer_mode, preemptive ? "preempt" : "coop", dt,
           (ks == 0) ? (k1.switches - k0.switches) : 0UL,
           g_banks_free, g_banks_total, g_pool_total);
}

/* ---- 5. Serial / 6551 ACIA readiness (A2-006 Findings 3 & 4) ---- */
#define SYS_NET    28
#define NET_INIT   0
#define NET_AVAIL  1
#define NET_LOCK   2
#define NET_UNLOCK 3
#define NET_STATS  5

/* Passive read-only Pascal 1.1 SSC slot lookup (slots 1..7; skips S3 unless
 * SLOTC3ROM is enabled; deselects $C800 via $CFFF). Returns slot 1..7 or 0. */
static int find_ssc_slot_ro(void)
{
    unsigned s;
    int found = 0;
    if ((*(volatile unsigned char *)0xC015) & 0x80)
        return 0; /* INTCXROM active: cannot passively scan slot ROMs */
    for (s = 1; s <= 7; ++s) {
        volatile unsigned char *rom;
        if (s == 3 && !((*(volatile unsigned char *)0xC017) & 0x80))
            continue; /* internal 80-col ROM active: avoid $C3xx */
        rom = (volatile unsigned char *)(0xC000u + (s << 8));
        if (rom[0x05] == 0x38 && rom[0x07] == 0x18 &&
            rom[0x0B] == 0x01 && rom[0x0C] == 0x31) {
            found = (int)s;
            break;
        }
    }
    (void)(*(volatile unsigned char *)0xCFFF);
    return found;
}

static void net_unlock(void)
{
    unsigned char parm[6];
    memset(parm, 0, sizeof parm);
    parm[0] = NET_UNLOCK;
    (void)maux_syscall_a(SYS_NET, parm);
}

static void check_serial(int probe_init)
{
    unsigned char parm[6], sb[7];
    unsigned r, irqs, ovr, drp;
    int avail = -1, slot = 0;
    unsigned char lock_pid;

    memset(parm, 0, sizeof parm);
    memset(sb, 0, sizeof sb);
    parm[0] = NET_STATS;
    parm[2] = (unsigned char)(unsigned)sb;
    parm[3] = (unsigned)sb >> 8;
    r = maux_syscall_a(SYS_NET, parm);
    if (r & 0x100) {
        g_serial_slot = 0;
        if (probe_init) {
            g_serial_mode = "missing";
            chk(0, "serial-present");
            printf("SERIAL: FAIL SYS_NET unavailable (err=%02X)\n", r & 0xFF);
        } else {
            g_serial_mode = "ro-unavail";
            printf("SERIAL(opt): ro SYS_NET unavailable (err=%02X)\n", r & 0xFF);
        }
        return;
    }

    irqs = sb[0] | ((unsigned)sb[1] << 8);
    ovr  = sb[2] | ((unsigned)sb[3] << 8);
    drp  = sb[4] | ((unsigned)sb[5] << 8);
    lock_pid = sb[6];

    memset(parm, 0, sizeof parm);
    parm[0] = NET_AVAIL;
    r = maux_syscall_a(SYS_NET, parm);
    if (!(r & 0x100))
        avail = (int)(r & 0xFF);

    if (!probe_init) {
        g_serial_slot = -1;
        g_serial_mode = "ro";
        printf("SERIAL(opt): ro avail=%d irqs=%u ovr=%u drp=%u lock=%u\n",
               avail, irqs, ovr, drp, (unsigned)lock_pid);
        return;
    }

    /* Active -s requested: honor existing serial ownership via NET_LOCK */
    if (lock_pid != 0) {
        g_serial_slot = 0;
        g_serial_mode = "busy";
        chk(0, "serial-unowned");
        printf("SERIAL: FAIL busy (lock_pid=%u); NET_INIT refused\n",
               (unsigned)lock_pid);
        return;
    }

    memset(parm, 0, sizeof parm);
    parm[0] = NET_LOCK;
    r = maux_syscall_a(SYS_NET, parm);
    if (r & 0x100) {
        g_serial_slot = 0;
        g_serial_mode = "busy";
        chk(0, "serial-lock");
        printf("SERIAL: FAIL NET_LOCK denied (err=%02X); NET_INIT refused\n",
               r & 0xFF);
        return;
    }

    /* Check whether serial is already active/configured before touching ACIA */
    slot = find_ssc_slot_ro();
    if (slot >= 1 && slot <= 7) {
        volatile unsigned char *acia =
            (volatile unsigned char *)(0xC088u + (unsigned)slot * 16u);
        unsigned char st = acia[1];
        unsigned char cmd = acia[2];
        unsigned char ctl = acia[3];
        if (irqs > 0 || avail > 0 || (cmd & 0x01)) {
            g_serial_slot = slot;
            g_serial_mode = "preserved";
            chk(ctl != 0, "serial-active-ctl");
            net_unlock();
            printf("SERIAL: slot=%d st=%02X cmd=%02X ctl=%02X avail=%d irqs=%u (active-preserved; NET_INIT skipped)\n",
                   slot, (unsigned)st, (unsigned)cmd, (unsigned)ctl, avail, irqs);
            return;
        }
    } else if (irqs > 0 || avail > 0) {
        /* Active traffic observed but slot ROM masked; refuse reprogramming */
        g_serial_slot = 0;
        g_serial_mode = "active-ro";
        chk(1, "serial-active-preserved");
        net_unlock();
        printf("SERIAL: active session detected (irqs=%u avail=%d); NET_INIT skipped\n",
               irqs, avail);
        return;
    }

    /* Idle, unowned, unconfigured: safe to run NET_INIT 9600 8N1 */
    memset(parm, 0, sizeof parm);
    parm[0] = NET_INIT;
    parm[1] = 0x1E; /* 9600 8N1 */
    r = maux_syscall_a(SYS_NET, parm);
    if (!(r & 0x100)) {
        slot = (int)(r & 0xFF);
        if (slot >= 1 && slot <= 7) {
            volatile unsigned char *acia =
                (volatile unsigned char *)(0xC088u + (unsigned)slot * 16u);
            unsigned char st = acia[1];
            unsigned char cmd = acia[2];
            unsigned char ctl = acia[3];
            g_serial_slot = slot;
            g_serial_mode = "init";
            chk(ctl == 0x1E, "serial-ctl-readback");
            net_unlock();
            printf("SERIAL: slot=%d st=%02X(TDRE=%u DSR=%u DCD=%u) cmd=%02X ctl=%02X avail=%d irqs=%u ovr=%u drp=%u\n",
                   slot, (unsigned)st,
                   (st & 0x10) ? 1u : 0u,
                   (st & 0x20) ? 0u : 1u,
                   (st & 0x40) ? 0u : 1u,
                   (unsigned)cmd, (unsigned)ctl, avail, irqs, ovr, drp);
            return;
        }
    }

    net_unlock();
    g_serial_slot = 0;
    g_serial_mode = "missing";
    chk(0, "serial-init");
    printf("SERIAL: FAIL no SSC detected (err=%02X) avail=%d irqs=%u\n",
           r & 0xFF, avail, irqs);
}

int main(int argc, char **argv)
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        fprintf(stderr, "usage: cdiag [--pool] [-s|--serial] [--allow-coop-timer]\n");
        return 0;
    }
    int probe_serial = 0, allow_coop = 0, i;
    const char *status_str;

    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--pool") == 0) {
            struct maux_kstat_sys ks;
            if (maux_kstat_sys(&ks) == 0)
                printf("%u\n", (unsigned)ks.pool_total);
            else
                printf("0\n");
            return 0;
        }
        if (strcmp(argv[i], "-s") == 0 || strcmp(argv[i], "--serial") == 0)
            probe_serial = 1;
        if (strcmp(argv[i], "--allow-coop-timer") == 0)
            allow_coop = 1;
    }

    check_cpu();
    check_lc();
    check_stacks();
    check_timer(allow_coop);
    check_serial(probe_serial);

    if (fails)
        status_str = "FAIL";
    else if (withheld)
        status_str = "WITHHELD";
    else
        status_str = "OK";

    printf("CDIAG_KV status=%s pass=%u/%u wh=%u tm=%u bnk=%u/%u pl=%u ser=%s:%d\n",
           status_str, checks - fails, checks, withheld,
           g_timer_mode, g_banks_free, g_banks_total, g_pool_total,
           g_serial_mode, g_serial_slot > 0 ? g_serial_slot : 0);
    printf("CDIAG %s %u/%u\n", status_str, checks - fails, checks);
    if (fails)
        return 1;
    if (withheld)
        return 2;
    return 0;
}

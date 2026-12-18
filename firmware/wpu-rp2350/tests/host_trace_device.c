/* host_trace_device.c — device-side harness for the wpuctl trace e2e.
 *
 * Acts as the WPU card: serves the real WSP protocol (wpu_proto +
 * WSP_SVC_TRACE) over pipes to the host-compiled /bin/wpuctl binary
 * (apps/maux/wpuctl.c built with -DWCTL_HOST_PIPE: WSP bytes on fd 3/4,
 * stdout stays human-readable).  Between guest invocations it runs a
 * real hand-assembled 65C02 program on the vendored cycle-stepped
 * vrEmu6502 core (the a2emu65 core) and taps every bus cycle into the
 * trace service, so the workflow is exactly:
 *
 *   wpuctl trace arm [--sync]  ->  (65C02 capture)  ->  status
 *   ->  drain <out.a2tr>  ->  reset
 *
 * The harness then compares the guest-drained file with a direct
 * a2f_capture_serialize() of the service ring and requires
 * a2f_trace_check() == OK, including one IRQ/RTI frame.  A malformed
 * option run (`trace arm --io bogus`) must exit 2.
 *
 * usage: host_trace_device <wpuctl-binary> <outdir>
 * Writes <outdir>/drained.a2tr and <outdir>/expected.a2tr.
 */
#define VR_EMU_6502_STATIC
#include "vrEmu6502.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "wpu_abi.h"
#include "wpu_bsp.h"
#include "wpu_trace_svc.h"
#include "wpu_rp2350_bridge.h"
#include "a2fpga_capture.h"
#include "a2fpga_replay.h"
#include "../../wpu-fpga/test/vr6502_fixture.h"

static int checks = 0, failures = 0;
#define CHECK(cond)                                                          \
    do {                                                                     \
        checks++;                                                            \
        if (!(cond)) {                                                       \
            failures++;                                                      \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
        }                                                                    \
    } while (0)

/* --- device state ------------------------------------------------------- */
static uint8_t g_rx_storage[2048], g_tx_storage[2048];
static wpu_ring_t g_rx, g_tx;
static wpu_proto_t g_proto;
static a2f_event_t g_store[4096];
static wpu_trace_svc_t g_svc;
static uint8_t g_arena[16384];
static wpu_bridge_t g_bridge;

/* --- 65C02 fixture (same program as test_wpu_trace_wsp.c) --------------- */
static uint8_t g_mem[65536];
static uint32_t g_cycle;
static VrEmu6502 *g_cpu;
static int g_irq_arm;
static int g_irq_raised;
static int g_rti_seen;
static uint32_t g_rti_cycle;

/* Body only; vr6502_fixture_load() prepends the deterministic P/SP
 * prologue at $0300 and entry is $0306 (see vr6502_fixture.h). */
static const uint8_t g_prog[] = {
    0xA9, 0x10, 0x8D, 0x30, 0xC0, 0xA9, 0x00, 0x8D, 0x00, 0x20,
    0xA2, 0x05, 0xBD, 0x00, 0xC0, 0x9D, 0x10, 0x20, 0xCA, 0xD0, 0xF7,
    0x58, 0x4C, 0x1C, 0x03
};

static const uint8_t g_handler[] = {0x48, 0xAD, 0x00, 0xC4, 0x8D, 0x20,
                                    0x20, 0x68, 0x40};

static void tap(uint16_t addr, uint8_t data, int is_write)
{
    uint8_t flags = 0;

    if (g_cpu == NULL) {
        return;
    }
    if (is_write) {
        flags |= A2F_FLAG_WRITE;
    } else if (vrEmu6502GetOpcodeCycle(g_cpu) == 0 &&
               addr == vrEmu6502GetCurrentOpcodeAddr(g_cpu)) {
        flags |= A2F_FLAG_SYNC;
    }
    if (addr >= 0xC000u && addr <= 0xCFFFu) {
        flags |= A2F_FLAG_IOSEL;
    }
    if (addr >= 0xC400u && addr <= 0xC4FFu) {
        flags |= A2F_FLAG_DEVSEL;
    }
    if (*vrEmu6502Int(g_cpu) == IntRequested) {
        flags |= A2F_FLAG_IRQ;
    }
    wpu_trace_svc_push(&g_svc, g_cycle, addr, data, flags);

    if (!is_write && (flags & A2F_FLAG_SYNC) != 0) {
        if (data == 0x58u) {
            g_irq_arm = 1;
        }
        if (data == 0x40u) {
            g_rti_seen = 1;
            g_rti_cycle = g_cycle;
        }
    }
}

static uint8_t bus_read(uint16_t addr, bool isDbg)
{
    uint8_t v;

    if (addr == 0xC400u) {
        v = 0x5Au;
        if (!isDbg && g_cpu != NULL &&
            *vrEmu6502Int(g_cpu) == IntRequested) {
            *vrEmu6502Int(g_cpu) = IntCleared;
        }
    } else if ((addr & 0xFF00u) == 0xC000u) {
        v = (addr == 0xC000u) ? 0xB3u : 0x00u;
    } else {
        v = g_mem[addr];
    }
    if (!isDbg) {
        tap(addr, v, 0);
    }
    return v;
}

static void bus_write(uint16_t addr, uint8_t val)
{
    if ((addr & 0xF000u) != 0xC000u) {
        g_mem[addr] = val;
    }
    tap(addr, val, 1);
}

static void fixture_run(void)
{
    uint32_t i;

    memset(g_mem, 0, sizeof(g_mem));
    /* body is copied by vr6502_fixture_load below (prologue + body) */
    memcpy(g_mem + 0x0400, g_handler, sizeof(g_handler));
    g_mem[0xFFFE] = 0x00u;
    g_mem[0xFFFF] = 0x04u;
    g_cycle = 0;
    g_irq_arm = 0;
    g_irq_raised = 0;
    g_rti_seen = 0;
    g_rti_cycle = 0;

    g_cpu = vrEmu6502New(CPU_W65C02, bus_read, bus_write);
    vrEmu6502SetPC(
        g_cpu, vr6502_fixture_load(g_mem, 0x0300, g_prog, sizeof(g_prog)));
    for (i = 0; i < 4000u; i++) {
        g_cycle = i;
        if (g_irq_arm && !g_irq_raised) {
            *vrEmu6502Int(g_cpu) = IntRequested;
            g_irq_raised = 1;
            g_irq_arm = 0;
        }
        vrEmu6502Tick(g_cpu);
        if (g_rti_seen && g_cycle > g_rti_cycle + 24u) {
            break;
        }
    }
    vrEmu6502Destroy(g_cpu);
    g_cpu = NULL;
}

/* --- guest serving (pipes) ---------------------------------------------- */

static int serve_guest(const char *bin, char *const *argv, int expect_rc)
{
    int to_dev[2], from_dev[2];
    pid_t pid;
    int status = 0, rc;

    if (pipe(to_dev) != 0 || pipe(from_dev) != 0) {
        return -1;
    }
    pid = fork();
    if (pid < 0) {
        return -1;
    }
    if (pid == 0) {
        /* Move the ends above the fixed fds before closing anything so
         * the child's fd 3/4 land on the right pipe ends regardless of
         * the numbers pipe() happened to allocate. */
        int wh = fcntl(to_dev[1], F_DUPFD, 10);
        int rh = fcntl(from_dev[0], F_DUPFD, 10);
        if (wh < 0 || rh < 0) {
            _exit(127);
        }
        close(to_dev[0]);
        close(to_dev[1]);
        close(from_dev[0]);
        close(from_dev[1]);
        if (dup2(wh, 3) < 0 || dup2(rh, 4) < 0) {
            _exit(127);
        }
        close(wh);
        close(rh);
        execv(bin, argv);
        _exit(127);
    }
    close(to_dev[1]);
    close(from_dev[0]);
    for (;;) {
        uint8_t b;
        ssize_t n = read(to_dev[0], &b, 1);
        if (n <= 0) {
            break;
        }
        wpu_proto_feed(&g_proto, b, &g_tx);
        while (wpu_ring_count(&g_tx) > 0u) {
            uint8_t out;
            if (wpu_ring_read(&g_tx, &out, 1) != 1u) {
                break;
            }
            if (write(from_dev[1], &out, 1) != 1) {
                break;
            }
        }
    }
    close(to_dev[0]);
    close(from_dev[1]);
    (void)waitpid(pid, &status, 0);
    rc = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    checks++;
    if (rc != expect_rc) {
        failures++;
        printf("FAIL serve_guest: exit %d want %d (argv[3]=%s)\n", rc,
               expect_rc, argv[3] != NULL ? argv[3] : "?");
    }
    return rc;
}

static int write_file(const char *path, const uint8_t *buf, size_t len);
static int read_file(const char *path, uint8_t *buf, size_t cap, size_t *len);

/* A2-1598: real `wpuctl exec --file` runs — 512/1024/4096 B staged over
 * EXEC_BEGIN/CHUNK/END (the guest reads in bounded chunks); the oversize
 * file must be refused client-side with a clean exit 1. */
static void stream_session(const char *bin, const char *sum,
                           const char *crc, const char *p512,
                           const char *p1024, const char *p4096,
                           const char *pbig, const char *rle_dec,
                           const char *rle_comp, const char *adler,
                           const char *rle_comp_mod, const char *raw1008,
                           const char *raw4092, const char *comp4092,
                           const char *outdir)
{
    char out4096[512], out252[512], out253[512], out_bad[512], rle_out[512];
    char comp_out[512], comp4k[512], raw4k[512], bad0[512], bad4097[512];
    char p252[512], p253[512];
    uint8_t tmp[512];
    size_t tlen = 0u;

    snprintf(out4096, sizeof out4096, "%s/out4096.bin", outdir);
    snprintf(out252, sizeof out252, "%s/out252.bin", outdir);
    snprintf(out253, sizeof out253, "%s/out253.bin", outdir);
    snprintf(out_bad, sizeof out_bad, "%s/out_bad.bin", outdir);
    snprintf(rle_out, sizeof rle_out, "%s/rle_out.bin", outdir);
    snprintf(comp_out, sizeof comp_out, "%s/comp_out.bin", outdir);
    snprintf(comp4k, sizeof comp4k, "%s/comp4k.bin", outdir);
    snprintf(raw4k, sizeof raw4k, "%s/raw4k.bin", outdir);
    snprintf(bad0, sizeof bad0, "%s/bad0.bin", outdir);
    snprintf(bad4097, sizeof bad4097, "%s/bad4097.bin", outdir);
    /* Boundary inputs: --out uses out_len = in_len, so 252/253 B inputs
     * exercise the inline/staged split. */
    snprintf(p252, sizeof p252, "%s/p252.bin", outdir);
    snprintf(p253, sizeof p253, "%s/p253.bin", outdir);
    if (read_file(p512, tmp, sizeof tmp, &tlen) == 0 && tlen >= 253u) {
        (void)write_file(p252, tmp, 252u);
        (void)write_file(p253, tmp, 253u);
    }

    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"load", (char *)sum, NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"exec", (char *)"0xA250", (char *)"--file",
                     (char *)p512, NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"exec", (char *)"0xA250", (char *)"--file",
                     (char *)p1024, NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"exec", (char *)"0xA250", (char *)"--file",
                     (char *)p4096, NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"unload", (char *)"0xA250", NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"load", (char *)crc, NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"exec", (char *)"0xA252", (char *)"--file",
                     (char *)p1024, NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"unload", (char *)"0xA252", NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"load", (char *)sum, NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"exec", (char *)"0xA250", (char *)"--file",
                     (char *)pbig, NULL};
        serve_guest(bin, a, 1);
    }

    /* A2-1602: staged output over the real CLI.  The length-aware sum
     * leaves the staged input in place, so --out is byte-identical to the
     * input; 252 stays inline, 253/4096 drain via EXEC_READ. */
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"exec", (char *)"0xA250", (char *)"--out",
                     out252, (char *)"--file", p252, NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"exec", (char *)"0xA250", (char *)"--out",
                     out253, (char *)"--file", p253, NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"exec", (char *)"0xA250", (char *)"--out",
                     out4096, (char *)"--file", (char *)p4096, NULL};
        serve_guest(bin, a, 0);
    }

    /* Bridge-side rejection through the CLI: adler32's mem_ceiling is
     * 2048, so a 4096 B staged run must fail and write nothing. */
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"load", (char *)adler, NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"exec", (char *)"0xA260", (char *)"--out",
                     out_bad, (char *)"--file", (char *)p4096, NULL};
        serve_guest(bin, a, 1);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"unload", (char *)"0xA260", NULL};
        serve_guest(bin, a, 0);
    }

    /* A2-1607 unpadded variable-length transforms: the module reports the
     * actual produced length, which differs from in_len and max_out. */
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"load", (char *)rle_comp_mod, NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"exec", (char *)"0xA261", (char *)"--out",
                     comp_out, (char *)"--out-len", (char *)"1024",
                     (char *)"--file", (char *)raw1008, NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"unload", (char *)"0xA261", NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"load", (char *)rle_dec, NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"exec", (char *)"0xA262", (char *)"--out",
                     rle_out, (char *)"--out-len", (char *)"3072",
                     (char *)"--file", (char *)rle_comp, NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"unload", (char *)"0xA262", NULL};
        serve_guest(bin, a, 0);
    }

    /* A2-1610 full 4 KiB round-trip: 4092 B raw -> 512 B -> 4092 B. */
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"load", (char *)rle_comp_mod, NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"exec", (char *)"0xA261", (char *)"--out",
                     comp4k, (char *)"--out-len", (char *)"4096",
                     (char *)"--file", (char *)raw4092, NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"unload", (char *)"0xA261", NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"load", (char *)rle_dec, NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"exec", (char *)"0xA262", (char *)"--out",
                     raw4k, (char *)"--out-len", (char *)"4092",
                     (char *)"--file", (char *)comp4092, NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"unload", (char *)"0xA262", NULL};
        serve_guest(bin, a, 0);
    }

    /* --out-len 0 / 4097 are rejected at parse time, no file created. */
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"exec", (char *)"0xA261", (char *)"--out",
                     bad0, (char *)"--out-len", (char *)"0",
                     (char *)"--file", (char *)raw4092, NULL};
        serve_guest(bin, a, 2);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"exec", (char *)"0xA261", (char *)"--out",
                     bad4097, (char *)"--out-len", (char *)"4097",
                     (char *)"--file", (char *)raw4092, NULL};
        serve_guest(bin, a, 2);
    }
}

/* A2-1597: three modules co-resident across the three bridge slots —
 * load all, list, exec each, unload/reload the middle, replace a
 * duplicate id, then capture + drain. */
static void multi_session(const char *bin, const char *sum, const char *xor,
                          const char *crc, const char *drained,
                          const char *expected)
{
    static uint8_t expbuf[65584];
    static uint8_t gotbuf[65584];
    size_t elen = 0u, glen = 0u;
    a2f_check_result_t res;
    a2f_replay_stats_t st;
    const char *in_hex = "313233343536373839";

    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"trace", (char *)"arm", NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"load", (char *)sum, NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"load", (char *)xor, NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"load", (char *)crc, NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"list", NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"exec", (char *)"0xA250", (char *)in_hex, NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"exec", (char *)"0xA251", (char *)in_hex, NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"exec", (char *)"0xA252", (char *)in_hex, NULL};
        serve_guest(bin, a, 0);
    }
    /* unload the middle slot, reload it, exec again */
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"unload", (char *)"0xA251", NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"list", NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"load", (char *)xor, NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"exec", (char *)"0xA251", (char *)in_hex, NULL};
        serve_guest(bin, a, 0);
    }
    /* duplicate id replaces in place: third load of sum, list still 3 */
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"load", (char *)sum, NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"list", NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"exec", (char *)"0xA250", (char *)in_hex, NULL};
        serve_guest(bin, a, 0);
    }
    fixture_run();
    CHECK(a2f_capture_count(&g_svc.cap) > 64u);
    CHECK(a2f_capture_serialize(&g_svc.cap, expbuf, sizeof(expbuf), &elen) == 0);
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"trace", (char *)"drain", (char *)drained, NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"trace", (char *)"reset", NULL};
        serve_guest(bin, a, 0);
    }
    CHECK(write_file(expected, expbuf, elen) == 0);
    CHECK(read_file(drained, gotbuf, sizeof(gotbuf), &glen) == 0);
    CHECK(glen == elen && elen > 0u && memcmp(gotbuf, expbuf, elen) == 0);
    res = a2f_trace_check(gotbuf, glen, NULL, &st);
    CHECK(res.code == A2F_CHECK_OK);
    CHECK(st.rti_fetches == 1u && st.irq_to_rti_valid == 1);
}

/* A2-1596: external .wmod session — arm, load from a packed file, capture
 * real 65C02 cycles while it is resident, list, exec, unload, drain. */
static void packed_session(const char *bin, const char *wmod,
                           const char *drained, const char *expected,
                           const char *mod_id)
{
    static uint8_t expbuf[65584];
    static uint8_t gotbuf[65584];
    size_t elen = 0u, glen = 0u;
    a2f_check_result_t res;
    a2f_replay_stats_t st;

    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"trace", (char *)"arm", NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"load", (char *)wmod, NULL};
        serve_guest(bin, a, 0);
    }
    fixture_run();
    CHECK(a2f_capture_count(&g_svc.cap) > 64u);
    CHECK(a2f_capture_serialize(&g_svc.cap, expbuf, sizeof(expbuf), &elen) == 0);
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"list", NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"exec", (char *)mod_id,
                     (char *)"313233343536373839", NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"unload", (char *)mod_id, NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"trace", (char *)"drain", (char *)drained, NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"trace", (char *)"reset", NULL};
        serve_guest(bin, a, 0);
    }

    CHECK(write_file(expected, expbuf, elen) == 0);
    CHECK(read_file(drained, gotbuf, sizeof(gotbuf), &glen) == 0);
    CHECK(glen == elen && elen > 0u && memcmp(gotbuf, expbuf, elen) == 0);
    res = a2f_trace_check(gotbuf, glen, NULL, &st);
    CHECK(res.code == A2F_CHECK_OK);
    CHECK(st.rti_fetches == 1u && st.irq_to_rti_valid == 1);
}

/* --- combined WSP_SVC_MOD + WSP_SVC_TRACE device (A2-1593) --------------
 * One proto, both services: the bridge hook is captured from
 * wpu_bridge_attach() and re-dispatched by a composite hook that sends
 * trace types to the trace service and module types to the bridge. */


typedef struct {
    wpu_proto_hook_fn bridge_hook;
    void *bridge_ctx;
} combined_ctx_t;

static combined_ctx_t g_combined;

static int combined_hook(void *ctx, wpu_proto_t *p, wpu_ring_t *tx,
                         uint8_t type, uint8_t seq, const uint8_t *pl,
                         uint16_t len)
{
    combined_ctx_t *c = (combined_ctx_t *)ctx;

    switch (type) {
    case WPU_TR_T_ARM:
    case WPU_TR_T_STATUS:
    case WPU_TR_T_DRAIN:
    case WPU_TR_T_RESET:
        return wpu_trace_svc_hook(&g_svc, p, tx, type, seq, pl, len);
    default:
        if (c->bridge_hook != NULL) {
            return c->bridge_hook(c->bridge_ctx, p, tx, type, seq, pl, len);
        }
        return 0;
    }
}

static void device_init_combined(void)
{
    memset(g_rx_storage, 0, sizeof(g_rx_storage));
    memset(g_tx_storage, 0, sizeof(g_tx_storage));
    CHECK(wpu_ring_init(&g_rx, g_rx_storage, sizeof(g_rx_storage)) == 0);
    CHECK(wpu_ring_init(&g_tx, g_tx_storage, sizeof(g_tx_storage)) == 0);
    wpu_proto_init(&g_proto, wpu_board_a2pico2());
    CHECK(wpu_trace_svc_init(&g_svc, g_store, 4096u) == 0);
    wpu_bridge_init(&g_bridge, g_arena, sizeof(g_arena), 0u);
    CHECK(wpu_bridge_attach(&g_bridge, &g_proto) == 0);
    g_combined.bridge_hook = g_proto.hook;
    g_combined.bridge_ctx = g_proto.hook_ctx;
    g_proto.hook = combined_hook;
    g_proto.hook_ctx = &g_combined;
    g_proto.hook_mask = WPU_BR_HOOK_MASK | WPU_TRACE_HOOK_MASK;
}

/* One combined session: arm -> module load (WSP_SVC_MOD) -> real 65C02
 * capture -> module exec -> unload -> status -> drain -> reset. */
static void combined_session(const char *bin, const char *drained,
                             const char *expected, const char *mod_id)
{
    static uint8_t expbuf[65584];
    static uint8_t gotbuf[65584];
    size_t elen = 0u, glen = 0u;
    a2f_check_result_t res;
    a2f_replay_stats_t st;

    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"trace", (char *)"arm", NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"load", (char *)"--builtin", (char *)"sum",
                     NULL};
        serve_guest(bin, a, 0);
    }
    fixture_run();
    CHECK(a2f_capture_count(&g_svc.cap) > 64u);
    CHECK(a2f_capture_serialize(&g_svc.cap, expbuf, sizeof(expbuf), &elen) == 0);
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"exec", (char *)mod_id,
                     (char *)"313233343536373839", NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"unload", (char *)mod_id, NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"trace", (char *)"status", NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"trace", (char *)"drain", (char *)drained, NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"trace", (char *)"reset", NULL};
        serve_guest(bin, a, 0);
    }

    CHECK(write_file(expected, expbuf, elen) == 0);
    CHECK(read_file(drained, gotbuf, sizeof(gotbuf), &glen) == 0);
    CHECK(glen == elen && elen > 0u && memcmp(gotbuf, expbuf, elen) == 0);
    res = a2f_trace_check(gotbuf, glen, NULL, &st);
    CHECK(res.code == A2F_CHECK_OK);
    CHECK(st.rti_fetches == 1u && st.irq_to_rti_valid == 1);
}

static int write_file(const char *path, const uint8_t *buf, size_t len)
{
    FILE *f = fopen(path, "wb");
    size_t w;
    if (!f) {
        return -1;
    }
    w = fwrite(buf, 1, len, f);
    if (fclose(f) != 0) {
        return -1;
    }
    return w == len ? 0 : -1;
}

static int read_file(const char *path, uint8_t *buf, size_t cap, size_t *len)
{
    FILE *f = fopen(path, "rb");
    size_t n;
    if (!f) {
        return -1;
    }
    n = fread(buf, 1, cap, f);
    if (ferror(f)) {
        fclose(f);
        return -1;
    }
    fclose(f);
    *len = n;
    return 0;
}

int main(int argc, char **argv)
{
    const char *bin;
    const char *outdir;
    char drained_path[512], expected_path[512];
    uint8_t expected[65584], got[65584];
    size_t elen = 0u, glen = 0u;
    a2f_header_t hdr;
    a2f_replay_stats_t st;
    a2f_check_result_t res;
    uint32_t i;

    if (argc < 3) {
        fprintf(stderr,
                "usage: host_trace_device <wpuctl-binary> <outdir>"
                " [sum.wmod xor.wmod crc32.wmod bad-magic.wmod"
                " bad-crc.wmod bad-trunc.wmod big.wmod"
                " p512.bin p1024.bin p4096.bin pbig.bin"
                " rle_decompress.wpu rle_comp.bin adler32.wpu"
                " rle_compress.wpu raw1008.bin raw4092.bin comp4092.bin]\n");
        return 2;
    }
    bin = argv[1];
    outdir = argv[2];
    snprintf(drained_path, sizeof(drained_path), "%s/drained.a2tr", outdir);
    snprintf(expected_path, sizeof(expected_path), "%s/expected.a2tr", outdir);

    memset(g_rx_storage, 0, sizeof(g_rx_storage));
    memset(g_tx_storage, 0, sizeof(g_tx_storage));
    CHECK(wpu_ring_init(&g_rx, g_rx_storage, sizeof(g_rx_storage)) == 0);
    CHECK(wpu_ring_init(&g_tx, g_tx_storage, sizeof(g_tx_storage)) == 0);
    wpu_proto_init(&g_proto, wpu_board_a2pico2());
    CHECK(wpu_trace_svc_init(&g_svc, g_store, 4096u) == 0);
    CHECK(wpu_trace_svc_attach(&g_svc, &g_proto) == 0);

    /* 1. SYNC-filtered run: real CLI arm -> capture -> reset. */
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"trace", (char *)"arm", (char *)"--sync",
                     NULL};
        serve_guest(bin, a, 0);
    }
    fixture_run();
    CHECK(a2f_capture_count(&g_svc.cap) > 0u);
    for (i = 0u; i < a2f_capture_count(&g_svc.cap); i++) {
        a2f_event_t ev;
        CHECK(a2f_capture_get(&g_svc.cap, i, &ev) == 0);
        CHECK((ev.flags & A2F_FLAG_SYNC) != 0u);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"trace", (char *)"reset", NULL};
        serve_guest(bin, a, 0);
    }

    /* 2. Full capture: arm -> capture -> status -> drain -> reset. */
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"trace", (char *)"arm", NULL};
        serve_guest(bin, a, 0);
    }
    fixture_run();
    CHECK(a2f_capture_count(&g_svc.cap) > 64u);
    /* Freeze the direct-serializer expectation before reset clears it. */
    CHECK(a2f_capture_serialize(&g_svc.cap, expected, sizeof(expected),
                                &elen) == 0);
    CHECK(elen > A2F_HEADER_SIZE);
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"trace", (char *)"status", NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"trace", (char *)"drain", drained_path, NULL};
        serve_guest(bin, a, 0);
    }
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"trace", (char *)"reset", NULL};
        serve_guest(bin, a, 0);
    }

    /* 3. Malformed option must fail before the wire leaves the guest. */
    {
        char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                     (char *)"trace", (char *)"arm", (char *)"--io",
                     (char *)"bogus", NULL};
        serve_guest(bin, a, 2);
    }

    /* 4. Guest-drained file must equal the direct serializer and pass
     * the strict trace checker. */
    CHECK(write_file(expected_path, expected, elen) == 0);
    CHECK(read_file(drained_path, got, sizeof(got), &glen) == 0);
    CHECK(glen == elen && elen > 0u && memcmp(got, expected, elen) == 0);
    res = a2f_trace_check(got, glen, &hdr, &st);
    CHECK(res.code == A2F_CHECK_OK);
    CHECK(st.rti_fetches == 1u && st.irq_to_rti_valid == 1);
    CHECK(hdr.recorded ==
          (uint64_t)((glen - A2F_HEADER_SIZE) / A2F_RECORD_SIZE));
    CHECK(hdr.capacity_records == 4096u && hdr.dropped == 0u);

    /* 5. Combined WSP_SVC_MOD + WSP_SVC_TRACE sessions (A2-1593): the
     * module runs over the same proto/rings while the capture holds real
     * 65C02 cycles; two identical sessions must drain identical files
     * for the a2trace diff gate. */
    {
        char c1d[512], c1e[512], c2d[512], c2e[512];
        snprintf(c1d, sizeof(c1d), "%s/combined1.a2tr", outdir);
        snprintf(c1e, sizeof(c1e), "%s/combined1.expected.a2tr", outdir);
        snprintf(c2d, sizeof(c2d), "%s/combined2.a2tr", outdir);
        snprintf(c2e, sizeof(c2e), "%s/combined2.expected.a2tr", outdir);
        device_init_combined();
        combined_session(bin, c1d, c1e, "0xA250");
        device_init_combined();
        combined_session(bin, c2d, c2e, "0xA250");
    }

    /* 6. External .wmod sessions (A2-1596): packed file -> WSP_SVC_MOD
     * load/list/exec while the capture runs; two runs must be identical.
     * argv[4]/argv[5] are corrupt/oversize fixtures that must be
     * refused by the guest with a clean nonzero exit. */
    if (argc >= 4) {
        char p1d[512], p1e[512], p2d[512], p2e[512];
        snprintf(p1d, sizeof(p1d), "%s/packed1.a2tr", outdir);
        snprintf(p1e, sizeof(p1e), "%s/packed1.expected.a2tr", outdir);
        snprintf(p2d, sizeof(p2d), "%s/packed2.a2tr", outdir);
        snprintf(p2e, sizeof(p2e), "%s/packed2.expected.a2tr", outdir);
        device_init_combined();
        packed_session(bin, argv[3], p1d, p1e, "0xA250");
        device_init_combined();
        packed_session(bin, argv[3], p2d, p2e, "0xA250");
    }

    /* 7. Multi-module coexistence + all four bad-.wmod rejections
     * (A2-1597): sum/xor/crc32 co-resident, middle-slot unload/reload,
     * duplicate-id replace, then one run of each rejection fixture. */
    if (argc >= 10) {
        char md[512], me[512];
        const char *bads[4];
        unsigned i;

        snprintf(md, sizeof(md), "%s/multi.a2tr", outdir);
        snprintf(me, sizeof(me), "%s/multi.expected.a2tr", outdir);
        device_init_combined();
        multi_session(bin, argv[3], argv[4], argv[5], md, me);

        bads[0] = argv[6]; /* bad-magic */
        bads[1] = argv[7]; /* bad-crc */
        bads[2] = argv[8]; /* bad-truncated */
        bads[3] = argv[9]; /* oversize */

        device_init_combined();
        for (i = 0u; i < 4u; i++) {
            char *a[] = {(char *)bin, (char *)"--slot", (char *)"1",
                         (char *)"load", (char *)bads[i], NULL};
            serve_guest(bin, a, 1);
        }
    }

    /* 8. `exec --file` streaming (A2-1598) + `--out` (A2-1602). */
    if (argc >= 21) {
        device_init_combined();
        stream_session(bin, argv[3], argv[5], argv[10], argv[11], argv[12],
                       argv[13], argv[14], argv[15], argv[16], argv[17],
                       argv[18], argv[19], argv[20], outdir);
    }

    printf("host_trace_device: %d checks, %d failures\n", checks, failures);
    if (failures == 0) {
        printf("PASS\n");
        return 0;
    }
    printf("FAIL\n");
    return 1;
}

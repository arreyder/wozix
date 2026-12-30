/* wpu_slot1_sim.c - A2-3672 65C02 host simulator with a Slot-1 WPU hook.
 *
 * Runs a bare-metal image at $0800 with vrEmu6502 (W65C02) and models the
 * armed Slot-1 A2Pico2 fast plane at $C090-$C09F by linking the real portable
 * firmware state machine (src/wpu_a2pico2_slot1_fast.c).  The peripheral is
 * present only with --present 1; absent runs expose zero/neutral reads.
 *
 * RP2350B completion latency model (guest cycles at 1.023 MHz), anchored to
 * the A2-3672 physical bring-up evidence on a2e0 @ cac87724:
 *   - Physical poll loop ~27 guest cycles/iteration (4,096 B SHA-256:
 *     72 polls ~1.9 ms => 1,944 cycles / 72 = 27).
 *   - CRC32: physical 9 B = 27 polls (729 cycles), 1,024 B = 24 polls
 *     (648 cycles).  Use the conservative worst observed 729 cycles for all
 *     sizes <= 4096 B.
 *   - SHA256: physical 1,024 B = 21 polls (567 cycles), 4,096 B = 72 polls
 *     (1,944 cycles).  For <= 1024 B use 567 cycles (conservative above the
 *     3 B 13-poll observation); above 1024 B interpolate linearly to 1,944
 *     at 4,096 B.  The device is BUSY from CTRL.START until that guest-cycle
 *     deadline, then the real firmware worker runs and poll publishes DONE.
 *
 * COUT ($FDED) is intercepted as an RTS that captures A (A2BENCH hooks CSW
 * this way on the real machine; no Apple II ROM is needed for host runs).
 * --cout-scramble writes junk into monitor zero-page cells $24/$25/$28/$29 on
 * every COUT call as a negative control proving the bench keeps live state in
 * $60-$9F.
 *
 * Negative-control fault injection (A2-3681): --fault err triggers the real
 * ERR_LENGTH path on START, --fault busy keeps STATUS=BUSY forever,
 * --fault outlen-zero/outlen-short/outlen-high corrupts completion OUT_LEN.
 * --prestage-junk N dirties the FIFO/OP/LEN and DONE state before the run.
 */
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vrEmu6502.h"
#include "wpu_a2pico2_slot1_fast.h"

#define LOAD_ADDR 0x0800u
#define BUF_ADDR  0x5000u
#define OUT_ADDR  0x7100u
#define PAYLOAD_LEN 4096u

#define PHYS_POLL_LOOP_CYCLES 27u
#define PHYS_CRC_WORST_POLLS  27u   /* 9 B physical bring-up, worst of 24/27 */
#define PHYS_SHA_1024_POLLS   21u
#define PHYS_SHA_4096_POLLS   72u

typedef struct {
    char name[16];
    uint16_t start;
    uint16_t end;
    uint64_t cycles;
} Seg;

enum {
    FAULT_NONE = 0,
    FAULT_ERR,
    FAULT_BUSY,
    FAULT_OUTLEN_ZERO,
    FAULT_OUTLEN_SHORT,
    FAULT_OUTLEN_HIGH
};

static uint8_t mem[65536];
static VrEmu6502 *g_cpu;
static int g_present;
static wpu_a2pico2_slot1_fast_t g_dev;
static uint64_t g_cycles;
static uint64_t g_busy_until;
static int g_busy;
static int g_fault = FAULT_NONE;
static int g_cout_scramble;
static char g_text[2048];
static size_t g_text_len;

static uint64_t modeled_latency(unsigned op, unsigned len)
{
    /* A2-3684: streaming ops ride the same modeled latencies as
     * their one-shot counterparts (by chunk length). */
    if (op == WPU_S1F_OP_CRC32 || op == WPU_S1F_OP_CRC32_INIT ||
        op == WPU_S1F_OP_CRC32_UPDATE || op == WPU_S1F_OP_CRC32_FINAL) { /* CRC32 */
        return (uint64_t)PHYS_CRC_WORST_POLLS * PHYS_POLL_LOOP_CYCLES;
    }
    if (op == WPU_S1F_OP_SHA256 || op == WPU_S1F_OP_SHA256_INIT ||
        op == WPU_S1F_OP_SHA256_UPDATE ||
        op == WPU_S1F_OP_SHA256_FINAL) { /* SHA256 */
        uint64_t lo = (uint64_t)PHYS_SHA_1024_POLLS * PHYS_POLL_LOOP_CYCLES;
        uint64_t hi = (uint64_t)PHYS_SHA_4096_POLLS * PHYS_POLL_LOOP_CYCLES;
        if (len <= 1024u)
            return lo;
        if (len >= 4096u)
            return hi;
        return lo + ((hi - lo) * (uint64_t)(len - 1024u) + 3071u) / 3072u;
    }
    return 0u;
}

static void dev_maybe_finish(void)
{
    if (!g_present || !g_busy)
        return;
    if (g_fault == FAULT_BUSY)
        return;
    if (g_cycles < g_busy_until)
        return;
    /* Core 1 handoff is immediate on START; run Core 0 to completion. */
    for (int i = 0; i < 8 && g_dev.computing; i++) {
        (void)wpu_a2pico2_slot1_fast_worker_step(&g_dev, 4096u);
        wpu_a2pico2_slot1_fast_poll(&g_dev);
    }
    if (g_dev.computing)
        wpu_a2pico2_slot1_fast_poll(&g_dev);
    if (g_fault == FAULT_OUTLEN_ZERO) {
        g_dev.out_len = 0u;
        g_dev.out_pos = 0u;
    } else if (g_fault == FAULT_OUTLEN_SHORT) {
        g_dev.out_len = (g_dev.op == WPU_S1F_OP_CRC32) ? 3u : 31u;
        g_dev.out_pos = 0u;
    } else if (g_fault == FAULT_OUTLEN_HIGH) {
        g_dev.out_len = (g_dev.op == WPU_S1F_OP_CRC32) ? 0x0104u : 0x0120u;
        g_dev.out_pos = 0u;
    }
    g_busy = 0;
}

static uint8_t sim_read(uint16_t addr, bool isDbg)
{
    if (!isDbg && addr == 0xFDEDu && g_cpu &&
        vrEmu6502GetPC(g_cpu) == 0xFDEEu) {
        uint8_t ch = (uint8_t)(vrEmu6502GetAcc(g_cpu) & 0x7Fu);
        if (ch == '\r')
            ch = '\n';
        if (g_text_len + 1 < sizeof g_text)
            g_text[g_text_len++] = (char)ch;
        if (g_cout_scramble) {
            mem[0x24] = 0x5Au;
            mem[0x25] = 0xA5u;
            mem[0x28] = 0x3Cu;
            mem[0x29] = 0xC3u;
        }
        return 0x60u; /* RTS */
    }
    if (g_present && addr >= 0xC090u && addr <= 0xC09Fu) {
        dev_maybe_finish();
        return wpu_a2pico2_slot1_fast_read(&g_dev, (unsigned)(addr - 0xC090u));
    }
    return mem[addr];
}

static void sim_write(uint16_t addr, uint8_t val)
{
    if (g_present && addr >= 0xC090u && addr <= 0xC09Fu) {
        unsigned reg = (unsigned)(addr - 0xC090u);
        int is_start = reg == WPU_S1F_REG_CTRL &&
                       (val & WPU_S1F_CTRL_START) != 0u &&
                       (val & (WPU_S1F_CTRL_RESET | WPU_S1F_CTRL_CLEAR)) == 0u;
        if (g_fault == FAULT_BUSY && is_start && !g_dev.computing) {
            /* Synthetic stuck BUSY without a worker handoff; CTRL.RESET
             * clears it cleanly so each run starts from a known state. */
            g_dev.last_ctrl = val;
            g_dev.status = WPU_S1F_STATUS_BUSY;
            g_dev.out_len = 0u;
            g_dev.out_pos = 0u;
            g_dev.result = 0u;
            g_dev.computing = 1u;
            g_dev.pending_start = 0u;
            g_busy = 1;
            g_busy_until = UINT64_MAX;
            return;
        }
        uint8_t was_computing = g_dev.computing;
        dev_maybe_finish();
        if (g_fault == FAULT_ERR && is_start && !g_dev.computing) {
            /* Force the real fast-plane START length check to fail with
             * STATUS.ERR|ERR_LENGTH (0x22) without handing off a job. */
            uint16_t saved_len = g_dev.in_len;
            g_dev.in_len = (saved_len == WPU_S1F_MAX_INPUT) ?
                (uint16_t)(saved_len - 1u) : (uint16_t)(saved_len ^ 0x0001u);
            wpu_a2pico2_slot1_fast_write(&g_dev, reg, val);
            g_dev.in_len = saved_len;
            return;
        }
        wpu_a2pico2_slot1_fast_write(&g_dev, reg, val);
        if (reg == WPU_S1F_REG_CTRL &&
            (val & WPU_S1F_CTRL_RESET) != 0u)
            g_busy = 0;
        if (is_start && !was_computing && g_dev.computing) {
            g_busy_until = g_cycles +
                modeled_latency(g_dev.pending_op, g_dev.pending_len);
            g_busy = 1;
        }
        return;
    }
    mem[addr] = val;
}

static uint64_t parse_u64(const char *s)
{
    char *end = NULL;
    errno = 0;
    unsigned long long v = strtoull(s, &end, 0);
    if (errno || !end || *end) {
        fprintf(stderr, "wpu_slot1_sim: bad number '%s'\n", s);
        exit(2);
    }
    return (uint64_t)v;
}

static void fill_payload(void)
{
    unsigned v = 0x11u;
    for (unsigned i = 0; i < PAYLOAD_LEN; i++) {
        mem[(BUF_ADDR + i) & 0xFFFFu] = (uint8_t)v;
        v = (v + 0x1Du) & 0xFFu;
    }
}

static void json_escape_print(const char *s, size_t n)
{
    putchar('"');
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\') {
            putchar('\\');
            putchar((int)c);
        } else if (c == '\n') {
            fputs("\\n", stdout);
        } else if (c == '\r') {
            fputs("\\r", stdout);
        } else if (c == '\t') {
            fputs("\\t", stdout);
        } else if (c < 0x20u || c > 0x7Eu) {
            printf("\\u%04x", (unsigned)c);
        } else {
            putchar((int)c);
        }
    }
    putchar('"');
}

int main(int argc, char **argv)
{
    const char *bin_path = NULL;
    uint16_t entry = LOAD_ADDR;
    uint16_t halt = 0xFFFFu;
    uint16_t dump_addr = OUT_ADDR;
    unsigned dump_len = 32u;
    unsigned param_op = 0u, param_mode = 0u, param_len = 0u;
    uint64_t max_cycles = 200000000ull;
    Seg segs[16];
    unsigned nsegs = 0;
    int have_halt = 0;
    int fill = 0;
    unsigned prestage_junk = 0u;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--bin") && i + 1 < argc) {
            bin_path = argv[++i];
        } else if (!strcmp(a, "--entry") && i + 1 < argc) {
            entry = (uint16_t)parse_u64(argv[++i]);
        } else if (!strcmp(a, "--halt") && i + 1 < argc) {
            halt = (uint16_t)parse_u64(argv[++i]);
            have_halt = 1;
        } else if (!strcmp(a, "--present") && i + 1 < argc) {
            g_present = (int)parse_u64(argv[++i]) != 0;
        } else if (!strcmp(a, "--op") && i + 1 < argc) {
            param_op = (unsigned)parse_u64(argv[++i]);
        } else if (!strcmp(a, "--mode") && i + 1 < argc) {
            param_mode = (unsigned)parse_u64(argv[++i]);
        } else if (!strcmp(a, "--len") && i + 1 < argc) {
            param_len = (unsigned)parse_u64(argv[++i]);
        } else if (!strcmp(a, "--fill-payload")) {
            fill = 1;
        } else if (!strcmp(a, "--cout-scramble")) {
            g_cout_scramble = 1;
        } else if (!strcmp(a, "--fault") && i + 1 < argc) {
            const char *fs = argv[++i];
            if (!strcmp(fs, "err"))
                g_fault = FAULT_ERR;
            else if (!strcmp(fs, "busy"))
                g_fault = FAULT_BUSY;
            else if (!strcmp(fs, "outlen-zero"))
                g_fault = FAULT_OUTLEN_ZERO;
            else if (!strcmp(fs, "outlen-short"))
                g_fault = FAULT_OUTLEN_SHORT;
            else if (!strcmp(fs, "outlen-high"))
                g_fault = FAULT_OUTLEN_HIGH;
            else {
                fprintf(stderr, "wpu_slot1_sim: unknown fault '%s'\n", fs);
                return 2;
            }
        } else if (!strcmp(a, "--prestage-junk") && i + 1 < argc) {
            prestage_junk = (unsigned)parse_u64(argv[++i]);
        } else if (!strcmp(a, "--dump") && i + 1 < argc) {
            const char *s = argv[++i];
            char *colon = strchr(s, ':');
            if (!colon) {
                fprintf(stderr, "wpu_slot1_sim: --dump wants addr:len\n");
                return 2;
            }
            *colon = '\0';
            dump_addr = (uint16_t)parse_u64(s);
            dump_len = (unsigned)parse_u64(colon + 1);
            *colon = ':';
        } else if (!strcmp(a, "--max-cycles") && i + 1 < argc) {
            max_cycles = parse_u64(argv[++i]);
        } else if (!strcmp(a, "--poke") && i + 1 < argc) {
            const char *s = argv[++i];
            char *colon = strchr(s, ':');
            if (!colon) {
                fprintf(stderr, "wpu_slot1_sim: --poke wants addr:val\n");
                return 2;
            }
            *colon = '\0';
            uint16_t pa = (uint16_t)parse_u64(s);
            uint8_t pv = (uint8_t)parse_u64(colon + 1);
            *colon = ':';
            mem[pa] = pv;
        } else if (!strcmp(a, "--seg") && i + 1 < argc) {
            char buf[64];
            snprintf(buf, sizeof buf, "%s", argv[++i]);
            char *c1 = strchr(buf, ':');
            if (!c1) {
                fprintf(stderr, "wpu_slot1_sim: --seg wants name:start:end\n");
                return 2;
            }
            *c1 = '\0';
            char *c2 = strchr(c1 + 1, ':');
            if (!c2) {
                fprintf(stderr, "wpu_slot1_sim: --seg wants name:start:end\n");
                return 2;
            }
            *c2 = '\0';
            if (nsegs >= sizeof segs / sizeof segs[0]) {
                fprintf(stderr, "wpu_slot1_sim: too many --seg\n");
                return 2;
            }
            if (strlen(buf) >= sizeof segs[nsegs].name) {
                fprintf(stderr, "wpu_slot1_sim: --seg name too long\n");
                return 2;
            }
            strcpy(segs[nsegs].name, buf);
            segs[nsegs].start = (uint16_t)parse_u64(c1 + 1);
            segs[nsegs].end = (uint16_t)parse_u64(c2 + 1);
            segs[nsegs].cycles = 0;
            nsegs++;
        } else {
            fprintf(stderr, "wpu_slot1_sim: unknown/incomplete arg %s\n", a);
            return 2;
        }
    }
    if (!bin_path || !have_halt) {
        fprintf(stderr, "usage: wpu_slot1_sim --bin FILE --entry ADDR --halt ADDR "
                        "[--present 0|1] [--op N --mode N --len N] "
                        "[--fill-payload] [--cout-scramble] "
                        "[--fault err|busy|outlen-zero|outlen-short|outlen-high] "
                        "[--prestage-junk N] [--seg name:s:e] [--dump addr:len]\n");
        return 2;
    }

    FILE *f = fopen(bin_path, "rb");
    if (!f) {
        fprintf(stderr, "wpu_slot1_sim: cannot read %s\n", bin_path);
        return 2;
    }
    size_t nrd = fread(mem + LOAD_ADDR, 1, sizeof(mem) - LOAD_ADDR, f);
    if (ferror(f)) {
        fprintf(stderr, "wpu_slot1_sim: read error %s\n", bin_path);
        fclose(f);
        return 2;
    }
    fclose(f);
    if (nrd == 0) {
        fprintf(stderr, "wpu_slot1_sim: empty image %s\n", bin_path);
        return 2;
    }
    /* Store only the actual image extent; a padded file is harmless. */
    (void)nrd;

    if (fill)
        fill_payload();
    mem[0] = (uint8_t)param_op;
    mem[1] = (uint8_t)param_mode;
    mem[2] = (uint8_t)(param_len & 0xFFu);
    mem[3] = (uint8_t)((param_len >> 8) & 0xFFu);

    if (g_present)
        wpu_a2pico2_slot1_fast_reset(&g_dev);
    if (g_present && prestage_junk) {
        for (unsigned i = 0; i < prestage_junk; i++)
            wpu_a2pico2_slot1_fast_write(&g_dev, WPU_S1F_REG_FIFO,
                                         (uint8_t)(0x80u + i));
        wpu_a2pico2_slot1_fast_write(&g_dev, WPU_S1F_REG_OP, WPU_S1F_OP_SHA256);
        wpu_a2pico2_slot1_fast_write(&g_dev, WPU_S1F_REG_LENLO, 0x34u);
        wpu_a2pico2_slot1_fast_write(&g_dev, WPU_S1F_REG_LENHI, 0x12u);
        g_dev.status = WPU_S1F_STATUS_DONE;
        g_dev.last_ctrl = WPU_S1F_CTRL_START;
        g_dev.out_len = 7u;
        g_dev.out_pos = 0u;
        g_dev.result = 0xDEADBEEFu;
    }

    g_cpu = vrEmu6502New(CPU_W65C02, sim_read, sim_write);
    if (!g_cpu) {
        fprintf(stderr, "wpu_slot1_sim: vrEmu6502New failed\n");
        return 1;
    }
    vrEmu6502Reset(g_cpu);
    (void)vrEmu6502InstCycle(g_cpu);
    vrEmu6502SetPC(g_cpu, entry);
    g_cycles = 0;

    int hit_halt = 0;
    while (g_cycles < max_cycles) {
        uint16_t pc = vrEmu6502GetPC(g_cpu);
        if (pc == halt) {
            hit_halt = 1;
            break;
        }
        uint8_t c = vrEmu6502InstCycle(g_cpu);
        g_cycles += c;
        for (unsigned i = 0; i < nsegs; i++) {
            if (pc >= segs[i].start && pc < segs[i].end) {
                segs[i].cycles += c;
                break;
            }
        }
    }

    uint64_t attributed = 0;
    for (unsigned i = 0; i < nsegs; i++)
        attributed += segs[i].cycles;

    printf("{\"cycles\":%llu,\"halt\":\"%s\",\"pc\":\"0x%04X\",",
           (unsigned long long)g_cycles,
           hit_halt ? "HALT_PC" : "MAX_CYCLES",
           (unsigned)vrEmu6502GetPC(g_cpu));
    printf("\"segments\":{");
    for (unsigned i = 0; i < nsegs; i++) {
        if (i)
            putchar(',');
        printf("\"%s\":%llu", segs[i].name,
               (unsigned long long)segs[i].cycles);
    }
    printf("},\"attributed\":%llu,\"unattributed\":%llu,",
           (unsigned long long)attributed,
           (unsigned long long)(g_cycles > attributed ?
                                g_cycles - attributed : 0));
    printf("\"flags\":%u,\"status\":%u,\"error\":%u,\"probe_caps\":%u,",
           (unsigned)mem[0x70], (unsigned)mem[0x71], (unsigned)mem[0x72],
           (unsigned)mem[0x74]);
    printf("\"out_hex\":\"");
    for (unsigned i = 0; i < dump_len; i++)
        printf("%02x", (unsigned)mem[(dump_addr + i) & 0xFFFFu]);
    printf("\",\"text\":");
    json_escape_print(g_text, g_text_len);
    printf("}\n");

    vrEmu6502Destroy(g_cpu);
    return hit_halt ? 0 : 1;
}

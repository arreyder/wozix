/* Deterministic 65C02 cycle benchmark for the RamFactor 8M fast loops
 * (GH #78 / A2-4047).  Uses the cycle-accurate vrEmu6502 core with the
 * accurate rf8m_mock hardware model mapped at $C0F0-$C0F3 (slot 7). */
#include "rf8m_mock.h"
#include "vendor/vrEmu6502/src/vrEmu6502.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LOAD_ADDR 0x1000u
#define HALT_ADDR 0xF000u
#define BUF_ADDR  0x4000u
#define TABLE_ADDR 0x0300u
#define BENCH_N     0x20
#define BENCH_DST   0x22
#define BENCH_SHAPE 0x24
#define BENCH_DIR   0x25
#define BENCH_SEEKS 0x26
#define BENCH_SKIP  0x27
#define BENCH_LEN   0x28

static uint8_t ram[65536];
static rf8m_mock mock;
static uint32_t foreign_io_writes;
static uint32_t foreign_io_reads;
static const uint8_t *g_image;
static long g_bin_size;

static uint8_t mem_read(uint16_t addr, bool isDbg)
{
    if (addr >= 0xC0F0u && addr <= 0xC0F3u) {
        if (isDbg) {
            uint8_t reg = (uint8_t)(addr - 0xC0F0u);
            if (!mock.present)
                return 0xFFu;
            if (reg == 0) return mock.addr_l;
            if (reg == 1) return mock.addr_m;
            if (reg == 2) return mock.addr_h;
            return rf8m_mock_peek(&mock, ((uint32_t)mock.addr_h << 16) |
                                         ((uint32_t)mock.addr_m << 8) |
                                         mock.addr_l);
        }
        return rf8m_mock_io_read(&mock, addr);
    }
    if (addr >= 0xC000u && addr <= 0xC0FFu) {
        if (!isDbg)
            foreign_io_reads++;
        return 0xFFu;
    }
    return ram[addr];
}

static void mem_write(uint16_t addr, uint8_t val)
{
    if (addr >= 0xC0F0u && addr <= 0xC0F3u) {
        rf8m_mock_io_write(&mock, addr, val);
        return;
    }
    if (addr >= 0xC000u && addr <= 0xC0FFu) {
        foreign_io_writes++;
        return;
    }
    ram[addr] = val;
}

struct label {
    char name[128];
    uint16_t addr;
};
static struct label labels[128];
static int nlabels;

static int load_labels(const char *path)
{
    FILE *f = fopen(path, "r");
    char line[256];

    if (!f)
        return -1;
    while (fgets(line, sizeof line, f)) {
        char kind[16], sym[128];
        unsigned addr;
        if (sscanf(line, "%15s %x %127s", kind, &addr, sym) == 3) {
            if (sym[0] == '.')
                memmove(sym, sym + 1, strlen(sym));
            if (nlabels < (int)(sizeof labels / sizeof labels[0])) {
                snprintf(labels[nlabels].name, sizeof labels[nlabels].name,
                         "%s", sym);
                labels[nlabels].addr = (uint16_t)addr;
                nlabels++;
            }
        }
    }
    fclose(f);
    return 0;
}

static uint16_t find_label(const char *name)
{
    int i;
    for (i = 0; i < nlabels; ++i)
        if (strcmp(labels[i].name, name) == 0)
            return labels[i].addr;
    fprintf(stderr, "rf8m_cycle_bench: missing label %s\n", name);
    exit(2);
}

static void reset_state(void)
{
    memset(ram, 0, sizeof ram);
    if (g_image && g_bin_size > 0)
        memcpy(ram + LOAD_ADDR, g_image, (size_t)g_bin_size);
    foreign_io_writes = 0;
    foreign_io_reads = 0;
    ram[0x01FE] = (uint8_t)((HALT_ADDR - 1u) & 0xFFu);
    ram[0x01FF] = (uint8_t)((HALT_ADDR - 1u) >> 8);
    mock.addr_l = mock.addr_m = mock.addr_h = 0;
    mock.crit_depth = 0;
    mock.irq_pending = 0;
}

static uint64_t run_entry(uint16_t entry, uint64_t max_cycles)
{
    VrEmu6502 *cpu = vrEmu6502New(CPU_W65C02, mem_read, mem_write);
    uint64_t cycles = 0;
    int steps = 0;

    if (!cpu) {
        fprintf(stderr, "rf8m_cycle_bench: cpu alloc failed\n");
        exit(2);
    }
    vrEmu6502SetPC(cpu, entry);
    while (cycles < max_cycles && steps < 2000000) {
        uint16_t pc = vrEmu6502GetPC(cpu);
        if (pc == HALT_ADDR)
            break;
        cycles += vrEmu6502InstCycle(cpu);
        steps++;
    }
    if (vrEmu6502GetPC(cpu) != HALT_ADDR) {
        fprintf(stderr, "rf8m_cycle_bench: runaway at PC=$%04X cycles=%llu\n",
                vrEmu6502GetPC(cpu), (unsigned long long)cycles);
        vrEmu6502Destroy(cpu);
        exit(2);
    }
    vrEmu6502Destroy(cpu);
    return cycles;
}

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)(v >> 8);
}

static uint32_t rng_state = 0x5246384Du;
static uint32_t rng_next(void)
{
    rng_state = rng_state * 1103515245u + 12345u;
    return (rng_state >> 16) & 0x7FFFu;
}

static uint16_t block_order[16384];
static void make_random_order(void)
{
    int i;
    for (i = 0; i < 16384; ++i)
        block_order[i] = (uint16_t)i;
    rng_state = 0x5246384Du;
    for (i = 16383; i > 0; --i) {
        int j = (int)(rng_next() % (uint32_t)(i + 1));
        uint16_t t = block_order[i];
        block_order[i] = block_order[j];
        block_order[j] = t;
    }
}

static int failures;

static void check(int ok, const char *what, const char *detail)
{
    if (ok)
        printf("OK   %s\n", what);
    else {
        printf("FAIL %s%s%s\n", what, detail ? " : " : "",
               detail ? detail : "");
        failures++;
    }
}

/* Direct routine correctness: one 256-byte chunk plus all partial-length
 * loop/tail paths (1/3/4/7/8/13/64/255) in each direction/shape. */
static void selftest_shape(uint16_t main_addr, const char *shape_name,
                           int shape, int dir, uint16_t copy_addr)
{
    uint16_t i;
    char name[128];
    uint32_t before_r, before_w;
    uint64_t cyc;
    uint32_t block = (dir == 0) ? (uint32_t)(11 + shape * 3)
                                : (uint32_t)(12 + shape * 3);
    uint32_t addr = block * 512u;
    uint8_t data[256];

    reset_state();
    for (i = 0; i < 256; ++i)
        data[i] = (uint8_t)((i * 37u + shape * 11u + dir * 7u) & 0xFFu);
    if (dir == 0) {
        for (i = 0; i < 512; ++i)
            rf8m_mock_poke(&mock, addr + i, data[i & 255]);
    } else {
        for (i = 0; i < 256; ++i)
            ram[BUF_ADDR + i] = data[i];
        mock.writable_enabled = 1;
        mock.writable_start_block = 0;
        mock.writable_blocks = 16384;
    }
    ram[0x14] = (uint8_t)(addr & 0xFF);
    ram[0x15] = (uint8_t)((addr >> 8) & 0xFF);
    ram[0x16] = (uint8_t)((addr >> 16) & 0xFF);
    put16(&ram[0x10], BUF_ADDR);
    ram[0x12] = 0x00;
    /* Use the bench driver with one chunk, seeks on, len 256. */
    ram[TABLE_ADDR + 0] = (uint8_t)(addr & 0xFF);
    ram[TABLE_ADDR + 1] = (uint8_t)((addr >> 8) & 0xFF);
    ram[TABLE_ADDR + 2] = (uint8_t)((addr >> 16) & 0xFF);
    put16(&ram[BENCH_N], 1);
    put16(&ram[BENCH_DST], BUF_ADDR);
    ram[BENCH_SHAPE] = (uint8_t)shape;
    ram[BENCH_DIR] = (uint8_t)dir;
    ram[BENCH_SEEKS] = 1;
    ram[BENCH_SKIP] = 0;
    ram[BENCH_LEN] = 0;
    before_r = mock.data_reads;
    before_w = mock.data_writes;
    cyc = run_entry(main_addr, 2000000);
    (void)cyc;
    (void)copy_addr;
    if (dir == 0) {
        int ok = 1;
        for (i = 0; i < 256; ++i)
            if (ram[BUF_ADDR + i] != data[i])
                ok = 0;
        snprintf(name, sizeof name, "%s read 256 B exact + one access/byte",
                 shape_name);
        check(ok && mock.data_reads - before_r == 256 &&
              mock.data_writes == before_w &&
              foreign_io_writes == 0 && mock.other_io_touches == 0,
              name, NULL);
    } else {
        int ok = 1;
        for (i = 0; i < 256; ++i)
            if (rf8m_mock_peek(&mock, addr + i) != data[i])
                ok = 0;
        snprintf(name, sizeof name, "%s write 256 B exact + one access/byte",
                 shape_name);
        check(ok && mock.data_writes - before_w == 256 &&
              mock.data_reads == before_r &&
              mock.ro_violations == 0 &&
              mock.out_of_extent_writes == 0 &&
              foreign_io_writes == 0 && mock.other_io_touches == 0,
              name, NULL);
    }

    /* Partial chunk lengths exercise every unrolled loop and tail path. */
    {
        static const uint8_t lens[] = { 1u, 3u, 4u, 7u, 8u, 13u, 64u, 255u };
        unsigned li;
        int partial_ok = 1;

        for (li = 0; li < sizeof(lens) / sizeof(lens[0]); ++li) {
            uint32_t len = lens[li];
            uint32_t before_rp, before_wp;
            int ok = 1;

            reset_state();
            for (i = 0; i < 256; ++i)
                data[i] = (uint8_t)((i * 37u + shape * 11u + dir * 7u +
                                     len) & 0xFFu);
            mock.writable_enabled = (dir == 1);
            mock.writable_start_block = 0;
            mock.writable_blocks = 16384;
            mock.ro_violations = 0;
            mock.out_of_extent_writes = 0;
            mock.other_io_touches = 0;
            if (dir == 0) {
                for (i = 0; i < 256; ++i)
                    rf8m_mock_poke(&mock, addr + i, data[i]);
                for (i = 0; i < 256; ++i)
                    ram[BUF_ADDR + i] = 0xEEu;
            } else {
                for (i = 0; i < 256; ++i)
                    ram[BUF_ADDR + i] = (i < len) ? data[i] : 0xEEu;
                for (i = 0; i < 256; ++i)
                    rf8m_mock_poke(&mock, addr + i, 0xDDu);
            }
            ram[0x14] = (uint8_t)(addr & 0xFF);
            ram[0x15] = (uint8_t)((addr >> 8) & 0xFF);
            ram[0x16] = (uint8_t)((addr >> 16) & 0xFF);
            put16(&ram[0x10], BUF_ADDR);
            ram[0x12] = (uint8_t)len;
            ram[TABLE_ADDR + 0] = (uint8_t)(addr & 0xFF);
            ram[TABLE_ADDR + 1] = (uint8_t)((addr >> 8) & 0xFF);
            ram[TABLE_ADDR + 2] = (uint8_t)((addr >> 16) & 0xFF);
            put16(&ram[BENCH_N], 1);
            put16(&ram[BENCH_DST], BUF_ADDR);
            ram[BENCH_SHAPE] = (uint8_t)shape;
            ram[BENCH_DIR] = (uint8_t)dir;
            ram[BENCH_SEEKS] = 1;
            ram[BENCH_SKIP] = 0;
            ram[BENCH_LEN] = (uint8_t)len;
            before_rp = mock.data_reads;
            before_wp = mock.data_writes;
            cyc = run_entry(main_addr, 2000000);
            (void)cyc;
            if (dir == 0) {
                for (i = 0; i < len; ++i)
                    if (ram[BUF_ADDR + i] != data[i])
                        ok = 0;
                for (i = len; i < 256u; ++i)
                    if (ram[BUF_ADDR + i] != 0xEEu)
                        ok = 0;
                if (mock.data_reads != before_rp + len ||
                    mock.data_writes != before_wp ||
                    foreign_io_writes != 0 ||
                    mock.other_io_touches != 0)
                    ok = 0;
            } else {
                for (i = 0; i < len; ++i)
                    if (rf8m_mock_peek(&mock, addr + i) != data[i])
                        ok = 0;
                for (i = len; i < 256u; ++i)
                    if (rf8m_mock_peek(&mock, addr + i) != 0xDDu)
                        ok = 0;
                if (mock.data_writes != before_wp + len ||
                    mock.data_reads != before_rp ||
                    mock.ro_violations != 0 ||
                    mock.out_of_extent_writes != 0 ||
                    foreign_io_writes != 0 ||
                    mock.other_io_touches != 0)
                    ok = 0;
            }
            if (!ok)
                partial_ok = 0;
        }
        snprintf(name, sizeof name,
                 "%s %s partial lengths 1/3/4/7/8/13/64/255 exact + one access/byte",
                 shape_name, dir ? "write" : "read");
        check(partial_ok, name, NULL);
    }
}

static double kib_per_s(uint64_t bytes, uint64_t cycles)
{
    if (!cycles)
        return 0.0;
    return ((double)bytes * 1023000.0) / ((double)cycles * 1024.0);
}

int main(int argc, char **argv)
{
    const char *bin_path = NULL, *lbl_path = NULL;
    FILE *bin;
    long bin_size;
    uint8_t *image;
    uint16_t bench_main, seek24;
    static const char *shape_names[3] = { "simple", "unroll4", "unroll8" };
    static const uint32_t sizes[4] = { 512u, 4096u, 16384u, 65536u };
    int a;

    for (a = 1; a < argc; ++a) {
        if (strcmp(argv[a], "--bin") == 0 && a + 1 < argc)
            bin_path = argv[++a];
        else if (strcmp(argv[a], "--lbl") == 0 && a + 1 < argc)
            lbl_path = argv[++a];
    }
    if (!bin_path || !lbl_path) {
        fprintf(stderr, "usage: %s --bin FILE --lbl FILE\n", argv[0]);
        return 2;
    }
    if (load_labels(lbl_path) != 0) {
        fprintf(stderr, "rf8m_cycle_bench: cannot read %s\n", lbl_path);
        return 2;
    }
    bench_main = find_label("rf8m_bench_main");
    seek24 = find_label("rf8m_seek24");
    bin = fopen(bin_path, "rb");
    if (!bin) {
        fprintf(stderr, "rf8m_cycle_bench: cannot read %s\n", bin_path);
        return 2;
    }
    fseek(bin, 0, SEEK_END);
    bin_size = ftell(bin);
    fseek(bin, 0, SEEK_SET);
    if (bin_size <= 0 || bin_size > 0x1000) {
        fprintf(stderr, "rf8m_cycle_bench: bad image size %ld\n", bin_size);
        return 2;
    }
    image = (uint8_t *)malloc((size_t)bin_size);
    if (!image || fread(image, 1, (size_t)bin_size, bin) != (size_t)bin_size) {
        fprintf(stderr, "rf8m_cycle_bench: read failed\n");
        return 2;
    }
    fclose(bin);

    g_image = image;
    g_bin_size = bin_size;
    rf8m_mock_init(&mock, 7);
    make_random_order();

    /* Pure seek routine cycles (JSR/RTS excluded; direct entry/RTS). */
    reset_state();
    memcpy(ram + LOAD_ADDR, image, (size_t)bin_size);
    ram[0x14] = 0x00; ram[0x15] = 0x80; ram[0x16] = 0x12;
    {
        uint64_t cyc = run_entry(seek24, 10000);
        printf("SEEK_ROUTINE_CYCLES=%llu\n", (unsigned long long)cyc);
    }

    /* Correctness of every shape/direction through assembled code. */
    for (a = 0; a < 3; ++a) {
        const char *copy_names[3] = {
            "rf8m_copy_in_simple", "rf8m_copy_in_unroll4",
            "rf8m_copy_in_unroll8"
        };
        const char *out_names[3] = {
            "rf8m_copy_out_simple", "rf8m_copy_out_unroll4",
            "rf8m_copy_out_unroll8"
        };
        selftest_shape(bench_main, shape_names[a], a, 0,
                       find_label(copy_names[a]));
        selftest_shape(bench_main, shape_names[a], a, 1,
                       find_label(out_names[a]));
    }

    /* Main cycle matrix: shape x dir x pattern x size. */
    for (a = 0; a < 3; ++a) {
        int shape = a;
        int dir;
        for (dir = 0; dir < 2; ++dir) {
            int pat;
            for (pat = 0; pat < 2; ++pat) {
                unsigned si;
                for (si = 0; si < 4; ++si) {
                    uint32_t bytes = sizes[si];
                    uint32_t blocks = bytes / 512u;
                    uint32_t chunks = blocks * 2u;
                    uint32_t bi, ci;
                    uint64_t total, setup_seeks, setup_noseek;
                    uint32_t before_r, before_w;
                    const char *pat_name = pat ? "rand" : "seq";

                    reset_state();
                    memcpy(ram + LOAD_ADDR, image, (size_t)bin_size);
                    mock.writable_enabled = (dir == 1);
                    mock.writable_start_block = 0;
                    mock.writable_blocks = 16384;
                    mock.data_reads = mock.data_writes = 0;
                    mock.ro_violations = 0;
                    mock.out_of_extent_writes = 0;
                    mock.other_io_touches = 0;
                    foreign_io_writes = foreign_io_reads = 0;
                    (void)before_r; (void)before_w;
                    for (bi = 0; bi < blocks; ++bi) {
                        uint32_t blk = pat ? block_order[bi] : bi;
                        uint32_t base = blk * 512u;
                        for (ci = 0; ci < 2u; ++ci) {
                            uint32_t idx = bi * 2u + ci;
                            uint32_t addr = base + ci * 256u;
                            ram[TABLE_ADDR + idx * 3u + 0] =
                                (uint8_t)(addr & 0xFFu);
                            ram[TABLE_ADDR + idx * 3u + 1] =
                                (uint8_t)((addr >> 8) & 0xFFu);
                            ram[TABLE_ADDR + idx * 3u + 2] =
                                (uint8_t)((addr >> 16) & 0xFFu);
                        }
                    }
                    put16(&ram[BENCH_N], (uint16_t)chunks);
                    put16(&ram[BENCH_DST], BUF_ADDR);
                    ram[BENCH_SHAPE] = (uint8_t)shape;
                    ram[BENCH_DIR] = (uint8_t)dir;
                    ram[BENCH_SEEKS] = 1;
                    ram[BENCH_SKIP] = 0;
                    ram[BENCH_LEN] = 0;
                    total = run_entry(bench_main, 200000000ULL);

                    if (dir == 0 ? (mock.data_reads != bytes ||
                                    mock.data_writes != 0)
                                 : (mock.data_writes != bytes ||
                                    mock.data_reads != 0)) {
                        printf("FAIL access-count shape=%s dir=%s pat=%s "
                               "bytes=%u reads=%u writes=%u\n",
                               shape_names[shape], dir ? "write" : "read",
                               pat_name, bytes, mock.data_reads,
                               mock.data_writes);
                        failures++;
                    }
                    if (foreign_io_writes || mock.other_io_touches ||
                        mock.ro_violations || mock.out_of_extent_writes) {
                        printf("FAIL invariant shape=%s dir=%s pat=%s\n",
                               shape_names[shape], dir ? "write" : "read",
                               pat_name);
                        failures++;
                    }

                    /* Setup-only runs (same table): seeks on then seeks off. */
                    reset_state();
                    memcpy(ram + LOAD_ADDR, image, (size_t)bin_size);
                    for (bi = 0; bi < blocks; ++bi) {
                        uint32_t blk = pat ? block_order[bi] : bi;
                        uint32_t base = blk * 512u;
                        for (ci = 0; ci < 2u; ++ci) {
                            uint32_t idx = bi * 2u + ci;
                            uint32_t addr = base + ci * 256u;
                            ram[TABLE_ADDR + idx * 3u + 0] =
                                (uint8_t)(addr & 0xFFu);
                            ram[TABLE_ADDR + idx * 3u + 1] =
                                (uint8_t)((addr >> 8) & 0xFFu);
                            ram[TABLE_ADDR + idx * 3u + 2] =
                                (uint8_t)((addr >> 16) & 0xFFu);
                        }
                    }
                    put16(&ram[BENCH_N], (uint16_t)chunks);
                    put16(&ram[BENCH_DST], BUF_ADDR);
                    ram[BENCH_SHAPE] = (uint8_t)shape;
                    ram[BENCH_DIR] = (uint8_t)dir;
                    ram[BENCH_SEEKS] = 1;
                    ram[BENCH_SKIP] = 1;
                    ram[BENCH_LEN] = 0;
                    setup_seeks = run_entry(bench_main, 200000000ULL);

                    reset_state();
                    memcpy(ram + LOAD_ADDR, image, (size_t)bin_size);
                    for (bi = 0; bi < blocks; ++bi) {
                        uint32_t blk = pat ? block_order[bi] : bi;
                        uint32_t base = blk * 512u;
                        for (ci = 0; ci < 2u; ++ci) {
                            uint32_t idx = bi * 2u + ci;
                            uint32_t addr = base + ci * 256u;
                            ram[TABLE_ADDR + idx * 3u + 0] =
                                (uint8_t)(addr & 0xFFu);
                            ram[TABLE_ADDR + idx * 3u + 1] =
                                (uint8_t)((addr >> 8) & 0xFFu);
                            ram[TABLE_ADDR + idx * 3u + 2] =
                                (uint8_t)((addr >> 16) & 0xFFu);
                        }
                    }
                    put16(&ram[BENCH_N], (uint16_t)chunks);
                    put16(&ram[BENCH_DST], BUF_ADDR);
                    ram[BENCH_SHAPE] = (uint8_t)shape;
                    ram[BENCH_DIR] = (uint8_t)dir;
                    ram[BENCH_SEEKS] = 0;
                    ram[BENCH_SKIP] = 1;
                    ram[BENCH_LEN] = 0;
                    setup_noseek = run_entry(bench_main, 200000000ULL);

                    printf("RESULT shape=%s dir=%s pat=%s bytes=%u "
                           "chunks=%u total_cycles=%llu setup_cycles=%llu "
                           "seek_only_cycles=%llu transfer_cycles=%llu "
                           "transfer_cycles_per_512b=%.2f throughput_kib_s=%.3f\n",
                           shape_names[shape], dir ? "write" : "read",
                           pat_name, bytes, chunks,
                           (unsigned long long)total,
                           (unsigned long long)setup_seeks,
                           (unsigned long long)(setup_seeks - setup_noseek),
                           (unsigned long long)(total - setup_seeks),
                           (double)(total - setup_seeks) /
                               (double)(bytes / 512u),
                           kib_per_s(bytes, total));
                }
            }
        }
    }

    free(image);
    rf8m_mock_free(&mock);
    if (failures) {
        printf("rf8m_cycle_bench: FAIL (%d checks)\n", failures);
        return 1;
    }
    printf("rf8m_cycle_bench: PASS\n");
    return 0;
}

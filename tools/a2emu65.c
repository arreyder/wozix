/*
 * a2emu65 -- Fast cycle-accurate Enhanced Apple //e (W65C02) + RamWorks +
 * Language Card + Main/Aux softswitch host test runner powered by vrEmu6502.
 *
 * Models:
 *   - WDC 65C02 (CPU_W65C02) via vrEmu6502
 *   - 64 KiB Main RAM + 64x 64 KiB RamWorks Aux banks ($C073 BANKSEL)
 *   - Main/Aux $0200-$BFFF ($C002-$C005, status $C013/$C014)
 *   - Main/Aux ZP/Stack/LC ($C008/$C009, status $C016)
 *   - Language Card Bank 1 & Bank 2 ($C080-$C08F, status $C011/$C012)
 *   - Optional IRQ injection at a given cycle (--irq-at <cycles>)
 *   - Optional Mockingboard in slot 4 (--mockingboard): the 6522 VIA at
 *     $C400 whose T1L-L latch answers the kernel's own echo probe, with
 *     the AY-3-8910's data bus on VIA port A and its control bus on port
 *     B, plus a --mb-trace register log (A2-1074's boot chime)
 *
 * Usage:
 *   a2emu65 --load main:0x4000:prog.bin --pc 0x4000 [--trace] [--irq-at 50]
 *           [--max-cycles 100000] [--halt-pc 0xFFFF] [--dump main:0x0300:16]
 *           [--mockingboard] [--mb-trace <file>]
 */
#define VR_EMU_6502_STATIC
#include "vendor/vrEmu6502/src/vrEmu6502.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#define MAX_AUX_BANKS 64

static uint8_t main_ram[65536];
static uint8_t main_lc_b1[0x1000];  /* $D000-$DFFF bank 1 */
static uint8_t main_lc_b2[0x1000];  /* $D000-$DFFF bank 2 */
static uint8_t main_lc_hi[0x2000];  /* $E000-$FFFF */
static uint8_t rom_hi[0x3000];      /* $D000-$FFFF ROM fallback */

static uint8_t aux_ram[MAX_AUX_BANKS][65536];
static uint8_t aux_lc_b1[MAX_AUX_BANKS][0x1000];
static uint8_t aux_lc_b2[MAX_AUX_BANKS][0x1000];
static uint8_t aux_lc_hi[MAX_AUX_BANKS][0x2000];

/* Apple //e MMU softswitches */
static bool sw_ramrd = false;    /* $C002/$C003 -> $C013 */
static bool sw_ramwrt = false;   /* $C004/$C005 -> $C014 */
static bool sw_altzp = false;    /* $C008/$C009 -> $C016 */
static bool sw_lc_bank2 = true;  /* $C011: bit7=1 -> bank 2, 0 -> bank 1 */
static bool sw_lc_read = false;  /* $C012: bit7=1 -> LC RAM read, 0 -> ROM */
static bool sw_lc_write = false; /* LC RAM write enabled */
static bool sw_lc_prewrite = false;
static uint8_t sw_banksel = 0;   /* $C073 RamWorks bank (0..63) */

static void lc_switch(uint16_t addr, bool is_read)
{
    /* Standard Apple IIe $C080-$C08F Language Card state machine */
    uint8_t low = (uint8_t)(addr & 0x0F);
    sw_lc_bank2 = (low & 0x08) == 0;
    uint8_t mode = low & 0x03;
    /* Read enable: modes 0 (RAM rd, no wr) and 3 (RAM rd+wr) */
    sw_lc_read = (mode == 0 || mode == 3);
    /* Write enable requires two consecutive reads of odd address (mode 1 or 3) */
    if (mode == 1 || mode == 3) {
        if (is_read) {
            if (sw_lc_prewrite)
                sw_lc_write = true;
            sw_lc_prewrite = true;
        }
    } else {
        sw_lc_write = false;
        sw_lc_prewrite = false;
    }
}

/* ---- Mockingboard: slot 4's 6522 + AY (A2-1074) ----
 *
 * --mockingboard answers the card the kernel's timer tier probes and the
 * boot chime plays; without it slot 4's $C400-$C40F is the floating bus
 * (reads $FF, writes dropped), which is what the physically empty slot
 * on our //e is.  --mb-trace logs every slot-4 access and decodes the AY
 * control bus: the AY's data bus is on VIA port A and its control bits
 * on port B (bit0 BC1, bit1 BDIR, bit2 /RESET) -- exactly how MAME's
 * a2bus_ayboard and the A2FPGA's hdl/mockingboard/mockingboard.sv wire
 * it.  A $C0FF write is the A2-982 program mark and prints as TICK (the
 * boot-chime rig marks its 60 Hz ticks with it).
 */
static bool mb;                          /* --mockingboard: the card is there */
static const char *mb_trace_path;
static FILE *mb_trace_f;
static uint8_t mb_via[16];               /* the VIA's register file */
static uint8_t mb_ay_reg;                /* the AY's latched register number */

static void mb_via_write(uint16_t addr, uint8_t val)
{
    uint8_t reg = (uint8_t)(addr & 0x0F);

    mb_via[reg] = val;
    if (reg == 0x00) {                   /* ORB drives the AY control bus */
        uint8_t ctrl = (uint8_t)(val & 0x07);

        if (!(ctrl & 0x04)) {            /* bit2 low: the AY in reset */
            mb_ay_reg = 0;
            if (mb_trace_f)
                fprintf(mb_trace_f, "AY reset\n");
        } else if ((ctrl & 0x03) == 0x03) {  /* BDIR=1, BC1=1: latch */
            mb_ay_reg = mb_via[0x01];
            if (mb_trace_f)
                fprintf(mb_trace_f, "AY latch %02X\n", mb_ay_reg);
        } else if ((ctrl & 0x03) == 0x02) {  /* BDIR=1, BC1=0: write */
            if (mb_trace_f)
                fprintf(mb_trace_f, "AY write %02X %02X\n", mb_ay_reg, mb_via[0x01]);
        }
    }
}

static uint8_t mem_read(uint16_t addr, bool isDbg)
{
    uint8_t b = sw_banksel & (MAX_AUX_BANKS - 1);
    if (addr < 0x0200)
        return sw_altzp ? aux_ram[b][addr] : main_ram[addr];
    if (addr < 0xC000)
        return sw_ramrd ? aux_ram[b][addr] : main_ram[addr];
    if (addr < 0xD000) {
        if (!isDbg && addr >= 0xC080 && addr <= 0xC08F) {
            lc_switch(addr, true);
            return 0x00;
        }
        if ((mb || mb_trace_f) && addr >= 0xC400 && addr <= 0xC40F) {
            uint8_t v = mb ? mb_via[addr & 0x0F] : 0xFF;   /* floating bus */

            if (mb_trace_f)
                fprintf(mb_trace_f, "R %04X %02X\n", addr, v);
            return v;
        }
        switch (addr) {
        case 0xC011: return sw_lc_bank2 ? 0x80 : 0x00;
        case 0xC012: return sw_lc_read ? 0x80 : 0x00;
        case 0xC013: return sw_ramrd ? 0x80 : 0x00;
        case 0xC014: return sw_ramwrt ? 0x80 : 0x00;
        case 0xC016: return sw_altzp ? 0x80 : 0x00;
        default: return main_ram[addr];
        }
    }
    /* $D000-$FFFF */
    if (!sw_lc_read)
        return rom_hi[addr - 0xD000];
    if (addr < 0xE000) {
        uint16_t off = addr - 0xD000;
        if (sw_altzp)
            return sw_lc_bank2 ? aux_lc_b2[b][off] : aux_lc_b1[b][off];
        return sw_lc_bank2 ? main_lc_b2[off] : main_lc_b1[off];
    }
    uint16_t off = addr - 0xE000;
    return sw_altzp ? aux_lc_hi[b][off] : main_lc_hi[off];
}

static void mem_write(uint16_t addr, uint8_t val)
{
    uint8_t b = sw_banksel & (MAX_AUX_BANKS - 1);
    if (addr < 0x0200) {
        if (sw_altzp) aux_ram[b][addr] = val;
        else main_ram[addr] = val;
        return;
    }
    if (addr < 0xC000) {
        if (sw_ramwrt) aux_ram[b][addr] = val;
        else main_ram[addr] = val;
        return;
    }
    if (addr < 0xD000) {
        if (addr >= 0xC080 && addr <= 0xC08F) {
            lc_switch(addr, false);
            return;
        }
        if (addr == 0xC0FF && mb_trace_f) {
            fprintf(mb_trace_f, "TICK\n");     /* A2-982 program mark */
            return;
        }
        if ((mb || mb_trace_f) && addr >= 0xC400 && addr <= 0xC40F) {
            if (mb_trace_f)
                fprintf(mb_trace_f, "W %04X %02X\n", addr, val);
            if (mb)
                mb_via_write(addr, val);
            return;
        }
        switch (addr) {
        case 0xC002: sw_ramrd = false; break;
        case 0xC003: sw_ramrd = true; break;
        case 0xC004: sw_ramwrt = false; break;
        case 0xC005: sw_ramwrt = true; break;
        case 0xC008: sw_altzp = false; break;
        case 0xC009: sw_altzp = true; break;
        case 0xC073: sw_banksel = val; break;
        default: main_ram[addr] = val; break;
        }
        return;
    }
    /* $D000-$FFFF */
    if (!sw_lc_write)
        return;
    if (addr < 0xE000) {
        uint16_t off = addr - 0xD000;
        if (sw_altzp) {
            if (sw_lc_bank2) aux_lc_b2[b][off] = val;
            else aux_lc_b1[b][off] = val;
        } else {
            if (sw_lc_bank2) main_lc_b2[off] = val;
            else main_lc_b1[off] = val;
        }
        return;
    }
    uint16_t off = addr - 0xE000;
    if (sw_altzp) aux_lc_hi[b][off] = val;
    else main_lc_hi[off] = val;
}

static bool load_region(const char *spec)
{
    /* format: <region>:<addr>:<file>
     * regions: main, aux<N>, lcb1, lcb2, lchi, rom */
    char buf[512];
    strncpy(buf, spec, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';
    char *c1 = strchr(buf, ':');
    if (!c1) return false;
    *c1 = '\0';
    char *c2 = strchr(c1 + 1, ':');
    if (!c2) return false;
    *c2 = '\0';
    const char *region = buf;
    uint32_t addr = (uint32_t)strtoul(c1 + 1, NULL, 0);
    const char *path = c2 + 1;

    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "a2emu65: cannot open %s\n", path);
        return false;
    }
    int ch;
    while ((ch = fgetc(f)) != EOF && addr < 0x10000) {
        uint8_t v = (uint8_t)ch;
        if (strcmp(region, "main") == 0) {
            main_ram[addr] = v;
        } else if (strncmp(region, "aux", 3) == 0) {
            unsigned bk = (unsigned)strtoul(region + 3, NULL, 0) & (MAX_AUX_BANKS - 1);
            aux_ram[bk][addr] = v;
        } else if (strcmp(region, "lcb1") == 0 && addr >= 0xD000 && addr < 0xE000) {
            main_lc_b1[addr - 0xD000] = v;
        } else if (strcmp(region, "lcb2") == 0 && addr >= 0xD000 && addr < 0xE000) {
            main_lc_b2[addr - 0xD000] = v;
        } else if (strcmp(region, "lchi") == 0 && addr >= 0xE000) {
            main_lc_hi[addr - 0xE000] = v;
        } else if (strcmp(region, "rom") == 0 && addr >= 0xD000) {
            rom_hi[addr - 0xD000] = v;
        }
        addr++;
    }
    fclose(f);
    return true;
}

static void dump_region(const char *spec)
{
    char buf[256];
    strncpy(buf, spec, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';
    char *c1 = strchr(buf, ':');
    if (!c1) return;
    *c1 = '\0';
    char *c2 = strchr(c1 + 1, ':');
    if (!c2) return;
    *c2 = '\0';
    const char *region = buf;
    uint32_t addr = (uint32_t)strtoul(c1 + 1, NULL, 0);
    uint32_t len = (uint32_t)strtoul(c2 + 1, NULL, 0);

    printf("%s:$%04X:", region, addr);
    for (uint32_t i = 0; i < len && addr + i < 0x10000; i++) {
        uint16_t a = (uint16_t)(addr + i);
        uint8_t v = 0;
        if (strcmp(region, "main") == 0) v = main_ram[a];
        else if (strncmp(region, "aux", 3) == 0)
            v = aux_ram[strtoul(region + 3, NULL, 0) & (MAX_AUX_BANKS - 1)][a];
        else if (strcmp(region, "lcb1") == 0 && a >= 0xD000 && a < 0xE000) v = main_lc_b1[a - 0xD000];
        else if (strcmp(region, "lcb2") == 0 && a >= 0xD000 && a < 0xE000) v = main_lc_b2[a - 0xD000];
        else if (strcmp(region, "lchi") == 0 && a >= 0xE000) v = main_lc_hi[a - 0xE000];
        printf(" %02X", v);
    }
    printf("\n");
}

/* Profile the pre-step mapping. LC $E000+ is shared by both LC banks. */
enum { MAIN, LCB1, LCB2, LCHI, ROM, AUX };
#define PROFILE_REGIONS (AUX + 4 * MAX_AUX_BANKS)

static unsigned profile_region(uint16_t pc)
{
    unsigned aux = AUX + 4 * (sw_banksel & (MAX_AUX_BANKS - 1));
    if (pc < 0xD000) {
        bool mapped = pc < 0x0200 ? sw_altzp : pc < 0xC000 && sw_ramrd;
        return mapped ? aux : MAIN;
    }
    if (!sw_lc_read)
        return ROM;
    unsigned lc = pc >= 0xE000 ? LCHI : sw_lc_bank2 ? LCB2 : LCB1;
    return sw_altzp ? aux + lc : lc;
}

static void profile_name(char *name, size_t size, unsigned region, unsigned pc)
{
    static const char *const names[] = {"main", "lcb1", "lcb2", "lchi", "rom"};
    if (region < AUX) {
        snprintf(name, size, "%s:$%04X", names[region], pc);
    } else {
        unsigned lc = (region - AUX) % 4;
        snprintf(name, size, "aux%u%s%s:$%04X", (region - AUX) / 4,
                 lc ? "-" : "", lc ? names[lc] : "", pc);
    }
}

/* The pprof profile.proto uses varints and length-delimited records here.
 * Every message below fits in 64 bytes (including its outer field header). */
static void proto_uint(uint8_t **out, uint64_t value)
{
    while (value >= 128) {
        *(*out)++ = (uint8_t)(value | 128);
        value >>= 7;
    }
    *(*out)++ = (uint8_t)value;
}

static void proto_field(uint8_t **out, unsigned field, uint64_t value)
{
    proto_uint(out, field << 3);
    proto_uint(out, value);
}

static bool proto_record(gzFile file, unsigned field, const void *data, unsigned size)
{
    uint8_t header[16], *end = header;
    proto_uint(&end, (field << 3) | 2);
    proto_uint(&end, size);
    unsigned length = (unsigned)(end - header);
    return gzwrite(file, header, length) == (int)length &&
           (!size || gzwrite(file, data, size) == (int)size);
}

static bool profile_sample(gzFile file, unsigned id, uint64_t address,
                           uint64_t cycles, const char *name)
{
    uint8_t buf[64], *end = buf;
    /* Sample.location_id and Sample.value use unpacked repeated varints. */
    proto_field(&end, 1, id);
    proto_field(&end, 2, cycles);
    if (!proto_record(file, 2, buf, end - buf))
        return false;

    end = buf;
    proto_field(&end, 1, id);               /* Location.id */
    proto_field(&end, 3, address);          /* Location.address */
    *end++ = (4 << 3) | 2;                  /* Location.line */
    uint8_t line[16], *line_end = line;
    proto_field(&line_end, 1, id);          /* Line.function_id */
    proto_uint(&end, line_end - line);
    memcpy(end, line, line_end - line);
    end += line_end - line;
    if (!proto_record(file, 4, buf, end - buf))
        return false;

    end = buf;
    proto_field(&end, 1, id);               /* Function.id */
    proto_field(&end, 2, id + 1);           /* Function.name */
    return proto_record(file, 5, buf, end - buf) &&
           proto_record(file, 6, name, strlen(name));
}

static bool write_profile(const char *path, bool json, uint64_t **counts, uint64_t total)
{
    FILE *out = json ? fopen(path, "w") : NULL;
    gzFile compressed = json ? NULL : gzopen(path, "wb1");
    if (!out && !compressed)
        return false;

    bool ok;
    if (json) {
        ok = fprintf(out, "{\"cycles\":%" PRIu64 ",\"samples\":[", total) >= 0;
    } else {
        const uint8_t value_type[] = {8, 1, 16, 1}; /* cycles as type and unit */
        ok = proto_record(compressed, 6, "", 0) &&
             proto_record(compressed, 6, "cycles", 6) &&
             proto_record(compressed, 1, value_type, sizeof(value_type));
    }

    unsigned id = 0;
    for (unsigned region = 0; ok && region < PROFILE_REGIONS; region++) {
        if (!counts[region])
            continue;
        for (unsigned pc = 0; ok && pc < 65536; pc++) {
            uint64_t cycles = counts[region][pc];
            if (!cycles)
                continue;
            char name[32];
            profile_name(name, sizeof(name), region, pc);
            if (json) {
                ok = fprintf(out, "%s{\"location\":\"%s\",\"cycles\":%" PRIu64 "}",
                             id ? "," : "", name, cycles) >= 0;
                id++;
            } else {
                ok = profile_sample(compressed, ++id, (region << 16) | pc, cycles, name);
            }
        }
    }

    if (json) {
        if (fputs("]}\n", out) == EOF || ferror(out))
            ok = false;
        if (fclose(out) != 0)
            ok = false;
    } else if (gzclose(compressed) != Z_OK) {
        ok = false;
    }
    return ok;
}

int main(int argc, char **argv)
{
    uint16_t entry_pc = 0x4000;
    uint16_t halt_pc = 0xFFFF;
    uint64_t max_cycles = 100000;
    int64_t irq_at = -1;
    bool trace = false;
    bool halt_on_brk = true;
    const char *profile_path = NULL;
    bool profile_json = false;
    uint64_t *profile_counts[PROFILE_REGIONS];
    const char *dumps[16];
    int ndumps = 0;

    /* Default ROM reset/IRQ vectors -> $FFFF halt sentinel */
    rom_hi[0x2FFC] = 0x00; rom_hi[0x2FFD] = 0x40;
    rom_hi[0x2FFE] = 0xFF; rom_hi[0x2FFF] = 0xFF;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--load") == 0 && i + 1 < argc) {
            if (!load_region(argv[++i])) return 1;
        } else if (strcmp(argv[i], "--pc") == 0 && i + 1 < argc) {
            entry_pc = (uint16_t)strtoul(argv[++i], NULL, 0);
        } else if (strcmp(argv[i], "--halt-pc") == 0 && i + 1 < argc) {
            halt_pc = (uint16_t)strtoul(argv[++i], NULL, 0);
        } else if (strcmp(argv[i], "--max-cycles") == 0 && i + 1 < argc) {
            max_cycles = strtoull(argv[++i], NULL, 0);
        } else if (strcmp(argv[i], "--irq-at") == 0 && i + 1 < argc) {
            irq_at = strtoll(argv[++i], NULL, 0);
            halt_on_brk = false;
        } else if (strcmp(argv[i], "--lc-ram") == 0) {
            sw_lc_read = true;
            sw_lc_write = true;
        } else if (strcmp(argv[i], "--profile") == 0 && i + 1 < argc) {
            profile_path = argv[++i];
            size_t len = strlen(profile_path);
            profile_json = len >= 5 && strcmp(profile_path + len - 5, ".json") == 0;
            if (!profile_json && (len < 6 || strcmp(profile_path + len - 6, ".pb.gz") != 0)) {
                fprintf(stderr, "a2emu65: --profile requires a .json or .pb.gz path\n");
                return 2;
            }
        } else if (strcmp(argv[i], "--trace") == 0) {
            trace = true;
        } else if (strcmp(argv[i], "--dump") == 0 && i + 1 < argc && ndumps < 16) {
            dumps[ndumps++] = argv[++i];
        } else if (strcmp(argv[i], "--mockingboard") == 0) {
            mb = true;
        } else if (strcmp(argv[i], "--mb-trace") == 0 && i + 1 < argc) {
            mb_trace_path = argv[++i];
        } else {
            fprintf(stderr, "usage: a2emu65 --load <region>:<addr>:<file> --pc <addr> [--lc-ram] [--irq-at <cyc>] [--max-cycles <N>] [--halt-pc <addr>] [--trace] [--profile <out.json|out.pb.gz>] [--dump <region>:<addr>:<len>] [--mockingboard] [--mb-trace <file>]\n");
            return 2;
        }
    }

    if (mb_trace_path) {
        mb_trace_f = fopen(mb_trace_path, "w");
        if (!mb_trace_f) {
            fprintf(stderr, "a2emu65: cannot write %s\n", mb_trace_path);
            return 2;
        }
    }

    /* Plant RTS sentinel $FFFF on stack at $01FE/$01FF (and $0101/$0102 for SP=$00) */
    rom_hi[0x2FFC] = (uint8_t)(entry_pc & 0xFF);
    rom_hi[0x2FFD] = (uint8_t)(entry_pc >> 8);
    main_ram[0x01FE] = 0xFF;
    main_ram[0x01FF] = 0xFF;
    main_ram[0x0101] = 0xFF;
    main_ram[0x0102] = 0xFF;

    VrEmu6502 *cpu = vrEmu6502New(CPU_W65C02, mem_read, mem_write);
    vrEmu6502Reset(cpu);
    /* Complete the 7-cycle reset sequence so SP initializes to $FD and PC loads reset vector */
    vrEmu6502InstCycle(cpu);
    vrEmu6502SetPC(cpu, entry_pc);

    uint64_t cycles = 0;
    const char *reason = "MAX_CYCLES";
    char dis[64];

    if (profile_path)
        memset(profile_counts, 0, sizeof(profile_counts));

    while (cycles < max_cycles) {
        uint16_t pc = vrEmu6502GetPC(cpu);
        if (pc == halt_pc || pc == 0x0000) {
            reason = (pc == halt_pc) ? "HALT_PC" : "RTS_SENTINEL";
            break;
        }
        uint8_t op = mem_read(pc, true);
        if (halt_on_brk && op == 0x00) {
            reason = "BRK";
            break;
        }
        if (trace) {
            vrEmu6502DisassembleInstruction(cpu, pc, sizeof(dis), dis, NULL, NULL);
            printf("%6llu  $%04X  %-18s  A=%02X X=%02X Y=%02X SP=%02X P=%02X  R=%c W=%c ZP=%c LC=%s%c B=%02X\n",
                   (unsigned long long)cycles, pc, dis,
                   vrEmu6502GetAcc(cpu), vrEmu6502GetX(cpu), vrEmu6502GetY(cpu),
                   vrEmu6502GetStackPointer(cpu), vrEmu6502GetStatus(cpu),
                   sw_ramrd ? 'A' : 'M', sw_ramwrt ? 'A' : 'M', sw_altzp ? 'A' : 'M',
                   sw_lc_read ? (sw_lc_bank2 ? "B2" : "B1") : "RO",
                   sw_lc_write ? 'W' : '-', sw_banksel);
        }
        if (irq_at >= 0 && (int64_t)cycles >= irq_at) {
            *vrEmu6502Int(cpu) = IntRequested;
            irq_at = -1;
        } else {
            *vrEmu6502Int(cpu) = IntCleared;
        }
        if (profile_path) {
            unsigned region = profile_region(pc);
            uint64_t *counts = profile_counts[region];
            if (!counts) {
                counts = calloc(65536, sizeof(*counts));
                if (!counts) {
                    fprintf(stderr, "a2emu65: cannot allocate profile histogram\n");
                    return 1;
                }
                profile_counts[region] = counts;
            }
            uint8_t ticks = vrEmu6502InstCycle(cpu);
            counts[pc] += ticks;
            cycles += ticks;
        } else {
            cycles += vrEmu6502InstCycle(cpu);
        }
    }

    printf("HALT=%s cycles=%llu PC=$%04X A=$%02X X=$%02X Y=$%02X SP=$%02X P=$%02X R=%c W=%c ZP=%c LC=%s%c B=$%02X\n",
           reason, (unsigned long long)cycles, vrEmu6502GetPC(cpu),
           vrEmu6502GetAcc(cpu), vrEmu6502GetX(cpu), vrEmu6502GetY(cpu),
           vrEmu6502GetStackPointer(cpu), vrEmu6502GetStatus(cpu),
           sw_ramrd ? 'A' : 'M', sw_ramwrt ? 'A' : 'M', sw_altzp ? 'A' : 'M',
           sw_lc_read ? (sw_lc_bank2 ? "B2" : "B1") : "RO",
           sw_lc_write ? 'W' : '-', sw_banksel);

    for (int i = 0; i < ndumps; i++)
        dump_region(dumps[i]);

    vrEmu6502Destroy(cpu);
    if (profile_path) {
        bool ok = write_profile(profile_path, profile_json, profile_counts, cycles);
        for (unsigned i = 0; i < PROFILE_REGIONS; i++)
            free(profile_counts[i]);
        if (!ok) {
            fprintf(stderr, "a2emu65: cannot write profile %s\n", profile_path);
            return 1;
        }
    }
    return 0;
}

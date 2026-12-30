/*
 * a2trace — A2FPGA a2trace_v1 passive bus-trace inspector (HOST CLI).
 *
 * Zero dynamic allocation: every buffer is static, sized to the fabric
 * budget (8192 records x 8 B + 48-byte header). I/O uses POSIX
 * open/read/write so nothing in this file allocates; the capture,
 * synth and replay paths it calls are allocation-free by construction.
 *
 * Exit codes: 0 ok, 2 usage, 3 I/O or file too large, 4 integrity.
 */
#define _POSIX_C_SOURCE 200809L

#include <fcntl.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "a2fpga_capture.h"
#include "a2fpga_flight_recorder.h"
#include "a2fpga_replay.h"
#include "a2fpga_synth.h"
#include "a2fpga_trace.h"

#define EXIT_OK        0
#define EXIT_USAGE     2
#define EXIT_IO        3
#define EXIT_INTEGRITY 4

#define OUT_FD 1
#define ERR_FD 2

#define A2TRACE_MAX_FILE \
    (A2F_HEADER_SIZE + A2F_BUDGET_RING_RECORDS * A2F_RECORD_SIZE)

static a2f_event_t g_ring[A2F_BUDGET_RING_RECORDS];
static a2f_event_t g_events[A2F_BUDGET_RING_RECORDS];
static uint8_t g_in[A2TRACE_MAX_FILE];
static uint8_t g_out[A2TRACE_MAX_FILE];
static char g_line[512];

/* ------------------------------------------------------------------ */
/* Small deterministic output helpers (no stdio buffering).            */
/* ------------------------------------------------------------------ */

static void emit(int fd, const char *fmt, ...)
{
    va_list ap;
    int n;
    ssize_t wr;

    va_start(ap, fmt);
    n = vsnprintf(g_line, sizeof(g_line), fmt, ap);
    va_end(ap);
    if (n < 0) {
        return;
    }
    if ((size_t)n >= sizeof(g_line)) {
        n = (int)strlen(g_line); /* truncated long path: still one line */
    }
    wr = write(fd, g_line, (size_t)n);
    (void)wr;
}

static int usage_err(const char *msg)
{
    emit(ERR_FD, "a2trace: %s\n", msg);
    emit(ERR_FD, "try: a2trace --help\n");
    return EXIT_USAGE;
}

static void usage(int fd)
{
    emit(fd, "a2trace - A2FPGA a2trace_v1 passive bus-trace inspector\n");
    emit(fd, "\n");
    emit(fd, "usage: a2trace <command> [options]\n");
    emit(fd, "\n");
    emit(fd, "commands:\n");
    emit(fd, "  gen <out.a2tr> [--scene NAME] [--capacity N] [--records N] [--seed N]\n");
    emit(fd, "      Deterministic synthetic capture. scenes: all (default),\n");
    emit(fd, "      slot-io, lc-bank, irq-rti, dma-wrap, overrun, empty.\n");
    emit(fd, "      capacity 1..8192 (default 8192), seed u32 (default 1),\n");
    emit(fd, "      records sizes the dma-wrap burst (0 = 4x capacity).\n");
    emit(fd, "  info <file.a2tr>\n");
    emit(fd, "      Header, computed CRC32 digests, strict verdict and replay\n");
    emit(fd, "      summary. Exit 0 on a strict pass, 4 otherwise.\n");
    emit(fd, "  verify <file.a2tr>\n");
    emit(fd, "      Strict verdict only. Exit 0 / 4.\n");
    emit(fd, "  export <file.a2tr> [--out <file.txt>]\n");
    emit(fd, "      One text line per record (abs cycle, delta, address, data,\n");
    emit(fd, "      flags, tags). stdout when --out is absent.\n");
    emit(fd, "  import <file.a2tr> --out <reencoded.a2tr>\n");
    emit(fd, "      Strict-verify, decode and re-encode canonically; a valid\n");
    emit(fd, "      v0.1 file must come back byte-identical.\n");
    emit(fd, "  stats <file.a2tr> [--json] [--top N]\n");
    emit(fd, "      Deterministic summary: opcode fetches, $C0xx read/write\n");
    emit(fd, "      totals with per-slot breakdown, IRQ count and IRQ->RTI\n");
    emit(fd, "      min/max/mean latency, top-N hot PCs (ties: lowest PC).\n");
    emit(fd, "  diff <a.a2tr> <b.a2tr>\n");
    emit(fd, "      Compare header metadata and records. Exit 0 identical,\n");
    emit(fd, "      1 divergent (first index/cycle/fields printed), 2 invalid.\n");
    emit(fd, "  hwprofile <file.a2tr> [--json] [--top N] [--initial-bank N]\n");
    emit(fd, "            [--sync-source emu-oracle]\n");
    emit(fd, "      Flight-recorder profile (GitHub #51): bank changes/unknown\n");
    emit(fd, "      banks, per-slot accesses, 4 KiB range hits, dropped events,\n");
    emit(fd, "      reset events/retention. PC hotspots require --sync-source;\n");
    emit(fd, "      PID attribution is unavailable without a process map.\n");
    emit(fd, "  hwcrash <file.a2tr> [--json] [--before N] [--after N]\n");
    emit(fd, "          [--initial-bank N] [--trigger-addr HEX]\n");
    emit(fd, "          [--trigger-rw read|write|any]\n");
    emit(fd, "          [--trigger-mask HEX] [--trigger-value HEX]\n");
    emit(fd, "      Bounded pre-event crash window around the first trigger\n");
    emit(fd, "      (default trigger: first IRQ-flagged record).\n");
    emit(fd, "\n");
    emit(fd, "exit codes: 0 ok, 2 usage, 3 I/O or file too large, 4 integrity.\n");
    emit(fd, "max file %u bytes (%u-record fabric budget + 48-byte header).\n",
         (unsigned)A2TRACE_MAX_FILE, (unsigned)A2F_BUDGET_RING_RECORDS);
}

/* ------------------------------------------------------------------ */
/* Argument and file helpers.                                          */
/* ------------------------------------------------------------------ */

/* 0 = not this option, 1 = consumed (value in *val), -1 = missing value. */
static int arg_value(int argc, char **argv, int *i, const char *key,
                     const char **val)
{
    const char *a = argv[*i];
    size_t k = strlen(key);

    if (strncmp(a, key, k) != 0) {
        return 0;
    }
    if (a[k] == '=') {
        *val = a + k + 1;
        return 1;
    }
    if (a[k] == '\0') {
        if (*i + 1 >= argc) {
            return -1;
        }
        *val = argv[++(*i)];
        return 1;
    }
    return 0;
}

static int parse_num(const char *s, size_t min, size_t max, size_t *out)
{
    char *end = NULL;
    unsigned long v;

    if (s == NULL || *s == '\0' || *s == '-' || *s == '+') {
        return -1;
    }
    v = strtoul(s, &end, 10);
    if (end == NULL || *end != '\0' || v < (unsigned long)min ||
        v > (unsigned long)max) {
        return -1;
    }
    *out = (size_t)v;
    return 0;
}

static int parse_u32(const char *s, uint32_t *out)
{
    size_t v;
    if (parse_num(s, 0u, 0xFFFFFFFFu, &v) != 0) {
        return -1;
    }
    *out = (uint32_t)v;
    return 0;
}

/* Accept decimal or 0x-prefixed hexadecimal (e.g. --trigger-addr 0xC073). */
static int parse_u32_auto(const char *s, uint32_t *out)
{
    char *end = NULL;
    unsigned long v;
    if (s == NULL || *s == '\0' || *s == '-' || *s == '+') {
        return -1;
    }
    v = strtoul(s, &end, 0);
    if (end == NULL || *end != '\0' || v > 0xFFFFFFFFul) {
        return -1;
    }
    *out = (uint32_t)v;
    return 0;
}

/* 0 ok, -1 open, -2 read, -3 file larger than `cap`. */
static int read_file(const char *path, uint8_t *buf, size_t cap, size_t *len)
{
    int fd;
    ssize_t n;
    size_t off = 0;

    fd = open(path, O_RDONLY);
    if (fd < 0) {
        return -1;
    }
    while (off < cap) {
        n = read(fd, buf + off, cap - off);
        if (n < 0) {
            (void)close(fd);
            return -2;
        }
        if (n == 0) {
            break;
        }
        off += (size_t)n;
    }
    if (off == cap) {
        char probe;
        n = read(fd, &probe, 1);
        if (n > 0) {
            (void)close(fd);
            return -3;
        }
        if (n < 0) {
            (void)close(fd);
            return -2;
        }
    }
    (void)close(fd);
    *len = off;
    return 0;
}

static int write_file(const char *path, const uint8_t *buf, size_t len)
{
    int fd;
    size_t off = 0;

    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        return -1;
    }
    while (off < len) {
        ssize_t n = write(fd, buf + off, len - off);
        if (n <= 0) {
            (void)close(fd);
            return -2;
        }
        off += (size_t)n;
    }
    if (close(fd) != 0) {
        return -2;
    }
    return 0;
}

/* Local little-endian readers for the `info` header preview. */
static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static const char *check_reason(a2f_check_t code)
{
    switch (code) {
    case A2F_CHECK_OK:
        return "ok";
    case A2F_CHECK_TRUNC_HEADER:
        return "file shorter than the 48-byte header";
    case A2F_CHECK_BAD_MAGIC:
        return "magic mismatch (expected 0x32525441)";
    case A2F_CHECK_BAD_VERSION:
        return "unsupported version (expected 0x0001)";
    case A2F_CHECK_BAD_HEADER_LEN:
        return "header_len is not 48";
    case A2F_CHECK_BAD_RECORD_SIZE:
        return "record_size is not 8";
    case A2F_CHECK_BAD_RESERVED:
        return "reserved header word is not 0";
    case A2F_CHECK_TRUNC_RECORD:
        return "payload is not a whole number of 8-byte records";
    case A2F_CHECK_COUNT_MISMATCH:
        return "header.recorded disagrees with the payload length";
    case A2F_CHECK_BAD_CAPACITY:
        return "capacity_records is 0 or smaller than recorded";
    case A2F_CHECK_BAD_FLAGS:
        return "IOSEL/DEVSEL flags disagree with the record address";
    case A2F_CHECK_BAD_MARKER:
        return "marker record has bad data or carries SYNC";
    case A2F_CHECK_TOTAL_MISMATCH:
        return "header.total_cycles is not the sum of record deltas";
    default:
        return "unknown verdict";
    }
}

static void fail_lines(const char *path, size_t len, a2f_check_t code,
                       const a2f_check_result_t *res)
{
    emit(OUT_FD, "verdict=fail:%s file=%s bytes=%zu reason=%s\n",
         a2f_check_name(code), path, len, check_reason(code));
    if ((code == A2F_CHECK_BAD_FLAGS || code == A2F_CHECK_BAD_MARKER) &&
        res != NULL) {
        emit(OUT_FD,
             "fail_record=%" PRIu64 " fail_addr=0x%04" PRIx16
             " fail_data=0x%02x fail_flags=0x%02x\n",
             res->record_index, res->address, res->data, res->flags);
    }
}

/* ------------------------------------------------------------------ */
/* Commands.                                                           */
/* ------------------------------------------------------------------ */

static int cmd_gen(int argc, char **argv)
{
    const char *out = NULL;
    const char *scene_name = "all";
    uint32_t seed = 1u;
    size_t capacity = A2F_BUDGET_RING_RECORDS;
    size_t records = 0u;
    size_t len = 0u;
    a2f_scene_t scene;
    a2f_capture_t cap;
    int i;

    for (i = 2; i < argc; i++) {
        const char *v = NULL;
        int m;
        if ((m = arg_value(argc, argv, &i, "--scene", &v)) != 0) {
            if (m < 0) {
                return usage_err("--scene needs a value");
            }
            scene_name = v;
        } else if ((m = arg_value(argc, argv, &i, "--capacity", &v)) != 0) {
            if (m < 0 || parse_num(v, 1u, A2F_BUDGET_RING_RECORDS,
                                   &capacity) != 0) {
                return usage_err("--capacity must be 1..8192");
            }
        } else if ((m = arg_value(argc, argv, &i, "--records", &v)) != 0) {
            if (m < 0 || parse_num(v, 0u, 1000000u, &records) != 0) {
                return usage_err("--records must be 0..1000000");
            }
        } else if ((m = arg_value(argc, argv, &i, "--seed", &v)) != 0) {
            if (m < 0 || parse_u32(v, &seed) != 0) {
                return usage_err("--seed must be a u32");
            }
        } else if (out == NULL) {
            out = argv[i];
        } else {
            return usage_err("unexpected argument");
        }
    }
    if (out == NULL) {
        return usage_err("gen needs an output path");
    }
    if (a2f_scene_parse(scene_name, &scene) != 0) {
        return usage_err("unknown scene (see --help)");
    }
    if (a2f_capture_init(&cap, g_ring, capacity, NULL) != 0) {
        return usage_err("bad capacity");
    }
    if (a2f_synth_run(&cap, scene, seed, records) != 0) {
        return EXIT_IO; /* unreachable for a valid ring */
    }
    if (a2f_capture_serialize(&cap, g_out, sizeof(g_out), &len) != 0) {
        return usage_err("capture does not fit the CLI buffer");
    }
    if (write_file(out, g_out, len) != 0) {
        emit(ERR_FD, "a2trace: cannot write %s\n", out);
        return EXIT_IO;
    }
    emit(OUT_FD,
         "gen scene=%s capacity=%zu seed=%" PRIu32 " captured=%zu offered=%" PRIu64
         " dropped=%" PRIu64 " trigger_hits=%" PRIu64 " bytes=%zu crc32=%08" PRIx32
         " file=%s\n",
         a2f_scene_name(scene), capacity, seed, a2f_capture_count(&cap),
         cap.seen, cap.dropped, cap.trigger_hits, len, a2f_crc32(0u, g_out, len),
         out);
    return EXIT_OK;
}

static int cmd_info(int argc, char **argv)
{
    const char *path;
    size_t len = 0u;
    size_t payload;
    a2f_header_t hdr;
    a2f_replay_stats_t st;
    a2f_check_result_t res;
    unsigned i;
    int rr;

    if (argc != 3) {
        return usage_err("info needs exactly one file");
    }
    path = argv[2];
    rr = read_file(path, g_in, sizeof(g_in), &len);
    if (rr == -3) {
        emit(ERR_FD, "a2trace: %s exceeds the %u-byte CLI limit\n", path,
             (unsigned)sizeof(g_in));
        return EXIT_IO;
    }
    if (rr != 0) {
        emit(ERR_FD, "a2trace: cannot read %s\n", path);
        return EXIT_IO;
    }

    emit(OUT_FD, "file=%s bytes=%zu crc32_raw=%08" PRIx32 "\n", path, len,
         a2f_crc32(0u, g_in, len));
    payload = (len >= A2F_HEADER_SIZE) ? len - A2F_HEADER_SIZE : 0u;
    if (len >= A2F_HEADER_SIZE) {
        emit(OUT_FD,
             "magic=%08" PRIx32 " version=0x%04" PRIx16 " header_len=%" PRIu16
             " record_size=%" PRIu16 " reserved=%" PRIu16 "\n",
             rd32(g_in + 0), rd16(g_in + 4), rd16(g_in + 6), rd16(g_in + 8),
             rd16(g_in + 10));
        emit(OUT_FD, "capacity_records=%" PRIu32 " crc32_records=%08" PRIx32 "\n",
             rd32(g_in + 12),
             (payload % A2F_RECORD_SIZE == 0) ? a2f_crc32(0u, g_in + A2F_HEADER_SIZE, payload)
                                              : 0u);
    } else {
        emit(OUT_FD, "magic=? version=? header_len=? record_size=? reserved=?\n");
        emit(OUT_FD, "capacity_records=? crc32_records=?\n");
    }

    res = a2f_trace_check(g_in, len, &hdr, &st);
    if (res.code != A2F_CHECK_OK) {
        fail_lines(path, len, res.code, &res);
        return EXIT_INTEGRITY;
    }
    emit(OUT_FD, "verdict=ok framing=ok\n");
    emit(OUT_FD,
         "records=%" PRIu64 " total_cycles=%" PRIu64 " dropped=%" PRIu64
         " trigger_hits=%" PRIu64 "\n",
         hdr.recorded, hdr.total_cycles, hdr.dropped, hdr.trigger_hits);
    emit(OUT_FD,
         "opcode_fetches=%" PRIu64 " marker_records=%" PRIu64
         " overflow_markers=%" PRIu64 "\n",
         st.opcode_fetches, st.marker_records, st.overflow_markers);
    emit(OUT_FD,
         "read_count=%" PRIu64 " write_count=%" PRIu64 " irq_events=%" PRIu64
         " rti_fetches=%" PRIu64 "\n",
         st.read_count, st.write_count, st.irq_events, st.rti_fetches);
    emit(OUT_FD,
         "irq_to_rti=%s irq_to_rti_cycles=%" PRIu64 " max_irq_gap_cycles=%" PRIu64
         "\n",
         st.irq_to_rti_valid ? "valid" : "none", st.irq_to_rti_cycles,
         st.max_irq_gap_cycles);
    emit(OUT_FD,
         "c0xx_total=%" PRIu64 " softswitch_count=%" PRIu64
         " slot_io_count=%" PRIu64 " softswitch_transitions=%" PRIu64 "\n",
         st.c0xx_total, st.softswitch_count, st.slot_io_count,
         st.softswitch_transitions);
    emit(OUT_FD, "c0xx_hist=");
    for (i = 0u; i < 16u; i++) {
        emit(OUT_FD, "%s%" PRIu64, (i == 0u) ? "" : ":", st.c0xx_hist[i]);
    }
    emit(OUT_FD, "\n");
    return EXIT_OK;
}

static int cmd_verify(int argc, char **argv)
{
    const char *path;
    size_t len = 0u;
    a2f_header_t hdr;
    a2f_check_result_t res;
    int rr;

    if (argc != 3) {
        return usage_err("verify needs exactly one file");
    }
    path = argv[2];
    rr = read_file(path, g_in, sizeof(g_in), &len);
    if (rr == -3) {
        emit(ERR_FD, "a2trace: %s exceeds the %u-byte CLI limit\n", path,
             (unsigned)sizeof(g_in));
        return EXIT_IO;
    }
    if (rr != 0) {
        emit(ERR_FD, "a2trace: cannot read %s\n", path);
        return EXIT_IO;
    }
    res = a2f_trace_check(g_in, len, &hdr, NULL);
    if (res.code != A2F_CHECK_OK) {
        fail_lines(path, len, res.code, &res);
        return EXIT_INTEGRITY;
    }
    emit(OUT_FD, "verdict=ok file=%s bytes=%zu records=%" PRIu64
         " crc32=%08" PRIx32 "\n",
         path, len, hdr.recorded, a2f_crc32(0u, g_in, len));
    return EXIT_OK;
}

static const char *flag_tags(uint8_t flags, char *buf, size_t buflen)
{
    static const struct {
        uint8_t bit;
        const char *name;
    } tab[] = {{A2F_FLAG_WRITE, "write"},   {A2F_FLAG_SYNC, "sync"},
               {A2F_FLAG_IRQ, "irq"},       {A2F_FLAG_RESET, "reset"},
               {A2F_FLAG_IOSEL, "iosel"},   {A2F_FLAG_DEVSEL, "devsel"},
               {A2F_FLAG_MARKER, "marker"}};
    size_t p = 0u;
    unsigned i;

    for (i = 0u; i < sizeof(tab) / sizeof(tab[0]); i++) {
        if ((flags & tab[i].bit) != 0 && p + strlen(tab[i].name) + 2u < buflen) {
            if (p != 0u) {
                buf[p++] = ',';
            }
            memcpy(buf + p, tab[i].name, strlen(tab[i].name));
            p += strlen(tab[i].name);
        }
    }
    if (p == 0u) {
        buf[p++] = 'r';
        buf[p++] = 'd';
    }
    buf[p] = '\0';
    return buf;
}

static int cmd_export(int argc, char **argv)
{
    const char *path = NULL;
    const char *out = NULL;
    size_t len = 0u;
    size_t count, i;
    uint64_t hdr_total;
    a2f_header_t hdr;
    a2f_replay_stats_t st;
    a2f_check_result_t res;
    uint64_t abs_cycle = 0u;
    char tags[96];
    int fd = OUT_FD;
    int rr;

    for (rr = 2; rr < argc; rr++) {
        const char *v = NULL;
        int m = arg_value(argc, argv, &rr, "--out", &v);
        if (m != 0) {
            if (m < 0) {
                return usage_err("--out needs a value");
            }
            out = v;
        } else if (path == NULL) {
            path = argv[rr];
        } else {
            return usage_err("unexpected argument");
        }
    }
    if (path == NULL) {
        return usage_err("export needs a file (and optional --out)");
    }
    rr = read_file(path, g_in, sizeof(g_in), &len);
    if (rr == -3) {
        emit(ERR_FD, "a2trace: %s exceeds the %u-byte CLI limit\n", path,
             (unsigned)sizeof(g_in));
        return EXIT_IO;
    }
    if (rr != 0) {
        emit(ERR_FD, "a2trace: cannot read %s\n", path);
        return EXIT_IO;
    }
    res = a2f_trace_check(g_in, len, &hdr, &st);
    if (res.code != A2F_CHECK_OK) {
        fail_lines(path, len, res.code, &res);
        return EXIT_INTEGRITY;
    }
    count = (size_t)hdr.recorded;
    if (a2f_replay_decode(g_in, len, g_events, A2F_BUDGET_RING_RECORDS, NULL) != 0) {
        emit(ERR_FD, "a2trace: internal decode disagreement\n");
        return EXIT_INTEGRITY;
    }
    hdr_total = hdr.total_cycles;
    (void)hdr_total;

    if (out != NULL) {
        fd = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd < 0) {
            emit(ERR_FD, "a2trace: cannot write %s\n", out);
            return EXIT_IO;
        }
    }
    emit(fd, "# a2trace export v1 file=%s records=%zu crc32=%08" PRIx32 "\n",
         path, count, a2f_crc32(0u, g_in, len));
    for (i = 0u; i < count; i++) {
        const a2f_event_t *ev = &g_events[i];
        abs_cycle += ev->delta_cycles;
        emit(fd,
             "record %zu abs=%" PRIu64 " delta=%" PRIu32 " addr=0x%04" PRIx16
             " data=0x%02x flags=0x%02x tags=%s\n",
             i, abs_cycle, ev->delta_cycles, ev->address, ev->data, ev->flags,
             flag_tags(ev->flags, tags, sizeof(tags)));
    }
    emit(fd, "records=%zu total_cycles=%" PRIu64 " dropped=%" PRIu64
         " trigger_hits=%" PRIu64 " c0xx_total=%" PRIu64
         " softswitch_transitions=%" PRIu64 "\n",
         count, st.total_cycles, hdr.dropped, hdr.trigger_hits, st.c0xx_total,
         st.softswitch_transitions);
    if (out != NULL && close(fd) != 0) {
        return EXIT_IO;
    }
    return EXIT_OK;
}

static int cmd_import(int argc, char **argv)
{
    const char *path = NULL;
    const char *out = NULL;
    size_t len = 0u;
    size_t olen = 0u;
    size_t count;
    a2f_header_t hdr;
    a2f_replay_stats_t st;
    a2f_check_result_t res;
    int i;
    int rr;

    for (i = 2; i < argc; i++) {
        const char *v = NULL;
        int m = arg_value(argc, argv, &i, "--out", &v);
        if (m != 0) {
            if (m < 0) {
                return usage_err("--out needs a value");
            }
            out = v;
        } else if (path == NULL) {
            path = argv[i];
        } else {
            return usage_err("unexpected argument");
        }
    }
    if (path == NULL || out == NULL) {
        return usage_err("import needs <file> and --out <file>");
    }
    rr = read_file(path, g_in, sizeof(g_in), &len);
    if (rr == -3) {
        emit(ERR_FD, "a2trace: %s exceeds the %u-byte CLI limit\n", path,
             (unsigned)sizeof(g_in));
        return EXIT_IO;
    }
    if (rr != 0) {
        emit(ERR_FD, "a2trace: cannot read %s\n", path);
        return EXIT_IO;
    }
    res = a2f_trace_check(g_in, len, &hdr, &st);
    if (res.code != A2F_CHECK_OK) {
        fail_lines(path, len, res.code, &res);
        return EXIT_INTEGRITY;
    }
    count = (size_t)hdr.recorded;
    if (a2f_replay_decode(g_in, len, g_events, A2F_BUDGET_RING_RECORDS, NULL) != 0) {
        emit(ERR_FD, "a2trace: internal decode disagreement\n");
        return EXIT_INTEGRITY;
    }
    if (a2f_trace_encode(&hdr, g_events, count, g_out, sizeof(g_out), &olen) != 0 ||
        olen != len || memcmp(g_out, g_in, len) != 0) {
        emit(OUT_FD,
             "import byte-identical=0 file=%s bytes=%zu reencoded=%zu"
             " crc32=%08" PRIx32 "\n",
             path, len, olen, a2f_crc32(0u, g_out, olen));
        return EXIT_INTEGRITY;
    }
    if (write_file(out, g_out, olen) != 0) {
        emit(ERR_FD, "a2trace: cannot write %s\n", out);
        return EXIT_IO;
    }
    emit(OUT_FD,
         "import byte-identical=1 records=%zu bytes=%zu crc32=%08" PRIx32
         " file=%s out=%s\n",
         count, olen, a2f_crc32(0u, g_out, olen), path, out);
    return EXIT_OK;
}

/* --- stats (A2-1593) ---------------------------------------------------- */

/* SYNC-fetch histogram over all 16-bit PCs; BSS-only, zero allocation. */
static uint16_t g_pc_counts[65536];
static uint64_t g_abs_cycles[A2F_BUDGET_RING_RECORDS];

#define A2TRACE_TOP_MAX 64u

static int cmd_stats(int argc, char **argv)
{
    const char *path = NULL;
    size_t top = 8u;
    size_t len = 0u, i;
    uint64_t count, c0_reads = 0u, c0_writes = 0u;
    uint64_t slot_reads[8], slot_writes[8];
    struct {
        uint16_t pc;
        uint64_t count;
    } hot[A2TRACE_TOP_MAX];
    size_t hot_n = 0u;
    uint64_t irq_mean;
    uint32_t crc;
    a2f_header_t hdr;
    a2f_replay_stats_t st;
    a2f_check_result_t res;
    int json = 0;
    int rr;

    for (i = 2u; i < (size_t)argc; i++) {
        if (strcmp(argv[i], "--json") == 0) {
            json = 1;
        } else if (strcmp(argv[i], "--top") == 0 &&
                   (i + 1u) < (size_t)argc) {
            if (parse_num(argv[i + 1], 1u, A2TRACE_TOP_MAX, &top) != 0) {
                return usage_err("--top must be 1..64");
            }
            i++;
        } else if (strcmp(argv[i], "-h") == 0 ||
                   strcmp(argv[i], "--help") == 0) {
            usage(OUT_FD);
            return EXIT_OK;
        } else if (path == NULL) {
            path = argv[i];
        } else {
            return usage_err("unexpected argument");
        }
    }
    if (path == NULL) {
        return usage_err("stats needs a file");
    }
    rr = read_file(path, g_in, sizeof(g_in), &len);
    if (rr == -3) {
        emit(ERR_FD, "a2trace: %s exceeds the %u-byte CLI limit\n", path,
             (unsigned)sizeof(g_in));
        return EXIT_IO;
    }
    if (rr != 0) {
        emit(ERR_FD, "a2trace: cannot read %s\n", path);
        return EXIT_IO;
    }
    crc = a2f_crc32(0u, g_in, len);
    res = a2f_trace_check(g_in, len, &hdr, &st);
    if (res.code != A2F_CHECK_OK) {
        fail_lines(path, len, res.code, &res);
        return EXIT_INTEGRITY;
    }
    if (a2f_replay_decode(g_in, len, g_events, A2F_BUDGET_RING_RECORDS, NULL) !=
        0) {
        emit(ERR_FD, "a2trace: internal decode disagreement\n");
        return EXIT_INTEGRITY;
    }
    count = hdr.recorded;

    memset(g_pc_counts, 0, sizeof(g_pc_counts));
    memset(slot_reads, 0, sizeof(slot_reads));
    memset(slot_writes, 0, sizeof(slot_writes));
    for (i = 0u; i < count; i++) {
        const a2f_event_t *ev = &g_events[i];
        unsigned slot;

        if ((ev->flags & A2F_FLAG_MARKER) != 0) {
            continue; /* synthesized markers are not bus cycles */
        }
        if ((ev->flags & A2F_FLAG_SYNC) != 0) {
            g_pc_counts[ev->address]++;
        }
        if ((ev->address & 0xFF00u) != 0xC000u) {
            continue;
        }
        if ((ev->flags & A2F_FLAG_WRITE) != 0) {
            c0_writes++;
        } else {
            c0_reads++;
        }
        if (ev->address >= 0xC080u) {
            slot = (unsigned)((ev->address - 0xC080u) >> 4) & 7u;
            if ((ev->flags & A2F_FLAG_WRITE) != 0) {
                slot_writes[slot]++;
            } else {
                slot_reads[slot]++;
            }
        }
    }

    /* Top-N PCs: highest count first, ties by ascending PC (strict >). */
    for (i = 0u; i < top; i++) {
        uint32_t best = 0u;
        uint64_t best_count = 0u;
        uint32_t a;
        for (a = 0u; a < 65536u; a++) {
            if (g_pc_counts[a] > best_count) {
                best_count = g_pc_counts[a];
                best = a;
            }
        }
        if (best_count == 0u) {
            break;
        }
        hot[hot_n].pc = (uint16_t)best;
        hot[hot_n].count = best_count;
        hot_n++;
        g_pc_counts[best] = 0u;
    }

    irq_mean = (st.irq_rti_count != 0u)
                   ? st.irq_rti_sum_cycles / st.irq_rti_count
                   : 0u;

    if (json) {
        emit(OUT_FD, "{\"file\":\"%s\",\"bytes\":%zu,\"crc32\":\"%08" PRIx32
                     "\",\"records\":%" PRIu64 ",\"opcode_fetches\":%" PRIu64
                     ",\"c0xx_reads\":%" PRIu64 ",\"c0xx_writes\":%" PRIu64
                     ",\n",
             path, len, crc, count, st.opcode_fetches, c0_reads, c0_writes);
        emit(OUT_FD, " \"slot_reads\":[");
        for (i = 0u; i < 8u; i++) {
            emit(OUT_FD, "%s%" PRIu64, (i == 0u) ? "" : ",", slot_reads[i]);
        }
        emit(OUT_FD, "],\"slot_writes\":[");
        for (i = 0u; i < 8u; i++) {
            emit(OUT_FD, "%s%" PRIu64, (i == 0u) ? "" : ",", slot_writes[i]);
        }
        emit(OUT_FD, "],\n");
        emit(OUT_FD, " \"irq_events\":%" PRIu64 ",\"irq_rti_count\":%" PRIu64
                     ",\"irq_rti_min\":%" PRIu64 ",\"irq_rti_max\":%" PRIu64
                     ",\"irq_rti_mean\":%" PRIu64 ",\n",
             st.irq_events, st.irq_rti_count, st.irq_rti_min_cycles,
             st.irq_rti_max_cycles, irq_mean);
        emit(OUT_FD, " \"top_pcs\":[");
        for (i = 0u; i < hot_n; i++) {
            emit(OUT_FD, "%s{\"pc\":\"0x%04x\",\"count\":%" PRIu64 "}",
                 (i == 0u) ? "" : ",", hot[i].pc, hot[i].count);
        }
        emit(OUT_FD, "]}\n");
        return EXIT_OK;
    }

    emit(OUT_FD,
         "stats file=%s bytes=%zu crc32=%08" PRIx32 " records=%" PRIu64
         " opcode_fetches=%" PRIu64 "\n",
         path, len, crc, count, st.opcode_fetches);
    emit(OUT_FD, "c0xx_reads=%" PRIu64 " c0xx_writes=%" PRIu64 "\n", c0_reads,
         c0_writes);
    for (i = 0u; i < 8u; i++) {
        emit(OUT_FD, "slot %zu reads=%" PRIu64 " writes=%" PRIu64 "\n", i,
             slot_reads[i], slot_writes[i]);
    }
    emit(OUT_FD,
         "irq_events=%" PRIu64 " irq_rti_count=%" PRIu64
         " irq_rti_min=%" PRIu64 " irq_rti_max=%" PRIu64
         " irq_rti_mean=%" PRIu64 "\n",
         st.irq_events, st.irq_rti_count, st.irq_rti_min_cycles,
         st.irq_rti_max_cycles, irq_mean);
    for (i = 0u; i < hot_n; i++) {
        emit(OUT_FD, "top_pc 0x%04x %" PRIu64 "\n", hot[i].pc, hot[i].count);
    }
    return EXIT_OK;
}

/* --- hwprofile / hwcrash (GitHub #51) --------------------------------- */

static void sort_hot_ranges(const uint64_t *hits, size_t top,
                            size_t *bins_out, size_t *n_out)
{
    uint64_t work[A2FR_RANGE_BINS];
    size_t n = 0u;
    size_t i, k;

    for (i = 0u; i < A2FR_RANGE_BINS; i++) {
        work[i] = hits[i];
    }
    for (k = 0u; k < top && k < A2FR_RANGE_BINS; k++) {
        size_t best = 0u;
        uint64_t best_hits = 0u;
        for (i = 0u; i < A2FR_RANGE_BINS; i++) {
            if (work[i] > best_hits) {
                best_hits = work[i];
                best = i;
            }
        }
        if (best_hits == 0u) {
            break;
        }
        bins_out[n] = best;
        n++;
        work[best] = 0u;
    }
    *n_out = n;
}

static void sort_hot_pcs(const uint16_t *counts, size_t top,
                         uint16_t *pcs_out, uint64_t *counts_out,
                         size_t *n_out)
{
    uint16_t work[65536];
    size_t n = 0u;
    size_t k;

    memcpy(work, counts, sizeof(work));
    for (k = 0u; k < top && k < A2TRACE_TOP_MAX; k++) {
        uint32_t best = 0u;
        uint32_t best_count = 0u;
        uint32_t a;
        for (a = 0u; a < 65536u; a++) {
            if (work[a] > best_count) {
                best_count = work[a];
                best = a;
            }
        }
        if (best_count == 0u) {
            break;
        }
        pcs_out[n] = (uint16_t)best;
        counts_out[n] = best_count;
        n++;
        work[best] = 0u;
    }
    *n_out = n;
}

static int cmd_hwprofile(int argc, char **argv)
{
    const char *path = NULL;
    const char *sync_source = NULL;
    size_t top = 8u;
    size_t len = 0u, i;
    size_t count;
    int argi;
    uint64_t overflow_markers = 0u, dropped_events;
    a2f_header_t hdr;
    a2f_replay_stats_t st;
    a2f_check_result_t res;
    a2fr_profile_t prof;
    int initial_bank_known = 0;
    uint8_t initial_bank = 0u;
    int json = 0;
    int rr;
    size_t hot_bins[A2FR_RANGE_BINS];
    size_t hot_bin_n = 0u;
    uint16_t hot_pcs[A2TRACE_TOP_MAX];
    uint64_t hot_pc_counts[A2TRACE_TOP_MAX];
    size_t hot_pc_n = 0u;
    const char *pc_attr = "unavailable";
    const char *pc_reason = "no-reliable-sync-source";

    for (argi = 2; argi < argc; argi++) {
        const char *v = NULL;
        int m;
        if (strcmp(argv[argi], "--json") == 0) {
            json = 1;
        } else if (strcmp(argv[argi], "-h") == 0 ||
                   strcmp(argv[argi], "--help") == 0) {
            usage(OUT_FD);
            return EXIT_OK;
        } else if ((m = arg_value(argc, argv, &argi, "--top", &v)) != 0) {
            if (m < 0 || parse_num(v, 1u, A2TRACE_TOP_MAX, &top) != 0) {
                return usage_err("--top must be 1..64");
            }
        } else if ((m = arg_value(argc, argv, &argi, "--initial-bank", &v)) != 0) {
            size_t bank_n;
            if (m < 0 || parse_num(v, 0u, 127u, &bank_n) != 0) {
                return usage_err("--initial-bank must be 0..127");
            }
            initial_bank_known = 1;
            initial_bank = (uint8_t)bank_n;
        } else if ((m = arg_value(argc, argv, &argi, "--sync-source", &v)) != 0) {
            if (m < 0 || strcmp(v, "emu-oracle") != 0) {
                return usage_err("--sync-source must be emu-oracle");
            }
            sync_source = v;
        } else if (path == NULL) {
            path = argv[argi];
        } else {
            return usage_err("unexpected argument");
        }
    }
    if (path == NULL) {
        return usage_err("hwprofile needs a file");
    }
    rr = read_file(path, g_in, sizeof(g_in), &len);
    if (rr == -3) {
        emit(ERR_FD, "a2trace: %s exceeds the %u-byte CLI limit\n", path,
             (unsigned)sizeof(g_in));
        return EXIT_IO;
    }
    if (rr != 0) {
        emit(ERR_FD, "a2trace: cannot read %s\n", path);
        return EXIT_IO;
    }
    res = a2f_trace_check(g_in, len, &hdr, &st);
    if (res.code != A2F_CHECK_OK) {
        fail_lines(path, len, res.code, &res);
        return EXIT_INTEGRITY;
    }
    if (a2f_replay_decode(g_in, len, g_events, A2F_BUDGET_RING_RECORDS,
                          NULL) != 0) {
        emit(ERR_FD, "a2trace: internal decode disagreement\n");
        return EXIT_INTEGRITY;
    }
    count = (size_t)hdr.recorded;
    a2fr_profile_init(&prof, initial_bank_known, initial_bank);
    memset(g_pc_counts, 0, sizeof(g_pc_counts));
    for (i = 0u; i < count; i++) {
        const a2f_event_t *ev = &g_events[i];
        a2fr_profile_event(&prof, ev);
        if ((ev->flags & A2F_FLAG_MARKER) != 0u) {
            if (ev->data == A2F_MARKER_OVERFLOW) {
                overflow_markers++;
            }
        } else if ((ev->flags & A2F_FLAG_SYNC) != 0u) {
            g_pc_counts[ev->address]++;
        }
    }
    dropped_events = hdr.dropped + overflow_markers;
    if (sync_source != NULL) {
        if (prof.instruction_fetches == 0u) {
            pc_attr = "unavailable";
            pc_reason = "no-sync-records";
        } else {
            pc_attr = sync_source;
            pc_reason = "reliable-sync";
            sort_hot_pcs(g_pc_counts, top, hot_pcs, hot_pc_counts,
                         &hot_pc_n);
        }
    }
    sort_hot_ranges(prof.range_hits, top, hot_bins, &hot_bin_n);

    if (json) {
        emit(OUT_FD, "{\"file\":\"%s\",\"records\":%" PRIu64
                     ",\"samples\":%" PRIu64 ",\"bus_events\":%" PRIu64
                     ",\"marker_events\":%" PRIu64 ",\n",
             path, hdr.recorded, prof.samples, prof.bus_events,
             prof.marker_events);
        emit(OUT_FD, " \"dropped_header\":%" PRIu64
                     ",\"overflow_markers\":%" PRIu64
                     ",\"dropped_events\":%" PRIu64 ",\n",
             hdr.dropped, overflow_markers, dropped_events);
        emit(OUT_FD, " \"bank\":{\"initial_known\":%d,\"initial\":%u,"
                     "\"final_known\":%u,\"final\":%u,\"changes\":%" PRIu64
                     ",\"unknown_writes\":%" PRIu64
                     ",\"unknown_accesses\":%" PRIu64 "},\n",
             initial_bank_known, (unsigned)initial_bank,
             (unsigned)prof.bank_known, (unsigned)prof.bank,
             prof.bank_changes, prof.unknown_bank_writes,
             prof.unknown_bank_accesses);
        emit(OUT_FD, " \"slot_reads\":[");
        for (i = 0u; i < A2FR_SLOT_COUNT; i++) {
            emit(OUT_FD, "%s%" PRIu64, (i == 0u) ? "" : ",",
                 prof.slot_reads[i]);
        }
        emit(OUT_FD, "],\"slot_writes\":[");
        for (i = 0u; i < A2FR_SLOT_COUNT; i++) {
            emit(OUT_FD, "%s%" PRIu64, (i == 0u) ? "" : ",",
                 prof.slot_writes[i]);
        }
        emit(OUT_FD, "],\n \"range_hits\":[");
        for (i = 0u; i < A2FR_RANGE_BINS; i++) {
            emit(OUT_FD, "%s%" PRIu64, (i == 0u) ? "" : ",",
                 prof.range_hits[i]);
        }
        emit(OUT_FD, "],\"hot_ranges\":[");
        for (i = 0u; i < hot_bin_n; i++) {
            emit(OUT_FD, "%s{\"base\":\"0x%04x\",\"hits\":%" PRIu64
                         "}", (i == 0u) ? "" : ",",
                 (unsigned)(hot_bins[i] << A2FR_RANGE_SHIFT),
                 prof.range_hits[hot_bins[i]]);
        }
        emit(OUT_FD, "],\n \"io_page_events\":%" PRIu64
                     ",\"reset_events\":%" PRIu64
                     ",\"reset_retention\":\"%s\","
                     "\"reset_retention_limits\":\"%s\",\n",
             prof.io_page_events, prof.reset_events, A2FR_RESET_RETENTION,
             A2FR_RESET_RETENTION_LIMITS);
        emit(OUT_FD, " \"instruction_fetches\":%" PRIu64
                     ",\"pc_attribution\":\"%s\","
                     "\"pc_attribution_reason\":\"%s\","
                     "\"pid_attribution\":\"unavailable\","
                     "\"pid_attribution_reason\":\"no-process-map\",\n",
             prof.instruction_fetches, pc_attr, pc_reason);
        emit(OUT_FD, " \"top_pcs\":[");
        for (i = 0u; i < hot_pc_n; i++) {
            emit(OUT_FD, "%s{\"pc\":\"0x%04x\",\"count\":%" PRIu64 "}",
                 (i == 0u) ? "" : ",", (unsigned)hot_pcs[i],
                 hot_pc_counts[i]);
        }
        emit(OUT_FD, "]}\n");
        return EXIT_OK;
    }

    emit(OUT_FD, "hwprofile file=%s records=%" PRIu64 " samples=%" PRIu64
                 " bus_events=%" PRIu64 " marker_events=%" PRIu64 "\n",
         path, hdr.recorded, prof.samples, prof.bus_events,
         prof.marker_events);
    emit(OUT_FD, "dropped header=%" PRIu64 " overflow_markers=%" PRIu64
                 " total=%" PRIu64 "\n",
         hdr.dropped, overflow_markers, dropped_events);
    emit(OUT_FD, "bank initial_known=%d initial=%u final_known=%u final=%u"
                 " changes=%" PRIu64 " unknown_writes=%" PRIu64
                 " unknown_accesses=%" PRIu64 "\n",
         initial_bank_known, (unsigned)initial_bank,
         (unsigned)prof.bank_known, (unsigned)prof.bank, prof.bank_changes,
         prof.unknown_bank_writes, prof.unknown_bank_accesses);
    emit(OUT_FD, "io_page_events=%" PRIu64 " reset_events=%" PRIu64
                 " reset_retention=%s\n",
         prof.io_page_events, prof.reset_events, A2FR_RESET_RETENTION);
    emit(OUT_FD, "reset_retention_limits=%s\n",
         A2FR_RESET_RETENTION_LIMITS);
    emit(OUT_FD, "instruction_fetches=%" PRIu64 " sync_source=%s"
                 " pc_attribution=%s pc_attribution_reason=%s"
                 " pid_attribution=unavailable pid_attribution_reason=no-process-map\n",
         prof.instruction_fetches, (sync_source != NULL) ? sync_source : "none",
         pc_attr, pc_reason);
    for (i = 0u; i < A2FR_SLOT_COUNT; i++) {
        emit(OUT_FD, "slot %zu reads=%" PRIu64 " writes=%" PRIu64 "\n", i,
             prof.slot_reads[i], prof.slot_writes[i]);
    }
    for (i = 0u; i < hot_bin_n; i++) {
        emit(OUT_FD, "hot_range 0x%04x hits=%" PRIu64 "\n",
             (unsigned)(hot_bins[i] << A2FR_RANGE_SHIFT),
             prof.range_hits[hot_bins[i]]);
    }
    for (i = 0u; i < hot_pc_n; i++) {
        emit(OUT_FD, "top_pc 0x%04x count=%" PRIu64 "\n",
             (unsigned)hot_pcs[i], hot_pc_counts[i]);
    }
    return EXIT_OK;
}

static int cmd_hwcrash(int argc, char **argv)
{
    const char *path = NULL;
    size_t before = 16u, after = 8u;
    size_t len = 0u, i;
    size_t count;
    int json = 0;
    int rr;
    int argi;
    int have_addr = 0;
    int have_mask = 0;
    int rw_set = 0;
    int rw_write = 0; /* 0 any, 1 write, 2 read */
    uint32_t trigger_addr = 0u;
    uint32_t trigger_mask = 0u;
    uint32_t trigger_value = 0u;
    uint64_t initial_bank0 = 0u;
    int have_initial_bank = 0;
    a2f_header_t hdr;
    a2f_replay_stats_t st;
    a2f_check_result_t res;
    a2fr_profile_t prof;
    uint64_t overflow_markers = 0u, dropped_events, abs_cycle = 0u;
    size_t trigger_index = 0u;
    int found = 0;
    char tags[96];

    for (argi = 2; argi < argc; argi++) {
        const char *v = NULL;
        int m;
        if (strcmp(argv[argi], "--json") == 0) {
            json = 1;
        } else if (strcmp(argv[argi], "-h") == 0 ||
                   strcmp(argv[argi], "--help") == 0) {
            usage(OUT_FD);
            return EXIT_OK;
        } else if ((m = arg_value(argc, argv, &argi, "--before", &v)) != 0) {
            if (m < 0 || parse_num(v, 0u, A2F_BUDGET_RING_RECORDS,
                                   &before) != 0) {
                return usage_err("--before must be 0..8192");
            }
        } else if ((m = arg_value(argc, argv, &argi, "--after", &v)) != 0) {
            if (m < 0 || parse_num(v, 0u, A2F_BUDGET_RING_RECORDS,
                                   &after) != 0) {
                return usage_err("--after must be 0..8192");
            }
        } else if ((m = arg_value(argc, argv, &argi, "--trigger-addr", &v)) != 0) {
            if (m < 0 || parse_u32_auto(v, &trigger_addr) != 0 ||
                trigger_addr > 0xFFFFu) {
                return usage_err("--trigger-addr must be 0..0xFFFF");
            }
            have_addr = 1;
        } else if ((m = arg_value(argc, argv, &argi, "--trigger-mask", &v)) != 0) {
            if (m < 0 || parse_u32_auto(v, &trigger_mask) != 0 ||
                trigger_mask > 0xFFu) {
                return usage_err("--trigger-mask must be 0..0xFF");
            }
            have_mask = 1;
        } else if ((m = arg_value(argc, argv, &argi, "--trigger-value", &v)) != 0) {
            if (m < 0 || parse_u32_auto(v, &trigger_value) != 0 ||
                trigger_value > 0xFFu) {
                return usage_err("--trigger-value must be 0..0xFF");
            }
        } else if ((m = arg_value(argc, argv, &argi, "--initial-bank", &v)) != 0) {
            if (m < 0 || parse_num(v, 0u, 127u, &initial_bank0) != 0) {
                return usage_err("--initial-bank must be 0..127");
            }
            have_initial_bank = 1;
        } else if ((m = arg_value(argc, argv, &argi, "--trigger-rw", &v)) != 0) {
            if (m < 0) {
                return usage_err("--trigger-rw needs a value");
            }
            if (strcmp(v, "any") == 0) {
                rw_write = 0;
            } else if (strcmp(v, "write") == 0) {
                rw_write = 1;
            } else if (strcmp(v, "read") == 0) {
                rw_write = 2;
            } else {
                return usage_err("--trigger-rw must be read|write|any");
            }
            rw_set = 1;
        } else if (path == NULL) {
            path = argv[argi];
        } else {
            return usage_err("unexpected argument");
        }
    }
    if (path == NULL) {
        return usage_err("hwcrash needs a file");
    }
    rr = read_file(path, g_in, sizeof(g_in), &len);
    if (rr == -3) {
        emit(ERR_FD, "a2trace: %s exceeds the %u-byte CLI limit\n", path,
             (unsigned)sizeof(g_in));
        return EXIT_IO;
    }
    if (rr != 0) {
        emit(ERR_FD, "a2trace: cannot read %s\n", path);
        return EXIT_IO;
    }
    res = a2f_trace_check(g_in, len, &hdr, &st);
    if (res.code != A2F_CHECK_OK) {
        fail_lines(path, len, res.code, &res);
        return EXIT_INTEGRITY;
    }
    if (a2f_replay_decode(g_in, len, g_events, A2F_BUDGET_RING_RECORDS,
                          NULL) != 0) {
        emit(ERR_FD, "a2trace: internal decode disagreement\n");
        return EXIT_INTEGRITY;
    }
    count = (size_t)hdr.recorded;
    {
        uint32_t mask = have_mask ? trigger_mask : A2F_FLAG_IRQ;
        uint32_t value = have_mask ? (trigger_value & trigger_mask)
                                   : A2F_FLAG_IRQ;
        int default_irq = !have_addr && !have_mask &&
                          !(rw_set && rw_write != 0);
        a2fr_profile_init(&prof, have_initial_bank,
                          (uint8_t)initial_bank0);
        for (i = 0u; i < count; i++) {
            const a2f_event_t *ev = &g_events[i];
            int match;
            abs_cycle += ev->delta_cycles;
            g_abs_cycles[i] = abs_cycle;
            a2fr_profile_event(&prof, ev);
            if ((ev->flags & A2F_FLAG_MARKER) != 0u) {
                if (ev->data == A2F_MARKER_OVERFLOW) {
                    overflow_markers++;
                }
                continue;
            }
            if (!found) {
                match = 1;
                if (default_irq) {
                    match = ((ev->flags & mask) == value) ? 1 : 0;
                } else {
                    if (have_addr && ev->address != (uint16_t)trigger_addr) {
                        match = 0;
                    }
                    if (have_mask &&
                        ((ev->flags & mask) != value)) {
                        match = 0;
                    }
                    if (rw_set) {
                        if (rw_write == 1 &&
                            (ev->flags & A2F_FLAG_WRITE) == 0u) {
                            match = 0;
                        }
                        if (rw_write == 2 &&
                            (ev->flags & A2F_FLAG_WRITE) != 0u) {
                            match = 0;
                        }
                    }
                }
            } else {
                match = 0;
            }
            if (match) {
                found = 1;
                trigger_index = i;
            }
        }
        dropped_events = hdr.dropped + overflow_markers;
        if (!found) {
            if (json) {
                emit(OUT_FD, "{\"file\":\"%s\",\"verdict\":\"no-trigger\","
                             "\"records\":%" PRIu64 ",\"dropped_events\":%" PRIu64
                             "}\n",
                     path, hdr.recorded, dropped_events);
            } else {
                emit(OUT_FD, "hwcrash file=%s verdict=no-trigger records=%" PRIu64
                             " dropped_events=%" PRIu64 "\n",
                     path, hdr.recorded, dropped_events);
            }
            return 1;
        }
        {
            size_t win_lo = (trigger_index > before) ?
                                (trigger_index - before) : 0u;
            size_t win_hi = trigger_index + after + 1u;
            if (win_hi > count) {
                win_hi = count;
            }
            if (win_hi <= win_lo) {
                win_hi = win_lo;
            }
            if (json) {
                emit(OUT_FD, "{\"file\":\"%s\",\"verdict\":\"triggered\","
                             "\"records\":%" PRIu64 ",\"trigger_index\":%zu,"
                             "\"trigger_abs_cycle\":%" PRIu64
                             ",\"before\":%zu,\"after\":%zu,"
                             "\"dropped_events\":%" PRIu64
                             ",\"unknown_bank_accesses\":%" PRIu64
                             ",\"reset_events\":%" PRIu64 ",\n",
                     path, hdr.recorded, trigger_index,
                     g_abs_cycles[trigger_index], before, after, dropped_events,
                     prof.unknown_bank_accesses, prof.reset_events);
                emit(OUT_FD, " \"window\":[");
                for (i = win_lo; i < win_hi; i++) {
                    const a2f_event_t *ev = &g_events[i];
                    emit(OUT_FD, "%s{\"index\":%zu,\"abs_cycle\":%" PRIu64
                                 ",\"delta_cycles\":%" PRIu32
                                 ",\"address\":\"0x%04x\",\"data\":\"0x%02x\","
                                 "\"flags\":\"0x%02x\",\"tags\":\"%s\"}",
                         (i == win_lo) ? "" : ",", i, g_abs_cycles[i],
                         ev->delta_cycles, (unsigned)ev->address,
                         (unsigned)ev->data, (unsigned)ev->flags,
                         flag_tags(ev->flags, tags, sizeof(tags)));
                }
                emit(OUT_FD, "]}\n");
            } else {
                emit(OUT_FD, "hwcrash file=%s verdict=triggered records=%" PRIu64
                             " trigger_index=%zu trigger_abs_cycle=%" PRIu64
                             " trigger_addr=0x%04x trigger_data=0x%02x"
                             " trigger_flags=0x%02x before=%zu after=%zu"
                             " dropped_events=%" PRIu64
                             " unknown_bank_accesses=%" PRIu64
                             " reset_events=%" PRIu64 "\n",
                     path, hdr.recorded, trigger_index,
                     g_abs_cycles[trigger_index],
                     (unsigned)g_events[trigger_index].address,
                     (unsigned)g_events[trigger_index].data,
                     (unsigned)g_events[trigger_index].flags, before, after,
                     dropped_events, prof.unknown_bank_accesses,
                     prof.reset_events);
                for (i = win_lo; i < win_hi; i++) {
                    const a2f_event_t *ev = &g_events[i];
                    emit(OUT_FD, "crash index=%zu abs=%" PRIu64
                                 " delta=%" PRIu32 " addr=0x%04x data=0x%02x"
                                 " flags=0x%02x tags=%s\n",
                         i, g_abs_cycles[i], ev->delta_cycles,
                         (unsigned)ev->address, (unsigned)ev->data,
                         (unsigned)ev->flags,
                         flag_tags(ev->flags, tags, sizeof(tags)));
                }
            }
        }
    }
    return EXIT_OK;
}

/* --- diff (A2-1593) ----------------------------------------------------- */

static int cmd_diff(int argc, char **argv)
{
    const char *pa = NULL;
    const char *pb = NULL;
    size_t la = 0u, lb = 0u, i;
    a2f_header_t ha, hb;
    a2f_check_result_t ra, rb;
    uint64_t n, abs_cycle;

    for (i = 2u; i < (size_t)argc; i++) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            usage(OUT_FD);
            return EXIT_OK;
        }
        if (pa == NULL) {
            pa = argv[i];
        } else if (pb == NULL) {
            pb = argv[i];
        } else {
            emit(ERR_FD, "a2trace: diff takes exactly two files\n");
            return EXIT_USAGE;
        }
    }
    if (pa == NULL || pb == NULL) {
        emit(ERR_FD, "a2trace: diff takes exactly two files\n");
        return EXIT_USAGE;
    }
    if (read_file(pa, g_in, sizeof(g_in), &la) != 0 ||
        read_file(pb, g_out, sizeof(g_out), &lb) != 0) {
        emit(ERR_FD, "a2trace: diff: cannot read inputs\n");
        return EXIT_USAGE; /* diff's contract: 2 = invalid/corrupt */
    }
    ra = a2f_trace_check(g_in, la, &ha, NULL);
    if (ra.code != A2F_CHECK_OK) {
        emit(OUT_FD, "diff=invalid file=%s reason=%s\n", pa,
             a2f_check_name(ra.code));
        return EXIT_USAGE;
    }
    rb = a2f_trace_check(g_out, lb, &hb, NULL);
    if (rb.code != A2F_CHECK_OK) {
        emit(OUT_FD, "diff=invalid file=%s reason=%s\n", pb,
             a2f_check_name(rb.code));
        return EXIT_USAGE;
    }

    if (ha.capacity_records != hb.capacity_records ||
        ha.recorded != hb.recorded || ha.dropped != hb.dropped ||
        ha.trigger_hits != hb.trigger_hits ||
        ha.total_cycles != hb.total_cycles || ha.version != hb.version) {
        emit(OUT_FD,
             "diff=divergent reason=header records_a=%" PRIu64
             " records_b=%" PRIu64 " cap_a=%" PRIu32 " cap_b=%" PRIu32
             " dropped_a=%" PRIu64 " dropped_b=%" PRIu64
             " hits_a=%" PRIu64 " hits_b=%" PRIu64
             " cycles_a=%" PRIu64 " cycles_b=%" PRIu64 "\n",
             ha.recorded, hb.recorded, ha.capacity_records, hb.capacity_records,
             ha.dropped, hb.dropped, ha.trigger_hits, hb.trigger_hits,
             ha.total_cycles, hb.total_cycles);
        return 1;
    }

    n = ha.recorded;
    abs_cycle = 0u;
    for (i = 0u; i < n; i++) {
        const uint8_t *ra_rec = g_in + A2F_HEADER_SIZE + i * A2F_RECORD_SIZE;
        const uint8_t *rb_rec = g_out + A2F_HEADER_SIZE + i * A2F_RECORD_SIZE;
        abs_cycle += rd32(ra_rec);
        if (memcmp(ra_rec, rb_rec, A2F_RECORD_SIZE) != 0) {
            emit(OUT_FD,
                 "diff=divergent files=%s %s records=%" PRIu64
                 " first_index=%zu abs_cycle=%" PRIu64 "\n",
                 pa, pb, n, i, abs_cycle);
            emit(OUT_FD, "  a: delta=%" PRIu32 " addr=0x%04" PRIx16
                         " data=0x%02x flags=0x%02x\n",
                 rd32(ra_rec), rd16(ra_rec + 4), ra_rec[6], ra_rec[7]);
            emit(OUT_FD, "  b: delta=%" PRIu32 " addr=0x%04" PRIx16
                         " data=0x%02x flags=0x%02x\n",
                 rd32(rb_rec), rd16(rb_rec + 4), rb_rec[6], rb_rec[7]);
            return 1;
        }
    }
    emit(OUT_FD,
         "diff=identical files=%s %s records=%" PRIu64 " crc32_a=%08" PRIx32
         " crc32_b=%08" PRIx32 "\n",
         pa, pb, n, a2f_crc32(0u, g_in, la), a2f_crc32(0u, g_out, lb));
    return EXIT_OK;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        usage(ERR_FD);
        return EXIT_USAGE;
    }
    if (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0 ||
        strcmp(argv[1], "help") == 0) {
        usage(OUT_FD);
        return EXIT_OK;
    }
    if (strcmp(argv[1], "gen") == 0) {
        return cmd_gen(argc, argv);
    }
    if (strcmp(argv[1], "info") == 0) {
        return cmd_info(argc, argv);
    }
    if (strcmp(argv[1], "verify") == 0) {
        return cmd_verify(argc, argv);
    }
    if (strcmp(argv[1], "export") == 0) {
        return cmd_export(argc, argv);
    }
    if (strcmp(argv[1], "import") == 0) {
        return cmd_import(argc, argv);
    }
    if (strcmp(argv[1], "stats") == 0) {
        return cmd_stats(argc, argv);
    }
    if (strcmp(argv[1], "diff") == 0) {
        return cmd_diff(argc, argv);
    }
    if (strcmp(argv[1], "hwprofile") == 0) {
        return cmd_hwprofile(argc, argv);
    }
    if (strcmp(argv[1], "hwcrash") == 0) {
        return cmd_hwcrash(argc, argv);
    }
    return usage_err("unknown command");
}

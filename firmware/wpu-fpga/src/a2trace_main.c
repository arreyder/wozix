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
    emit(fd, "      slot-io, lc-bank, irq-rti, dma-wrap, overrun.\n");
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
    return usage_err("unknown command");
}

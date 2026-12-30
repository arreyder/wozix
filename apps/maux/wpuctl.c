/* wpuctl — WPU (RP2350 slot peripheral) userland client (A2-1567).
 *
 * Commands: probe, ping, load <mod.wpu>, exec <mod_id> [hex_args],
 * unload <mod_id>, status, and the WSP_SVC_TRACE group `trace
 * arm|status|drain|reset` (A2-1590). Talks the exact 3edc5edd wire ABI
 * (see wpuctl_core.h) over the $C0n0-$C0nF register window: TX push, RX
 * pop, RXCNT/TXFREE polling. With no card in any slot, probe prints a
 * clean ENODEV diagnostic and exits nonzero; it never writes TX to a
 * slot whose ID registers do not read 'W','P'.
 *
 * `trace drain <out.a2tr>` walks TRACE_DRAIN_CHUNK and writes the
 * 48-byte a2trace_v1 header (built from TRACE_STATUS) plus the drained
 * records, so the file can be checked with `a2trace verify/info`.
 *
 * -DWCTL_HOST_PIPE swaps the slot-register transport for fds 3/4 so the
 * HOST e2e harness (firmware/wpu-rp2350/tests/host_trace_device.c) can
 * run this exact binary against a real WSP device over pipes.
 *
 * 0 kernel bytes: userland only. All large buffers are static.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "wpuctl_core.h"
#include "wpuctl_slot.h"

#include <fcntl.h>
#include <unistd.h>

/* Built-in images only (80 B); external .wmod files are streamed from
 * disk in bounded 250-byte chunks, so no 4208-byte image buffer is held
 * (A2-1598 keeps the 65C02 soft-stack budget healthy). */
/* One shared command buffer: every command consumes its input before
 * writing its output, so mod/in/out (and the list entries) can alias
 * (A2-1607 BSS reclaim). */
static union {
    uint8_t buf[WCTL_EXEC_OUT_MAX];
    wpuctl_module_t entries[4];
} io_store;
#define io_buf io_store.buf
#define mod_entries io_store.entries

/* Raw guest I/O (A2-1744): the shipped tools must not call libc fopen(),
 * which allocates from a process heap that can be absent on the card. */
static int fd_read_full(int fd, uint8_t *dst, uint16_t n)
{
    uint16_t got = 0u;

    while (got < n) {
        int r = (int)read(fd, dst + got, (unsigned)(n - got));

        if (r <= 0)
            return -1;
        got = (uint16_t)(got + (uint16_t)r);
    }
    return 0;
}

static int fd_write_all(int fd, const uint8_t *src, uint16_t n)
{
    while (n > 0u) {
        int w = (int)write(fd, src, n);

        if (w <= 0)
            return -1;
        src += w;
        n = (uint16_t)(n - (uint16_t)w);
    }
    return 0;
}

/* Bounded file source for streamed module load / EXEC staging. The first
 * `pre_len` bytes (a module header) were already read into `pre` and are
 * served from there; everything else streams sequentially. */
typedef struct {
    int fd;
    uint8_t pre[12];
    uint16_t pre_len;
} file_src_t;

static int file_src_read(void *ctx, uint16_t off, uint8_t *dst, uint16_t n)
{
    file_src_t *fs = (file_src_t *)ctx;
    uint16_t got = 0u;

    while (got < n && (uint32_t)(off + got) < fs->pre_len) {
        dst[got] = fs->pre[off + got];
        got++;
    }
    if (got < n && fd_read_full(fs->fd, dst + got, (uint16_t)(n - got)) != 0)
        return -1;
    return 0;
}

typedef struct {
    int fd;
} file_sink_t;

static int file_sink_write(void *ctx, uint16_t off, const uint8_t *src,
                           uint16_t n)
{
    file_sink_t *fs = (file_sink_t *)ctx;

    (void)off; /* strictly increasing, sequential */
    return fd_write_all(fs->fd, src, n);
}

static int file_size(const char *path, uint32_t *out)
{
    struct stat st;

    if (stat(path, &st) != 0 || st.st_size < 0)
        return -1;
    *out = (uint32_t)st.st_size;
    return 0;
}

/* Stream a module file over LOAD_BEGIN/CHUNK/END. Fills id_out/size_out
 * on success. */
static int streamed_load(wpuctl_t *c, const char *path, uint32_t *id_out,
                         uint16_t *size_out)
{
    file_src_t fs;
    uint32_t sz;
    int rc;

    if (file_size(path, &sz) != 0 || sz < 12u || sz > WCTL_MOD_MAX)
        return WCTL_E_BADARG;
    fs.fd = open(path, O_RDONLY);
    if (fs.fd < 0)
        return WCTL_E_IO;
    fs.pre_len = 12u;
    if (fd_read_full(fs.fd, fs.pre, (uint16_t)sizeof(fs.pre)) != 0) {
        (void)close(fs.fd);
        return WCTL_E_IO;
    }
    rc = wpuctl_load_from(c, wctl_rd32(fs.pre + WCTL_MOD_ID_OFF),
                          (uint16_t)sz, file_src_read, &fs);
    (void)close(fs.fd);
    if (rc == WCTL_OK) {
        if (id_out != NULL)
            *id_out = wctl_rd32(fs.pre + WCTL_MOD_ID_OFF);
        if (size_out != NULL)
            *size_out = (uint16_t)sz;
    }
    return rc;
}

/* --- transport ---------------------------------------------------------- */
typedef struct {
    uint8_t slot; /* 1..7 */
} guest_ctx_t;

#ifdef WCTL_HOST_PIPE
/* Host harness transport: WSP bytes go out fd 3 and come back on fd 4;
 * the guest's stdout stays human-readable.  The harness is the card, so
 * slot 1 counts as present and the probe path works unchanged. */
#include <unistd.h>
static int guest_put(void *ctx, uint8_t byte)
{
    (void)ctx;
    return write(3, &byte, 1) == 1 ? 0 : -1;
}
static int guest_get(void *ctx, uint8_t *out)
{
    (void)ctx;
    return read(4, out, 1) == 1 ? 1 : -1;
}
static int slot_present(uint8_t slot)
{
    return slot == 1u;
}
#else /* guest slot bus */
/* Single slot-register access seam.  Guest builds dereference the
 * validated slot-window address directly (zp-indirect: one bus cycle, see
 * scripts/check-wpuctl-slotio.py).  The HOST test build maps the whole
 * $C000-$C0FF I/O page and traps any $C000-$C08F motherboard access
 * (A2-1824): WCTL_SLOT_HOST_TEST is set by apps/maux/wpuctl_slot_host_test.c. */
#ifdef WCTL_SLOT_HOST_TEST
extern uint8_t wctl_test_io_read(uint16_t addr);
extern void wctl_test_io_write(uint16_t addr, uint8_t val);
#define WCTL_SLOT_RD(a) wctl_test_io_read(a)
#define WCTL_SLOT_WR(a, v) wctl_test_io_write((a), (v))
#else
#define WCTL_SLOT_RD(a) (*(volatile uint8_t *)(uintptr_t)(a))
#define WCTL_SLOT_WR(a, v) (*(volatile uint8_t *)(uintptr_t)(a) = (v))
#endif

static __attribute__((noinline)) int guest_put(void *ctx, uint8_t byte)
{
    guest_ctx_t *g = (guest_ctx_t *)ctx;
    uint32_t budget = 200000u;
    uint16_t tx_free, tx;

    if (wctl_slot_reg_addr(g->slot, WCTL_REG_TXFREE, &tx_free) != 0 ||
        wctl_slot_reg_addr(g->slot, WCTL_REG_TX, &tx) != 0)
        return -1;
    while (budget-- > 0u) {
        if (WCTL_SLOT_RD(tx_free) != 0u) {
            WCTL_SLOT_WR(tx, byte);
            return 0;
        }
    }
    return -1;
}

static __attribute__((noinline)) int guest_get(void *ctx, uint8_t *out)
{
    guest_ctx_t *g = (guest_ctx_t *)ctx;
    uint16_t rx_cnt, rx;

    if (wctl_slot_reg_addr(g->slot, WCTL_REG_RXCNT, &rx_cnt) != 0 ||
        wctl_slot_reg_addr(g->slot, WCTL_REG_RX, &rx) != 0)
        return 0;
    if (WCTL_SLOT_RD(rx_cnt) == 0u)
        return 0;
    *out = WCTL_SLOT_RD(rx);
    return 1;
}

static int slot_present(uint8_t slot)
{
    uint16_t id0, id1;

    if (wctl_slot_reg_addr(slot, WCTL_REG_ID0, &id0) != 0 ||
        wctl_slot_reg_addr(slot, WCTL_REG_ID1, &id1) != 0)
        return 0;
    return WCTL_SLOT_RD(id0) == WCTL_MAGIC0 &&
           WCTL_SLOT_RD(id1) == WCTL_MAGIC1;
}
#endif /* WCTL_HOST_PIPE */

/* Bind a client to the first present slot (or the forced slot).
 * Returns 0 and fills capsbus when a card answers CAPS, else -1. */
static int bind_card(wpuctl_t *c, wpuctl_bus_t *bus, guest_ctx_t *g,
                     uint8_t forced_slot, wpuctl_caps_t *caps)
{
    uint8_t s;
    for (s = 1u; s <= 7u; s++) {
        if (forced_slot != 0u && s != forced_slot)
            continue;
        if (!slot_present(s))
            continue;
        g->slot = s;
        bus->ctx = g;
        bus->put = guest_put;
        bus->get = guest_get;
        wpuctl_init(c, bus);
        if (wpuctl_probe(c, caps) == WCTL_OK)
            return 0;
    }
    return -1;
}

static void print_caps(const wpuctl_caps_t *c)
{
    printf("slot %u board 0x%04x abi 0x%04x caps 0x%08lx\n",
           (unsigned)c->slot, (unsigned)c->board_id, (unsigned)c->abi,
           (unsigned long)c->caps);
    printf("max-frame %u tx-ring %u rx-ring %u clock %lu kHz flags 0x%02x\n",
           (unsigned)c->max_frame, (unsigned)c->tx_ring,
           (unsigned)c->rx_ring, (unsigned long)c->clock_khz,
           (unsigned)c->flags);
}

static int report_rc(const char *what, wpuctl_t *c, int rc)
{
    if (rc == WCTL_OK)
        return 0;
    if (rc == WCTL_E_NODEV)
        fprintf(stderr, "wpuctl: no WPU card found (ENODEV)\n");
    else if (rc == WCTL_E_REJECTED)
        fprintf(stderr, "wpuctl: %s rejected: %s (0x%02x, sub %u)\n", what,
                wpuctl_status_name(c->last_status),
                (unsigned)c->last_status, (unsigned)c->last_subcode);
    else if (rc == WCTL_E_TIMEOUT)
        fprintf(stderr, "wpuctl: %s timed out (no reply)\n", what);
    else if (rc == WCTL_E_MISMATCH)
        fprintf(stderr, "wpuctl: %s: result mismatch\n", what);
    else if (rc == WCTL_E_BADRESP)
        fprintf(stderr, "wpuctl: %s: malformed reply\n", what);
    else
        fprintf(stderr, "wpuctl: %s failed (%d)\n", what, rc);
    return 1;
}

static void usage(void)
{
    puts("usage: wpuctl [-h|--help] [--slot N] <command> [args]");
    puts("  probe              scan slots, print capability/version banner");
    puts("  ping               ping the card");
    puts("  load <mod.wpu>     load a wpu_mod_v1 module file (or load -f <path>)");
    puts("  run <mod.wpu> [in] load, exec once with --hex/-f input, unload");
    puts("  load --builtin S   load built-in module S (sum)");
    puts("  exec <id> [in]     run module id (hex, --hex HEX, --file FILE,");
    puts("                     --out FILE [--out-len N] up to 4096 B)");
    puts("  selftest           load built-in sum, exec known input, unload");
    puts("  bench [opts]       loop built-in exec N times, verify each result");
    puts("    --builtin NAME   sum (default) or xor");
    puts("    -n N             iterations (default 16, max 4096)");
    puts("    --hex HEX | -f F input bytes (default: \"123456789\")");
    puts("  unload <id>        unload module id");
    puts("  list               list loaded modules");
    puts("  status             print card capability/status banner + modules");
    puts("  trace <arm|status|drain|reset>");
    puts("    arm opts: --addr LO:HI --io any|only|none --sync --trig-irq --window N");
}

static int parse_id(const char *s, uint32_t *out)
{
    if (s && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        uint32_t v = 0u;
        const char *p = s + 2;
        if (!*p)
            return -1;
        for (; *p; p++) {
            int h = wctl_hexval(*p);
            if (h < 0 || v > (0xFFFFFFFFu - (uint32_t)h) / 16u)
                return -1;
            v = v * 16u + (uint32_t)h;
        }
        *out = v;
        return 0;
    }
    return wpuctl_parse_u32(s, out);
}

/* --- trace helpers (A2-1590) ------------------------------------------- */

/* Parse a hex span (optional 0x prefix); *end points past the digits. */
static int parse_hex_span(const char *s, uint32_t *out, const char **end)
{
    uint32_t v = 0u;
    int n = 0;
    if (!s || !out)
        return -1;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
        s += 2;
    for (; *s; s++) {
        int h = wctl_hexval(*s);
        if (h < 0)
            break;
        v = v * 16u + (uint32_t)h;
        n++;
        if (n > 4)
            return -1;
    }
    if (n == 0)
        return -1;
    *out = v;
    if (end)
        *end = s;
    return 0;
}

/* Parse `trace arm` options into a filter descriptor. 0 ok, -1 bad.
 * Char-wise matching (no strcmp chains) keeps the 65C02 image small. */
static int trace_parse_arm(int argc, char **argv, int i,
                           wpuctl_trace_filter_t *f)
{
    int trig_set = 0, window_set = 0;
    memset(f, 0, sizeof(*f));
    while (i < argc) {
        const char *o = argv[i];
        if (o[0] != '-' || o[1] != '-')
            return -1;
        switch (o[2]) {
        case 'a': /* --addr LO:HI */
            if (o[3] != 'd' || o[4] != 'd' || o[5] != 'r' || o[6] != '\0' ||
                i + 1 >= argc)
                return -1;
            {
                uint32_t lo = 0u, hi = 0u;
                const char *e = NULL;
                if (parse_hex_span(argv[i + 1], &lo, &e) != 0 || *e != ':')
                    return -1;
                if (parse_hex_span(e + 1, &hi, &e) != 0 || *e != '\0' ||
                    lo > hi)
                    return -1;
                f->addr_filter_en = 1u;
                f->addr_lo = (uint16_t)lo;
                f->addr_hi = (uint16_t)hi;
            }
            i += 2;
            break;
        case 'i': /* --io any|only|none */
            if (o[3] != 'o' || o[4] != '\0' || i + 1 >= argc)
                return -1;
            {
                const char *v = argv[i + 1];
                if (v[0] == 'a' && v[1] == 'n' && v[2] == 'y' && v[3] == '\0')
                    f->io_mode = WCTL_TR_IO_ANY;
                else if (v[0] == 'o' && v[1] == 'n' && v[2] == 'l' &&
                         v[3] == 'y' && v[4] == '\0')
                    f->io_mode = WCTL_TR_IO_ONLY_C0XX;
                else if (v[0] == 'n' && v[1] == 'o' && v[2] == 'n' &&
                         v[3] == 'e' && v[4] == '\0')
                    f->io_mode = WCTL_TR_IO_EXCLUDE_C0XX;
                else
                    return -1;
            }
            i += 2;
            break;
        case 's': /* --sync */
            if (o[3] != 'y' || o[4] != 'n' || o[5] != 'c' || o[6] != '\0')
                return -1;
            f->required_mask |= WCTL_TR_FLAG_SYNC;
            f->required_value |= WCTL_TR_FLAG_SYNC;
            i++;
            break;
        case 't': /* --trig-irq */
            if (o[3] != 'r' || o[4] != 'i' || o[5] != 'g' || o[6] != '-' ||
                o[7] != 'i' || o[8] != 'r' || o[9] != 'q' || o[10] != '\0')
                return -1;
            trig_set = 1;
            f->trigger_mask = WCTL_TR_FLAG_IRQ;
            f->trigger_value = WCTL_TR_FLAG_IRQ;
            if (!window_set)
                f->trigger_mode = WCTL_TR_TRIG_ONLY;
            i++;
            break;
        case 'w': /* --window N */
            if (o[3] != 'i' || o[4] != 'n' || o[5] != 'd' || o[6] != 'o' ||
                o[7] != 'w' || o[8] != '\0' || i + 1 >= argc)
                return -1;
            {
                uint32_t w = 0u;
                if (wpuctl_parse_u32(argv[i + 1], &w) != 0 || w == 0u)
                    return -1;
                window_set = 1;
                f->window_events = w;
                f->trigger_mode = WCTL_TR_TRIG_WINDOW;
                if (!trig_set) {
                    f->trigger_mask = WCTL_TR_FLAG_IRQ;
                    f->trigger_value = WCTL_TR_FLAG_IRQ;
                }
            }
            i += 2;
            break;
        default:
            return -1;
        }
    }
    return 0;
}

static void print_trace_filter(const wpuctl_trace_filter_t *f)
{
    const char *io = f->io_mode == WCTL_TR_IO_ONLY_C0XX    ? "only"
                     : f->io_mode == WCTL_TR_IO_EXCLUDE_C0XX ? "none"
                                                             : "any";
    const char *trig = f->trigger_mode == WCTL_TR_TRIG_ONLY     ? "only"
                       : f->trigger_mode == WCTL_TR_TRIG_WINDOW ? "window"
                                                                : "off";
    if (f->addr_filter_en)
        printf("trace armed addr=0x%04x-0x%04x io=%s sync=%s trig=%s win=%lu\n",
               (unsigned)f->addr_lo, (unsigned)f->addr_hi, io,
               (f->required_mask & WCTL_TR_FLAG_SYNC) != 0u ? "yes" : "no",
               trig, (unsigned long)f->window_events);
    else
        printf("trace armed addr=any io=%s sync=%s trig=%s win=%lu\n", io,
               (f->required_mask & WCTL_TR_FLAG_SYNC) != 0u ? "yes" : "no",
               trig, (unsigned long)f->window_events);
}

static void print_trace_status(const wpuctl_trace_status_t *st)
{
    printf("trace armed=%u rec=%u/%u total=%lu err=0x%02x\n",
           (unsigned)st->armed, (unsigned)st->ring_count,
           (unsigned)st->capacity_records, (unsigned long)st->total_lo,
           (unsigned)st->last_error);
}

/* Raw fd so the guest link never pulls the buffered fwrite path (a2-1590:
 * fwrite + snprintf pushed wpuctl 9 KiB over $BE00). */
static int wr_bytes(int fd, const uint8_t *buf, uint16_t n)
{
    return fd_write_all(fd, buf, n);
}

/* Walk TRACE_DRAIN_CHUNK and write the a2trace_v1 file. Returns 0 on
 * success (file written), -1 after reporting an I/O or protocol error. */
static int cmd_trace_drain(wpuctl_t *c, const char *path)
{
    uint8_t hdr[WCTL_TR_HEADER_LEN];
    wpuctl_trace_status_t st = {0};
    uint32_t start = 0u;
    uint32_t total = 0u;
    int fd;
    int rc;

    rc = wpuctl_trace_status(c, &st);
    if (report_rc("trace drain", c, rc) != 0)
        return -1;
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        fprintf(stderr, "wpuctl: cannot write %s\n", path);
        return -1;
    }
    wpuctl_trace_header_build(&st, hdr);
    rc = wr_bytes(fd, hdr, (uint16_t)WCTL_TR_HEADER_LEN);
    while (rc == 0) {
        uint32_t chunk_start = 0u;
        uint16_t count = 0u;
        uint8_t last = 0u;
        rc = wpuctl_trace_drain_chunk(c, start,
                                      (uint8_t)WCTL_TR_DRAIN_MAX_RECORDS,
                                      &chunk_start, &count, &last, io_buf,
                                      (uint16_t)sizeof(io_buf));
        if (rc != WCTL_OK)
            break;
        if (count > 0u &&
            wr_bytes(fd, io_buf,
                     (uint16_t)(count * WCTL_TR_RECORD_LEN)) != 0) {
            rc = WCTL_E_IO;
            break;
        }
        total += count;
        start += count;
        if (last != 0u || count == 0u)
            break;
    }
    if (close(fd) != 0 && rc == 0)
        rc = WCTL_E_IO;
    if (rc != WCTL_OK) {
        if (rc == WCTL_E_IO)
            fprintf(stderr, "wpuctl: write error\n");
        else
            report_rc("trace drain", c, rc);
        return -1;
    }
    printf("trace drained %lu records -> %s\n", (unsigned long)total, path);
    return 0;
}

int main(int argc, char **argv)
{
    static guest_ctx_t g;
    static wpuctl_bus_t bus;
    static wpuctl_t client;
    wpuctl_caps_t caps;
    uint8_t forced_slot = 0u;
    int i = 1;
    const char *cmd;

    if (argc >= 2 && (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0)) {
        usage();
        return 0;
    }
    while (i < argc && strcmp(argv[i], "--slot") == 0) {
        uint32_t v;
        if (i + 1 >= argc || parse_id(argv[i + 1], &v) != 0 || v < 1u || v > 7u) {
            fprintf(stderr, "wpuctl: --slot takes 1..7\n");
            return 2;
        }
        forced_slot = (uint8_t)v;
        i += 2;
    }
    if (i >= argc) {
        usage();
        return 2;
    }
    cmd = argv[i++];

    if (strcmp(cmd, "-h") == 0 || strcmp(cmd, "--help") == 0) {
        usage();
        return 0;
    }
    if (strcmp(cmd, "trace") == 0 && i < argc &&
        (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0)) {
        usage();
        usage();
        return 0;
    }

    if (strcmp(cmd, "probe") == 0) {
        uint8_t s;
        int found = 0;
        for (s = 1u; s <= 7u; s++) {
            if (forced_slot != 0u && s != forced_slot)
                continue;
            if (!slot_present(s))
                continue;
            g.slot = s;
            bus.ctx = &g;
            bus.put = guest_put;
            bus.get = guest_get;
            wpuctl_init(&client, &bus);
            if (wpuctl_probe(&client, &caps) == WCTL_OK) {
                print_caps(&caps);
                found = 1;
            }
        }
        if (!found) {
            fprintf(stderr, "wpuctl: no WPU card found (ENODEV)\n");
            return 1;
        }
        return 0;
    }

    if (strcmp(cmd, "ping") != 0 && strcmp(cmd, "status") != 0 &&
        strcmp(cmd, "selftest") != 0 &&
        strcmp(cmd, "bench") != 0 && strcmp(cmd, "run") != 0 &&
        strcmp(cmd, "list") != 0 && strcmp(cmd, "load") != 0 &&
        strcmp(cmd, "exec") != 0 && strcmp(cmd, "unload") != 0 &&
        strcmp(cmd, "trace") != 0) {
        usage();
        return 2;
    }

    if (bind_card(&client, &bus, &g, forced_slot, &caps) != 0) {
        fprintf(stderr, "wpuctl: no WPU card found (ENODEV)\n");
        return 1;
    }

    if (strcmp(cmd, "trace") == 0) {
        const char *sub;
        if ((caps.caps & WCTL_CAP_TRACE) == 0u) {
            fprintf(stderr,
                    "wpuctl: card has no CAPS_TRACE\n");
            return 1;
        }
        if (i >= argc) {
            usage();
            return 2;
        }
        sub = argv[i++];
        if (strcmp(sub, "arm") == 0) {
            wpuctl_trace_filter_t f;
            int rc;
            if (trace_parse_arm(argc, argv, i, &f) != 0) {
                fprintf(stderr,
                        "wpuctl: bad trace arm option\n");
                return 2;
            }
            rc = wpuctl_trace_arm(&client, &f);
            if (report_rc("trace arm", &client, rc) != 0)
                return 1;
            print_trace_filter(&f);
            return 0;
        }
        if (strcmp(sub, "status") == 0) {
            wpuctl_trace_status_t st = {0};
            int rc;
            if (i < argc) {
                usage();
                return 2;
            }
            rc = wpuctl_trace_status(&client, &st);
            if (report_rc("trace status", &client, rc) != 0)
                return 1;
            print_trace_status(&st);
            return 0;
        }
        if (strcmp(sub, "drain") == 0) {
            if (i >= argc) {
                fprintf(stderr, "wpuctl: drain needs a path\n");
                return 2;
            }
            if (cmd_trace_drain(&client, argv[i]) != 0)
                return 1;
            return 0;
        }
        if (strcmp(sub, "reset") == 0) {
            int rc;
            if (i < argc) {
                usage();
                return 2;
            }
            rc = wpuctl_trace_reset(&client);
            if (report_rc("trace reset", &client, rc) != 0)
                return 1;
            puts("trace reset ok");
            return 0;
        }
        usage();
        return 2;
    }

    if (strcmp(cmd, "ping") == 0) {
        int rc = wpuctl_ping(&client);
        if (report_rc("ping", &client, rc) != 0)
            return 1;
        puts("pong");
        return 0;
    }
    if (strcmp(cmd, "status") == 0 || strcmp(cmd, "list") == 0) {
        wpuctl_module_t *entries = mod_entries;
        uint16_t count = 0u, k;
        uint8_t slots = 0u;
        int rc;
        if (strcmp(cmd, "status") == 0)
            print_caps(&caps);
        rc = wpuctl_list(&client, entries, 4, &count, &slots);
        if (report_rc("list", &client, rc) != 0)
            return 1;
        if (count == 0u) {
            puts("modules (none)");
            return 0;
        }
        printf("modules %u\n", (unsigned)count);
        for (k = 0; k < count; k++)
            printf("  slot %u id 0x%08lx code %u execs %u flags 0x%02x\n",
                   (unsigned)entries[k].slot,
                   (unsigned long)entries[k].module_id,
                   (unsigned)entries[k].code_size,
                   (unsigned)entries[k].exec_count,
                   (unsigned)entries[k].flags);
        return 0;
    }
    if (strcmp(cmd, "selftest") == 0) {
        static const uint8_t probe_in[9] = {'1','2','3','4','5','6','7','8','9'};
        uint16_t mlen = 0u, got = 0u, k;
        uint32_t mid = 0u, result = 0u, expect = 0u;
        int rc;
        if (wpuctl_builtin_build("sum", io_buf,
                                 (uint16_t)sizeof io_buf, &mlen, &mid) != 0) {
            fprintf(stderr, "wpuctl: selftest: builtin build failed\n");
            return 1;
        }
        rc = wpuctl_load(&client, io_buf, mlen);
        if (report_rc("selftest load", &client, rc) != 0)
            return 1;
        for (k = 0; k < 9u; k++)
            expect += probe_in[k];
        rc = wpuctl_exec(&client, mid, probe_in, 9u, 9u, &result, io_buf, &got);
        if (report_rc("selftest exec", &client, rc) != 0)
            return 1;
        rc = wpuctl_unload(&client, mid);
        if (report_rc("selftest unload", &client, rc) != 0)
            return 1;
        if (result != expect) {
            fprintf(stderr, "wpuctl: selftest FAIL result %lu expect %lu\n",
                    (unsigned long)result, (unsigned long)expect);
            return 1;
        }
        printf("selftest PASS sum=%lu loaded=0x%08lx\n",
               (unsigned long)result, (unsigned long)mid);
        return 0;
    }
    if (strcmp(cmd, "load") == 0) {
        uint16_t n = 0u;
        uint32_t mid = 0u;
        int rc;
        if (i >= argc) {
            usage();
            return 2;
        }
        if (strcmp(argv[i], "--builtin") == 0) {
            if (i + 1 >= argc ||
                wpuctl_builtin_build(argv[i + 1], io_buf,
                                     (uint16_t)sizeof io_buf, &n, &mid) != 0) {
                fprintf(stderr, "wpuctl: load --builtin takes a name (sum)\n");
                return 2;
            }
            rc = wpuctl_load(&client, io_buf, n);
        } else {
            const char *path = argv[i];
            if (strcmp(argv[i], "-f") == 0) {
                if (i + 1 >= argc) {
                    fprintf(stderr, "wpuctl: load -f takes a file path\n");
                    return 2;
                }
                path = argv[i + 1];
            }
            {
                uint32_t sz;
                if (file_size(path, &sz) == 0 && sz > WCTL_MOD_MAX) {
                    fprintf(stderr,
                            "wpuctl: cannot read %s (too large)\n", path);
                    return 1;
                }
            }
            rc = streamed_load(&client, path, &mid, &n);
        }
        if (report_rc("load", &client, rc) != 0)
            return 1;
        printf("loaded module 0x%08lx (%lu bytes)\n",
               (unsigned long)mid, (unsigned long)n);
        return 0;
    }
    if (strcmp(cmd, "exec") == 0) {
        uint32_t id, result = 0u;
        uint16_t in_len = 0u, got = 0u, k;
        uint8_t *src = io_buf;
        file_src_t fs;
        file_sink_t os;
        const char *out_path = NULL;
        uint16_t max_out = 0u;
        int max_set = 0;
        int use_file = 0;
        int rc;
        fs.fd = -1;
        fs.pre_len = 0;
        os.fd = -1;
        if (i >= argc || parse_id(argv[i], &id) != 0) {
            fprintf(stderr, "wpuctl: exec takes a module id\n");
            return 2;
        }
        i++;
        while (i < argc) {
            if (strcmp(argv[i], "--out") == 0) {
                if (i + 1 >= argc) {
                    fprintf(stderr, "wpuctl: --out takes a file path\n");
                    return 2;
                }
                out_path = argv[i + 1];
                i += 2;
                continue; /* an option, not the input source */
            }
            if (strcmp(argv[i], "--out-len") == 0) {
                uint32_t v;
                if (i + 1 >= argc ||
                    wpuctl_parse_u32(argv[i + 1], &v) != 0 || v == 0u ||
                    v > WCTL_EXEC_OUT_STREAM_MAX) {
                    fprintf(stderr, "wpuctl: bad --out-len\n");
                    return 2;
                }
                max_out = (uint16_t)v;
                max_set = 1;
                i += 2;
                continue;
            }
            if (strcmp(argv[i], "--file") == 0) {
                uint32_t sz;
                if (i + 1 >= argc) {
                    fprintf(stderr, "wpuctl: --file takes a file path\n");
                    return 2;
                }
                if (file_size(argv[i + 1], &sz) != 0 ||
                    sz > WCTL_EXEC_STREAM_MAX) {
                    fprintf(stderr,
                            "wpuctl: cannot read exec input %s (too large)\n",
                            argv[i + 1]);
                    return 1;
                }
                if (sz <= WCTL_EXEC_IN_MAX) {
                    int frc = wpuctl_read_input_file(
                        argv[i + 1], io_buf, (uint16_t)WCTL_EXEC_IN_MAX, &in_len);
                    if (frc != 0) {
                        fprintf(stderr, "wpuctl: cannot read exec input %s\n",
                                argv[i + 1]);
                        return 1;
                    }
                    src = io_buf;
                } else {
                    fs.fd = open(argv[i + 1], O_RDONLY);
                    if (fs.fd < 0) {
                        fprintf(stderr, "wpuctl: cannot read exec input %s\n",
                                argv[i + 1]);
                        return 1;
                    }
                    use_file = 1;
                    in_len = (uint16_t)sz;
                }
                i += 2;
            } else if (strcmp(argv[i], "--hex") == 0) {
                if (i + 1 >= argc ||
                    wpuctl_hex_decode(argv[i + 1], io_buf,
                                      (uint16_t)sizeof io_buf, &in_len) != 0) {
                    fprintf(stderr, "wpuctl: --hex takes even-length hex\n");
                    return 2;
                }
                i += 2;
            } else {
                if (wpuctl_hex_decode(argv[i], io_buf,
                                      (uint16_t)sizeof io_buf, &in_len) != 0) {
                    fprintf(stderr,
                            "wpuctl: hex args must be even-length hex\n");
                    return 2;
                }
                i++;
            }
            break; /* exactly one input source */
        }
        if (i < argc) {
            fprintf(stderr, "wpuctl: exec takes one input source\n");
            return 2;
        }
        {
            /* --out declares max_out_len (default in_len) and writes the
             * actual produced length: <=252 from the inline EXEC_END
             * response, larger outputs drained with EXEC_READ. */
            uint16_t out_len =
                (out_path != NULL)
                    ? (max_set ? max_out : in_len)
                    : ((in_len > WCTL_EXEC_OUT_MAX) ? (uint16_t)WCTL_EXEC_OUT_MAX
                                                    : in_len);
            if (out_path != NULL) {
                os.fd = open(out_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
                if (os.fd < 0)
                    rc = WCTL_E_IO;
            }
            if (out_path == NULL || os.fd >= 0) {
                if (use_file || out_path != NULL) {
                    rc = wpuctl_exec_stream_from(
                        &client, id, (uint32_t)in_len, out_len,
                        use_file ? file_src_read : wctl_mem_src,
                        use_file ? (void *)&fs : (void *)io_buf, &result,
                        io_buf, &got);
                } else {
                    rc = wpuctl_exec_stream(&client, id, src,
                                            (uint32_t)in_len, out_len,
                                            &result, io_buf, &got);
                }
                if (rc == WCTL_OK && out_path != NULL) {
                    if (out_len > WCTL_EXEC_OUT_MAX && got != 0u) {
                        rc = wpuctl_exec_read_out(&client, got,
                                                  file_sink_write, &os);
                    } else if (got != 0u) {
                        (void)k;
                        (void)fd_write_all(os.fd, io_buf, got);
                    }
                }
            }
            if (os.fd >= 0)
                (void)close(os.fd);
            if (use_file)
                (void)close(fs.fd);
        }
        if (report_rc("exec", &client, rc) != 0)
            return 1;
        printf("result %lu (0x%08lx)\n", (unsigned long)result,
               (unsigned long)result);
        if (out_path == NULL && got != 0u) {
            fputs("out ", stdout);
            for (k = 0; k < got; k++)
                printf("%02x", (unsigned)io_buf[k]);
            putchar('\n');
        }
        return 0;
    }

    if (strcmp(cmd, "run") == 0) {
        uint16_t n = 0u, in_len = 0u, got = 0u, k;
        uint32_t mid, result = 0u;
        int rc;
        if (i >= argc) {
            usage();
            return 2;
        }
        rc = streamed_load(&client, argv[i], &mid, &n);
        if (rc != WCTL_OK) {
            (void)report_rc("run load", &client, rc);
            return 1;
        }
        i++;
        (void)n;
        while (i < argc) {
            if (strcmp(argv[i], "-f") == 0 && i + 1 < argc) {
                rc = wpuctl_read_input_file(argv[i + 1], io_buf,
                                            (uint16_t)sizeof io_buf, &in_len);
                if (rc != 0) {
                    fprintf(stderr, "wpuctl: cannot read exec input %s%s\n",
                            argv[i + 1], rc == -2 ? " (too large)" : "");
                    return 1;
                }
                i += 2;
            } else if (strcmp(argv[i], "--hex") == 0 && i + 1 < argc) {
                if (wpuctl_hex_decode(argv[i + 1], io_buf,
                                      (uint16_t)sizeof io_buf, &in_len) != 0) {
                    fprintf(stderr, "wpuctl: --hex takes even-length hex\n");
                    return 2;
                }
                i += 2;
            } else if (wpuctl_hex_decode(argv[i], io_buf,
                                         (uint16_t)sizeof io_buf, &in_len) == 0) {
                i++;
            } else {
                fprintf(stderr, "wpuctl: run: bad argument %s\n", argv[i]);
                return 2;
            }
            break; /* exactly one input source */
        }
        if (i < argc) {
            fprintf(stderr, "wpuctl: run takes one input source\n");
            return 2;
        }
        rc = wpuctl_exec(&client, mid, io_buf, in_len, in_len, &result,
                         io_buf, &got);
        {
            int urc = wpuctl_unload(&client, mid);
            if (rc == WCTL_OK)
                rc = urc;
        }
        if (report_rc("run", &client, rc) != 0)
            return 1;
        printf("result %lu (0x%08lx)\n", (unsigned long)result,
               (unsigned long)result);
        if (got != 0u) {
            fputs("out ", stdout);
            for (k = 0; k < got; k++)
                printf("%02x", (unsigned)io_buf[k]);
            putchar('\n');
        }
        return 0;
    }
    if (strcmp(cmd, "bench") == 0) {
        const char *bname = "sum";
        uint32_t iters32 = WCTL_BENCH_DEFAULT_ITERS, bn = 0u;
        uint16_t mlen = 0u, in_len = 0u, done = 0u, k;
        uint32_t mid = 0u, expected;
        unsigned long t0, ticks;
        int rc, use_xor = 0;
        static const uint8_t def_in[9] = {'1','2','3','4','5','6','7','8','9'};

        while (i < argc) {
            if (strcmp(argv[i], "--builtin") == 0 && i + 1 < argc) {
                bname = argv[++i];
            } else if (strcmp(argv[i], "-n") == 0 && i + 1 < argc) {
                if (parse_id(argv[i + 1], &bn) != 0 || bn == 0u) {
                    fprintf(stderr, "wpuctl: bench -n takes an iteration count >= 1\n");
                    return 2;
                }
                iters32 = bn > WCTL_BENCH_MAX_ITERS ? WCTL_BENCH_MAX_ITERS : bn;
                i++;
            } else if (strcmp(argv[i], "--hex") == 0 && i + 1 < argc) {
                if (wpuctl_hex_decode(argv[i + 1], io_buf,
                                      (uint16_t)sizeof io_buf, &in_len) != 0) {
                    fprintf(stderr, "wpuctl: --hex takes even-length hex\n");
                    return 2;
                }
                i++;
            } else if (strcmp(argv[i], "-f") == 0 && i + 1 < argc) {
                rc = wpuctl_read_input_file(argv[i + 1], io_buf,
                                            (uint16_t)sizeof io_buf, &in_len);
                if (rc != 0) {
                    fprintf(stderr, "wpuctl: cannot read bench input %s%s\n",
                            argv[i + 1], rc == -2 ? " (too large)" : "");
                    return 1;
                }
                i++;
            } else {
                fprintf(stderr, "wpuctl: bench: bad argument %s\n", argv[i]);
                return 2;
            }
            i++;
        }
        if (in_len == 0u) {
            for (k = 0; k < 9u; k++)
                io_buf[k] = def_in[k];
            in_len = 9u;
        }
        if (wpuctl_builtin_build(bname, io_buf, (uint16_t)sizeof io_buf,
                                 &mlen, &mid) != 0) {
            fprintf(stderr, "wpuctl: bench --builtin takes sum or xor\n");
            return 2;
        }
        use_xor = mid == WCTL_BUILTIN_XOR_ID;
        expected = use_xor ? wpuctl_expected_xor(io_buf, in_len)
                           : wpuctl_expected_sum(io_buf, in_len);
        rc = wpuctl_load(&client, io_buf, mlen);
        if (report_rc("bench load", &client, rc) != 0)
            return 1;
        t0 = (unsigned long)clock();
        rc = wpuctl_bench(&client, mid, io_buf, in_len, (uint16_t)iters32,
                          expected, &done);
        ticks = (unsigned long)clock() - t0;
        {
            int urc = wpuctl_unload(&client, mid);
            if (rc == WCTL_OK)
                rc = urc;
        }
        if (report_rc("bench", &client, rc) != 0)
            return 1;
        printf("bench module 0x%08lx iters %u bytes %lu ticks %lu result %lu\n",
               (unsigned long)mid, (unsigned)done,
               (unsigned long)((uint32_t)done * in_len), ticks,
               (unsigned long)expected);
        return 0;
    }
    /* unload */
    {
        uint32_t id;
        int rc;
        if (i >= argc || parse_id(argv[i], &id) != 0) {
            fprintf(stderr, "wpuctl: unload takes a module id\n");
            return 2;
        }
        rc = wpuctl_unload(&client, id);
        if (report_rc("unload", &client, rc) != 0)
            return 1;
        printf("unloaded module 0x%08lx\n", (unsigned long)id);
        return 0;
    }
}

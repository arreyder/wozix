/* wpuctl — WPU (RP2350 slot peripheral) userland client (A2-1567).
 *
 * Commands: probe, ping, load <mod.wpu>, exec <mod_id> [hex_args],
 * unload <mod_id>, status. Talks the exact 3edc5edd wire ABI (see
 * wpuctl_core.h) over the $C0n0-$C0nF register window: TX push, RX pop,
 * RXCNT/TXFREE polling. With no card in any slot, probe prints a clean
 * ENODEV diagnostic and exits nonzero; it never writes TX to a slot
 * whose ID registers do not read 'W','P'.
 *
 * 0 kernel bytes: userland only. All large buffers are static.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "wpuctl_core.h"
#include "wpuctl_slot.h"

static uint8_t img_buf[WCTL_MOD_MAX];
static uint8_t in_buf[WCTL_EXEC_IN_MAX];
static uint8_t out_buf[WCTL_EXEC_OUT_MAX];
static wpuctl_module_t mod_entries[4];

/* --- guest slot bus ---------------------------------------------------- */
typedef struct {
    uint8_t slot; /* 1..7 */
} guest_ctx_t;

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
    puts("  exec <id> [in]     run module id; input: hex, --hex HEX, or -f FILE");
    puts("  selftest           load built-in sum, exec known input, unload");
    puts("  bench [opts]       loop built-in exec N times, verify each result");
    puts("    --builtin NAME   sum (default) or xor");
    puts("    -n N             iterations (default 16, max 4096)");
    puts("    --hex HEX | -f F input bytes (default: \"123456789\")");
    puts("  unload <id>        unload module id");
    puts("  list               list loaded modules");
    puts("  status             print card capability/status banner + modules");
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
        strcmp(cmd, "exec") != 0 && strcmp(cmd, "unload") != 0) {
        usage();
        return 2;
    }

    if (bind_card(&client, &bus, &g, forced_slot, &caps) != 0) {
        fprintf(stderr, "wpuctl: no WPU card found (ENODEV)\n");
        return 1;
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
        if (wpuctl_builtin_build("sum", img_buf, (uint16_t)sizeof img_buf,
                                 &mlen, &mid) != 0) {
            fprintf(stderr, "wpuctl: selftest: builtin build failed\n");
            return 1;
        }
        rc = wpuctl_load(&client, img_buf, mlen);
        if (report_rc("selftest load", &client, rc) != 0)
            return 1;
        for (k = 0; k < 9u; k++)
            expect += probe_in[k];
        rc = wpuctl_exec(&client, mid, probe_in, 9u, 9u, &result, out_buf, &got);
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
        int rc;
        if (i >= argc) {
            usage();
            return 2;
        }
        if (strcmp(argv[i], "--builtin") == 0) {
            uint32_t mid = 0u;
            if (i + 1 >= argc ||
                wpuctl_builtin_build(argv[i + 1], img_buf,
                                     (uint16_t)sizeof img_buf, &n, &mid) != 0) {
                fprintf(stderr, "wpuctl: load --builtin takes a name (sum)\n");
                return 2;
            }
            (void)mid;
        } else {
            const char *path = argv[i];
            if (strcmp(argv[i], "-f") == 0) {
                if (i + 1 >= argc) {
                    fprintf(stderr, "wpuctl: load -f takes a file path\n");
                    return 2;
                }
                path = argv[i + 1];
            }
            rc = wpuctl_read_input_file(path, img_buf,
                                        (uint16_t)sizeof img_buf, &n);
            if (rc != 0) {
                fprintf(stderr, "wpuctl: cannot read %s%s\n", path,
                        rc == -2 ? " (too large)" : "");
                return 1;
            }
        }
        rc = wpuctl_load(&client, img_buf, n);
        if (report_rc("load", &client, rc) != 0)
            return 1;
        printf("loaded module 0x%08lx (%lu bytes)\n",
               (unsigned long)wctl_rd32(img_buf + WCTL_MOD_ID_OFF),
               (unsigned long)n);
        return 0;
    }
    if (strcmp(cmd, "exec") == 0) {
        uint32_t id, result = 0u;
        uint16_t in_len = 0u, got = 0u, k;
        int rc;
        if (i >= argc || parse_id(argv[i], &id) != 0) {
            fprintf(stderr, "wpuctl: exec takes a module id\n");
            return 2;
        }
        i++;
        while (i < argc) {
            if (strcmp(argv[i], "-f") == 0) {
                int frc;
                if (i + 1 >= argc) {
                    fprintf(stderr, "wpuctl: -f takes a file path\n");
                    return 2;
                }
                frc = wpuctl_read_input_file(argv[i + 1], in_buf,
                                             (uint16_t)sizeof in_buf, &in_len);
                if (frc != 0) {
                    fprintf(stderr, "wpuctl: cannot read exec input %s%s\n",
                            argv[i + 1], frc == -2 ? " (too large)" : "");
                    return 1;
                }
                i += 2;
            } else if (strcmp(argv[i], "--hex") == 0) {
                if (i + 1 >= argc ||
                    wpuctl_hex_decode(argv[i + 1], in_buf,
                                      (uint16_t)sizeof in_buf, &in_len) != 0) {
                    fprintf(stderr, "wpuctl: --hex takes even-length hex\n");
                    return 2;
                }
                i += 2;
            } else {
                if (wpuctl_hex_decode(argv[i], in_buf,
                                      (uint16_t)sizeof in_buf, &in_len) != 0) {
                    fprintf(stderr, "wpuctl: hex args must be even-length hex\n");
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
        rc = wpuctl_exec(&client, id, in_buf, in_len, in_len, &result,
                         out_buf, &got);
        if (report_rc("exec", &client, rc) != 0)
            return 1;
        printf("result %lu (0x%08lx)\n", (unsigned long)result,
               (unsigned long)result);
        if (got != 0u) {
            fputs("out ", stdout);
            for (k = 0; k < got; k++)
                printf("%02x", (unsigned)out_buf[k]);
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
        rc = wpuctl_read_input_file(argv[i], img_buf,
                                    (uint16_t)sizeof img_buf, &n);
        if (rc != 0) {
            fprintf(stderr, "wpuctl: cannot read %s%s\n", argv[i],
                    rc == -2 ? " (too large)" : "");
            return 1;
        }
        i++;
        if (n < WCTL_MOD_ID_OFF + 4u) {
            fprintf(stderr, "wpuctl: %s: not a .wpu module (too small)\n",
                    argv[i - 1]);
            return 1;
        }
        while (i < argc) {
            if (strcmp(argv[i], "-f") == 0 && i + 1 < argc) {
                rc = wpuctl_read_input_file(argv[i + 1], in_buf,
                                            (uint16_t)sizeof in_buf, &in_len);
                if (rc != 0) {
                    fprintf(stderr, "wpuctl: cannot read exec input %s%s\n",
                            argv[i + 1], rc == -2 ? " (too large)" : "");
                    return 1;
                }
                i += 2;
            } else if (strcmp(argv[i], "--hex") == 0 && i + 1 < argc) {
                if (wpuctl_hex_decode(argv[i + 1], in_buf,
                                      (uint16_t)sizeof in_buf, &in_len) != 0) {
                    fprintf(stderr, "wpuctl: --hex takes even-length hex\n");
                    return 2;
                }
                i += 2;
            } else if (wpuctl_hex_decode(argv[i], in_buf,
                                         (uint16_t)sizeof in_buf, &in_len) == 0) {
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
        mid = wctl_rd32(img_buf + WCTL_MOD_ID_OFF);
        rc = wpuctl_load(&client, img_buf, n);
        if (report_rc("run load", &client, rc) != 0)
            return 1;
        rc = wpuctl_exec(&client, mid, in_buf, in_len, in_len, &result,
                         out_buf, &got);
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
                printf("%02x", (unsigned)out_buf[k]);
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
                if (wpuctl_hex_decode(argv[i + 1], in_buf,
                                      (uint16_t)sizeof in_buf, &in_len) != 0) {
                    fprintf(stderr, "wpuctl: --hex takes even-length hex\n");
                    return 2;
                }
                i++;
            } else if (strcmp(argv[i], "-f") == 0 && i + 1 < argc) {
                rc = wpuctl_read_input_file(argv[i + 1], in_buf,
                                            (uint16_t)sizeof in_buf, &in_len);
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
                in_buf[k] = def_in[k];
            in_len = 9u;
        }
        if (wpuctl_builtin_build(bname, img_buf, (uint16_t)sizeof img_buf,
                                 &mlen, &mid) != 0) {
            fprintf(stderr, "wpuctl: bench --builtin takes sum or xor\n");
            return 2;
        }
        use_xor = mid == WCTL_BUILTIN_XOR_ID;
        expected = use_xor ? wpuctl_expected_xor(in_buf, in_len)
                           : wpuctl_expected_sum(in_buf, in_len);
        rc = wpuctl_load(&client, img_buf, mlen);
        if (report_rc("bench load", &client, rc) != 0)
            return 1;
        t0 = (unsigned long)clock();
        rc = wpuctl_bench(&client, mid, in_buf, in_len, (uint16_t)iters32,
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

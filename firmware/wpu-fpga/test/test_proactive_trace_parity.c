/*
 * test_proactive_trace_parity.c -- A2-1889 HOST parity check: replays the
 * A2-1885 held-out trace (shared LCG, seed 0x1885) through the SDK's
 * result-decoding path into the executable C model -- the same
 * transport/query/counters code the bare-metal guest image runs -- and
 * compares the decoded CRC and streaming counters with the generator's
 * expectations, i.e. with the values the RTL throughput tb matched on
 * the same tape.
 *
 * The transport writes every trace event as a CPU store (the model's
 * snoop observes it) and the model drains one event per write, exactly
 * like the RTL's one snoop_adv per observed write.
 */
#include <stdio.h>
#include <string.h>

#include "a2fpga_proactive.h"
#include "a2fpga_proactive_sdk.h"
#include "a2fpga_proactive_trace.h"

static int checks;
static int fails;

#define CHECK(cond)                                                          \
    do {                                                                     \
        checks++;                                                            \
        if (!(cond)) {                                                       \
            fails++;                                                         \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
        }                                                                    \
    } while (0)

typedef struct {
    a2f_proactive_t card;
    uint32_t reads;
} host_t;

static uint8_t h_read(void *ctx, uint16_t addr)
{
    host_t *h = (host_t *)ctx;
    uint8_t v = 0u;

    h->reads++;
    if (addr == 0xC0CCu) {
        return A2F_PRO_SDK_ID;
    }
    if (addr == 0xC0CDu) {
        (void)a2f_pro_port_read(&h->card, A2F_PRO_EXT_DATA, &v);
        return v;
    }
    if (addr == 0xC0CEu) {
        (void)a2f_pro_port_read(&h->card, A2F_PRO_EXT_STAT, &v);
        return v;
    }
    return 0xFFu;
}

static void h_write(void *ctx, uint16_t addr, uint8_t v)
{
    host_t *h = (host_t *)ctx;

    if (addr >= 0xC0CCu && addr <= 0xC0CEu) {
        (void)a2f_pro_port_write(&h->card, (uint8_t)(addr - 0xC0C0u), v);
        return;
    }
    /* a CPU store: the passive tap observes it and the fabric drains one
     * event, mirroring the RTL tape's write+adv pair */
    (void)a2f_pro_bus_write(&h->card, addr, v, A2F_PRO_FLAG_WRITE);
    (void)a2f_pro_cycle(&h->card);
}

static int read_exp(const char *name, uint32_t *out)
{
    char path[128];
    FILE *f;
    unsigned v = 0u;

    snprintf(path, sizeof(path), "build/proactive-vectors/heldout/%s", name);
    f = fopen(path, "r");
    if (f == NULL) {
        return -1;
    }
    if (fscanf(f, "%x", &v) != 1) {
        fclose(f);
        return -1;
    }
    fclose(f);
    *out = (uint32_t)v;
    return 0;
}

int main(void)
{
    host_t h;
    a2f_sdk_io_t io;
    a2f_pro_sdk_t s;
    a2f_pro_trace_t t;
    a2f_pro_sdk_counters_t cnt;
    uint32_t crc = 0u;
    uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS];
    uint16_t addr;
    uint8_t data;
    uint32_t e_crc, e_moved, e_hits, e_drops, e_fifo;
    unsigned events = 0u;

    memset(&h, 0, sizeof(h));
    (void)a2f_pro_init(&h.card, NULL);
    io.ctx = &h;
    io.read = h_read;
    io.write = h_write;
    io.getenv = NULL;
    CHECK(a2f_pro_sdk_probe(&s, &io) == 0);
    CHECK(s.present == 1u);
    CHECK(a2fpga_proactive_arm(&s, A2F_PRO_TRACE_WIN_BASE,
                               A2F_PRO_TRACE_WIN_LEN) == A2F_PRO_SDK_OK);

    a2f_pro_trace_begin(&t);
    while (a2f_pro_trace_next(&t, &addr, &data) != 0) {
        h_write(&h, addr, data);
        events++;
    }
    CHECK(events == 4106u);
    CHECK(a2f_pro_sdk_counters(&s, &cnt) == A2F_PRO_SDK_OK);
    CHECK(a2fpga_proactive_query(&s, &crc, dirty) == A2F_PRO_SDK_OK);

    CHECK(read_exp("exp_crc.hex", &e_crc) == 0);
    CHECK(read_exp("exp_moved.hex", &e_moved) == 0);
    CHECK(read_exp("exp_hits.hex", &e_hits) == 0);
    CHECK(read_exp("exp_drops.hex", &e_drops) == 0);
    CHECK(read_exp("exp_fifo.hex", &e_fifo) == 0);

    printf("trace-parity: events=%u crc=%08x/%08x moved=%lu/%lu hits=%lu/%lu "
           "drops=%lu/%lu fifo=%u/%lu range=%lu status=%02x\n",
           events, crc, e_crc, (unsigned long)cnt.moved,
           (unsigned long)e_moved, (unsigned long)cnt.hits,
           (unsigned long)e_hits, (unsigned long)cnt.drops,
           (unsigned long)e_drops, (unsigned)cnt.fifo, (unsigned long)e_fifo,
           (unsigned long)cnt.range, (unsigned)cnt.status);

    CHECK(crc == e_crc);
    CHECK(cnt.moved == e_moved);
    CHECK(cnt.hits == e_hits);
    CHECK(cnt.drops == e_drops);
    CHECK(cnt.drops == 0u);
    CHECK((uint32_t)cnt.fifo == e_fifo);
    CHECK(cnt.status & A2F_PRO_ST_READY);
    printf("trace-parity: %s (%d checks, %d failures)\n",
           fails == 0 ? "PASS" : "FAIL", checks, fails);
    return fails == 0 ? 0 : 1;
}

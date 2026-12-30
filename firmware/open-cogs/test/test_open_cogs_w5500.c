/*
 * test_open_cogs_w5500.c - host tests for the clean-room W5500 layer
 * against a deterministic register/RAM SPI mock (A2-4053, gh#60).
 */
#include <stdio.h>
#include <string.h>

#include "cogs_w5500.h"

static int checks_run;
static int checks_failed;

#define CHECK(cond)                                                     \
    do {                                                                \
        checks_run++;                                                   \
        if (!(cond)) {                                                  \
            checks_failed++;                                            \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
        }                                                               \
    } while (0)

/* ---- deterministic W5500 mock ---- */
#define MOCK_SENT_MAX 65536u

typedef struct {
    uint8_t common[0x40];
    uint8_t sreg[COGS_W5500_HW_SOCKETS][0x30];
    uint8_t tx[COGS_W5500_HW_SOCKETS][COGS_W5500_BUF_BYTES];
    uint8_t rx[COGS_W5500_HW_SOCKETS][COGS_W5500_BUF_BYTES];
    uint16_t rx_wr[COGS_W5500_HW_SOCKETS];
    uint8_t sent[COGS_W5500_HW_SOCKETS][MOCK_SENT_MAX];
    uint32_t sent_len[COGS_W5500_HW_SOCKETS];
    uint16_t start_ptr;
    bool link;
    bool hold_tx; /* peer not draining: TX backpressure */
    bool cr_stuck;
    bool rst_stuck;
    bool bad_version;
    bool bad_fsr;
    bool send_timeout; /* raise Sn_IR TIMEOUT instead of SEND_OK */
    bool send_never; /* CR_SEND leaves Sn_IR clear indefinitely */
    unsigned send_delay_polls; /* Sn_IR reads before deferred completion */
    bool send_pending;
    unsigned send_pending_s;
    unsigned send_pending_polls;
    unsigned send_cmds; /* CR_SEND commands accepted by the mock */
    int fail_after; /* frames until a transport fault; <0 = never */
    unsigned frames;
    unsigned bad_frames; /* OM!=0, bad BSB, or buffer frame past end */
    unsigned hw_resets;
    unsigned ir_clears;
    unsigned delay_calls;
    uint32_t delay_us_total;
    unsigned rst_delay_reads; /* extra MR reads still reporting reset */
} mock_t;

static mock_t mock;

static uint16_t g16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }
static void p16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void mock_chip_reset(void)
{
    memset(mock.common, 0, sizeof(mock.common));
    memset(mock.sreg, 0, sizeof(mock.sreg));
    memset(mock.rx_wr, 0, sizeof(mock.rx_wr));
    if (mock.rst_stuck) {
        mock.common[COGS_W5500_MR] = COGS_W5500_MR_RST;
    }
    mock.send_pending = false;
    mock.send_pending_polls = 0;
}

static void mock_init(void)
{
    memset(&mock, 0, sizeof(mock));
    mock.link = true;
    mock.fail_after = -1;
    mock_chip_reset();
}

static void mock_tx_drain(unsigned s)
{
    uint8_t *r = mock.sreg[s];
    uint16_t rd = g16(&r[COGS_W5500_SN_TX_RD]);
    uint16_t wr = g16(&r[COGS_W5500_SN_TX_WR]);
    while (rd != wr) {
        if (mock.sent_len[s] < MOCK_SENT_MAX) {
            mock.sent[s][mock.sent_len[s]++] =
                mock.tx[s][rd & (COGS_W5500_BUF_BYTES - 1u)];
        }
        rd++;
    }
    p16(&r[COGS_W5500_SN_TX_RD], rd);
}

static void mock_cmd(unsigned s, uint8_t cmd)
{
    uint8_t *r = mock.sreg[s];
    switch (cmd) {
    case COGS_W5500_CR_OPEN:
        r[COGS_W5500_SN_SR] = r[COGS_W5500_SN_MR] == COGS_W5500_MODE_TCP
                                  ? COGS_W5500_SR_INIT
                                  : COGS_W5500_SR_UDP;
        p16(&r[COGS_W5500_SN_TX_RD], mock.start_ptr);
        p16(&r[COGS_W5500_SN_TX_WR], mock.start_ptr);
        p16(&r[COGS_W5500_SN_RX_RD], mock.start_ptr);
        mock.rx_wr[s] = mock.start_ptr;
        mock.sent_len[s] = 0;
        break;
    case COGS_W5500_CR_LISTEN:
        r[COGS_W5500_SN_SR] = COGS_W5500_SR_LISTEN;
        break;
    case COGS_W5500_CR_CONNECT:
        r[COGS_W5500_SN_SR] =
            mock.link ? COGS_W5500_SR_ESTABLISHED : COGS_W5500_SR_CLOSED;
        break;
    case COGS_W5500_CR_DISCON:
    case COGS_W5500_CR_CLOSE:
        r[COGS_W5500_SN_SR] = COGS_W5500_SR_CLOSED;
        break;
    case COGS_W5500_CR_SEND:
        mock.send_cmds++;
        if (!mock.hold_tx) {
            mock_tx_drain(s);
        }
        if (mock.send_never) {
            break;
        }
        if (mock.send_delay_polls > 0) {
            mock.send_pending = true;
            mock.send_pending_s = s;
            mock.send_pending_polls = mock.send_delay_polls;
        } else {
            r[COGS_W5500_SN_IR] |= mock.send_timeout
                                       ? COGS_W5500_SN_IR_TIMEOUT
                                       : COGS_W5500_SN_IR_SEND_OK;
        }
        break;
    default:
        break;
    }
    r[COGS_W5500_SN_CR] = mock.cr_stuck ? cmd : 0;
}

static uint8_t mock_rd_sreg(unsigned s, uint16_t a)
{
    uint8_t *r = mock.sreg[s];
    uint16_t v;
    if (a == COGS_W5500_SN_IR && mock.send_pending &&
        mock.send_pending_s == s && mock.send_pending_polls > 0) {
        mock.send_pending_polls--;
        if (mock.send_pending_polls == 0) {
            r[COGS_W5500_SN_IR] |= mock.send_timeout
                                       ? COGS_W5500_SN_IR_TIMEOUT
                                       : COGS_W5500_SN_IR_SEND_OK;
            mock.send_pending = false;
        }
    }
    switch (a) {
    case COGS_W5500_SN_TX_FSR:
    case COGS_W5500_SN_TX_FSR + 1:
        v = mock.bad_fsr ? 0xFFFFu
                         : (uint16_t)(COGS_W5500_BUF_BYTES -
                                      (uint16_t)(g16(&r[COGS_W5500_SN_TX_WR]) -
                                                 g16(&r[COGS_W5500_SN_TX_RD])));
        return a == COGS_W5500_SN_TX_FSR ? (uint8_t)(v >> 8) : (uint8_t)v;
    case COGS_W5500_SN_RX_RSR:
    case COGS_W5500_SN_RX_RSR + 1:
        v = (uint16_t)(mock.rx_wr[s] - g16(&r[COGS_W5500_SN_RX_RD]));
        return a == COGS_W5500_SN_RX_RSR ? (uint8_t)(v >> 8) : (uint8_t)v;
    default:
        return a < 0x30 ? r[a] : 0;
    }
}

static int mock_frame(void *ctx, const uint8_t hdr[3], const uint8_t *tx,
                      uint8_t *rx, uint16_t len)
{
    (void)ctx;
    uint16_t addr = (uint16_t)((hdr[0] << 8) | hdr[1]);
    uint8_t bsb = hdr[2] >> 3;
    bool wr = (hdr[2] & 0x04u) != 0;
    unsigned s = bsb >> 2;
    unsigned kind = bsb & 3u;
    int cr_written = -1;
    mock.frames++;
    if (mock.fail_after >= 0 && mock.fail_after-- == 0) {
        return -1; /* SPI fault / rail dip mid-transfer */
    }
    if ((hdr[2] & 0x03u) != 0 || (wr ? tx == NULL : rx == NULL) ||
        len == 0 || (bsb != 0 && kind == 0) || s >= COGS_W5500_HW_SOCKETS) {
        mock.bad_frames++;
        return -1;
    }
    if (kind >= 2 && (uint32_t)addr + len > COGS_W5500_BUF_BYTES) {
        mock.bad_frames++; /* driver must split at the physical wrap */
        return -1;
    }
    for (uint16_t i = 0; i < len; i++) {
        uint16_t a = (uint16_t)(addr + i);
        if (bsb == 0) {
            if (a >= sizeof(mock.common)) {
                mock.bad_frames++;
                return -1;
            }
            if (wr) {
                if (a == COGS_W5500_MR && (tx[i] & COGS_W5500_MR_RST)) {
                    mock_chip_reset();
                } else {
                    mock.common[a] = tx[i];
                }
            } else if (a == COGS_W5500_VERSIONR) {
                rx[i] = mock.bad_version ? 0x03 : COGS_W5500_VERSION;
            } else if (a == COGS_W5500_PHYCFGR) {
                rx[i] = mock.link ? 0xBFu : 0xBEu;
            } else if (a == COGS_W5500_MR && mock.rst_delay_reads > 0) {
                mock.rst_delay_reads--;
                rx[i] = COGS_W5500_MR_RST;
            } else {
                rx[i] = mock.common[a];
            }
        } else if (kind == 1) {
            if (a >= 0x30) {
                mock.bad_frames++;
                return -1;
            }
            if (wr) {
                if (a == COGS_W5500_SN_IR) {
                    /* Sn_IR is write-1-to-clear. */
                    if ((tx[i] & (COGS_W5500_SN_IR_SEND_OK |
                                  COGS_W5500_SN_IR_TIMEOUT)) != 0) {
                        mock.ir_clears++;
                    }
                    mock.sreg[s][a] &= (uint8_t)~tx[i];
                } else {
                    mock.sreg[s][a] = tx[i];
                }
                if (a == COGS_W5500_SN_CR) {
                    cr_written = tx[i];
                }
            } else {
                rx[i] = mock_rd_sreg(s, a);
            }
        } else if (kind == 2) {
            if (wr) {
                mock.tx[s][a] = tx[i];
            } else {
                rx[i] = mock.tx[s][a];
            }
        } else {
            if (wr) {
                mock.rx[s][a] = tx[i];
            } else {
                rx[i] = mock.rx[s][a];
            }
        }
    }
    if (cr_written >= 0) {
        mock_cmd(s, (uint8_t)cr_written);
    }
    return 0;
}

static void mock_hw_reset(void *ctx)
{
    (void)ctx;
    mock.hw_resets++;
    mock_chip_reset();
}

static void mock_delay(void *ctx, uint32_t us)
{
    (void)ctx;
    mock.delay_calls++;
    mock.delay_us_total += us;
}

static void mock_inject(unsigned s, const uint8_t *d, uint16_t n)
{
    for (uint16_t i = 0; i < n; i++) {
        mock.rx[s][mock.rx_wr[s] & (COGS_W5500_BUF_BYTES - 1u)] = d[i];
        mock.rx_wr[s]++;
    }
}

static const cogs_w5500_spi_ops ops = {NULL, mock_frame, NULL, NULL};
static const cogs_w5500_spi_ops ops_hw = {NULL, mock_frame, mock_hw_reset,
                                         mock_delay};
static const cogs_w5500_spi_ops ops_delay = {NULL, mock_frame, NULL,
                                             mock_delay};
static const cogs_w5500_netcfg cfg = {
    {0x02, 0xA2, 0xC0, 0x65, 0x00, 0x01}, {203, 0, 113, 50},
    {255, 255, 255, 0}, {203, 0, 113, 1}};
static const uint8_t peer[4] = {203, 0, 113, 10};

static cogs_w5500_t w;
static uint8_t big[8192];
static uint8_t got[8192];

static void fill(uint8_t *b, unsigned n, unsigned seed)
{
    for (unsigned i = 0; i < n; i++) {
        b[i] = (uint8_t)(i * 7u + seed);
    }
}

static int open_tcp(void)
{
    int s = cogs_w5500_socket(&w, COGS_W5500_MODE_TCP, 5000);
    if (s >= 0 && cogs_w5500_connect(&w, s, peer, 80) != COGS_W5500_OK) {
        return -100;
    }
    return s;
}

static void test_frame_and_init(void)
{
    mock_init();
    CHECK(COGS_W5500_CTRL(COGS_W5500_BSB_SREG(3), 1) == 0x6Cu);
    CHECK(COGS_W5500_CTRL(COGS_W5500_BSB_SRX(7), 0) == 0xF8u);
    CHECK(COGS_GPIO_W5500_CS == 0u && COGS_GPIO_W5500_INT == 1u);
    CHECK(COGS_GPIO_W5500_MOSI == 19u && COGS_GPIO_W5500_MISO == 20u);
    CHECK(COGS_GPIO_W5500_SCK == 22u);
    CHECK(cogs_w5500_init(&w, &ops, &cfg) == COGS_W5500_OK);
    CHECK(w.ready);
    CHECK(memcmp(&mock.common[COGS_W5500_SHAR], cfg.mac, 6) == 0);
    CHECK(memcmp(&mock.common[COGS_W5500_SIPR], cfg.ip, 4) == 0);
    CHECK(memcmp(&mock.common[COGS_W5500_SUBR], cfg.subnet, 4) == 0);
    CHECK(memcmp(&mock.common[COGS_W5500_GAR], cfg.gateway, 4) == 0);
    for (unsigned n = 0; n < COGS_W5500_HW_SOCKETS; n++) {
        uint8_t kb = n < COGS_W5500_SOCKETS ? 4u : 0u;
        CHECK(mock.sreg[n][COGS_W5500_SN_TXBUF_SIZE] == kb);
        CHECK(mock.sreg[n][COGS_W5500_SN_RXBUF_SIZE] == kb);
    }
    CHECK(cogs_w5500_init(NULL, &ops, &cfg) == COGS_W5500_ERR_PARAM);
    CHECK(cogs_w5500_init(&w, NULL, &cfg) == COGS_W5500_ERR_PARAM);
    mock.bad_version = true;
    CHECK(cogs_w5500_init(&w, &ops, &cfg) == COGS_W5500_ERR_CHIP);
    CHECK(!w.ready);
    mock_init();
    mock.rst_stuck = true;
    mock_chip_reset();
    CHECK(cogs_w5500_init(&w, &ops, &cfg) == COGS_W5500_ERR_TIMEOUT);
    mock_init();
    CHECK(cogs_w5500_init(&w, &ops_hw, &cfg) == COGS_W5500_OK);
    CHECK(mock.hw_resets == 1u);
    CHECK(mock.delay_calls == 1u);
    CHECK(mock.delay_us_total == COGS_W5500_RESET_DELAY_US);
    CHECK(mock.bad_frames == 0u);
    /* Reset wait poll uses platform delay between bounded retries. */
    mock_init();
    mock.rst_delay_reads = 2;
    CHECK(cogs_w5500_init(&w, &ops_hw, &cfg) == COGS_W5500_OK);
    CHECK(mock.delay_calls == 3u);
    CHECK(mock.delay_us_total == 3u * COGS_W5500_RESET_DELAY_US);
    CHECK(cogs_w5500_sockets_in_use(NULL) == 0u);
}

static void test_link(void)
{
    mock_init();
    CHECK(cogs_w5500_init(&w, &ops, &cfg) == COGS_W5500_OK);
    CHECK(cogs_w5500_link_up(&w) == 1);
    mock.link = false;
    CHECK(cogs_w5500_link_up(&w) == 0);
    int s = cogs_w5500_socket(&w, COGS_W5500_MODE_TCP, 5000);
    CHECK(s == 0);
    CHECK(cogs_w5500_connect(&w, s, peer, 80) == COGS_W5500_ERR_LINK);
    CHECK(cogs_w5500_status(&w, s) == COGS_W5500_SR_INIT);
    mock.link = true;
    CHECK(cogs_w5500_connect(&w, s, peer, 80) == COGS_W5500_OK);
    CHECK(cogs_w5500_status(&w, s) == COGS_W5500_SR_ESTABLISHED);
    CHECK(memcmp(&mock.sreg[0][COGS_W5500_SN_DIPR], peer, 4) == 0);
    CHECK(g16(&mock.sreg[0][COGS_W5500_SN_DPORT]) == 80u);
    CHECK(g16(&mock.sreg[0][COGS_W5500_SN_PORT]) == 5000u);
    CHECK(cogs_w5500_close(&w, s) == COGS_W5500_OK);
    CHECK(cogs_w5500_sockets_in_use(&w) == 0u);
}

static void test_ring_wrap(void)
{
    static const uint16_t starts[] = {0xFFF0u, 0x0FF0u, 0x7FFFu, 0x0000u};
    CHECK(cogs_w5500_ring_used(0x0005u, 0xFFF0u) == 0x15u);
    CHECK(cogs_w5500_ring_phys(0xFFF0u, 4096) == 0x0FF0u);
    for (unsigned k = 0; k < 4; k++) {
        mock_init();
        mock.start_ptr = starts[k];
        CHECK(cogs_w5500_init(&w, &ops, &cfg) == COGS_W5500_OK);
        int s = open_tcp();
        CHECK(s == 0);
        fill(big, 300, k);
        CHECK(cogs_w5500_send(&w, s, big, 100) == 100);
        CHECK(cogs_w5500_send(&w, s, big + 100, 200) == 200);
        CHECK(mock.sent_len[0] == 300u && memcmp(mock.sent[0], big, 300) == 0);
        CHECK(g16(&mock.sreg[0][COGS_W5500_SN_TX_WR]) ==
              (uint16_t)(starts[k] + 300u));
        fill(big, 250, 99 + k);
        mock_inject(0, big, 250);
        CHECK(cogs_w5500_recv(&w, s, got, 50) == 50); /* partial */
        CHECK(cogs_w5500_recv(&w, s, got + 50, 1000) == 200);
        CHECK(memcmp(got, big, 250) == 0);
        CHECK(cogs_w5500_recv(&w, s, got, 10) == 0); /* nothing pending */
        CHECK(g16(&mock.sreg[0][COGS_W5500_SN_RX_RD]) ==
              (uint16_t)(starts[k] + 250u));
        CHECK(cogs_w5500_close(&w, s) == COGS_W5500_OK);
        CHECK(mock.bad_frames == 0u);
    }
}

static void test_backpressure(void)
{
    mock_init();
    mock.start_ptr = 0xFF00u;
    CHECK(cogs_w5500_init(&w, &ops, &cfg) == COGS_W5500_OK);
    int s = open_tcp();
    mock.hold_tx = true;
    fill(big, 8192, 3);
    CHECK(cogs_w5500_send(&w, s, big, 4000) == 4000);
    CHECK(cogs_w5500_send(&w, s, big + 4000, 200) == 96); /* partial */
    CHECK(cogs_w5500_send(&w, s, big + 4096, 10) == 0); /* full */
    mock.hold_tx = false;
    mock_tx_drain(0);
    CHECK(mock.sent_len[0] == 4096u && memcmp(mock.sent[0], big, 4096) == 0);
    CHECK(cogs_w5500_send(&w, s, big + 4096, 4096) == 4096);
    CHECK(mock.sent_len[0] == 8192u && memcmp(mock.sent[0], big, 8192) == 0);
    /* RX full buffer: exactly BUF bytes, wraps physically. */
    fill(big, 4096, 77);
    mock_inject(0, big, 4096);
    CHECK(cogs_w5500_recv(&w, s, got, 8192) == 4096);
    CHECK(memcmp(got, big, 4096) == 0);
    CHECK(mock.bad_frames == 0u);
}

static void test_exhaustion_and_malformed(void)
{
    int s[COGS_W5500_SOCKETS];
    uint8_t b = 0;
    mock_init();
    CHECK(cogs_w5500_init(&w, &ops, &cfg) == COGS_W5500_OK);
    for (unsigned i = 0; i < COGS_W5500_SOCKETS; i++) {
        s[i] = cogs_w5500_socket(&w, COGS_W5500_MODE_UDP, (uint16_t)(6000 + i));
        CHECK(s[i] == (int)i);
        CHECK(cogs_w5500_status(&w, s[i]) == COGS_W5500_SR_UDP);
    }
    /* UDP framing (sendto/recvfrom headers + Sn_DIPR/Sn_DPORT) is
     * deferred to Phase 2; UDP xfer fails closed with ERR_STATE. */
    CHECK(cogs_w5500_send(&w, s[0], &b, 1) == COGS_W5500_ERR_STATE);
    CHECK(cogs_w5500_recv(&w, s[0], &b, 1) == COGS_W5500_ERR_STATE);
    CHECK(cogs_w5500_socket(&w, COGS_W5500_MODE_TCP, 7000) ==
          COGS_W5500_ERR_NOSOCK);
    CHECK(cogs_w5500_close(&w, s[2]) == COGS_W5500_OK);
    CHECK(cogs_w5500_socket(&w, COGS_W5500_MODE_TCP, 7000) == 2);
    CHECK(cogs_w5500_sockets_in_use(&w) == COGS_W5500_SOCKETS);
    /* Malformed requests. */
    CHECK(cogs_w5500_socket(&w, 0x07, 1) == COGS_W5500_ERR_PARAM);
    CHECK(cogs_w5500_socket(&w, COGS_W5500_MODE_TCP, 0) == COGS_W5500_ERR_PARAM);
    CHECK(cogs_w5500_send(&w, -1, &b, 1) == COGS_W5500_ERR_PARAM);
    CHECK(cogs_w5500_send(&w, 4, &b, 1) == COGS_W5500_ERR_PARAM);
    CHECK(cogs_w5500_recv(&w, 99, &b, 1) == COGS_W5500_ERR_PARAM);
    CHECK(cogs_w5500_send(&w, 0, NULL, 1) == COGS_W5500_ERR_PARAM);
    CHECK(cogs_w5500_send(&w, 0, &b, 0) == COGS_W5500_ERR_PARAM);
    CHECK(cogs_w5500_listen(&w, 0) == COGS_W5500_ERR_STATE); /* UDP */
    CHECK(cogs_w5500_send(&w, 2, &b, 1) == COGS_W5500_ERR_STATE); /* INIT */
    CHECK(cogs_w5500_connect(&w, 2, NULL, 80) == COGS_W5500_ERR_PARAM);
    CHECK(cogs_w5500_listen(&w, 2) == COGS_W5500_OK);
    CHECK(cogs_w5500_status(&w, 2) == COGS_W5500_SR_LISTEN);
    CHECK(cogs_w5500_listen(&w, 2) == COGS_W5500_ERR_STATE); /* twice */
    for (unsigned i = 0; i < COGS_W5500_SOCKETS; i++) {
        CHECK(cogs_w5500_close(&w, (int)i) == COGS_W5500_OK);
    }
    CHECK(cogs_w5500_close(&w, 1) == COGS_W5500_ERR_STATE); /* double */
    CHECK(cogs_w5500_status(&w, 1) == COGS_W5500_ERR_STATE);
    /* Malformed chip readings + stuck command register. */
    int t = open_tcp();
    CHECK(t == 0);
    mock.bad_fsr = true;
    CHECK(cogs_w5500_send(&w, t, &b, 1) == COGS_W5500_ERR_CHIP);
    mock.bad_fsr = false;
    mock.cr_stuck = true;
    CHECK(cogs_w5500_send(&w, t, &b, 1) == COGS_W5500_ERR_TIMEOUT);
    CHECK(cogs_w5500_close(&w, t) == COGS_W5500_ERR_TIMEOUT);
    CHECK(cogs_w5500_sockets_in_use(&w) == 0u); /* no leak on failure */
    mock.cr_stuck = false;
    CHECK(mock.bad_frames == 0u);
}

static void test_send_completion(void)
{
    mock_init();
    CHECK(cogs_w5500_init(&w, &ops_delay, &cfg) == COGS_W5500_OK);
    int s = open_tcp();
    CHECK(s == 0);
    fill(big, 16, 42);
    /* A stale SEND_OK must be cleared before the command, not satisfy it. */
    mock.sreg[0][COGS_W5500_SN_IR] |= COGS_W5500_SN_IR_SEND_OK;
    mock.send_timeout = true;
    CHECK(cogs_w5500_send(&w, s, big, 16) == COGS_W5500_ERR_TIMEOUT);
    CHECK(mock.sreg[0][COGS_W5500_SN_IR] == 0u);
    mock.send_timeout = false;
    CHECK(cogs_w5500_send(&w, s, big, 16) == 16);
    CHECK(mock.sreg[0][COGS_W5500_SN_IR] == 0u);
    /* Delayed SEND_OK must exercise the multi-poll delay_us hook. */
    mock.send_delay_polls = 3;
    unsigned before_delay = mock.delay_calls;
    fill(big, 20, 43);
    CHECK(cogs_w5500_send(&w, s, big, 20) == 20);
    CHECK(mock.delay_calls >= before_delay + 2u);
    CHECK(mock.sreg[0][COGS_W5500_SN_IR] == 0u);
    CHECK(mock.send_cmds == 3u);
    mock.send_delay_polls = 0;
    /* Spin-exhaustion timeout leaves SEND in flight: a retry must poll
     * Sn_IR and must not issue an overlapping CR_SEND. */
    mock.send_never = true;
    unsigned sends_before = mock.send_cmds;
    CHECK(cogs_w5500_send(&w, s, big, 8) == COGS_W5500_ERR_TIMEOUT);
    CHECK(mock.send_cmds == sends_before + 1u);
    CHECK(cogs_w5500_send(&w, s, big, 8) == COGS_W5500_ERR_TIMEOUT);
    CHECK(mock.send_cmds == sends_before + 1u);
    /* Once the chip finally reports SEND_OK, the next call resolves the
     * in-flight send and transmits normally. */
    mock.send_never = false;
    mock.send_pending = true;
    mock.send_pending_s = (unsigned)s;
    mock.send_pending_polls = 1;
    CHECK(cogs_w5500_send(&w, s, big, 8) == 8);
    CHECK(mock.send_cmds == sends_before + 2u);
    CHECK(mock.sreg[0][COGS_W5500_SN_IR] == 0u);
    CHECK(mock.ir_clears >= 5u);
    CHECK(mock.bad_frames == 0u);
}

static void test_midtransfer_reset(void)
{
    mock_init();
    mock.start_ptr = 0xFFFAu;
    CHECK(cogs_w5500_init(&w, &ops, &cfg) == COGS_W5500_OK);
    int a = open_tcp();
    int b = open_tcp();
    CHECK(a == 0 && b == 1);
    uint32_t gen = w.generation;
    fill(big, 64, 5);
    for (int f = 0; f < 6; f++) { /* fault at each frame of a send */
        mock.fail_after = f;
        int rc = cogs_w5500_send(&w, a, big, 64);
        CHECK(rc == COGS_W5500_ERR_SPI || rc == 64);
        mock.fail_after = -1;
        if (rc == COGS_W5500_ERR_SPI) {
            CHECK(!w.ready);
            CHECK(cogs_w5500_send(&w, b, big, 1) == COGS_W5500_ERR_STALE);
            CHECK(cogs_w5500_close(&w, b) == COGS_W5500_OK); /* stale free */
            CHECK(cogs_w5500_sockets_in_use(&w) == 1u);
            CHECK(cogs_w5500_socket(&w, COGS_W5500_MODE_TCP, 1) ==
                  COGS_W5500_ERR_PARAM); /* not ready */
            CHECK(cogs_w5500_reset_recover(&w) == COGS_W5500_OK);
            CHECK(w.generation > gen);
            CHECK(cogs_w5500_sockets_in_use(&w) == 0u);
            for (unsigned n = 0; n < COGS_W5500_HW_SOCKETS; n++) {
                CHECK(mock.sreg[n][COGS_W5500_SN_SR] == COGS_W5500_SR_CLOSED);
            }
            CHECK(memcmp(&mock.common[COGS_W5500_SHAR], cfg.mac, 6) == 0);
            a = open_tcp();
            b = open_tcp();
            CHECK(a == 0 && b == 1);
            gen = w.generation;
        }
    }
    /* Public post-recovery contract: reset_recover clears the socket
     * table, so a discarded bare slot handle is refused without any
     * private-state simulation and cannot leak the slot. */
    CHECK(cogs_w5500_reset_recover(&w) == COGS_W5500_OK);
    CHECK(cogs_w5500_sockets_in_use(&w) == 0u);
    CHECK(cogs_w5500_send(&w, a, big, 1) == COGS_W5500_ERR_STATE);
    CHECK(cogs_w5500_status(&w, b) == COGS_W5500_ERR_STATE);
    CHECK(cogs_w5500_close(&w, a) == COGS_W5500_ERR_STATE);
    CHECK(cogs_w5500_sockets_in_use(&w) == 0u);
    CHECK(mock.bad_frames == 0u);
}

static void test_stress(void)
{
    uint32_t lcg = 12345u;
    unsigned ok = 0;
    mock_init();
    mock.start_ptr = 0xF000u;
    CHECK(cogs_w5500_init(&w, &ops, &cfg) == COGS_W5500_OK);
    for (unsigned it = 0; it < 500; it++) {
        int s = open_tcp();
        lcg = lcg * 1103515245u + 12345u;
        uint16_t n = (uint16_t)(1u + (lcg >> 16) % 4096u);
        fill(big, n, it);
        int sent = cogs_w5500_send(&w, s, big, n);
        mock_inject((unsigned)s, big, n);
        int rcv = cogs_w5500_recv(&w, s, got, 4096);
        if (sent == n && rcv == n && memcmp(got, big, n) == 0 &&
            memcmp(mock.sent[s], big, n) == 0) {
            ok++;
        }
        if (it % 97 == 0) {
            CHECK(cogs_w5500_reset_recover(&w) == COGS_W5500_OK);
            continue; /* handle intentionally dropped by recovery */
        }
        cogs_w5500_close(&w, s);
    }
    CHECK(ok == 500u);
    CHECK(cogs_w5500_sockets_in_use(&w) == 0u);
    CHECK(mock.bad_frames == 0u);
}

static void test_static_budget(void)
{
    CHECK(sizeof(cogs_w5500_t) < 256u);
}

int main(void)
{
    test_frame_and_init();
    test_link();
    test_ring_wrap();
    test_backpressure();
    test_exhaustion_and_malformed();
    test_send_completion();
    test_midtransfer_reset();
    test_stress();
    test_static_budget();
    printf("open-cogs w5500 tests: %d checks, %d failed\n", checks_run,
           checks_failed);
    if (checks_failed == 0) {
        printf("PASS\n");
        return 0;
    }
    return 1;
}

/*
 * cogs_w5500.c - clean-room portable W5500 register/socket layer.
 * Static allocation only; every wait is bounded; no platform headers.
 */
#include "cogs_w5500.h"

#include <string.h>

static int frame(cogs_w5500_t *w, uint8_t bsb, uint16_t off, bool wr,
                 const uint8_t *tx, uint8_t *rx, uint16_t len)
{
    uint8_t hdr[3];
    if (w == NULL || w->ops == NULL || w->ops->frame == NULL) {
        return COGS_W5500_ERR_PARAM;
    }
    hdr[0] = (uint8_t)(off >> 8);
    hdr[1] = (uint8_t)off;
    hdr[2] = COGS_W5500_CTRL(bsb, wr);
    if (w->ops->frame(w->ops->ctx, hdr, tx, rx, len) != 0) {
        w->ready = false; /* transport fault: require reset recovery */
        return COGS_W5500_ERR_SPI;
    }
    return COGS_W5500_OK;
}

int cogs_w5500_read(cogs_w5500_t *w, uint8_t bsb, uint16_t off,
                    uint8_t *buf, uint16_t len)
{
    if (buf == NULL || len == 0) {
        return COGS_W5500_ERR_PARAM;
    }
    return frame(w, bsb, off, false, NULL, buf, len);
}

int cogs_w5500_write(cogs_w5500_t *w, uint8_t bsb, uint16_t off,
                     const uint8_t *buf, uint16_t len)
{
    if (buf == NULL || len == 0) {
        return COGS_W5500_ERR_PARAM;
    }
    return frame(w, bsb, off, true, buf, NULL, len);
}

static int rd8(cogs_w5500_t *w, uint8_t bsb, uint16_t off, uint8_t *v)
{
    return cogs_w5500_read(w, bsb, off, v, 1);
}

static int wr8(cogs_w5500_t *w, uint8_t bsb, uint16_t off, uint8_t v)
{
    return cogs_w5500_write(w, bsb, off, &v, 1);
}

static int rd16(cogs_w5500_t *w, uint8_t bsb, uint16_t off, uint16_t *v)
{
    uint8_t b[2];
    int rc = cogs_w5500_read(w, bsb, off, b, 2);
    if (rc == COGS_W5500_OK) {
        *v = (uint16_t)((b[0] << 8) | b[1]);
    }
    return rc;
}

static int wr16(cogs_w5500_t *w, uint8_t bsb, uint16_t off, uint16_t v)
{
    uint8_t b[2] = {(uint8_t)(v >> 8), (uint8_t)v};
    return cogs_w5500_write(w, bsb, off, b, 2);
}

/* Live 16-bit counters (TX_FSR/RX_RSR) need two matching reads. */
static int rd16_stable(cogs_w5500_t *w, uint8_t bsb, uint16_t off,
                       uint16_t *v)
{
    uint16_t a, b;
    int rc = rd16(w, bsb, off, &a);
    for (unsigned i = 0; rc == COGS_W5500_OK && i < COGS_W5500_STABLE_READS;
         i++) {
        rc = rd16(w, bsb, off, &b);
        if (rc == COGS_W5500_OK && a == b) {
            *v = a;
            return COGS_W5500_OK;
        }
        a = b;
    }
    return rc == COGS_W5500_OK ? COGS_W5500_ERR_TIMEOUT : rc;
}

static int sock_cmd(cogs_w5500_t *w, int s, uint8_t cmd)
{
    uint8_t bsb = COGS_W5500_BSB_SREG((unsigned)s);
    int rc = wr8(w, bsb, COGS_W5500_SN_CR, cmd);
    for (unsigned i = 0; rc == COGS_W5500_OK && i < COGS_W5500_CMD_SPINS;
         i++) {
        uint8_t cr;
        rc = rd8(w, bsb, COGS_W5500_SN_CR, &cr);
        if (rc == COGS_W5500_OK && cr == 0) {
            return COGS_W5500_OK;
        }
    }
    return rc == COGS_W5500_OK ? COGS_W5500_ERR_TIMEOUT : rc;
}

static int check_sock(cogs_w5500_t *w, int s)
{
    if (w == NULL || s < 0 || s >= (int)COGS_W5500_SOCKETS) {
        return COGS_W5500_ERR_PARAM;
    }
    if (!w->sock[s].in_use) {
        return COGS_W5500_ERR_STATE;
    }
    if (!w->ready) {
        return COGS_W5500_ERR_STALE; /* transport fault: recover chip */
    }
    return COGS_W5500_OK;
}

static int chip_setup(cogs_w5500_t *w)
{
    uint8_t v = 0;
    int rc;
    memset(w->sock, 0, sizeof(w->sock));
    w->generation++;
    w->ready = false;
    if (w->ops->hw_reset != NULL) {
        w->ops->hw_reset(w->ops->ctx);
    }
    rc = wr8(w, COGS_W5500_BSB_COMMON, COGS_W5500_MR, COGS_W5500_MR_RST);
    if (rc != COGS_W5500_OK) {
        return rc;
    }
    for (unsigned i = 0;; i++) {
        if (i >= COGS_W5500_RESET_SPINS) {
            return COGS_W5500_ERR_TIMEOUT;
        }
        if (w->ops->delay_us != NULL) {
            w->ops->delay_us(w->ops->ctx, COGS_W5500_RESET_DELAY_US);
        }
        rc = rd8(w, COGS_W5500_BSB_COMMON, COGS_W5500_MR, &v);
        if (rc != COGS_W5500_OK) {
            return rc;
        }
        if ((v & COGS_W5500_MR_RST) == 0) {
            break;
        }
    }
    rc = rd8(w, COGS_W5500_BSB_COMMON, COGS_W5500_VERSIONR, &v);
    if (rc != COGS_W5500_OK) {
        return rc;
    }
    if (v != COGS_W5500_VERSION) {
        return COGS_W5500_ERR_CHIP;
    }
    if ((rc = cogs_w5500_write(w, 0, COGS_W5500_GAR, w->cfg.gateway, 4)) ||
        (rc = cogs_w5500_write(w, 0, COGS_W5500_SUBR, w->cfg.subnet, 4)) ||
        (rc = cogs_w5500_write(w, 0, COGS_W5500_SHAR, w->cfg.mac, 6)) ||
        (rc = cogs_w5500_write(w, 0, COGS_W5500_SIPR, w->cfg.ip, 4))) {
        return rc;
    }
    for (unsigned n = 0; n < COGS_W5500_HW_SOCKETS; n++) {
        uint8_t kb = n < COGS_W5500_SOCKETS ? COGS_W5500_BUF_KB : 0u;
        uint8_t bsb = COGS_W5500_BSB_SREG(n);
        if ((rc = wr8(w, bsb, COGS_W5500_SN_RXBUF_SIZE, kb)) ||
            (rc = wr8(w, bsb, COGS_W5500_SN_TXBUF_SIZE, kb))) {
            return rc;
        }
    }
    w->ready = true;
    return COGS_W5500_OK;
}

int cogs_w5500_init(cogs_w5500_t *w, const cogs_w5500_spi_ops *ops,
                    const cogs_w5500_netcfg *cfg)
{
    if (w == NULL || ops == NULL || ops->frame == NULL || cfg == NULL) {
        return COGS_W5500_ERR_PARAM;
    }
    memset(w, 0, sizeof(*w));
    w->ops = ops;
    w->cfg = *cfg;
    return chip_setup(w);
}

int cogs_w5500_reset_recover(cogs_w5500_t *w)
{
    if (w == NULL || w->ops == NULL) {
        return COGS_W5500_ERR_PARAM;
    }
    /* Rail dip / SPI fault: the MR reset clears every socket on chip,
     * so dropping the whole table here is leak-free by construction.
     * SHAR + buffer sizes are re-programmed together (audit 2.x). */
    return chip_setup(w);
}

int cogs_w5500_link_up(cogs_w5500_t *w)
{
    uint8_t v;
    int rc = rd8(w, COGS_W5500_BSB_COMMON, COGS_W5500_PHYCFGR, &v);
    if (rc != COGS_W5500_OK) {
        return rc;
    }
    return (v & COGS_W5500_PHY_LNK) ? 1 : 0;
}

unsigned cogs_w5500_sockets_in_use(const cogs_w5500_t *w)
{
    if (w == NULL) {
        return 0u;
    }
    unsigned n = 0;
    for (unsigned i = 0; i < COGS_W5500_SOCKETS; i++) {
        n += w->sock[i].in_use ? 1u : 0u;
    }
    return n;
}

int cogs_w5500_status(cogs_w5500_t *w, int s)
{
    uint8_t sr;
    int rc = check_sock(w, s);
    if (rc != COGS_W5500_OK) {
        return rc;
    }
    rc = rd8(w, COGS_W5500_BSB_SREG((unsigned)s), COGS_W5500_SN_SR, &sr);
    return rc == COGS_W5500_OK ? (int)sr : rc;
}

int cogs_w5500_socket(cogs_w5500_t *w, uint8_t mode, uint16_t port)
{
    int s = -1;
    int rc;
    uint8_t sr = 0;
    if (w == NULL || !w->ready || port == 0 ||
        (mode != COGS_W5500_MODE_TCP && mode != COGS_W5500_MODE_UDP)) {
        return COGS_W5500_ERR_PARAM;
    }
    for (unsigned i = 0; i < COGS_W5500_SOCKETS; i++) {
        if (!w->sock[i].in_use) {
            s = (int)i;
            break;
        }
    }
    if (s < 0) {
        return COGS_W5500_ERR_NOSOCK;
    }
    uint8_t bsb = COGS_W5500_BSB_SREG((unsigned)s);
    if ((rc = sock_cmd(w, s, COGS_W5500_CR_CLOSE)) ||
        (rc = wr8(w, bsb, COGS_W5500_SN_MR, mode)) ||
        (rc = wr16(w, bsb, COGS_W5500_SN_PORT, port)) ||
        (rc = sock_cmd(w, s, COGS_W5500_CR_OPEN)) ||
        (rc = rd8(w, bsb, COGS_W5500_SN_SR, &sr))) {
        return rc;
    }
    if (sr != (mode == COGS_W5500_MODE_TCP ? COGS_W5500_SR_INIT
                                           : COGS_W5500_SR_UDP)) {
        (void)sock_cmd(w, s, COGS_W5500_CR_CLOSE);
        return COGS_W5500_ERR_STATE;
    }
    w->sock[s].in_use = true;
    w->sock[s].mode = mode;
    w->sock[s].send_inflight = false;
    return s;
}

static int expect_tcp_init(cogs_w5500_t *w, int s)
{
    int st = cogs_w5500_status(w, s);
    if (st < 0) {
        return st;
    }
    if (w->sock[s].mode != COGS_W5500_MODE_TCP ||
        st != COGS_W5500_SR_INIT) {
        return COGS_W5500_ERR_STATE;
    }
    return COGS_W5500_OK;
}

int cogs_w5500_listen(cogs_w5500_t *w, int s)
{
    int rc = expect_tcp_init(w, s);
    return rc ? rc : sock_cmd(w, s, COGS_W5500_CR_LISTEN);
}

int cogs_w5500_connect(cogs_w5500_t *w, int s, const uint8_t ip[4],
                       uint16_t port)
{
    int rc;
    if (ip == NULL || port == 0) {
        return COGS_W5500_ERR_PARAM;
    }
    if ((rc = expect_tcp_init(w, s))) {
        return rc;
    }
    if ((rc = cogs_w5500_link_up(w)) <= 0) {
        return rc == 0 ? COGS_W5500_ERR_LINK : rc;
    }
    uint8_t bsb = COGS_W5500_BSB_SREG((unsigned)s);
    if ((rc = cogs_w5500_write(w, bsb, COGS_W5500_SN_DIPR, ip, 4)) ||
        (rc = wr16(w, bsb, COGS_W5500_SN_DPORT, port))) {
        return rc;
    }
    return sock_cmd(w, s, COGS_W5500_CR_CONNECT);
}

static bool can_xfer(uint8_t mode, int st)
{
    /* UDP send/recv is deferred to Phase 2 (sendto/recvfrom need
     * Sn_DIPR/Sn_DPORT plus the 8-byte UDP RX header); fail closed. */
    if (mode == COGS_W5500_MODE_UDP) {
        return false;
    }
    return st == COGS_W5500_SR_ESTABLISHED ||
           st == COGS_W5500_SR_CLOSE_WAIT;
}

/* Copy across the physical end of a socket buffer in at most 2 frames. */
static int buf_xfer(cogs_w5500_t *w, uint8_t bsb, uint16_t ptr, bool wr,
                    const uint8_t *tx, uint8_t *rx, uint16_t len)
{
    uint16_t phys = cogs_w5500_ring_phys(ptr, COGS_W5500_BUF_BYTES);
    uint16_t first = (uint16_t)(COGS_W5500_BUF_BYTES - phys);
    int rc;
    if (first > len) {
        first = len;
    }
    rc = frame(w, bsb, phys, wr, tx, rx, first);
    if (rc == COGS_W5500_OK && first < len) {
        rc = frame(w, bsb, 0, wr, tx ? tx + first : NULL,
                   rx ? rx + first : NULL, (uint16_t)(len - first));
    }
    return rc;
}

/* Sn_IR is write-1-to-clear: wait for SEND_OK/TIMEOUT, ack both and
 * report completion or timeout (e.g. ARP/peer timeout on silicon).
 * *completed is true only when Sn_IR produced a terminal event; on
 * poll-budget exhaustion the send remains in flight. */
static int wait_send_ir(cogs_w5500_t *w, uint8_t bsb, bool *completed)
{
    *completed = false;
    for (unsigned i = 0; i < COGS_W5500_SEND_SPINS; i++) {
        uint8_t ir = 0;
        int rc = rd8(w, bsb, COGS_W5500_SN_IR, &ir);
        if (rc != COGS_W5500_OK) {
            return rc;
        }
        if ((ir & (COGS_W5500_SN_IR_SEND_OK | COGS_W5500_SN_IR_TIMEOUT)) != 0) {
            rc = wr8(w, bsb, COGS_W5500_SN_IR,
                     COGS_W5500_SN_IR_SEND_OK | COGS_W5500_SN_IR_TIMEOUT);
            if (rc != COGS_W5500_OK) {
                return rc;
            }
            *completed = true;
            return (ir & COGS_W5500_SN_IR_SEND_OK) ? COGS_W5500_OK
                                                   : COGS_W5500_ERR_TIMEOUT;
        }
        if (w->ops->delay_us != NULL) {
            w->ops->delay_us(w->ops->ctx, COGS_W5500_SEND_DELAY_US);
        }
    }
    return COGS_W5500_ERR_TIMEOUT;
}

int cogs_w5500_send(cogs_w5500_t *w, int s, const uint8_t *buf,
                    uint16_t len)
{
    uint16_t fsr, wr_ptr;
    int rc, st;
    if (buf == NULL || len == 0) {
        return COGS_W5500_ERR_PARAM;
    }
    if ((st = cogs_w5500_status(w, s)) < 0) {
        return st;
    }
    if (!can_xfer(w->sock[s].mode, st)) {
        return COGS_W5500_ERR_STATE;
    }
    uint8_t bsb = COGS_W5500_BSB_SREG((unsigned)s);
    bool completed = false;
    if (w->sock[s].send_inflight) {
        /* Resolve a prior timed-out SEND before touching TX or issuing
         * another CR_SEND; fail closed if it is still in flight. */
        rc = wait_send_ir(w, bsb, &completed);
        if (completed) {
            w->sock[s].send_inflight = false;
        }
        if (rc != COGS_W5500_OK) {
            return rc;
        }
    }
    if ((rc = rd16_stable(w, bsb, COGS_W5500_SN_TX_FSR, &fsr))) {
        return rc;
    }
    if (fsr > COGS_W5500_BUF_BYTES) {
        return COGS_W5500_ERR_CHIP; /* malformed free-size reading */
    }
    if (fsr == 0) {
        return 0; /* backpressure */
    }
    if (len > fsr) {
        len = fsr; /* partial send */
    }
    if ((rc = wr8(w, bsb, COGS_W5500_SN_IR,
                  COGS_W5500_SN_IR_SEND_OK | COGS_W5500_SN_IR_TIMEOUT)) ||
        (rc = rd16(w, bsb, COGS_W5500_SN_TX_WR, &wr_ptr)) ||
        (rc = buf_xfer(w, COGS_W5500_BSB_STX((unsigned)s), wr_ptr, true,
                       buf, NULL, len)) ||
        (rc = wr16(w, bsb, COGS_W5500_SN_TX_WR, (uint16_t)(wr_ptr + len)))) {
        return rc;
    }
    /* Mark in flight before issuing CR_SEND so a command timeout or a
     * poll-budget timeout cannot overlap a second SEND on chip. */
    w->sock[s].send_inflight = true;
    rc = sock_cmd(w, s, COGS_W5500_CR_SEND);
    if (rc == COGS_W5500_OK) {
        rc = wait_send_ir(w, bsb, &completed);
        if (completed) {
            w->sock[s].send_inflight = false;
        }
    }
    if (rc != COGS_W5500_OK) {
        return rc;
    }
    return (int)len;
}

int cogs_w5500_recv(cogs_w5500_t *w, int s, uint8_t *buf, uint16_t len)
{
    uint16_t rsr, rd_ptr;
    int rc, st;
    if (buf == NULL || len == 0) {
        return COGS_W5500_ERR_PARAM;
    }
    if ((st = cogs_w5500_status(w, s)) < 0) {
        return st;
    }
    if (!can_xfer(w->sock[s].mode, st)) {
        return COGS_W5500_ERR_STATE;
    }
    uint8_t bsb = COGS_W5500_BSB_SREG((unsigned)s);
    if ((rc = rd16_stable(w, bsb, COGS_W5500_SN_RX_RSR, &rsr))) {
        return rc;
    }
    if (rsr > COGS_W5500_BUF_BYTES) {
        return COGS_W5500_ERR_CHIP;
    }
    if (rsr == 0) {
        return 0;
    }
    if (len > rsr) {
        len = rsr; /* partial recv */
    }
    if ((rc = rd16(w, bsb, COGS_W5500_SN_RX_RD, &rd_ptr)) ||
        (rc = buf_xfer(w, COGS_W5500_BSB_SRX((unsigned)s), rd_ptr, false,
                       NULL, buf, len)) ||
        (rc = wr16(w, bsb, COGS_W5500_SN_RX_RD, (uint16_t)(rd_ptr + len))) ||
        (rc = sock_cmd(w, s, COGS_W5500_CR_RECV))) {
        return rc;
    }
    return (int)len;
}

int cogs_w5500_close(cogs_w5500_t *w, int s)
{
    int rc = check_sock(w, s);
    if (rc == COGS_W5500_ERR_STALE) {
        w->sock[s].in_use = false; /* chip transport unusable: free local */
        return COGS_W5500_OK;
    }
    if (rc != COGS_W5500_OK) {
        return rc;
    }
    /* Free the slot first so a failed CLOSE still cannot leak it; the
     * caller recovers a wedged chip with cogs_w5500_reset_recover. */
    w->sock[s].in_use = false;
    return sock_cmd(w, s, COGS_W5500_CR_CLOSE);
}

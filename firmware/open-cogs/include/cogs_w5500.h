/*
 * cogs_w5500.h - clean-room portable W5500 SPI/socket layer for Open
 * CoGS Phase 1B (gh#60). Written from the public WIZnet W5500 datasheet
 * register map only; no vendor ioLibrary or stock firmware code.
 *
 * Pins (Phase 0 audit section 3.2, include/cogs_pinmap.h): SPI0
 * CS=GPIO0, INT=GPIO1, MOSI=GPIO19, MISO=GPIO20, SCK=GPIO22. /RST is an
 * RC power-on reset on the carrier (no GPIO), so recovery uses the MR
 * software reset unless the platform supplies a hw_reset hook.
 *
 * The SPI transport is abstracted behind cogs_w5500_spi_ops so all
 * register, socket and ring-pointer logic is host-testable and
 * cross-compiles for RP2350 without Pico SDK headers. Runs on the
 * Core-1 service runtime only; never on the bus core.
 */
#ifndef COGS_W5500_H
#define COGS_W5500_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cogs_pinmap.h"

/* SPI frame transport. One call = one CS-asserted VDM frame: the
 * 3-byte header (offset hi, offset lo, control) followed by len data
 * bytes, written from tx (write frames) or read into rx (read frames).
 * Return 0 on success, negative on transport fault. */
typedef struct {
    void *ctx;
    int (*frame)(void *ctx, const uint8_t hdr[3], const uint8_t *tx,
                 uint8_t *rx, uint16_t len);
    void (*hw_reset)(void *ctx); /* optional; NULL = MR soft reset only */
    void (*delay_us)(void *ctx, uint32_t us); /* optional; NULL = poll */
} cogs_w5500_spi_ops;

/* Control byte: BSB[7:3] | RWB[2] | OM[1:0]=00 (VDM). */
#define COGS_W5500_BSB_COMMON 0x00u
#define COGS_W5500_BSB_SREG(n) ((uint8_t)(((n) << 2) | 1u))
#define COGS_W5500_BSB_STX(n) ((uint8_t)(((n) << 2) | 2u))
#define COGS_W5500_BSB_SRX(n) ((uint8_t)(((n) << 2) | 3u))
#define COGS_W5500_CTRL(bsb, wr) \
    ((uint8_t)(((bsb) << 3) | ((wr) ? 0x04u : 0x00u)))

/* Common registers. */
#define COGS_W5500_MR 0x0000u
#define COGS_W5500_MR_RST 0x80u
#define COGS_W5500_GAR 0x0001u
#define COGS_W5500_SUBR 0x0005u
#define COGS_W5500_SHAR 0x0009u
#define COGS_W5500_SIPR 0x000Fu
#define COGS_W5500_PHYCFGR 0x002Eu
#define COGS_W5500_PHY_LNK 0x01u
#define COGS_W5500_VERSIONR 0x0039u
#define COGS_W5500_VERSION 0x04u

/* Socket registers. */
#define COGS_W5500_SN_MR 0x0000u
#define COGS_W5500_SN_CR 0x0001u
#define COGS_W5500_SN_IR 0x0002u
#define COGS_W5500_SN_SR 0x0003u
#define COGS_W5500_SN_PORT 0x0004u
#define COGS_W5500_SN_DIPR 0x000Cu
#define COGS_W5500_SN_DPORT 0x0010u
#define COGS_W5500_SN_RXBUF_SIZE 0x001Eu
#define COGS_W5500_SN_TXBUF_SIZE 0x001Fu
#define COGS_W5500_SN_TX_FSR 0x0020u
#define COGS_W5500_SN_TX_RD 0x0022u
#define COGS_W5500_SN_TX_WR 0x0024u
#define COGS_W5500_SN_RX_RSR 0x0026u
#define COGS_W5500_SN_RX_RD 0x0028u

#define COGS_W5500_MODE_TCP 0x01u
#define COGS_W5500_MODE_UDP 0x02u
/* UDP socket open/status is supported, but UDP send/recv is deferred to
 * Phase 2: cogs_w5500_send()/recv() reject UDP with COGS_W5500_ERR_STATE
 * until sendto/recvfrom program Sn_DIPR/Sn_DPORT and handle the W5500
 * 8-byte UDP RX header ([src_ip:4][src_port:2][len:2]). */

#define COGS_W5500_CR_OPEN 0x01u
#define COGS_W5500_CR_LISTEN 0x02u
#define COGS_W5500_CR_CONNECT 0x04u
#define COGS_W5500_CR_DISCON 0x08u
#define COGS_W5500_CR_CLOSE 0x10u
#define COGS_W5500_CR_SEND 0x20u
#define COGS_W5500_CR_RECV 0x40u

#define COGS_W5500_SR_CLOSED 0x00u
#define COGS_W5500_SR_INIT 0x13u
#define COGS_W5500_SR_LISTEN 0x14u
#define COGS_W5500_SR_ESTABLISHED 0x17u
#define COGS_W5500_SR_CLOSE_WAIT 0x1Cu
#define COGS_W5500_SR_UDP 0x22u

/* Sn_IR interrupt bits (write-1-to-clear) tracked for SEND completion. */
#define COGS_W5500_SN_IR_TIMEOUT 0x08u
#define COGS_W5500_SN_IR_SEND_OK 0x10u

/* Bounded socket table: 4 sockets x 4 KiB TX + 4 KiB RX (16 KiB each
 * direction total, the W5500 limit); hardware sockets 4-7 get 0 KiB. */
#define COGS_W5500_HW_SOCKETS 8u
#define COGS_W5500_SOCKETS 4u
#define COGS_W5500_BUF_KB 4u
#define COGS_W5500_BUF_BYTES (COGS_W5500_BUF_KB * 1024u)
_Static_assert(COGS_W5500_SOCKETS * COGS_W5500_BUF_KB <= 16u,
               "W5500 socket buffers exceed 16 KiB");
_Static_assert((COGS_W5500_BUF_BYTES & (COGS_W5500_BUF_BYTES - 1u)) == 0,
               "socket buffer size must be a power of two");

/* Bounds on every busy-wait (no unbounded spins). */
#define COGS_W5500_CMD_SPINS 64u
#define COGS_W5500_RESET_SPINS 64u
#ifndef COGS_W5500_SEND_SPINS
#define COGS_W5500_SEND_SPINS 1000u /* ~1 s with delay hook below */
#endif
#define COGS_W5500_STABLE_READS 4u
/* Platform delay_us hook values; host mock needs no real sleep. The
 * SEND budget is overridable before include for BSP/silicon bring-up;
 * defaults allow ms-scale peer-ACK RTT or ARP resolution (~1 s). */
#define COGS_W5500_RESET_DELAY_US 1000u
#ifndef COGS_W5500_SEND_DELAY_US
#define COGS_W5500_SEND_DELAY_US 1000u
#endif

/* Results: >= 0 success/byte counts, negative errors. */
#define COGS_W5500_OK 0
#define COGS_W5500_ERR_PARAM (-1)
#define COGS_W5500_ERR_SPI (-2)
#define COGS_W5500_ERR_TIMEOUT (-3)
#define COGS_W5500_ERR_NOSOCK (-4)
#define COGS_W5500_ERR_STATE (-5)
#define COGS_W5500_ERR_CHIP (-6)
#define COGS_W5500_ERR_LINK (-7)
#define COGS_W5500_ERR_STALE (-8) /* transport/ready state invalid; recover */

typedef struct {
    uint8_t mac[6];
    uint8_t ip[4];
    uint8_t subnet[4];
    uint8_t gateway[4];
} cogs_w5500_netcfg;

typedef struct {
    bool in_use;
    uint8_t mode;
    bool send_inflight; /* CR_SEND issued; blocks overlapping SEND */
} cogs_w5500_sock;

typedef struct {
    const cogs_w5500_spi_ops *ops;
    cogs_w5500_netcfg cfg;
    cogs_w5500_sock sock[COGS_W5500_SOCKETS];
    uint32_t generation; /* bumped by every init/reset recovery (diagnostic) */
    bool ready;
} cogs_w5500_t;

/* Ring pointer math (16-bit free-running pointers, power-of-two buf). */
static inline uint16_t cogs_w5500_ring_used(uint16_t wr, uint16_t rd)
{
    return (uint16_t)(wr - rd);
}
static inline uint16_t cogs_w5500_ring_phys(uint16_t ptr, uint16_t size)
{
    return (uint16_t)(ptr & (uint16_t)(size - 1u));
}

int cogs_w5500_read(cogs_w5500_t *w, uint8_t bsb, uint16_t off,
                    uint8_t *buf, uint16_t len);
int cogs_w5500_write(cogs_w5500_t *w, uint8_t bsb, uint16_t off,
                     const uint8_t *buf, uint16_t len);

int cogs_w5500_init(cogs_w5500_t *w, const cogs_w5500_spi_ops *ops,
                    const cogs_w5500_netcfg *cfg);
int cogs_w5500_reset_recover(cogs_w5500_t *w); /* drop all sockets */
int cogs_w5500_link_up(cogs_w5500_t *w); /* 1 up, 0 down, <0 error */

/* Socket handles are bare slot indices 0..COGS_W5500_SOCKETS-1. They
 * are valid until close/reset; cogs_w5500_reset_recover() clears the
 * socket table, so callers must discard old handles across recovery. */
int cogs_w5500_socket(cogs_w5500_t *w, uint8_t mode, uint16_t port);
int cogs_w5500_listen(cogs_w5500_t *w, int s);
int cogs_w5500_connect(cogs_w5500_t *w, int s, const uint8_t ip[4],
                       uint16_t port);
int cogs_w5500_status(cogs_w5500_t *w, int s); /* Sn_SR or error */
int cogs_w5500_send(cogs_w5500_t *w, int s, const uint8_t *buf,
                    uint16_t len); /* TCP only; bytes queued; 0 =
                                      backpressure; clears/polls Sn_IR
                                      SEND_OK/TIMEOUT with the configurable
                                      SEND_SPINS/SEND_DELAY_US budget;
                                      ERR_TIMEOUT on ARP/send timeout;
                                      a timed-out send stays in flight and
                                      is polled before any retry CR_SEND */
int cogs_w5500_recv(cogs_w5500_t *w, int s, uint8_t *buf,
                    uint16_t len); /* bytes read; 0 = nothing pending */
int cogs_w5500_close(cogs_w5500_t *w, int s); /* also cancel */
unsigned cogs_w5500_sockets_in_use(const cogs_w5500_t *w);

#endif /* COGS_W5500_H */

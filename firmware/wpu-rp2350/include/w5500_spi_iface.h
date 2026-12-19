/* w5500_spi_iface.h - hardware-independent W5500 SPI seam (A2-1900).
 *
 * The open CoGS target separates networking (W5500 SPI Ethernet) from WPU
 * compute (spec section 4): this module owns link/socket bring-up register
 * access and knows nothing about the bridge, the protocol state machine or
 * the module runtime.  It is compiled as its own archive (libwpu-net.a) and
 * talks to hardware only through the `w5500_spi_ops_t` vtable, so a host
 * mock can drive the exact frame shaping the silicon sees.
 *
 * W5500 SPI frame shape (datasheet): CS low, then
 *   byte 0: BSB[4:0] << 3 | RWB (bit 2; 1 = write), bits 1:0 zero
 *   byte 1: address high byte
 *   byte 2: address low byte
 *   bytes 3..: data (address auto-increments in variable-length mode)
 * The seam asserts/releases CS around every frame and releases it on all
 * error paths.
 *
 * Enable/disable contract for the service object: `w5500_net_disable()`
 * never touches the bus (the transfer count must freeze), and a failed
 * probe (absent/wrong version/spi fault) leaves the object disabled and
 * present=0 -- networking degrades, compute does not (spec section 4).
 */
#ifndef W5500_SPI_IFACE_H
#define W5500_SPI_IFACE_H

#include <stddef.h>
#include <stdint.h>

/* --- W5500 block select (BSB) values ----------------------------------- */
#define W5500_BSB_COMMON        0x00u
#define W5500_BSB_SOCKET_REG(n) ((uint8_t)(4u * (n) + 1u))
#define W5500_BSB_SOCKET_TX(n)  ((uint8_t)(4u * (n) + 2u))
#define W5500_BSB_SOCKET_RX(n)  ((uint8_t)(4u * (n) + 3u))
#define W5500_SOCKETS           8u

/* --- Common registers (block 0) ---------------------------------------- */
#define W5500_REG_MR        0x0000u
#define W5500_REG_GAR       0x0001u
#define W5500_REG_SUBR      0x0005u
#define W5500_REG_SHAR      0x0009u
#define W5500_REG_SIPR      0x000Fu
#define W5500_REG_PHYCFGR   0x002Eu
#define W5500_REG_VERSIONR  0x0039u
#define W5500_VERSION       0x04u   /* VERSIONR silicon value */

/* --- Socket registers (offset in a socket register block) -------------- */
#define W5500_SREG_MR       0x0000u
#define W5500_SREG_CR       0x0001u
#define W5500_SREG_SR       0x0003u
#define W5500_SREG_PORT     0x0004u
#define W5500_SREG_RXBUF_SIZE 0x001Eu
#define W5500_SREG_TXBUF_SIZE 0x001Fu

#define W5500_SR_CLOSED     0x00u
#define W5500_SR_OPENED     0x13u
#define W5500_CMD_OPEN      0x01u
#define W5500_CMD_CLOSE     0x10u

/* --- Status codes ------------------------------------------------------ */
#define W5500_OK         0
#define W5500_ERR_ARG   (-1)
#define W5500_ERR_SPI   (-2)
#define W5500_ERR_ABSENT (-3)
#define W5500_ERR_VERSION (-4)

/* SPI seam: `transfer` clocks exactly `len` bytes from `tx` (NULL = zeros)
 * and captures `len` bytes into `rx` (NULL = discard), returning 0 on
 * success.  `cs_assert`/`cs_release` bracket every frame. */
typedef struct {
    int (*transfer)(void *ctx, const uint8_t *tx, uint8_t *rx, uint16_t len);
    void (*cs_assert)(void *ctx);
    void (*cs_release)(void *ctx);
} w5500_spi_ops_t;

typedef struct {
    const w5500_spi_ops_t *ops;
    void *ctx;
} w5500_spi_iface_t;

void w5500_spi_bind(w5500_spi_iface_t *iface, const w5500_spi_ops_t *ops,
                    void *ctx);

/* Register access.  `bsb` is a W5500_BSB_* value, `addr` the 16-bit register
 * offset; addresses auto-increment across `len` bytes. */
int w5500_read(w5500_spi_iface_t *iface, uint8_t bsb, uint16_t addr,
               uint8_t *dst, uint16_t len);
int w5500_write(w5500_spi_iface_t *iface, uint8_t bsb, uint16_t addr,
                const uint8_t *src, uint16_t len);
int w5500_read8(w5500_spi_iface_t *iface, uint8_t bsb, uint16_t addr,
                uint8_t *out);
int w5500_write8(w5500_spi_iface_t *iface, uint8_t bsb, uint16_t addr,
                 uint8_t value);
uint16_t w5500_read16(w5500_spi_iface_t *iface, uint8_t bsb, uint16_t addr,
                      int *err);
int w5500_write16(w5500_spi_iface_t *iface, uint8_t bsb, uint16_t addr,
                  uint16_t value);

/* Register/socket probe stub.  `w5500_probe` reads VERSIONR and returns
 * W5500_OK only for the expected silicon value; an all-0x00/0xFF bus is
 * W5500_ERR_VERSION (no device), a transfer fault W5500_ERR_SPI.
 * `w5500_socket_probe` reads Sn_SR for a socket (0..7). */
int w5500_probe(w5500_spi_iface_t *iface);
int w5500_socket_probe(w5500_spi_iface_t *iface, uint8_t socket,
                       uint8_t *status_out);

/* Force-close stub: write Sn_CR = CLOSE (no wait loop; the caller polls
 * Sn_SR).  Socket open stays bench bring-up work until the continuity
 * record exists. */
int w5500_socket_close(w5500_spi_iface_t *iface, uint8_t socket);

/* --- Networking service object (enable/disable independence) ----------- */
typedef struct {
    w5500_spi_iface_t spi;
    uint8_t enabled;
    uint8_t present;
    uint8_t version;
    int last_error; /* W5500_* from the last enable attempt */
} w5500_net_t;

void w5500_net_init(w5500_net_t *net);

/* Bind the seam and probe VERSIONR.  Returns W5500_OK when the device is
 * present; on any failure the object stays disabled (present=0) and carries
 * `last_error`.  Networking never blocks compute either way. */
int w5500_net_enable(w5500_net_t *net, const w5500_spi_ops_t *ops, void *ctx);

/* Disable networking.  Never touches the SPI bus. */
void w5500_net_disable(w5500_net_t *net);

/* 1 when enabled and the probe succeeded. */
int w5500_net_ready(const w5500_net_t *net);

/* Socket probe through an enabled object (W5500_ERR_ABSENT when disabled). */
int w5500_net_socket_probe(w5500_net_t *net, uint8_t socket,
                           uint8_t *status_out);

#endif /* W5500_SPI_IFACE_H */

/* w5500_spi.c - hardware-independent W5500 SPI seam (A2-1900).
 *
 * Frame shaping, register access and the register/socket probe stub; no
 * dependency on wpu_bsp.h, the bridge or the module runtime.  See
 * w5500_spi_iface.h for the wire shape and the enable/disable contract.
 */
#include "w5500_spi_iface.h"

void w5500_spi_bind(w5500_spi_iface_t *iface, const w5500_spi_ops_t *ops,
                    void *ctx)
{
    if (iface == NULL)
        return;
    iface->ops = ops;
    iface->ctx = ctx;
}

static int seam_ready(const w5500_spi_iface_t *iface)
{
    return iface != NULL && iface->ops != NULL &&
           iface->ops->transfer != NULL && iface->ops->cs_assert != NULL &&
           iface->ops->cs_release != NULL;
}

static int frame(w5500_spi_iface_t *iface, uint8_t bsb, int write,
                 uint16_t addr, uint8_t *buf, uint16_t len)
{
    uint8_t hdr[3];
    uint16_t off = 0u;
    int rc;

    if (!seam_ready(iface) || (len != 0u && buf == NULL))
        return W5500_ERR_ARG;

    hdr[0] = (uint8_t)((uint8_t)(bsb << 3) | (write ? 0x04u : 0x00u));
    hdr[1] = (uint8_t)(addr >> 8);
    hdr[2] = (uint8_t)(addr & 0xFFu);

    iface->ops->cs_assert(iface->ctx);
    rc = iface->ops->transfer(iface->ctx, hdr, NULL, 3u);
    while (rc == 0 && off < len) {
        uint16_t chunk = (uint16_t)(len - off);

        if (write)
            rc = iface->ops->transfer(iface->ctx, buf + off, NULL, chunk);
        else
            rc = iface->ops->transfer(iface->ctx, NULL, buf + off, chunk);
        off = (uint16_t)(off + chunk);
    }
    iface->ops->cs_release(iface->ctx); /* released on every path */
    return (rc == 0) ? W5500_OK : W5500_ERR_SPI;
}

int w5500_read(w5500_spi_iface_t *iface, uint8_t bsb, uint16_t addr,
               uint8_t *dst, uint16_t len)
{
    return frame(iface, bsb, 0, addr, dst, len);
}

int w5500_write(w5500_spi_iface_t *iface, uint8_t bsb, uint16_t addr,
                const uint8_t *src, uint16_t len)
{
    return frame(iface, bsb, 1, addr, (uint8_t *)(uintptr_t)src, len);
}

int w5500_read8(w5500_spi_iface_t *iface, uint8_t bsb, uint16_t addr,
                uint8_t *out)
{
    return w5500_read(iface, bsb, addr, out, 1u);
}

int w5500_write8(w5500_spi_iface_t *iface, uint8_t bsb, uint16_t addr,
                 uint8_t value)
{
    return w5500_write(iface, bsb, addr, &value, 1u);
}

uint16_t w5500_read16(w5500_spi_iface_t *iface, uint8_t bsb, uint16_t addr,
                      int *err)
{
    uint8_t b[2] = {0u, 0u};
    int rc = w5500_read(iface, bsb, addr, b, 2u);

    if (err != NULL)
        *err = rc;
    if (rc != 0)
        return 0u;
    return (uint16_t)(((uint16_t)b[0] << 8) | b[1]);
}

int w5500_write16(w5500_spi_iface_t *iface, uint8_t bsb, uint16_t addr,
                  uint16_t value)
{
    uint8_t b[2];

    b[0] = (uint8_t)(value >> 8);
    b[1] = (uint8_t)(value & 0xFFu);
    return w5500_write(iface, bsb, addr, b, 2u);
}

int w5500_probe(w5500_spi_iface_t *iface)
{
    uint8_t v = 0u;
    int rc = w5500_read8(iface, W5500_BSB_COMMON, W5500_REG_VERSIONR, &v);

    if (rc != 0)
        return rc;
    return (v == W5500_VERSION) ? W5500_OK : W5500_ERR_VERSION;
}

int w5500_socket_probe(w5500_spi_iface_t *iface, uint8_t socket,
                       uint8_t *status_out)
{
    if (socket >= W5500_SOCKETS || status_out == NULL)
        return W5500_ERR_ARG;
    return w5500_read8(iface, W5500_BSB_SOCKET_REG(socket), W5500_SREG_SR,
                       status_out);
}

int w5500_socket_close(w5500_spi_iface_t *iface, uint8_t socket)
{
    if (socket >= W5500_SOCKETS)
        return W5500_ERR_ARG;
    return w5500_write8(iface, W5500_BSB_SOCKET_REG(socket), W5500_SREG_CR,
                        W5500_CMD_CLOSE);
}

void w5500_net_init(w5500_net_t *net)
{
    if (net == NULL)
        return;
    net->spi.ops = NULL;
    net->spi.ctx = NULL;
    net->enabled = 0u;
    net->present = 0u;
    net->version = 0u;
    net->last_error = W5500_ERR_ABSENT;
}

int w5500_net_enable(w5500_net_t *net, const w5500_spi_ops_t *ops, void *ctx)
{
    uint8_t v = 0u;
    int rc;

    if (net == NULL)
        return W5500_ERR_ARG;

    w5500_net_init(net);
    w5500_spi_bind(&net->spi, ops, ctx);

    rc = w5500_read8(&net->spi, W5500_BSB_COMMON, W5500_REG_VERSIONR, &v);
    if (rc == 0 && v != W5500_VERSION)
        rc = W5500_ERR_VERSION;

    net->last_error = rc;
    net->version = v;
    if (rc == 0) {
        net->enabled = 1u;
        net->present = 1u;
    } else {
        net->enabled = 0u;
        net->present = 0u;
    }
    return rc;
}

void w5500_net_disable(w5500_net_t *net)
{
    if (net == NULL)
        return;
    /* Deliberately no SPI traffic: a disabled module must not disturb the
     * bus another owner may share. */
    net->enabled = 0u;
    net->present = 0u;
    net->version = 0u;
}

int w5500_net_ready(const w5500_net_t *net)
{
    return net != NULL && net->enabled != 0u && net->present != 0u;
}

int w5500_net_socket_probe(w5500_net_t *net, uint8_t socket,
                           uint8_t *status_out)
{
    if (!w5500_net_ready(net))
        return W5500_ERR_ABSENT;
    return w5500_socket_probe(&net->spi, socket, status_out);
}

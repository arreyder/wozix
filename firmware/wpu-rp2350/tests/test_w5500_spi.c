/* test_w5500_spi.c - A2-1900 W5500 SPI seam unit tests.
 *
 * Drives the hardware-independent seam against the register-model mock:
 * exact MOSI frame encoding, CS discipline (released on every path), burst
 * auto-increment reads, 16-bit helpers, the VERSIONR probe (present /
 * all-00 / all-FF / SPI fault), socket status and command stubs, and the
 * enable/disable contract (disable touches no bus line; a failed probe
 * leaves the object disabled).  No bridge/runtime dependency.
 */
#include "w5500_spi_iface.h"
#include "w5500_spi_mock.h"

#include <stdio.h>
#include <string.h>

static int checks = 0, failures = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        checks++;                                                            \
        if (!(cond)) {                                                       \
            failures++;                                                      \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
        }                                                                    \
    } while (0)

static w5500_mock_t mock;
static w5500_spi_ops_t ops;
static w5500_spi_iface_t iface;

static void reset(void)
{
    w5500_mock_init(&mock);
    w5500_mock_bind(&ops, &mock);
    w5500_spi_bind(&iface, &ops, &mock);
}

static void test_frame_encoding(void)
{
    uint8_t v = 0u;

    reset();
    /* VERSIONR read: BSB=0, RWB=0, addr 0x0039 -> 00 00 39. */
    CHECK(w5500_read8(&iface, W5500_BSB_COMMON, W5500_REG_VERSIONR, &v) == 0);
    CHECK(v == W5500_VERSION);
    CHECK(mock.tx_log_len == 4 && mock.tx_log[0] == 0x00u &&
          mock.tx_log[1] == 0x00u && mock.tx_log[2] == 0x39u);
    CHECK(mock.cs_asserts == 1 && mock.cs_releases == 1 &&
          mock.cs_errors == 0 && !mock.cs_asserted);

    /* Socket 0 register write: BSB=(4*0+1)=1, RWB=1 -> (1<<3)|4 = 0x0C. */
    reset();
    CHECK(w5500_write8(&iface, W5500_BSB_SOCKET_REG(0), W5500_SREG_MR, 0x01u)
          == 0);
    CHECK(mock.tx_log_len == 4 && mock.tx_log[0] == 0x0Cu &&
          mock.tx_log[1] == 0x00u && mock.tx_log[2] == 0x00u &&
          mock.tx_log[3] == 0x01u);
    CHECK(mock.sreg[0][W5500_SREG_MR] == 0x01u);

    /* Socket 3 register read: BSB=(4*3+1)=13 -> op 13<<3 = 0x68. */
    reset();
    mock.sreg[3][W5500_SREG_SR] = W5500_SR_OPENED;
    CHECK(w5500_read8(&iface, W5500_BSB_SOCKET_REG(3), W5500_SREG_SR, &v) == 0);
    CHECK(v == W5500_SR_OPENED);
    CHECK(mock.tx_log[0] == 0x68u);

    /* TX/RX buffer blocks decode but are unmodeled storage: a read returns
     * the mock's idle MISO (0xFF), no crash, still one CS frame. */
    reset();
    CHECK(w5500_read8(&iface, W5500_BSB_SOCKET_TX(0), 0x0000u, &v) == 0);
    CHECK(v == 0xFFu);
}

static void test_burst_and_helpers(void)
{
    uint8_t buf[4] = {0u};
    int err = 123;

    reset();
    mock.common[W5500_REG_GAR] = 0x0Au;
    mock.common[W5500_REG_GAR + 1u] = 0x00u;
    mock.common[W5500_REG_GAR + 2u] = 0x00u;
    mock.common[W5500_REG_GAR + 3u] = 0x02u;
    CHECK(w5500_read(&iface, W5500_BSB_COMMON, W5500_REG_GAR, buf, 4u) == 0);
    CHECK(buf[0] == 0x0Au && buf[1] == 0x00u && buf[2] == 0x00u &&
          buf[3] == 0x02u);

    /* 16-bit helpers are big-endian on the wire (W5500 order). */
    reset();
    CHECK(w5500_write16(&iface, W5500_BSB_COMMON, W5500_REG_SIPR, 0x0A0Bu)
          == 0);
    CHECK(mock.tx_log[3] == 0x0Au && mock.tx_log[4] == 0x0Bu);
    mock.common[W5500_REG_SIPR] = 0x0Cu;
    mock.common[W5500_REG_SIPR + 1u] = 0x0Du;
    CHECK(w5500_read16(&iface, W5500_BSB_COMMON, W5500_REG_SIPR, &err)
          == 0x0C0Du);
    CHECK(err == 0);

    /* arg validation */
    CHECK(w5500_read8(&iface, W5500_BSB_COMMON, 0u, NULL) == W5500_ERR_ARG);
    CHECK(w5500_read8(NULL, W5500_BSB_COMMON, 0u, buf) == W5500_ERR_ARG);
    {
        w5500_spi_iface_t unbound;

        w5500_spi_bind(&unbound, NULL, NULL);
        CHECK(w5500_read8(&unbound, W5500_BSB_COMMON, 0u, buf) ==
              W5500_ERR_ARG);
    }
}

static void test_probe_and_faults(void)
{
    reset();
    CHECK(w5500_probe(&iface) == W5500_OK);

    /* absent device: all-zero and all-FF MISO both mean no W5500 */
    reset();
    mock.force_miso = 0x00;
    CHECK(w5500_probe(&iface) == W5500_ERR_VERSION);
    reset();
    mock.force_miso = 0xFF;
    CHECK(w5500_probe(&iface) == W5500_ERR_VERSION);

    /* SPI fault on the header: error propagates, CS still released */
    reset();
    mock.fail_at = 0;
    CHECK(w5500_probe(&iface) == W5500_ERR_SPI);
    CHECK(mock.cs_releases == 1 && !mock.cs_asserted);

    /* SPI fault mid-burst: error propagates, CS still released */
    reset();
    mock.fail_at = 1;
    {
        uint8_t buf[4];

        CHECK(w5500_read(&iface, W5500_BSB_COMMON, 0u, buf, 4u) ==
              W5500_ERR_SPI);
        CHECK(mock.cs_releases == 1 && !mock.cs_asserted);
    }
}

static void test_socket_stubs(void)
{
    uint8_t sr = 0u;

    reset();
    mock.sreg[2][W5500_SREG_SR] = W5500_SR_CLOSED;
    CHECK(w5500_socket_probe(&iface, 2u, &sr) == 0 && sr == W5500_SR_CLOSED);
    mock.sreg[2][W5500_SREG_SR] = W5500_SR_OPENED;
    CHECK(w5500_socket_probe(&iface, 2u, &sr) == 0 && sr == W5500_SR_OPENED);
    CHECK(w5500_socket_probe(&iface, W5500_SOCKETS, &sr) == W5500_ERR_ARG);
    CHECK(w5500_socket_probe(&iface, 0u, NULL) == W5500_ERR_ARG);

    CHECK(w5500_socket_close(&iface, 5u) == 0);
    CHECK(mock.sreg[5][W5500_SREG_CR] == W5500_CMD_CLOSE);
    CHECK(w5500_socket_close(&iface, 8u) == W5500_ERR_ARG);
}

static void test_net_enable_disable(void)
{
    w5500_net_t net;
    int frozen;

    reset();
    w5500_net_init(&net);
    CHECK(!w5500_net_ready(&net));

    CHECK(w5500_net_enable(&net, &ops, &mock) == W5500_OK);
    CHECK(w5500_net_ready(&net));
    CHECK(net.version == W5500_VERSION && net.present && net.enabled);
    CHECK(mock.transfers == 2);

    /* socket probe through the service */
    mock.sreg[1][W5500_SREG_SR] = W5500_SR_OPENED;
    {
        uint8_t sr = 0u;

        CHECK(w5500_net_socket_probe(&net, 1u, &sr) == 0 &&
              sr == W5500_SR_OPENED);
    }

    /* disable never touches the bus */
    frozen = mock.transfers;
    w5500_net_disable(&net);
    CHECK(!w5500_net_ready(&net));
    CHECK(mock.transfers == frozen);
    CHECK(w5500_net_socket_probe(&net, 1u, &mock.sreg[1][0]) ==
          W5500_ERR_ABSENT);

    /* re-enable after disable works */
    CHECK(w5500_net_enable(&net, &ops, &mock) == W5500_OK);
    CHECK(w5500_net_ready(&net));
    CHECK(mock.transfers > frozen);

    /* absent device: enable fails closed, no bus disturbance afterwards */
    reset();
    mock.force_miso = 0x00;
    w5500_net_init(&net);
    CHECK(w5500_net_enable(&net, &ops, &mock) == W5500_ERR_VERSION);
    CHECK(!w5500_net_ready(&net));
    CHECK(net.last_error == W5500_ERR_VERSION && net.present == 0u);
    frozen = mock.transfers;
    w5500_net_disable(&net);
    CHECK(mock.transfers == frozen);
}

int main(void)
{
    test_frame_encoding();
    test_burst_and_helpers();
    test_probe_and_faults();
    test_socket_stubs();
    test_net_enable_disable();
    printf("test_w5500_spi: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}

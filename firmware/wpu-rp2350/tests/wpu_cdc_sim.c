/* wpu_cdc_sim.c — A2-1875: host stand-in for the Pico 2 WH USB CDC
 * firmware.  Framed WSP bytes arrive on stdin, the real wpu_usb_cdc +
 * wpu_rp2350_bridge process them (module load/exec/unload included), and
 * the responses go back on stdout.
 *
 * scripts/wpu-cdc-bench.py runs this on a Linux PTY (--loopback-pty); the
 * same client can talk to a real /dev/ttyACM* once the Pico 2 WH runs
 * pico/main_cdc.c, so the wire behavior is identical by construction.
 *
 * Host-only (blocking fd 0/1); no dynamic allocation; exits 0 on EOF/EIO.
 */
#define _DEFAULT_SOURCE 1 /* usleep under -std=c11 */

#include "wpu_rp2350_bridge.h"
#include "wpu_usb_cdc.h"

#include <errno.h>
#include <unistd.h>

static wpu_usb_cdc_t g_usb;
static wpu_bridge_t g_bridge;
static uint8_t g_arena[WPU_MEM_MAX];

static int write_all(int fd, const uint8_t *p, size_t n)
{
    while (n > 0u) {
        ssize_t w = write(fd, p, n);

        if (w <= 0) {
            if (w < 0 && errno == EINTR)
                continue;
            return -1;
        }
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

static int drain(void)
{
    uint8_t out[256];

    for (;;) {
        uint16_t got = wpu_usb_cdc_poll(&g_usb, out, sizeof(out));

        if (got == 0u)
            return 0;
        if (write_all(1, out, got) != 0)
            return -1;
    }
}

int main(void)
{
    if (wpu_usb_cdc_init(&g_usb, wpu_board_a2pico2()) != 0)
        return 1;
    wpu_bridge_init(&g_bridge, g_arena, sizeof(g_arena), 0u);
    if (wpu_bridge_attach(&g_bridge, wpu_usb_cdc_proto(&g_usb)) != 0)
        return 1;

    for (;;) {
        uint8_t in[256];
        ssize_t n = read(0, in, sizeof(in));

        if (n < 0) {
            if (errno == EINTR)
                continue;
            if (errno == EIO) /* PTY master closed */
                return 0;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                usleep(1000);
                continue;
            }
            return 1;
        }
        if (n == 0) { /* stdin EOF: flush and leave */
            (void)drain();
            return 0;
        }
        {
            uint16_t off = 0u;

            while (off < (uint16_t)n) {
                uint16_t got = wpu_usb_cdc_rx(&g_usb, in + off,
                                              (uint16_t)(n - off));

                if (got == 0u) {
                    /* RX ring full: drain the device and retry */
                    if (drain() != 0)
                        return 1;
                    continue;
                }
                off = (uint16_t)(off + got);
                if (drain() != 0)
                    return 1;
            }
        }
    }
}

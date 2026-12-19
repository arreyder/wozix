/* Realistic-range GetKeyboardMapping wire benchmark on mos-sim.
 * Server model: min_keycode=8, max_keycode=255, keysyms_per_keycode=7
 * (typical Xwayland evdev). Counts request/reply wire bytes and verifies
 * every keysym a2xterm's xt_key can consume (evdev codes 9..117). */
#include <net.h>
#include <stdio.h>
#include <string.h>

#include "x11_client.h"

enum { FIRST = 8, LAST = 255, WIDTH = 7, GATEWAY_CAP = 128 };
static uint16_t map[256][2];
static unsigned width, read_cap, queries, req_bytes, reply_bytes, offset;
static unsigned first, count;
static unsigned char response[32 + 16 * 32 * 4];

static uint32_t symbol(unsigned key, unsigned column)
{
    if (column == 0) {
        switch (key) {
        case 9: return 0xff1b;   /* Escape */
        case 22: return 0xff08;  /* BackSpace */
        case 23: return 0xff09;  /* Tab */
        case 36: return 0xff0d;  /* Return */
        case 111: return 0xff52; /* Up */
        case 112: return 0xff55; /* Prior (Page_Up) */
        case 113: return 0xff51; /* Left */
        case 114: return 0xff53; /* Right */
        case 116: return 0xff54; /* Down */
        case 117: return 0xff56; /* Next (Page_Down) */
        default: return 32 + (key % 95);
        }
    }
    return 32 + ((key + 32) % 95);
}

int net_write(const void *buf, unsigned n)
{
    const unsigned char *q = buf;
    unsigned i;

    if (n != 8 || q[0] != 101 || q[2] != 2 || q[5] == 0 || q[5] > 16)
        return -1;
    if (count && offset != 32 + count * width * 4)
        return -1;
    first = q[4];
    count = q[5];
    offset = 0;
    queries++;
    req_bytes += n;
    reply_bytes += 32 + count * width * 4;
    memset(response, 0, 32);
    response[0] = 1;
    response[1] = (unsigned char)width;
    x11_put32(response + 4, count * width);
    for (i = 0; i < count * width; i++)
        x11_put32(response + 32 + i * 4, symbol(first + i / width, i % width));
    return (int)n;
}

void net_prefer_ksock(int enabled) { (void)enabled; }
unsigned net_get_conn(void) { return 1; }

int net_read(void *buf, unsigned n)
{
    unsigned left = 32 + count * width * 4 - offset;
    if (!count || !left)
        return -1;
    if (n > left)
        n = left;
    if (n > read_cap)
        n = read_cap;
    memcpy(buf, response + offset, n);
    offset += n;
    return (int)n;
}

int net_status(struct net_status *status) { (void)status; return -1; }
int net_poll(void) { return -1; }

int main(void)
{
    struct x11_conn conn = {0};
    unsigned key, column;

    width = WIDTH;
    read_cap = GATEWAY_CAP;
    conn.connected = 1;
    conn.setup.min_keycode = FIRST;
    conn.setup.max_keycode = LAST;
    if (x11_keyboard_map(&conn, map) != 0)
        return 1;
    /* Every keysym xt_key consumes lives at an evdev keycode <= 117;
     * those must survive any range narrowing exactly. */
    for (key = FIRST; key <= 127; key++)
        for (column = 0; column < 2; column++)
            if (map[key][column] != (uint16_t)symbol(key, column))
                return 1;
    printf("startup queries=%u req_bytes=%u reply_bytes=%u total=%u\n",
           queries, req_bytes, reply_bytes, req_bytes + reply_bytes);
#ifndef X11_BENCH_BASELINE
    if (queries != 8 || req_bytes + reply_bytes >= 4000)
        return 1;
#endif
    return 0;
}

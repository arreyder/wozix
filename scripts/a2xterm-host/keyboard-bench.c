/* Run x11_keyboard_map on mos-sim using a gateway that caps and fragments reads. */
#include <net.h>
#include <stdio.h>
#include <string.h>

#include "x11_client.h"

enum { FIRST = 8, LAST = 63, GATEWAY_CAP = 128 };
static uint16_t map[256][2];
static unsigned width, read_cap, reads, first, count, offset;
static unsigned char response[32 + 16 * 32 * 4];

static uint32_t symbol(unsigned key, unsigned column)
{
    if (column == 1 && key % 5 == 0)
        return 0x10061UL; /* a keysym outside the supported 16-bit range */
    return 32 + key * 2 + column;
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
    reads++;
    return (int)n;
}

int net_status(struct net_status *status)
{
    (void)status;
    return -1;
}

int net_poll(void)
{
    return -1;
}

static int check(unsigned columns, unsigned cap, unsigned expected_reads)
{
    struct x11_conn conn = {0};
    unsigned key, column;

    width = columns;
    read_cap = cap;
    reads = count = 0;
    conn.connected = 1;
    conn.setup.min_keycode = FIRST;
    conn.setup.max_keycode = LAST;
    if (x11_keyboard_map(&conn, map) != 0 || offset != 32 + count * width * 4)
        return 1;
    for (key = 0; key < 256; key++) {
        for (column = 0; column < 2; column++) {
            uint32_t expected = 0;
            if (key >= FIRST && key <= LAST && column < width)
                expected = symbol(key, column);
            if (map[key][column] != (expected <= 0xffffu ? expected : 0))
                return 1;
        }
    }
    printf("%u columns, %u-byte transport cap: %u READs\n", width, read_cap, reads);
#ifndef X11_BENCH_BASELINE
    if (reads != expected_reads)
        return 1;
#else
    (void)expected_reads;
#endif
    return 0;
}

int main(void)
{
    return check(2, GATEWAY_CAP, 8) || check(5, 47, 32) || check(32, GATEWAY_CAP, 60);
}

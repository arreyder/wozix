/* 65C02 benchmark of the production renderer and gateway exchange. The
 * deterministic peer below replaces only the ACIA and maux syscall edges. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define main terminal_main
#include "apps/maux/a2xterm.c"
#undef main
#include "sdk/maux/common/net.c"

static unsigned char request[FRAME_OVERHEAD + MAX_PAYLOAD], reply[2 * (FRAME_OVERHEAD + MAX_READ) + 2];
static unsigned request_len, reply_len, taken, credits;
static unsigned payload_in, payload_out, read_ops, write_ops, syscalls, ready_polls;
static unsigned uart_reads, uart_writes, xbytes, xhash = 0xffff;
static unsigned char escaped, inside, busy, failed;
static unsigned long ticks;

static unsigned peer_crc(unsigned value, unsigned char byte)
{
    unsigned bit;

    value ^= (unsigned)byte << 8;
    for (bit = 0; bit < 8; bit++)
        value = value & 0x8000 ? (value << 1) ^ 0x1021 : value << 1;
    return value;
}

static void peer_byte(unsigned char c)
{
    if (c == 0x7e || c == 0x7d || c == 0x11 || c == 0x13 || c == 0x16) {
        reply[reply_len++] = 0x7d;
        c ^= 0x20;
    }
    reply[reply_len++] = c;
}

static void peer_reply(void)
{
    unsigned i, len, checksum = 0xffff;
    unsigned char body[MAX_READ + 2];
    unsigned char cmd = request[4];

    if (request_len < FRAME_OVERHEAD || request[0] != 0x31 ||
        request[1] != 5 || request[5] != 1) {
        failed = 1;
        return;
    }
    for (i = 0; i < request_len; i++)
        checksum = peer_crc(checksum, request[i]);
    if (checksum) {
        failed = 1;
        return;
    }
    body[0] = 1;
    if (cmd == 'W') {
        write_ops++;
        body[1] = request_len - FRAME_OVERHEAD;
        payload_out += body[1];
        for (i = FRAME_HEADER; i < request_len - 2; i++) {
            xhash = peer_crc(xhash, request[i]);
            xbytes++;
        }
        len = 2;
    } else if (cmd == 'R' && request_len == FRAME_OVERHEAD + 1 &&
               request[FRAME_HEADER] <= MAX_READ) {
        read_ops++;
        body[1] = 0;
        len = request[FRAME_HEADER] + 2u;
        for (i = 2; i < len; i++)
            body[i] = (unsigned char)(i - 2);
        payload_in += len - 2;
    } else {
        failed = 1;
        return;
    }

    request[4] |= 0x80;
    reply_len = 0;
    reply[reply_len++] = 0x7e;
    checksum = 0xffff;
    for (i = 0; i < FRAME_HEADER; i++) {
        checksum = peer_crc(checksum, request[i]);
        peer_byte(request[i]);
    }
    for (i = 0; i < len; i++) {
        checksum = peer_crc(checksum, body[i]);
        peer_byte(body[i]);
    }
    peer_byte((unsigned char)(checksum >> 8));
    peer_byte((unsigned char)checksum);
    reply[reply_len++] = 0x7e;
}

__attribute__((noinline)) unsigned char bench_status(void)
{
    ready_polls++;
    if (busy) {
        busy--;
        return 0;
    }
    return 0x10;
}

__attribute__((noinline)) void bench_put(unsigned char c)
{
    uart_writes++;
    busy = 2;
    if (c == 0x16) {
        credits++;
        return;
    }
    if (c == 0x7e) {
        if (inside && request_len)
            peer_reply();
        request_len = 0;
        inside = 1;
        escaped = 0;
    } else if (!inside || request_len == sizeof request) {
        failed = 1;
    } else if (escaped) {
        request[request_len++] = c ^ 0x20;
        escaped = 0;
    } else if (c == 0x7d) {
        escaped = 1;
    } else {
        request[request_len++] = c;
    }
}

int bench_read(int fd, void *buf, unsigned cap)
{
    unsigned char *out = buf;
    unsigned count = 0;

    (void)fd;
    uart_reads++;
    while (count < cap && taken < reply_len && credits) {
        out[count++] = reply[taken++];
        credits--;
    }
    return (int)count;
}

unsigned char __oserror;
void (*maux_intr_hook)(void);

int open(const char *path, int flags, ...)
{
    (void)path;
    (void)flags;
    failed = 1;
    return -1;
}

int maux_fail(unsigned char code)
{
    __oserror = code;
    return -1;
}

unsigned maux_syscall_a(unsigned char call, void *parm)
{
    unsigned char op = *(unsigned char *)parm;

    syscalls++;
    if (call != SYS_NET)
        return 0x101;
    if (op == NET_FLUSH) {
        inside = 0;
        taken = reply_len = credits = 0;
    } else if (op == NET_AVAIL) {
        return taken < reply_len && credits ? 1 : 0;
    } else if (op != NET_LOCK && op != NET_UNLOCK) {
        failed = 1;
    }
    return 0;
}

unsigned char maux_syscall(unsigned char call, void *parm)
{
    syscalls++;
    if (call == SYS_TICK) {
        unsigned char *out = *(unsigned char **)parm;
        unsigned i;
        out[0] = 2;
        for (i = 0; i < 4; i++)
            out[1 + i] = (unsigned char)(ticks >> (i * 8));
    } else if (call == SYS_SLPUNTIL) {
        ticks = *(unsigned long *)parm;
    } else {
        failed = 1;
    }
    return 0;
}

/* A2-1687: a2xterm resolves -d over the chip since A2-1626; the bench has no
 * resolver, so pass the host through unchanged (the drawing stream it
 * measures does not depend on it). */
int maux_resolve_literal(const char *host, char *out, unsigned cap)
{
    unsigned n = (unsigned)strlen(host);
    if (n >= cap)
        return -1;
    memcpy(out, host, n + 1);
    return 0;
}

int maux_poll(unsigned char mask, unsigned long deadline)
{
    (void)mask;
    (void)deadline;
    syscalls++;
    failed = 1;
    return 0;
}

static int exercise_draw(void)
{
    struct x11_conn c = {0};
    unsigned i, j;

    c.connected = 1;
    cell_w = 8;
    cell_h = 16;
    font_ascent = 13;
    xt_init(&grid);
    if (draw(&c, 2, 3, 4))
        return 1;
    for (i = 0; i < 27; i++) {
        for (j = 0; j < 43; j++)
            xt_feed(&grid, (unsigned char)('A' + (i + j) % 26));
        xt_feed(&grid, '\r');
        xt_feed(&grid, '\n');
    }
    if (draw(&c, 2, 3, 4))
        return 1;
    grid.view = 2;
    if (draw(&c, 2, 3, 4))
        return 1;
    grid.view = 0;
    xt_feed(&grid, 'x');
    if (draw(&c, 2, 3, 4))
        return 1;
    /* A redraw with no intervening terminal output must emit zero
     * bytes: every row, including the cursor row, is unchanged. */
    return draw(&c, 2, 3, 4) != 0;
}

static int exercise_exchange(void)
{
    static unsigned char payload[MAX_READ], received[MAX_READ];
    unsigned i, count;

    for (i = 0; i < sizeof payload; i++)
        payload[i] = (unsigned char)(i + 17);
    for (count = 8; count <= MAX_READ; count *= 2) {
        if (net_write(payload, count) != (int)count ||
            net_read(received, count) != (int)count)
            return 1;
        for (i = 0; i < count; i++)
            if (received[i] != i)
                return 1;
    }
    return 0;
}

int main(void)
{
    int mode = getchar();

    BANK_ID = pid = 5;
    conn = synced = 1;
    acia = (volatile unsigned char *)0xc0a8;
    rxfd = 3;
    if ((mode == 'e' ? exercise_exchange() : exercise_draw()) || failed)
        return 1;
    /* The renderer must preserve the complete X11 byte stream, including
     * request order, row contents, coordinates, and the cursor overlay.
     * A2-1495: the draw oracle is A2-1488's SGR dirty-bitset renderer
     * (measured at -Oz, identical at -Oz and -fno-inline). */
#ifndef DRAW_BENCH_ANY
    if (mode == 'e' ? xbytes != 248 || xhash != 0x8552
                    : xbytes != 10476 || xhash != 0x29bb)
        return 1;
#endif
    printf("%s READ=%u WRITE=%u read_payload=%u write_payload=%u "
           "serial_read=%u serial_write=%u status=%u syscalls=%u bytes=%u crc=%04x\n",
           mode == 'e' ? "exchange" : "draw", read_ops, write_ops, payload_in, payload_out,
           uart_reads, uart_writes, ready_polls, syscalls, xbytes, xhash);
    return 0;
}

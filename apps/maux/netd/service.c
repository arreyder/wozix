#include "device.h"
#include "bench-mark.h"

#include <string.h>
#include <time.h>

#ifdef NETD_BENCH_POLL
#include <maux.h>
#endif

struct message packet;
unsigned char send_bytes[APP_MTU], recv_bytes[200];
unsigned char send_size, recv_size, send_fin;
unsigned socket_open(void);
unsigned socket_flush(void);
unsigned char socket_state(void);
unsigned char socket_pending(void);

static struct message rpc;
static struct packet_device device;
static clock_t last_tick;
static unsigned char link_dead;

/* The pipe peer offers one response to each complete raw IP packet. A
 * turn returns ownership before the service reuses its workspace. */
static int pump(unsigned length)
{
    unsigned char turns = 0;
    while (length) {
        if (length > RAW_MTU || ++turns > 4)
            return -1;
        packet.length = (unsigned char)length;
        if (device_exchange(&device, &packet) < 0)
            return -1;
        length = packet.length ? packet_input(packet.length) : 0;
    }
    return 0;
}

static int update_time(void)
{
    clock_t now = clock();
    unsigned long ticks;
    unsigned char elapsed;
    if (now == (clock_t)-1)
        return -1;
    ticks = (now - last_tick) / 6UL;
    if (!ticks)
        return 0;
    elapsed = ticks > 255 ? 255 : (unsigned char)ticks;
    last_tick += 6UL * elapsed;
    return pump(packet_tick(elapsed));
}

static unsigned char handle(unsigned char operation, unsigned char size)
{
    unsigned char count, state;
    rpc.length = 0;
    if (link_dead)
        return LINK_DOWN;
    if (update_time() < 0)
        goto failed;
    switch (operation) {
    case OPEN:
        if (size || socket_state() != TCP_CLOSED || recv_size)
            return BAD_REQUEST;
        if (pump(socket_open()) < 0)
            goto failed;
        return socket_state() == TCP_ESTABLISHED ? OK : AGAIN;
    case WRITE:
    case IPC_WRITE:
        if (!size)
            return BAD_REQUEST;
        if (operation == WRITE && socket_state() != TCP_ESTABLISHED)
            return CLOSED;
        if (send_size || recv_size || socket_pending())
            return AGAIN;
        count = size > APP_MTU ? APP_MTU : size;
        if (operation == IPC_WRITE) {
            memcpy(recv_bytes, rpc.bytes, count);
            recv_size = count;
        } else {
            memcpy(send_bytes, rpc.bytes, count);
            send_size = count;
            if (pump(socket_flush()) < 0)
                goto failed;
        }
        rpc.bytes[0] = count;
        rpc.length = 1;
        return OK;
    case READ:
        if (size != 1 || !rpc.bytes[0])
            return BAD_REQUEST;
        if (!recv_size)
            return socket_state() == TCP_ESTABLISHED ? AGAIN : CLOSED;
        count = rpc.bytes[0] < recv_size ? rpc.bytes[0] : recv_size;
        memcpy(rpc.bytes, recv_bytes, count);
        recv_size -= count;
        memmove(recv_bytes, recv_bytes + count, recv_size);
        rpc.length = count;
        return OK;
    case POLL:
        if (size)
            return BAD_REQUEST;
        if (pump(socket_flush()) < 0)
            goto failed;
        state = socket_state();
        rpc.bytes[0] = recv_size ? READABLE : 0;
        if (state == TCP_ESTABLISHED) {
            if (!recv_size && !send_size && !socket_pending())
                rpc.bytes[0] |= WRITABLE;
        } else if (state == TCP_TIMEWAIT || state == TCP_CLOSED) {
            rpc.bytes[0] |= HANGUP;
        }
        rpc.length = 1;
        return OK;
    case FINISH:
        if (size || socket_state() != TCP_ESTABLISHED)
            return BAD_REQUEST;
        if (send_size || socket_pending())
            return AGAIN;
        send_fin = 1;
        if (pump(socket_flush()) < 0)
            goto failed;
        return socket_state() == TCP_TIMEWAIT ? OK : AGAIN;
    case DROP_NEXT:
        if (size || device.drop_next || socket_state() != TCP_ESTABLISHED ||
            send_size || recv_size || socket_pending())
            return BAD_REQUEST;
        device.drop_next = 1;
        return OK;
    default:
        return BAD_REQUEST;
    }
failed:
    link_dead = 1;
    packet_init(1);
    send_size = recv_size = send_fin = 0;
    return LINK_DOWN;
}

#ifdef NETD_BENCH_POLL
/* The candidate kernel's existing SYS_POLL (30) ABI. This probe only
 * requests a deadline when a retransmission is outstanding. The pipe
 * peer has no unsolicited packets or device readiness to subscribe to. */
static int read_request(void)
{
    unsigned long deadline;
    unsigned result;
    unsigned char args[5];
    while (socket_pending()) {
        deadline = last_tick + 6UL;
        args[0] = 1; /* fd 0 */
        args[1] = (unsigned char)deadline;
        args[2] = (unsigned char)(deadline >> 8);
        args[3] = (unsigned char)(deadline >> 16);
        args[4] = (unsigned char)(deadline >> 24);
        result = maux_syscall_a(30, args);
        if (result & 0x100)
            return -1;
        if (result)
            break;
        BENCH_MARK(TIMER_WAKE);
        if (update_time() < 0)
            return -1;
    }
    return receive(0, &rpc);
}
#else
#define read_request() receive(0, &rpc)
#endif

int main(void)
{
    int result, failed = 0;
    unsigned char stop;
    packet_init(1);
    last_tick = clock();
    if (last_tick == (clock_t)-1 || device_open(&device) < 0)
        return 1;
    while ((result = read_request()) > 0) {
        BENCH_MARK(CALL_RECEIVED);
        stop = rpc.op == STOP && !rpc.length;
        rpc.op = stop ? OK : handle(rpc.op, rpc.length);
        BENCH_MARK(REPLY_START);
        if (transmit(4, &rpc) < 0) {
            failed = 1;
            break;
        }
        if (stop)
            break;
    }
    if (device_close(&device) < 0)
        failed = 1;
    return failed || result < 0;
}

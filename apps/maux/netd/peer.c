#include "protocol.h"
#include "bench-mark.h"

/* Separate maux process with the same production TCP core and a passive
 * echo endpoint. This emulates a bounded raw-IP device, wholly inside maux. */
struct message packet;

int main(void)
{
    int result;
    unsigned length;
    packet_init(2);
    while ((result = receive(0, &packet)) > 0) {
        BENCH_MARK(PACKET_RECEIVED);
        if (packet.op > 1 || !packet.length)
            return 1;
        length = packet.op ? 0 : packet_input(packet.length);
        if (length > RAW_MTU)
            return 1;
        packet.op = 0;
        packet.length = (unsigned char)length;
        BENCH_MARK(PACKET_REPLY);
        if (transmit(4, &packet) < 0)
            return 1;
    }
    return result < 0;
}

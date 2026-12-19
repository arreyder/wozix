#ifndef NETD_BENCH_MARK_H
#define NETD_BENCH_MARK_H

enum {
    BENCH_START = 121, BENCH_END, ECHO_START, ECHO_END, LOAD_START, LOAD_END,
    RETRY_IDLE_START, RETRY_IDLE_END,
    CALL_START = 130, CALL_RECEIVED, REPLY_START, REPLY_RECEIVED,
    PACKET_START, PACKET_RECEIVED, PACKET_REPLY, PACKET_END,
    TIMER_WAKE
};

#ifdef NETD_BENCH_TRACE
#define BENCH_MARK(value) (*(volatile unsigned char *)0x037C = (value))
#define BENCH_PACKET(event, length) do { BENCH_MARK(event); BENCH_MARK((length) + 1); } while (0)
#else
#define BENCH_MARK(value) ((void)0)
#define BENCH_PACKET(event, length) ((void)0)
#endif

#endif

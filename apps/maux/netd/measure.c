#include "bench-mark.h"
#include "protocol.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

enum { PATTERNS = 8, WRITE_SIZE = APP_MTU + 7 };

static struct channel service;
static struct message request;
static unsigned char vectors[PATTERNS][WRITE_SIZE];
static unsigned char echoed[APP_MTU];
static volatile unsigned char spin;

static int call(unsigned char operation, unsigned char length, unsigned char status)
{
    request.op = operation;
    request.length = length;
    BENCH_MARK(CALL_START);
    if (transmit(service.output, &request) < 0 || receive(service.input, &request) != 1)
        return 0;
    BENCH_MARK(REPLY_RECEIVED);
    return request.op == status;
}

static void precompute(void)
{
    unsigned i, n;
    for (n = 0; n < PATTERNS; ++n)
        for (i = 0; i < WRITE_SIZE; ++i)
            vectors[n][i] = (unsigned char)(i * 73u + n * 31u);
}

static int measure(unsigned char op, unsigned rounds, unsigned char read_limit, int sustained)
{
    unsigned n, offset;
    unsigned char chunk;
    const unsigned char *source;
    precompute();
    BENCH_MARK(BENCH_START);
    for (n = 0; n < rounds; ++n) {
        source = vectors[n % PATTERNS];
        memcpy(request.bytes, source, WRITE_SIZE);
        if (sustained)
            request.bytes[0] = (unsigned char)n;
        BENCH_MARK(ECHO_START);
        if (!call(op, sustained ? APP_MTU : WRITE_SIZE, OK) ||
            request.length != 1 || request.bytes[0] != APP_MTU)
            return 0;
        if (!sustained && (!call(op, 1, AGAIN) || request.length))
            return 0;
        offset = 0;
        while (offset < APP_MTU) {
            request.bytes[0] = read_limit;
            chunk = APP_MTU - offset > read_limit ? read_limit : APP_MTU - offset;
            if (!call(READ, 1, OK) || request.length != chunk)
                return 0;
            memcpy(echoed + offset, request.bytes, chunk);
            offset += chunk;
        }
        BENCH_MARK(ECHO_END);
        if (echoed[0] != (sustained ? (unsigned char)n : source[0]) ||
            memcmp(echoed + 1, source + 1, APP_MTU - 1))
            return 0;
    }
    BENCH_MARK(BENCH_END);
    return 1;
}

static int retry(void)
{
    static const unsigned char data[] = {0, 0x7d, 0x7e, 0xff};
    if (!call(DROP_NEXT, 0, OK))
        return 0;
    memcpy(request.bytes, data, sizeof data);
    if (!call(WRITE, sizeof data, OK) || request.length != 1 || request.bytes[0] != sizeof data)
        return 0;
    BENCH_MARK(RETRY_IDLE_START);
    if (sleep(2))
        return 0;
    BENCH_MARK(RETRY_IDLE_END);
    request.bytes[0] = sizeof data;
    return call(READ, 1, OK) && request.length == sizeof data &&
           memcmp(request.bytes, data, sizeof data) == 0;
}

static void load(void)
{
    clock_t start = clock();
    unsigned n;
    BENCH_MARK(LOAD_START);
    do {
        for (n = 0; n < 256; ++n)
            spin += (unsigned char)n;
    } while (clock() - start < 1200UL);
    BENCH_MARK(LOAD_END);
    puts("NETLOAD OK");
}

static int outcome(int ok, const char *stage)
{
    volatile unsigned char *mailbox = (volatile unsigned char *)0x0300;
    printf("NETMEASURE %s %s\n", ok ? "OK" : "FAIL", stage);
    memcpy((void *)mailbox, "A2LB\002\000\000\002NETMEASURE", 19);
    mailbox[5] = !ok;
    return !ok;
}

int main(int argc, char **argv)
{
    unsigned rounds, limit;
    int sustained, ok;
    const char *stage;
    unsigned char op, status;

    if (argc == 2 && !strcmp(argv[1], "cpu")) {
        load();
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "retry")) {
        stage = "retry";
        op = WRITE;
        rounds = 0;
        limit = APP_MTU;
        sustained = 0;
    } else if (argc == 4 && (!strcmp(argv[1], "tcp") || !strcmp(argv[1], "ipc"))) {
        stage = argv[2];
        sustained = !strcmp(stage, "stream");
        limit = !strcmp(stage, "split") ? 79 : APP_MTU;
        rounds = (unsigned)atoi(argv[3]);
        if ((limit == APP_MTU && !sustained && strcmp(stage, "single")) || !rounds || rounds > 128)
            return outcome(0, "arguments");
        op = !strcmp(argv[1], "tcp") ? WRITE : IPC_WRITE;
    } else {
        return outcome(0, "arguments");
    }
    if (launch(&service, "/bin/netd") < 0 || !call(OPEN, 0, OK))
        return outcome(0, "open");
    ok = rounds ? measure(op, rounds, (unsigned char)limit, sustained) : retry();
    if (!call(FINISH, 0, OK) || !call(STOP, 0, OK) || finish(&service, &status) < 0 || status)
        return outcome(0, "close");
    return outcome(ok, stage);
}

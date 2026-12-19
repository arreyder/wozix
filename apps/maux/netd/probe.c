#include "protocol.h"

#include <maux.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static struct channel service;
static struct message request;
static volatile unsigned char *const mark = (volatile unsigned char *)0x037C;

static int call(unsigned char operation, unsigned char length, unsigned char status)
{
    request.op = operation;
    request.length = length;
    if (transmit(service.output, &request) < 0 || receive(service.input, &request) != 1)
        return 0;
    return request.op == status;
}

static unsigned char sample(unsigned index, unsigned round)
{
    return (unsigned char)(index * 73u + round * 31u);
}

static int transfer(unsigned char operation, unsigned round)
{
    unsigned index, offset = 0;
    unsigned char chunk;
    for (index = 0; index < APP_MTU + 7; ++index)
        request.bytes[index] = sample(index, round);
    if (!call(operation, APP_MTU + 7, OK) || request.length != 1 || request.bytes[0] != APP_MTU)
        return 0;
    if (!call(operation, 1, AGAIN) || request.length)
        return 0;
    while (offset < APP_MTU) {
        request.bytes[0] = 79;
        if (!call(READ, 1, OK))
            return 0;
        chunk = request.length;
        if (chunk != (offset ? APP_MTU - 79 : 79))
            return 0;
        for (index = 0; index < chunk; ++index)
            if (request.bytes[index] != sample(offset + index, round))
                return 0;
        offset += chunk;
    }
    return 1;
}

static int timed_retry(void)
{
    static const unsigned char binary[] = {0x00, 0x7d, 0x7e, 0xff};
    if (!call(DROP_NEXT, 0, OK))
        return 0;
    memcpy(request.bytes, binary, sizeof binary);
    if (!call(WRITE, sizeof binary, OK))
        return 0;
    request.bytes[0] = sizeof binary;
    if (!call(READ, 1, AGAIN) || sleep(2))
        return 0;
    if (!call(POLL, 0, OK) || request.length != 1 || request.bytes[0] != READABLE)
        return 0;
    request.bytes[0] = sizeof binary;
    return call(READ, 1, OK) && request.length == sizeof binary &&
           memcmp(request.bytes, binary, sizeof binary) == 0;
}

static int measured(unsigned char operation, unsigned char start_mark, const char *name)
{
    unsigned round;
    clock_t start = clock();
    *mark = start_mark;
    for (round = 0; round < 8; ++round)
        if (!transfer(operation, round))
            return 0;
    *mark = start_mark + 1;
    printf("%s: 1024 bytes each way, %lu ticks\n", name, (unsigned long)(clock() - start));
    return 1;
}

int main(void)
{
    unsigned char status;
    const char *phase = "launch";
    if (launch(&service, "/bin/netd") < 0)
        goto failed;
    phase = "connect";
    if (!call(OPEN, 0, OK) || !call(POLL, 0, OK) || request.length != 1 || request.bytes[0] != WRITABLE)
        goto failed;
    request.bytes[0] = 1;
    if (!call(READ, 1, AGAIN) || request.length)
        goto failed;
    phase = "pipe baseline";
    if (!measured(IPC_WRITE, 101, "IPC"))
        goto failed;
    phase = "TCP echo";
    if (!measured(WRITE, 103, "TCP"))
        goto failed;
    phase = "clock-driven retry";
    if (!timed_retry())
        goto failed;
    printf("Dropped packet recovered on poll\n");
    phase = "failed service";
    /* On this kernel an externally killed child keeps file references
     * until reap. Waiting for EOF first can sleep on the dead writer. */
    if (kill(service.pid, SIGKILL) < 0 || maux_wait(&status) != service.pid ||
        status != (0x80 | SIGKILL) || receive(service.input, &request) != 0)
        goto failed;
    close(service.input);
    close(service.output);
    printf("Service death signalled EOF\n");
    phase = "restart and close";
    if (launch(&service, "/bin/netd") < 0 || !call(OPEN, 0, OK) ||
        !transfer(WRITE, 9) || !call(FINISH, 0, OK) ||
        !call(POLL, 0, OK) || request.length != 1 || request.bytes[0] != HANGUP)
        goto failed;
    request.bytes[0] = 1;
    if (!call(READ, 1, CLOSED) || !call(STOP, 0, OK) ||
        finish(&service, &status) < 0 || status)
        goto failed;
    printf("NETD RESTART AND FIN OK\n");
    return 0;
failed:
    printf("NETD FAIL: %s op=%u len=%u\n", phase, request.op, request.length);
    return 1;
}

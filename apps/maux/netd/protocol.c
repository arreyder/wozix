#include "protocol.h"

#include <errno.h>
#include <maux.h>
#include <unistd.h>

/* netd uses a pipe on fd 0 so it has four allocatable descriptors for
 * constructing the device channels. Use the same committed READ ABI
 * as the SDK and bypass its fd 0 text conversion for this private fd. */
static int read_channel(int fd, unsigned char *bytes, unsigned length)
{
    unsigned char parm[8];
    unsigned char error;
    if (fd != 0)
        return read(fd, bytes, length);
    parm[0] = 4;
    parm[1] = 0;
    parm[2] = (unsigned char)(unsigned)bytes;
    parm[3] = (unsigned)bytes >> 8;
    parm[4] = (unsigned char)length;
    parm[5] = length >> 8;
    parm[6] = parm[7] = 0;
    error = maux_syscall(0xCA, parm);
    if (error == 0x4C)
        return 0;
    if (error) {
        errno = error == MAUX_ERR_INTR ? EINTR : EIO;
        return -1;
    }
    return parm[6] | ((unsigned)parm[7] << 8);
}

/* Every direction has one writer and one outstanding record. The
 * pinned kernel transfers a write of up to 242 bytes into an empty
 * pipe in one call, including ring wrap. Fail on a partial record. */
int receive(int fd, struct message *msg)
{
    int result;
    do {
        result = read_channel(fd, &msg->op, RAW_MTU + 2);
    } while (result < 0 && errno == EINTR);
    if (result <= 0)
        return result;
    if (result < 2 || msg->length > RAW_MTU || result != msg->length + 2)
        return -1;
    return 1;
}

int transmit(int fd, const struct message *msg)
{
    unsigned length = msg->length + 2;
    int result;
    if (msg->length > RAW_MTU)
        return -1;
    do {
        result = write(fd, &msg->op, length);
    } while (result < 0 && errno == EINTR);
    return result == length ? 1 : -1;
}

int launch(struct channel *channel, const char *path)
{
    int request[2], response[2], pid;
    unsigned char actions[7];
    char *argv[2];
    if (maux_pipe(request) < 0)
        return -1;
    if (maux_pipe(response) < 0) {
        close(request[0]);
        close(request[1]);
        return -1;
    }
    actions[0] = MAUX_FDACT_DUP; actions[1] = 0; actions[2] = request[0];
    actions[3] = MAUX_FDACT_DUP; actions[4] = 4; actions[5] = response[1];
    actions[6] = MAUX_FDACT_END;
    argv[0] = (char *)path;
    argv[1] = 0;
    pid = maux_spawn(path, argv, actions, 0);
    close(request[0]);
    close(response[1]);
    if (pid < 0) {
        close(request[1]);
        close(response[0]);
        return -1;
    }
    channel->input = response[0];
    channel->output = request[1];
    channel->pid = pid;
    return 0;
}

int finish(const struct channel *channel, unsigned char *status)
{
    close(channel->output);
    close(channel->input);
    return maux_wait(status) == channel->pid ? 0 : -1;
}

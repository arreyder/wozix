/* Transcription of the W5100 driver's ls_listen port guard
 * (os/maux/direct/drv/w5100.s:1017-1031) plus the kernel SK_OPEN reply
 * shape: a zero local port is SKE_INVAL, no driver at all is ENODEV. */
static unsigned w5_armed_port;
static int w5_armed;
static int w5_last_fd;
static int w5_listen_calls;
static int w5_chip = 1;

static void w5_reset(void)
{
    w5_armed = 0;
    w5_armed_port = 0;
    w5_last_fd = -1;
}

static int w5_listen(unsigned port)
{
    ++w5_listen_calls;
    if (!w5_chip) {
        errno = ENODEV;
        return -1;
    }
    if (port == 0) {                    /* ls_listen: lda/ora/beq @inval */
        errno = EINVAL;
        return -1;
    }
    w5_armed = 1;
    w5_armed_port = port;
    w5_last_fd = 7;
    return w5_last_fd;
}

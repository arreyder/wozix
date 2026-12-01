#include "device.h"

int device_open(struct packet_device *device)
{
    device->drop_next = 0;
    return launch(&device->channel, "/bin/netpeer");
}

int device_exchange(struct packet_device *device, struct message *frame)
{
    frame->op = device->drop_next;
    device->drop_next = 0;
    if (!frame->length || transmit(device->channel.output, frame) < 0 ||
        receive(device->channel.input, frame) != 1 || frame->op)
        return -1;
    return 0;
}

int device_close(const struct packet_device *device)
{
    unsigned char status;
    return finish(&device->channel, &status) < 0 || status ? -1 : 0;
}

#ifndef NETD_DEVICE_H
#define NETD_DEVICE_H

#include "protocol.h"

/* Test raw-IPv4 packet device. One granted transfer or one completion
 * occupies the packet. The validated response can replace the request. */
struct packet_device {
    struct channel channel;
    unsigned char drop_next;
};

int device_open(struct packet_device *device);
int device_exchange(struct packet_device *device, struct message *frame);
int device_close(const struct packet_device *device);

#endif

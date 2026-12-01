#ifndef NETD_PROTOTYPE_H
#define NETD_PROTOTYPE_H

/* Private one-client pipe protocol. Frames fit a 256-byte pipe ring. */
enum { RAW_MTU = 240, APP_MTU = 128, PACKET_SPACE = 576 };
enum { OPEN = 1, WRITE, READ, POLL, FINISH, STOP, IPC_WRITE, DROP_NEXT };
enum { OK, AGAIN, CLOSED, BAD_REQUEST, LINK_DOWN };
enum { READABLE = 1, WRITABLE = 2, HANGUP = 4 };
enum { TCP_CLOSED = 0, TCP_ESTABLISHED = 2, TCP_TIMEWAIT = 6 };

struct message {
    unsigned char op, length;
    unsigned char bytes[PACKET_SPACE];
};

struct channel {
    int input, output, pid;
};

/* Positive means complete, zero means clean EOF, negative means error. */
int receive(int fd, struct message *msg);
int transmit(int fd, const struct message *msg);
int launch(struct channel *channel, const char *path);
int finish(const struct channel *channel, unsigned char *status);

/* ca65 packet adapter and cc65 register conversion. */
extern struct message packet;
void __fastcall__ packet_init(unsigned char address_last_octet);
unsigned __fastcall__ packet_input(unsigned length);
unsigned __fastcall__ packet_tick(unsigned char deciseconds);

#endif

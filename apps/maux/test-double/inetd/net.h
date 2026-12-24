/* Host-test double for <net.h> for the A2-1293 inetd bridge simulation.
 *
 * Only what apps/maux/inetd.c names. The one "connection" is a host
 * socketpair endpoint held at guest fd 4 by the bridge process (the test
 * puts it there), so NET_IS_CHIP is always true and the net_* calls are
 * thin read/write/poll wrappers.
 */
#ifndef INETD_BRIDGE_TEST_NET_H
#define INETD_BRIDGE_TEST_NET_H

#define NET_POLL_IN   0x01
#define NET_POLL_OUT  0x02
#define NET_POLL_HUP  0x04
#define NET_POLL_ERR  0x08
#define NET_POLL_FIN  0x10
#define NET_POLL_NVAL 0x80

#define NET_FD_BASE 0x100
#define NET_FD(id) (NET_FD_BASE ^ (int)(id))
#define NET_IS_CHIP(id) 1

void net_prefer_ksock(int enabled);
int net_listen(unsigned port, unsigned *actual);
int net_listen_quota(unsigned port, unsigned reserve, unsigned *actual);
int net_listen_reserved(unsigned port, unsigned reserve, unsigned *actual);
int net_listen_set_reserve(unsigned listener, unsigned reserve);
int net_listen_arm(unsigned listener);
int net_listen_disarm(unsigned listener);
int net_listen_poll(unsigned id);
int net_listen_close(unsigned id);
int net_accept(unsigned listener);
int net_accept_noarm(unsigned listener);
void net_nonblock(unsigned id, int set);
int net_poll(void);
int net_read(void *buf, unsigned n);
int net_write(const void *buf, unsigned n);
void net_set_conn(unsigned id);
int net_close(void);

#endif

#ifndef A2XTERM_HOST_SHIM
#define A2XTERM_HOST_SHIM
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>
struct net_status { unsigned avail; unsigned char connected, error; };
static int host_xfd;
static int net_status(struct net_status *s) {
 int n=0; if(ioctl(host_xfd,FIONREAD,&n)<0) return -1;
 s->avail=n; s->connected=1; s->error=0; return 0;
}
#define MAUX_POLL_FD(fd) (1u<<(fd))
static int maux_poll(unsigned mask,unsigned long deadline) {
 struct pollfd p[8]; int i,n=0; (void)deadline;
 for(i=0;i<8;i++) if(mask & (1u<<i)) {p[n].fd=i;p[n].events=POLLIN|POLLHUP;n++;}
 /* A2-1687: return the ready-fd BITMASK, like the guest SYS_POLL -- a2xterm
  * tests ready & MAUX_POLL_FD(fd) since A2-1509; poll()'s count (1) never
  * matched the child pipe's bit, so the host test never read and timed out. */
 int r=poll(p,n,1),m=0;
 if(r<=0) return r;
 for(i=0;i<n;i++) if(p[i].revents) m|=1<<p[i].fd;
 return m;
}
#endif

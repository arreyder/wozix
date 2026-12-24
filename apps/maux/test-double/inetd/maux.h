/* Host-test double for <maux.h> for the A2-1293 inetd bridge simulation.
 *
 * Only what apps/maux/inetd.c names. The test (apps/maux/
 * inetd_bridge_host_test.c) implements all of it over POSIX: maux_spawn is
 * fork + the fdaction list, maux_poll is poll(2) over the mask bits with a
 * 60 Hz tick deadline, and maux_environ is the host environ.
 */
#ifndef INETD_BRIDGE_TEST_MAUX_H
#define INETD_BRIDGE_TEST_MAUX_H

#define MAUX_FDACT_END   0
#define MAUX_FDACT_DUP   1
#define MAUX_FDACT_CLOSE 2

#define maux_spawn_buf(path,argv,act,env,buf,cap) maux_spawn(path,argv,act,env)
int maux_spawn(const char *path, char *const argv[], const unsigned char *fdact,
               char *const envp[]);
int maux_poll(unsigned char mask, unsigned long deadline);
int maux_sigdispatch(void);

#define MAUX_POLL_FD(fd) ((unsigned char)(1u << (fd)))

extern char **maux_environ;

#endif

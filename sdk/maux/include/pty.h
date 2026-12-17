/* maux SDK: <pty.h> -- kernel pseudoterminals (A2-1381, Step 1 of
 * P1-FIRSTCLASS-REMOTE-TERMINALS-PTYS).
 *
 * Four fixed pairs exist: /dev/pty0../dev/pty3 are the SLAVES
 * (isatty() == 1, SYS_TTYGEO reports the pair's 80x24 geometry,
 * SYS_TTYMODE steers the line discipline: ICANON/ECHO/OPOST) and
 * /dev/ptym0../dev/ptym3 are the MASTERS. Each pair is two pipe
 * rings in the kernel; the master's writes are the keyboard
 * (canonical editing, echo back to the master, ^C = SIGINT to
 * the SYS_TCSETFG foreground pid, ^D = EOF/commit), the slave's
 * writes are its terminal output, read back from the master.
 *
 * There is no dynamic allocation in Step 1: pty_open_pair asks
 * for a NAMED pair. Step 2 (inetd/getty/a2xterm wiring) is
 * expected to add a first-free allocator on top of these. */
#ifndef _MAUX_PTY_H
#define _MAUX_PTY_H

#define PTY_PAIRS 4

/* Open pair n (0..3): *master_out gets /dev/ptymN, *slave_out
 * gets /dev/ptyN, both O_RDWR. Returns 0, or -1 with errno set
 * (EINVAL for n out of range, else the failing open's errno;
 * the master is closed again if the slave open fails). */
int pty_open_pair(int n, int *master_out, int *slave_out);

#endif

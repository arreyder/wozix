/* maux SDK: signals. maux 1.0 delivers no handlers: every signal either
 * terminates (SIG_DFL), is discarded (SIG_IGN), or -- maux's CATCH -- is
 * held pending and interrupts a blocking call with EINTR, to be fetched
 * with maux_sigpending(). signal() with a handler function therefore
 * registers CATCH and records the handler; maux_sigdispatch() runs the
 * recorded handlers for pending signals at a point the program chooses.
 * See sdk/maux/POSIX.md. */
#ifndef _MAUX_SIGNAL_H
#define _MAUX_SIGNAL_H
#ifndef _SIGNAL_H
#define _SIGNAL_H
#endif
#include <sys/types.h>
typedef unsigned char sig_atomic_t;
typedef void (*__sigfunc)(int);
#define SIG_DFL ((__sigfunc)0)
#define SIG_IGN ((__sigfunc)1)
#define SIG_ERR ((__sigfunc)-1)
#define SIGHUP  1
#define SIGINT  2
#define SIGQUIT 3
#define SIGILL  4
#define SIGTRAP 5
#define SIGABRT 6
#define SIGFPE  8
#define SIGKILL 9
#define SIGUSR1 10
#define SIGSEGV 11
#define SIGUSR2 12
#define SIGPIPE 13
#define SIGTSTP 14          /* maux's number; Linux uses 20 */
#define SIGTERM 15
#define NSIG    16
__sigfunc signal(int sig, __sigfunc func);
int raise(int sig);
int kill(pid_t pid, int sig);
int maux_sigpending(void);          /* fetch-and-clear the lowest held signal, 0 = none */
int maux_sigdispatch(void);         /* run handlers for every held signal; returns how many */
#endif

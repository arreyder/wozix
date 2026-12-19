/* sesstest -- sessions on the card (A2-896).
 *
 *   sesstest            start a session, make children and an orphan, hang the
 *                       session up, and count the process slots before and after
 *   sesstest probe      (child) exit with the session id
 *   sesstest middle     (child) start a sleeper and exit at once: the sleeper
 *                       is an orphan init adopts
 *   sesstest sleeper    (child) sleep for a minute
 *
 * Each line is "ok NAME" or "FAIL NAME"; the last says how many checks failed. */
#include <errno.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <kstat.h>
#include <maux.h>
#include <tinyfmt.h>

#include "session.h"

static int checks, failed;

static void report(int good, const char *name)
{
    checks++;
    if (!good)
        failed++;
    tf_puts(1, good ? "ok " : "FAIL ");
    tf_puts(1, name);
    tf_nl(1);
}

/* slots in the session that are not free: live, or dead and not yet reaped */
static int slots_in_session(unsigned char sid, unsigned char self)
{
    struct maux_pstat s;
    unsigned char slot;
    int n = 0;

    for (slot = 1; slot < MAUX_PCB_MAX; slot++)
        if (slot != self && !maux_pstat(slot, &s) && s.state != MAUX_PCB_UNUSED &&
            getsid(slot) == sid)
            n++;
    return n;
}

static int run(const char *mode)
{
    char *argv[3];
    int pid, status = -1;

    argv[0] = (char *)"/bin/sesstest";
    argv[1] = (char *)mode;
    argv[2] = 0;
    pid = maux_spawn(argv[0], argv, 0, maux_environ);
    if (pid < 0)
        return -1;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
        maux_sigdispatch();
    return (status >> 8) & 0xFF;
}

int main(int argc, char **argv)
{
    int sid, i, pid, st, parent = -1;
    struct maux_pstat s;
    struct sess_proc p[MAUX_PCB_MAX];
    unsigned char who[MAUX_PCB_MAX];

    if (argc == 2 && !strcmp(argv[1], "probe"))
        return getsid(getpid()) & 0xFF;
    if (argc == 2 && !strcmp(argv[1], "sleeper")) {
        sleep(60);
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "middle")) {
        char *a[3];

        a[0] = (char *)"/bin/sesstest";
        a[1] = (char *)"sleeper";
        a[2] = 0;
        return maux_spawn(a[0], a, 0, maux_environ) > 0 ? 0 : 1;
    }

    report(getsid(getpid()) == 0, "a process starts in no session");
    sid = setsid();
    report(sid == getpid() && getsid(getpid()) == sid, "setsid: the leader's own pid");
    report(setsid() == sid, "and again");
    report(getsid(2) == 0, "other processes are not in it");

    pid = fork();
    if (pid == 0)
        _exit(getsid(getpid()) == sid ? 0 : 1);
    st = -1;
    report(pid > 0 && waitpid(pid, &st, 0) == pid && ((st >> 8) & 0xFF) == 0,
           "fork: the child is in the session");
    report(run("probe") == sid, "spawn: the child is in the session");

    /* a process that spawned a job and exited: the job is an orphan, still ours */
    report(run("middle") == 0, "a middle process starts a sleeper and exits");
    for (i = 0; i < 10 && sess_live((unsigned char)sid, (unsigned char)sid) < 1; i++)
        usleep(200000UL);
    pid = sess_pick(p, sess_load(p), (unsigned char)sid, (unsigned char)sid, who) == 1
              ? who[0] : 0;
    report(pid > 0, "the sleeper is found by its session");
    if (pid > 0 && !maux_pstat((unsigned char)pid, &s))
        parent = s.parent;
    report(parent == 1, "though init has adopted it (parent 1)");

    sess_hangup((unsigned char)sid, (unsigned char)sid);
    report(sess_live((unsigned char)sid, (unsigned char)sid) == 0, "SIGHUP: no live member is left");
    for (i = 0; i < 40 && slots_in_session((unsigned char)sid, (unsigned char)sid); i++)
        usleep(250000UL);
    report(slots_in_session((unsigned char)sid, (unsigned char)sid) == 0,
           "init reaped it: no slot of the session is left, not even a zombie");

    tf_puts(1, "sesstest: ");
    tf_u32(1, (unsigned long)checks);
    tf_puts(1, " checks, ");
    tf_u32(1, (unsigned long)failed);
    tf_puts(1, " failed\n");
    return failed != 0;
}

/* session.h -- hang up or interrupt a login or getty session (A2-896).
 *
 * A session is a byte per process (SYS_CRED op 5/6, `setsid`/`getsid`): the
 * pid of the process that started it, handed on by spawn and fork and kept
 * by a process init has adopted. A leader that has died, or a shell that
 * `exit`ed with a job still running, does not hide the rest: every process
 * is asked its session. The one that ends a session (getty, login) is the
 * leader and is never among the processes it signals.
 *
 * With SESS_HOST (the host tests of getty) the table comes from /proc and the
 * session is the one setsid made. */
#ifndef MAUX_SESSION_H
#define MAUX_SESSION_H

#include <signal.h>
#include <unistd.h>

#include "sess_core.h"

#ifdef SESS_HOST
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#define SESS_CAP 1024

static int sess_load(struct sess_proc *p)
{
    DIR *d = opendir("/proc");
    struct dirent *e;
    int n = 0;

    while (d && (e = readdir(d)) && n < SESS_CAP) {
        char path[64], line[512], *c;
        int pid = atoi(e->d_name), ppid, pgrp, session;
        char st;
        FILE *f;

        if (pid <= 0)
            continue;
        snprintf(path, sizeof path, "/proc/%d/stat", pid);
        f = fopen(path, "r");
        if (!f)
            continue;
        c = fgets(line, sizeof line, f) ? strrchr(line, ')') : 0;
        fclose(f);
        if (!c || sscanf(c + 2, "%c %d %d %d", &st, &ppid, &pgrp, &session) != 4)
            continue;
        p[n].pid = (sess_id_t)pid;
        p[n].state = st == 'Z' ? SESS_ZOMBIE : 1;
        p[n].sid = (sess_id_t)session;
        p[n].parent = (sess_id_t)ppid;
        n++;
    }
    if (d)
        closedir(d);
    return n;
}
#else
#include <kstat.h>
#define SESS_CAP MAUX_PCB_MAX

static int sess_load(struct sess_proc *p)
{
    unsigned char slot;
    int n = 0;

    for (slot = 1; slot < MAUX_PCB_MAX; slot++) {
        struct maux_pstat s;
        pid_t sid;

        if (maux_pstat(slot, &s) || s.state == MAUX_PCB_UNUSED)
            continue;
        sid = getsid(s.pid);
        p[n].pid = s.pid;
        p[n].state = s.state;
        /* A2-3519: failed SYS_CRED (-1) means unknown session, not 255 */
        p[n].sid = sid > 0 ? (unsigned char)sid : 0;
        p[n].parent = s.parent;
        n++;
    }
    return n;
}
#endif

/* Signal every live member of session sid but `self`; how many there were. */
static int sess_signal(sess_id_t sid, sess_id_t self, int sig)
{
    static struct sess_proc p[SESS_CAP];
    static sess_id_t who[SESS_CAP];
    int k = sess_pick(p, sess_load(p), sid, self, who), i;

    for (i = 0; i < k; i++)
        kill(who[i], sig);
    return k;
}

/* A ^C: the session's jobs, not the shells that read the line (see
 * sess_pick_jobs). `top` is the process the leader started. */
static int sess_interrupt(sess_id_t sid, sess_id_t self,
                          sess_id_t top, int spine)
{
    static struct sess_proc p[SESS_CAP];
    static sess_id_t who[SESS_CAP];
    int k = sess_pick_jobs(p, sess_load(p), sid, self, top, spine, who), i;

    for (i = 0; i < k; i++)
        kill(who[i], SIGINT);
    return k;
}

static int sess_live(sess_id_t sid, sess_id_t self)
{
    static struct sess_proc p[SESS_CAP];
    static sess_id_t who[SESS_CAP];

    return sess_pick(p, sess_load(p), sid, self, who);
}

/* The session is over: SIGHUP to everything left in it, a few seconds to go,
 * then SIGKILL for what ignored it. Processes that die are zombies until
 * their parent (or init, once they are orphans) reaps them. */
static void sess_hangup(sess_id_t sid, sess_id_t self)
{
    int i;

    if (!sess_signal(sid, self, SIGHUP))
        return;
    for (i = 0; i < 12 && sess_live(sid, self); i++)
        usleep(250000UL);
    if (sess_live(sid, self)) {
        sess_signal(sid, self, SIGKILL);
        for (i = 0; i < 8 && sess_live(sid, self); i++)
            usleep(250000UL);
    }
}

#endif

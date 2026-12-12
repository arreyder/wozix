/* sess_core.h -- which processes belong to a session (A2-896). Pure: the
 * table is passed in, so a host test can hold it to the same answers the
 * target gets from the kernel. */
#ifndef MAUX_SESS_CORE_H
#define MAUX_SESS_CORE_H

#ifdef SESS_HOST                /* the host's pids are wider than maux's */
typedef unsigned sess_id_t;
#else
typedef unsigned char sess_id_t;
#endif

#define SESS_FREE     0         /* the kernel's PCB_UNUSED */
#define SESS_ZOMBIE   4         /* PCB_ZOMBIE */

struct sess_proc {
    sess_id_t pid;
    unsigned char state;
    sess_id_t sid;              /* the session's leader pid, 0 for none */
    sess_id_t parent;
};

static int sess_live_member(const struct sess_proc *p, sess_id_t sid,
                            sess_id_t self)
{
    return sid && p->sid == sid && p->pid != self && p->state != SESS_FREE &&
           p->state != SESS_ZOMBIE;
}

/* The pids in p[0..n) that are live members of session sid: not free, not a
 * zombie (it has already died), not `self` (the one that is asking), and
 * only if sid is not 0. Returns how many were put in out. */
static int sess_pick(const struct sess_proc *p, int n, sess_id_t sid,
                     sess_id_t self, sess_id_t *out)
{
    int i, k = 0;

    for (i = 0; i < n; i++)
        if (sess_live_member(&p[i], sid, self))
            out[k++] = p[i].pid;
    return k;
}

/* How many generations pid is below `top` (0 for top itself), or -1 if the
 * line of parents does not lead to it: a process init has adopted. */
static int sess_depth(const struct sess_proc *p, int n, sess_id_t pid,
                      sess_id_t top)
{
    int hops, i;

    for (hops = 0; hops <= n; hops++) {
        if (pid == top)
            return hops;
        for (i = 0; i < n && p[i].pid != pid; i++)
            ;
        if (i == n)
            return -1;
        pid = p[i].parent;
    }
    return -1;
}

/* What a ^C from the line is for: the live members of session sid that are
 * not part of the way in. `top` is the process getty started and `spine` how
 * many generations of shells there are below it that read the line (0 for
 * msh; 1 under login: login, then the user's shell). A job is a member more
 * than `spine` generations below `top`, or one whose parents no longer lead
 * to it (orphaned): the shell stays and prompts again, the job dies. */
static int sess_pick_jobs(const struct sess_proc *p, int n, sess_id_t sid,
                          sess_id_t self, sess_id_t top, int spine,
                          sess_id_t *out)
{
    int i, k = 0, d;

    for (i = 0; i < n; i++) {
        if (!sess_live_member(&p[i], sid, self))
            continue;
        d = sess_depth(p, n, p[i].pid, top);
        if (d < 0 || d > spine)
            out[k++] = p[i].pid;
    }
    return k;
}

#endif

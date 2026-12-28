/* maux SDK: cooperative pthread implementation (A2-1622, Step 0 spec).
 *
 * One scheduler serves both targets:
 *   - HOST SIM (PTHREAD_HOST_SIM, tests/host/pthread_host_test.c):
 *     each TCB owns a ucontext_t; the switch is swapcontext().
 *   - 65C02 guest: pthread_switch.s exchanges the soft-stack
 *     pointer (__rc0/__rc1), the hardware SP byte, and the live
 *     hardware-stack slice in/out of page 1. No bank, ZP-mapping
 *     or LC softswitch is touched (Step 0 spec sections 2/6).
 *
 * The scheduling policy (round-robin scan, spin-yield mutex/cond,
 * generation-counter cond) is the code under test on the host;
 * the guest differs only in pthread_platform_switch() and in
 * thread seeding. */
#include <stddef.h>
#include <stdint.h>       /* int32_t for the tick-deadline helpers */
#include <errno.h>        /* SDK codes + the real global errno cell */
#include <pthread.h>
#ifndef PTHREAD_HOST_SIM
#include <maux.h>         /* maux_poll(0, deadline), SYS_POLL */
#include <kstat.h>        /* maux_tick() for the absolute deadline */
extern void _exit(int status); /* <unistd.h>: sole-thread exit path */
#endif

#ifdef PTHREAD_HOST_SIM
/* The SDK <pthread.h> (included above via -I) owns the pthread_*
 * names in this TU; stop glibc <sys/types.h> from also defining
 * its pthreadtypes through stdlib.h/ucontext.h. */
#ifndef _BITS_PTHREADTYPES_COMMON_H
#define _BITS_PTHREADTYPES_COMMON_H 1
#endif
#ifndef _BITS_THREAD_SHARED_TYPES_H
#define _BITS_THREAD_SHARED_TYPES_H 1
#endif
#include <stdlib.h>
#include <string.h>
#include <ucontext.h>
#endif

#define PT_FREE     0
#define PT_RUNNABLE 1
#define PT_ZOMBIE   2

struct pthread_tcb {
    unsigned char hw_sp;        /* offset 0: hardware SP at switch */
    unsigned char soft_lo;      /* 1..2: __rc0/__rc1 (soft SP) */
    unsigned char soft_hi;
    int err;                    /* 3..4 on the guest */
    void *tls;                  /* 5..6 on the guest */
    unsigned char tid;          /* 7 */
    unsigned char state;        /* 8 */
    unsigned char wchan_lo;     /* 9 */
    unsigned char join_tid;     /* 10 */
    unsigned char pad;          /* 11 */
    void *retval;               /* exit status */
    unsigned char *hw_slice;    /* guest: live page-1 slice image */
    unsigned char rc_spill[12]; /* guest: rc20..rc31 at switch (off 16) */
    pthread_start_fn start;
    void *arg;
#ifdef PTHREAD_HOST_SIM
    ucontext_t ctx;
    unsigned char *stack;
#endif
};

#ifndef PTHREAD_HOST_SIM
/* A2-3963/A2-3969: pthread_switch.s hardcodes TCB offsets (hw_sp 0,
 * soft_lo 1, soft_hi 2, hw_slice 14, rc_spill 16). Pin the guest
 * layout here so C and 65C02 asm can never silently drift. (Host-sim
 * layout differs: 64-bit pointers change every offset after pad.) */
_Static_assert(offsetof(struct pthread_tcb, hw_sp) == 0,
               "pthread_switch.s hw_sp offset drift");
_Static_assert(offsetof(struct pthread_tcb, soft_lo) == 1,
               "pthread_switch.s soft_lo offset drift");
_Static_assert(offsetof(struct pthread_tcb, soft_hi) == 2,
               "pthread_switch.s soft_hi offset drift");
_Static_assert(offsetof(struct pthread_tcb, hw_slice) == 14,
               "pthread_switch.s hw_slice offset drift");
_Static_assert(offsetof(struct pthread_tcb, rc_spill) == 16,
               "pthread_switch.s rc_spill offset drift");
_Static_assert(sizeof(struct pthread_tcb) == 32,
               "guest TCB must stay 32 bytes (8 x 32 B pool)");
#endif

#ifdef PTHREAD_HOST_SIM
#define PT_MAX 8
#else
#define PT_MAX PTHREAD_MAX_THREADS
#endif

static struct pthread_tcb pt_pool[PT_MAX];
static int pt_cur = -1;

/* Guest only: static soft-stack slices (2 KiB BSS, pulled only
 * when a program references pthread_create). Host: unused. */
#ifndef PTHREAD_HOST_SIM
static unsigned char pt_soft_stacks[PT_MAX][512];
static unsigned char pt_hw_slices[PT_MAX][256];
extern void _pthread_switch_asm(void);
extern unsigned char _pthread_soft_sp_get_lo(void);
extern unsigned char _pthread_soft_sp_get_hi(void);
struct pthread_tcb *_pthread_switch_cur;
struct pthread_tcb *_pthread_switch_next;
#endif

static void pthread_trampoline_common(int idx);

static int pt_find_runnable(int from)
{
    int i;
    for (i = 1; i <= PT_MAX; i++) {
        int j = (from + i) % PT_MAX;
        if (j != pt_cur && pt_pool[j].state == PT_RUNNABLE)
            return j;
    }
    return -1;
}

static void pt_ensure_main(void)
{
    if (pt_cur >= 0)
        return;
    pt_pool[0].state = PT_RUNNABLE;
    pt_pool[0].tid = 0;
    pt_pool[0].err = 0;
#ifndef PTHREAD_HOST_SIM
    /* Main thread slice/soft-SP MUST be seeded before the first
     * switch touches it (A2-1623 guest-smoke root cause fix). */
    pt_pool[0].hw_slice = pt_hw_slices[0];
    /* A2-3978: seed soft SP through symbolic __rc0/__rc1 asm helpers,
     * never raw ((volatile unsigned char *)0x0000) casts (UB). */
    pt_pool[0].soft_lo = _pthread_soft_sp_get_lo();
    pt_pool[0].soft_hi = _pthread_soft_sp_get_hi();
#endif
    pt_cur = 0;
}

#ifdef PTHREAD_HOST_SIM
static void pthread_platform_switch(int cur, int next)
{
    /* A2-3978: save/restore the REAL global errno around the switch
     * (stored in the outgoing TCB's err field). The counterpart call
     * on the other side performs the matching restore when this
     * thread is resumed. */
    pt_pool[cur].err = errno;
    pt_cur = next;
    errno = pt_pool[next].err;
    swapcontext(&pt_pool[cur].ctx, &pt_pool[next].ctx);
}

/* entry point handed to makecontext; idx is the TCB slot */
static void pthread_host_entry(int idx)
{
    pthread_trampoline_common(idx);
}
#else
static void pthread_platform_switch(int cur, int next)
{
    /* A2-3978: save/restore the REAL global errno (the __errno cell
     * libmaux syscalls write) in the TCB err field, exactly as the
     * host variant does. */
    pt_pool[cur].err = errno;
    _pthread_switch_cur = &pt_pool[cur];
    _pthread_switch_next = &pt_pool[next];
    pt_cur = next;
    errno = pt_pool[next].err;
    _pthread_switch_asm();
    /* Resumed here only when this thread is switched back; pt_cur
     * has been reset to our index by the switcher before the asm
     * restored our slice. Nothing below touches pt_cur. */
}
#endif

#ifndef EDEADLK
#define EDEADLK 35
#endif

static void pthread_trampoline_common(int idx)
{
    /* idx is only passed by the host makecontext entry; the guest
     * seeds a fake RTS to here, so the current TCB (set by the
     * switcher before the asm) is authoritative in both cases. */
    struct pthread_tcb *t;
    (void)idx;
    t = &pt_pool[pt_cur];
    void *r = t->start(t->arg);
    pthread_exit(r);
}

/* A2-3978: no _pthread_errno_ptr cell any more. `errno` is the
 * standard global; pthread_platform_switch saves it into the
 * outgoing TCB's err field and restores the incoming thread's. */

pthread_t pthread_self(void)
{
    pt_ensure_main();
    return &pt_pool[pt_cur];
}

int pthread_yield(void);
unsigned long pthread_spin_yields;
unsigned long pthread_poll_sleeps;

/* A2-3963/A2-3969/A2-3977 tick-deadline helpers (also exercised
 * host- and guest-side). Fixed-width uint32_t to match the kernel
 * ABI exactly: struct maux_tickinfo.ticks and maux_poll() deadline
 * are 32-bit absolute 60 Hz ticks (unsigned long on 65C02). Plain
 * 'unsigned' is 16-bit on LLVM-MOS and would truncate ti.ticks and
 * make the signed cast always non-negative (A2-3977 SDK-01). The
 * addition intentionally wraps: the kernel poll path (patch 0010,
 * procpoll.s) tests signed `(int32_t)(now - deadline) >= 0`, so a
 * wrapped deadline is still correct for any sleep well under 2^31
 * ticks. Clamping to UINT32_MAX would break that signed comparison
 * near the wrap, so wrapping is the safe behaviour here. */
uint32_t _pthread_sleep_deadline(uint32_t now, uint32_t ticks)
{
    return now + ticks;
}

int _pthread_deadline_reached(uint32_t now, uint32_t deadline)
{
    return (int)((int32_t)(now - deadline) >= 0);
}

/* A2-3938 poll sleep: empty mask never becomes ready, so SYS_POLL
 * returns when the absolute 60 Hz deadline passes; the kernel
 * scheduler owns the process meanwhile (0 kernel bytes). Any
 * error (no patch 0010, coop timer, EINTR) falls back to a yield
 * so older kernels and cmdsim keep working. A2-3977 EVID-01:
 * pthread_poll_sleeps counts only sleeps where maux_poll actually
 * succeeded; every fallback (including host sim, which has no
 * kernel poll) counts as a spin yield instead. */
static void pt_poll_sleep(unsigned ticks)
{
#ifdef PTHREAD_HOST_SIM
    (void)ticks;
    pthread_spin_yields++;
    pthread_yield();
#else
    {
        struct maux_tickinfo ti;
        if (ticks == 0)
            ticks = 2;
        if (maux_tick(&ti) == 0 &&
            maux_poll(0, _pthread_sleep_deadline((uint32_t)ti.ticks,
                                                 ticks)) >= 0) {
            pthread_poll_sleeps++;
            return;
        }
        pthread_spin_yields++;
        pthread_yield();
    }
#endif
}

int pthread_sleep_ticks(unsigned ticks)
{
    pt_poll_sleep(ticks ? ticks : 2);
    return 0;
}

/* Wait-loop step: yield to a rival fiber a few times (cheap, runs
 * the producer in-process), then poll-sleep the whole process. */
static void pt_wait_step(unsigned *spins)
{
    if ((++*spins & 7u) == 0) {
        pt_poll_sleep(2);
    } else {
        pthread_spin_yields++;
        pthread_yield();
    }
}

/* A2-4082 (GH #75): runnable fiber count for <pthread_wait.h> idle
 * aggregation (main counts once pthreads are in use). Compiled only into
 * the opt-in libmaux_wait.a variant (and host sim) so libmaux.a's
 * pthread.o -- and every LC build ID hashed from it -- stays unchanged. */
#if defined(PTHREAD_WAIT_NLIVE) || defined(PTHREAD_HOST_SIM)
int _pthread_nlive(void)
{
    int i, n = 0;
    pt_ensure_main();
    for (i = 0; i < PT_MAX; i++)
        if (pt_pool[i].state == PT_RUNNABLE)
            n++;
    return n;
}
#endif

int pthread_yield(void)
{
    int next;
    pt_ensure_main();
    next = pt_find_runnable(pt_cur);
    if (next < 0)
        return 0;
    pthread_platform_switch(pt_cur, next);
    return 0;
}

int pthread_create(pthread_t *thread, const void *attr,
                   pthread_start_fn start, void *arg)
{
    int i;
    (void)attr;
    pt_ensure_main();
    for (i = 1; i < PT_MAX; i++)
        if (pt_pool[i].state == PT_FREE)
            break;
    if (i >= PT_MAX || start == NULL)
        return ENOMEM;
    pt_pool[i].tid = (unsigned char)i;
    pt_pool[i].state = PT_RUNNABLE;
    pt_pool[i].err = 0;
    pt_pool[i].tls = NULL;
    pt_pool[i].retval = NULL;
    pt_pool[i].start = start;
    pt_pool[i].arg = arg;
    pt_pool[i].join_tid = 0;
#ifdef PTHREAD_HOST_SIM
    pt_pool[i].stack = (unsigned char *)malloc(65536);
    if (pt_pool[i].stack == NULL) {
        pt_pool[i].state = PT_FREE;
        return ENOMEM;
    }
    getcontext(&pt_pool[i].ctx);
    pt_pool[i].ctx.uc_stack.ss_sp = pt_pool[i].stack;
    pt_pool[i].ctx.uc_stack.ss_size = 65536;
    pt_pool[i].ctx.uc_link = NULL;
    makecontext(&pt_pool[i].ctx, (void (*)(void))pthread_host_entry, 1, i);
#else
    /* Seed soft SP at the top of this thread's slice and a fake
     * hardware frame whose RTS lands in the trampoline. The slice
     * image is indexed by absolute page-1 offset. */
    {
        unsigned short top = (unsigned short)(void *)pt_soft_stacks[i];
        unsigned short tramp = (unsigned short)(void *)pthread_trampoline_common;
        pt_soft_stacks[i][0] = 0;
        pt_pool[i].hw_slice = pt_hw_slices[i];
        pt_pool[i].soft_lo = (unsigned char)(top + 500);
        pt_pool[i].soft_hi = (unsigned char)((top + 500) >> 8);
        pt_pool[i].hw_sp = 0xFD;
        pt_hw_slices[i][0xFE] = (unsigned char)(tramp - 1);
        pt_hw_slices[i][0xFF] = (unsigned char)((tramp - 1) >> 8);
    }
#endif
    if (thread != NULL)
        *thread = &pt_pool[i];
    return 0;
}

void pthread_exit(void *retval)
{
    int next;
    pt_ensure_main();
    pt_pool[pt_cur].retval = retval;
    pt_pool[pt_cur].state = PT_ZOMBIE;
    next = pt_find_runnable(pt_cur);
    if (next < 0) {
#ifdef PTHREAD_HOST_SIM
        abort();
#else
        /* A2-3963: a sole-thread program exiting must terminate the
         * process cleanly, not hang in an empty loop. */
        _exit(0);
#endif
    }
    pthread_platform_switch(pt_cur, next);
    /* A zombie is never switched back to. */
    for (;;) { }
}

int pthread_join(pthread_t thread, void **retval)
{
    struct pthread_tcb *t = (struct pthread_tcb *)thread;
    pt_ensure_main();
    /* A2-3978: self-join can never complete; fail immediately even
     * when another runnable thread exists. */
    if (t == &pt_pool[pt_cur])
        return EDEADLK;
    if (t == NULL || t->state == PT_FREE)
        return ESRCH;
    {
        unsigned spins = 0;
    while (t->state != PT_ZOMBIE) {
        if (pt_find_runnable(pt_cur) < 0)
            return EDEADLK; /* A2-3963: *retval untouched on EDEADLK */
        pt_wait_step(&spins);
    }
    }
    if (retval != NULL)
        *retval = t->retval;
    t->state = PT_FREE;
    t->start = NULL;
#ifdef PTHREAD_HOST_SIM
    free(t->stack);
    t->stack = NULL;
#endif
    return 0;
}

/* --- Phase 2: spin-yield mutex --- */

int pthread_mutex_init(pthread_mutex_t *mutex, const void *attr)
{
    (void)attr;
    if (mutex == NULL)
        return EINVAL;
    mutex->locked = 0;
    return 0;
}

int pthread_mutex_trylock(pthread_mutex_t *mutex)
{
    if (mutex == NULL)
        return EINVAL;
    if (mutex->locked)
        return EBUSY;
    mutex->locked = 1;
    return 0;
}

int pthread_mutex_lock(pthread_mutex_t *mutex)
{
    if (mutex == NULL)
        return EINVAL;
    /* Cooperative atomicity: check-and-set cannot be preempted
     * here because rivals run only when we yield, and we yield
     * only after observing locked==1. */
    pt_ensure_main();
    {
        unsigned spins = 0;
        while (mutex->locked) {
            /* A2-3963: if we are the only runnable thread (every
             * rival is blocked, zombie or free) nobody can unlock
             * for us; fail with EDEADLK instead of spinning forever
             * (this also catches same-thread relock). */
            if (pt_find_runnable(pt_cur) < 0)
                return EDEADLK;
            pt_wait_step(&spins);
        }
    }
    mutex->locked = 1;
    return 0;
}

int pthread_mutex_unlock(pthread_mutex_t *mutex)
{
    if (mutex == NULL)
        return EINVAL;
    mutex->locked = 0;
    return 0;
}

int pthread_mutex_destroy(pthread_mutex_t *mutex)
{
    if (mutex == NULL)
        return EINVAL;
    return mutex->locked ? EBUSY : 0;
}

/* --- Phase 2: generation-counter cond (lost-wakeup-safe) --- */

int pthread_cond_init(pthread_cond_t *cond, const void *attr)
{
    (void)attr;
    if (cond == NULL)
        return EINVAL;
    cond->generation = 0;
    return 0;
}

int pthread_cond_wait(pthread_cond_t *cond, pthread_mutex_t *mutex)
{
    unsigned short gen;
    if (cond == NULL || mutex == NULL)
        return EINVAL;
    /* Snapshot BEFORE releasing the mutex: a signal that lands
     * between snapshot and unlock still bumps the generation, so
     * the loop below cannot miss it (no lost wakeup). Spurious
     * wakeups (generation changed by a broadcast meant for others)
     * are POSIX-permitted; callers re-test their predicate. */
    gen = cond->generation;
    pthread_mutex_unlock(mutex);
    {
        unsigned spins = 0;
        while (cond->generation == gen) {
            if (pt_find_runnable(pt_cur) < 0) {
                /* A2-3963: POSIX invariant - cond_wait returns with
                 * the mutex held. Re-acquire before EDEADLK; with no
                 * other runnable thread that relock cannot block on
                 * a runnable rival (it can only fail EDEADLK again
                 * if a blocked/zombie thread holds it, in which case
                 * spinning would never return either). */
                (void)pthread_mutex_lock(mutex);
                return EDEADLK;
            }
            pt_wait_step(&spins);
        }
    }
    return pthread_mutex_lock(mutex); /* re-acquire before return */
}

int pthread_cond_signal(pthread_cond_t *cond)
{
    if (cond == NULL)
        return EINVAL;
    /* A2-3978: bump only. Yielding here would bounce the lock back
     * and forth; the waiter runs cleanly when the signaler unlocks
     * or next yields/blocks. */
    cond->generation++;
    return 0;
}

int pthread_cond_broadcast(pthread_cond_t *cond)
{
    return pthread_cond_signal(cond);
}

int pthread_cond_destroy(pthread_cond_t *cond)
{
    (void)cond;
    return cond == NULL ? EINVAL : 0;
}

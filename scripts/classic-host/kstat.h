/* A2-876 host tests: the kstat calls who and w make, over a process table in
 * $A2_PS: one "slot pid parent state cpu command" line per process. */
#ifndef CLASSIC_HOST_KSTAT_H
#define CLASSIC_HOST_KSTAT_H
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAUX_PCB_UNUSED 0
#define MAUX_PCB_ZOMBIE 4

struct maux_pstat { unsigned char pid, state, wchan, bank, parent, exitstat; };
struct maux_kstat_proc { unsigned long cpu_ticks; };
struct maux_kstat_sys { unsigned long ticks, idle_ticks; };
struct maux_tickinfo { unsigned char mode; unsigned long ticks; };

static int fake_row(unsigned char slot, unsigned *pid, unsigned *parent,
                    unsigned *state, unsigned long *cpu, char *cmd)
{
    FILE *f = fopen(getenv("A2_PS"), "r");
    unsigned s;
    int found = 0;

    while (f && !found &&
           fscanf(f, "%u %u %u %u %lu %63[^\n]", &s, pid, parent, state, cpu,
                  cmd) == 6)
        found = s == slot;
    if (f)
        fclose(f);
    return found;
}

static int maux_pstat(unsigned char slot, struct maux_pstat *out)
{
    unsigned pid, parent, state;
    unsigned long cpu;
    char cmd[64];

    memset(out, 0, sizeof *out);
    if (fake_row(slot, &pid, &parent, &state, &cpu, cmd)) {
        out->pid = (unsigned char)pid;
        out->parent = (unsigned char)parent;
        out->state = (unsigned char)state;
    }
    return 0;
}
static int maux_kstat_proc(unsigned char slot, struct maux_kstat_proc *out)
{
    unsigned pid, parent, state;
    char cmd[64];

    return fake_row(slot, &pid, &parent, &state, &out->cpu_ticks, cmd) ? 0 : -1;
}
static int maux_pstat_cmd(unsigned char slot, char *buf, unsigned n)
{
    unsigned pid, parent, state;
    unsigned long cpu;
    char cmd[64];

    if (!fake_row(slot, &pid, &parent, &state, &cpu, cmd))
        return -1;
    snprintf(buf, n, "%s", cmd);
    return 0;
}
static int maux_kstat_sys(struct maux_kstat_sys *out)
{
    out->ticks = 100000;
    out->idle_ticks = 93000;
    return 0;
}
static int maux_tick(struct maux_tickinfo *out)
{
    out->mode = 1;
    out->ticks = 7380UL * 60;       /* up 2:03 */
    return 0;
}
#endif

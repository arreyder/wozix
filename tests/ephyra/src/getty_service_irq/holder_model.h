/* Transcription of ssc_net_holder() from apps/maux/ssc_slot.h (A2-1252). */
#ifndef A2_GIA_HOLDER_MODEL_H
#define A2_GIA_HOLDER_MODEL_H
#include <kstat.h>
#include "pgrep_core.h"
static int ssc_net_holder(void)
{
    struct maux_pstat st;
    char cmd[64], name[16];
    int i, me = (int)getpid();
    for (i = 0; i < MAUX_PCB_MAX; i++) {
        if (maux_pstat((unsigned char)i, &st) < 0 || st.state == MAUX_PCB_UNUSED)
            continue;
        if ((int)st.pid == me)
            continue;
        if (maux_pstat_cmd((unsigned char)i, cmd, sizeof cmd) < 0)
            continue;
        pg_name(cmd, name, sizeof name);
        if (!strcmp(name, "netd") || !strcmp(name, "pppnetd"))
            return st.pid;
    }
    return 0;
}
#endif

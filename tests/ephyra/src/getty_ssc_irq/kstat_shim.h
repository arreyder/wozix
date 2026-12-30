/* A2-1271 getty_ssc_irq: the kstat.h surface the extracted
 * ssc_net_holder() needs. The real <kstat.h> is a maux SDK header; the
 * struct layout and the two constants are copied verbatim from it
 * (sdk/maux/include/kstat.h). */
#ifndef GIR_KSTAT_SHIM_H
#define GIR_KSTAT_SHIM_H

#define MAUX_PCB_MAX      48
#define MAUX_PCB_UNUSED   0

struct maux_pstat {
    unsigned char pid;
    unsigned char state;
    unsigned char wchan;
    unsigned char bank;
    unsigned char parent;
    unsigned char exitstat;
};

int maux_pstat(unsigned char slot, struct maux_pstat *out);
int maux_pstat_cmd(unsigned char slot, char *buf, unsigned buflen);

#endif

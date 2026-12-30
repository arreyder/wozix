#ifndef KSTAT_H
#define KSTAT_H
#define MAUX_PCB_MAX      48
#define MAUX_PCB_UNUSED   0
struct maux_kstat_sys { unsigned short banks_total; };
struct maux_pstat { unsigned char pid; unsigned char state; unsigned char wchan; unsigned char bank; unsigned char parent; unsigned char exitstat; };
int maux_kstat_sys(struct maux_kstat_sys *out);
int maux_pstat(unsigned char slot, struct maux_pstat *out);
int maux_pstat_cmd(unsigned char slot, char *buf, unsigned buflen);
#endif

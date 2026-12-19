/* Host shim for <kstat.h>: the only field the A2-1246 boot predicate reads
 * (maux_kstat_sys().banks_total). A2-1259. */
#ifndef KSTAT_H
#define KSTAT_H
struct maux_kstat_sys {
    unsigned short banks_total;
};
int maux_kstat_sys(struct maux_kstat_sys *st);
#endif

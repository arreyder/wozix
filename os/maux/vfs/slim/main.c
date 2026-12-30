/* main.c -- 65C02 size-measurement harness for the slim VFS (A2-1113).
 *
 * Reads (never calls) every entry in sv_table (slim_vfs.c) through a
 * volatile pointer, keeping exactly the slim surface alive under
 * --gc-sections without per-call harness overhead distorting RO-vs-RW
 * deltas. This proves linkage only; execution proof is the HOST test
 * (slim_host_test.c). Returns 0 so mos-sim smoke runs complete.
 */
#include "slim_vfs.h"

/* One fs instance: its bss (1-zone cache + superblock state, ~1.1 KB
 * with MX_CACHE_SLOTS=1) is real runtime footprint the budget must pay. */
static mx_fs_t fs;

int main(void)
{
    volatile const sv_generic_fn *t = sv_table;
    uint16_t i, acc = ((volatile mx_fs_t *)&fs)->s_magic;
    for (i = 0; i < sv_table_len; i++)
        acc = (uint16_t)(acc + (uint16_t)(uintptr_t)t[i]);
    return acc == 0;
}

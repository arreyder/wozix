/* placement_root.c -- production-shaped roots for the Wozix-128 segment
 * placement link (A2-1120): the sw128_t instance the
 * kernel would own, plus the API pointer table. No harness code: this is
 * what the placement link sizes. sw.buf is the $0800 SmartPort bounce (A2-1201:
 * the C Minix core and its wz_fs cache slot are gone). */
#include "swap128.h"
#include "wozix_glue.h"

sw128_t wz_sw;
/* wz_slab (256 B Main-RAM bounce buffer) is defined in wozix_glue.c. */

/* wz_api_table removed (A2-1159): entry points are kept by
 * -u flags in the links and by wz_boot_register references. */



/* KSEG_CALL-style trampoline stub (counted in the flat segment): the real
 * kernel reaches KSEG-resident sw128_store through a flat stub like this. */
__attribute__((used)) void wz_kseg_store_trampoline(void)
{
    ((void (*)(void))sw128_store)();
}

/* ls -- the POSIX-style long listing under its usual name (A2-1637).
 *
 * The C implementation (with the timezone-aware -l column) lives in lsx.c,
 * which also ships as /bin/lsx.  The direct-boot workstation image stages
 * this source as /bin/ls, so `ls -l` shows local time; the native assembly
 * `ls` keeps its device heuristics on images that prefer it.  Keep the two
 * names in lockstep: edit lsx.c (this file is only the program name).
 */
#define LSX_PROG "ls"
#include "lsx.c"

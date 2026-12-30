/* free_core.h -- the user-visible memory-map labels free prints (A2-1616).
 *
 * Pure, so apps/maux/free_host_test.c pins the wording on the HOST: direct
 * boot Wozix fills MainRAM with the flat kernel plus the VFS and the
 * drivers, not with a ProDOS MLI image.  The old "kernel flat + ProDOS MLI
 * + video/io" line described the pre-Direct-Wozix boot and was the last
 * stale ProDOS MLI runtime label in the shipped tools (A2-1616 audit:
 * iostat's prodos-mli row names the kernel's mli_reads/mli_writes counters
 * exactly, so it stays). */
#ifndef FREE_CORE_H
#define FREE_CORE_H

#define FREE_MAINRAM_LINE \
    "MainRAM:  64 KiB fixed (kernel flat + VFS/drivers + video/io)\n"

#endif /* FREE_CORE_H */

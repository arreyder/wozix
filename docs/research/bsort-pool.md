# bsort: sorting files bigger than a process, with the data pool

`apps/maux/bsort.c`: external merge sort. Phase 1 fills a main-memory run
buffer (~12-13 KB of the process's 64 KiB), sorts it (pointer array +
qsort) and stores the run in pool memory (`bankmem.h`, local maux patch
0004). Phase 2 merges up to 28 runs with a 256-byte buffer each. `-T` puts
the runs in a temporary file instead: same program, so pool vs disk is the
only variable. Byte-order comparison (GNU `sort` with `LC_ALL=C`).

## Correctness

- difftest `tests/diff/bsort.json`: 16/16 PASS vs GNU sort 9.7 (cc65 and
  LLVM-MOS builds; in-memory, pool, `-T`, `-r`, empty, stdin, missing file;
  the multi-run cases use a 31 KB, 1,200-line file = 3 runs).
- 154 KB / 6,000 lines (`benchmarks/fixtures/words6k.txt`, 12 runs):
  output of the pool run and of the `-T` run read back from the disk image,
  both byte-identical to `LC_ALL=C gnusort` (checked 2026-11-30).
- Emu case `maux-bsort` (31 KB through the pool, compared with a Go sort).

## Measurements (MAME, maux + patch 0004, 128-bank model; 60 Hz ticks)

154 KB input, LLVM-MOS build, after the fixes below:

| run storage | read + make runs | merge + output | total |
|---|---|---|---|
| data pool | 4,003 ticks (67 s) | 8,989 ticks (150 s) | 217 s |
| temp file (`-T`, MAME's a2sd SmartPort card) | 4,385 ticks | 9,805 ticks | 236 s |

The pool is 8-9% faster here because MAME's SD-card SmartPort is fast and
CPU work dominates; on slower storage the gap should grow (unmeasured).
cc65 build, same input: 9,779 + 17,968 ticks (2.1x slower than LLVM-MOS).

What the first measurements exposed (each fixed and re-measured):

| finding | effect |
|---|---|
| LLVM-MOS libc's default heap limit is 4 KiB (weak `__heap_default_limit`) | `malloc(14000)` failed; the SDK link script now gives the heap everything up to a 2 KiB stack |
| one maux WRITE (a ProDOS MLI call) per output line through stdio | merge 13,096 -> 8,989 ticks (-31%) with a 2 KiB output block |
| SDK `rw.c` tty translation counted in an `unsigned char`: with a 256-byte chunk it wrapped and dropped data | output truncated at 17 KB; fixed (a latent bug the old 64-byte chunk hid) |
| LLVM-MOS programs got the minimal stdio unless they used `fopen`: `stderr` went to fd 1 | statistics appeared inside redirected output; the driver now always links the full stdio (+1.6 KB) |

## Profile-driven optimisation (31 KB input, LLVM-MOS, `make profile PROG=maux-bsort`)

The profile showed per-byte overhead, not merge logic or pool I/O:
`getb` ~289 cycles per byte, the SDK's tty `write` ~193 cycles per byte,
`readfd` ~110. Two changes, each re-checked against a byte-order sort:

| change | merge phase (ticks) |
|---|---|
| before | 1,525 |
| merge copies a record out of the run buffer with memcpy, not getb per byte | 1,095 (-28%) |
| SDK `write`: 255-byte chunks with an 8-bit index instead of 16-bit counters | 827 (-24%; -46% total) |

The SDK change speeds up stdout for every LLVM-MOS program.

## Limits

One merge pass (28 runs, about 360 KB of input); lines up to 255 bytes;
merge picks the minimum by linear scan (a heap would cut compares from k
to log k per line); the pool must be empty enough for all runs (it takes
every free bank).

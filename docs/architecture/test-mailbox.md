# Test mailbox ($0300-$037F)

Test programs report results in main RAM so a harness can read them
without OCR: MAME's Lua harness today, the resident serial monitor on the
physical machine later. $0300-$03CF is free to ProDOS system programs; we use
128 bytes.

| offset | size | field |
|---:|---:|---|
| $00 | 4 | magic `A2LB` |
| $04 | 1 | state: 1 = running, 2 = done |
| $05 | 1 | on-target failure count (self-checks: asm vs C, sieve = 97) |
| $06 | 1 | number of bench entries (0 for non-bench programs) |
| $07 | 1 | toolchain: 1 asm (ca65), 2 cc65, 3 LLVM-MOS |
| $08 | ... | non-bench: printable ASCII payload (program name), e.g. `HELLO` |
| $08 + 12k | 12 | bench entry k: kernel id, impl (0 C / 1 asm), cksum LE16, cycles LE32 ($FFFFFFFF none, $FFFFFFFE overflow), hw stack, sw stack LE16, reserved |
| $7C | 1 | timing mark: kernel k writes 2k+1 before and 2k+2 after its timed region |

Timing marks are timestamped by a MAME write tap (`emulator/mame/harness.lua`)
and converted to cycles at 1,021,800 Hz (MAME's apple2ee CPU clock). They
include the timer-probe overhead; compare against the `null` kernel row.

Kernel ids: 0 null, 1 arith, 2 sieve, 3 str, 4 copy. Decoder:
`internal/bench.DecodeMailbox`.

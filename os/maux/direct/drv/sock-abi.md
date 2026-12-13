# Socket driver ABI (A2-982)

What a driver implements so that the kernel's socket descriptors (patch `0015`,
`<ksock.h>`) work on its hardware. `w5100.drv` is the first; `cogs.drv` plugs
in the same way.

## The page

`$E0C0-$E0FF` of main Language Card RAM. Every boot clears it (`__init` copies
a zero-padded page with `COPYIN_LC`), so a hook left by an earlier boot cannot
survive.

| address | bytes | meaning |
|---|---|---|
| `$E0E0` | 2 | caller's buffer address |
| `$E0E2` | 1 | caller's RamWorks bank |
| `$E0E3` | 2 | bytes asked for; on return, bytes moved |
| `$E0E5` | 2 | local port, network order (0: the driver picks) |
| `$E0E7` | 4 | peer IPv4 address |
| `$E0EB` | 2 | peer port, network order |
| `$E0ED` | 1 | 1 TCP, 2 UDP |
| `$E0EE-$E0F3` | 6 | the kernel's (socket in hand, OFT entry, backoff) |
| `$E0FE` | 2 | **the hook**: the driver's entry, 0 = none |

A driver's init stores its entry at `$E0FE` if it found its hardware and the
hook is still 0.

## The call

`jsr` through the hook with `A` = operation, `X` = socket (0-3). Interrupts are
masked, `ALTZP`, `RAMRD` and `RAMWRT` are main, the card reads and writes.
Carry clear: success. Carry set: `A` is the error byte the system call returns.
The driver may change `A`, `X`, `Y`, the flags and `$C073`; it must leave
`RAMRD`, `RAMWRT` and `80STORE` as it found them and use no zero page.

| A | operation | in | out |
|---|---|---|---|
| 0 | STAT | X = socket | A = status bits |
| 1 | OPEN | X = mask of the sockets the kernel holds; the block | A = the socket taken |
| 2 | READ | X = socket; buffer, bank, length | length = moved, 0 = end of stream |
| 3 | WRITE | X = socket; buffer, bank, length | length = moved |
| 4 | CLOSE | X = socket | |

Status bits: `$01` IN (a read would not wait), `$02` OUT, `$04` HUP, `$08` ERR,
`$10` connected, `$20` timed out.

Errors: `$E4` would wait (the kernel sleeps and calls again, or `EAGAIN`),
`$E1` bad buffer or datagram too long, `$E5` the peer is gone, `$27` the
connection failed, `$E9` no socket free. With no driver the kernel answers
`$2F` (`ENODEV`).

## Rules

- The buffer must lie in `$0200-$BFFF`. Copy straight into the caller's bank:
  bank in `$C073`, `80STORE` off, `RAMWRT` or `RAMRD` auxiliary only around the
  copy. Code and variables stay in the Language Card, which neither moves.
- Bound a call. `w5100.drv` moves at most 512 bytes (about 11 ms with
  interrupts off).
- Never block: answer "would wait". The kernel retries on a timer (1, 2, 4 ...
  16 ticks); no interrupt handler calls the driver.
- CLOSE must free the socket whatever the chip says. The kernel calls it from
  system calls only: a killed process's sockets close when it is reaped.
- A program that pokes the chip itself must keep interrupts off around each
  address-then-data sequence, as `w5100ctl` does: another process's socket call
  moves the address register.

## For `cogs.drv`

It has to move: `w5100.drv` is now 3,042 B and ends near `$ECE2`, past the
`$E800` that A2-949 links `cogs.drv` at. `$ED00` or higher fits its 1,891 B.
Only one driver holds the hook, and the loader takes drivers in directory order,
each above the last.

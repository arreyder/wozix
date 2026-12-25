# Socket driver ABI (A2-982, A2-986)

What a driver implements so that the kernel's socket descriptors (patch `0015`,
`<ksock.h>`) work on its hardware. `w5100.drv` implements it; `cogs.drv` takes
the same hook and implements nothing yet.

## The page

`$E0C0-$E0FF` of main Language Card RAM. Every boot clears it (`__init` copies
the staged page with `COPYIN_LC`), so a hook left by an earlier boot cannot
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
| `$E0EE-$E0F7` | 10 | the kernel's (handle in hand, OFT entry, a backoff per handle) |
| `$E0F8-$E0F9` | 2 | active bulk IRQ window: auxiliary bank and mapping |
| `$E0FA` | 1 | `SK_MODE` (A2-3525): kernel listener control, 0 normally; see below |
| `$E0FE` | 2 | **the hook**: the driver's entry, 0 = none |

A driver's init stores its entry at `$E0FE` if it found its hardware and the
hook is still 0.

## The call

`jsr` through the hook with `A` = operation, `X` = handle. A handle is the
driver's: 0-3 a socket, 4-7 a listener. Interrupts are masked, `ALTZP`, `RAMRD`
and `RAMWRT` are main, the card reads and writes. Carry clear: success. Carry
set: `A` is the error byte the system call returns. The driver may change `A`,
`X`, `Y`, the flags and `$C073`; it must leave `RAMRD`, `RAMWRT` and `80STORE`
as it found them and use no zero page. The driver keeps track of which sockets
are held.

| A | operation | in | out |
|---|---|---|---|
| 0 | STAT | X = handle | A = status bits (a listener: IN when a connection waits) |
| 1 | OPEN | the block | A = the socket |
| 2 | READ | X = socket; buffer, bank, length | length = moved, 0 = end of stream |
| 3 | WRITE | X = socket; buffer, bank, length | length = moved |
| 4 | CLOSE | X = handle | |
| 5 | LISTEN | the block's local port, not 0 | A = the listener |
| 6 | ACCEPT | X = listener | A = the socket of a connection |

## Listener control (`$E0FA`, A2-3525)

The kernel sets `SK_MODE` before a listener call and never relies on the driver
remembering it:

- **0** normal: LISTEN arms the listener; ACCEPT accepts and re-arms a new
  listening socket (matching the pre-A2-3525 behaviour).
- **nonzero on LISTEN** no auto-arm: create a bounded/deaf listener (the
  driver records it but leaves no physical socket armed).
- **nonzero on ACCEPT** accept without re-arm (the kernel also uses this for a
  legacy `SYS_NET` ACCEPT on a claimed listener): on success the existing
  listening socket becomes the connected socket and the listener stays deaf
  until an explicit arm.
- **2 on STAT** arm the listener: idempotent if a socket is already armed;
  otherwise allocate a physical listener. The kernel checks the socket quota
  before asking for this.
- **3 on STAT** disarm the listener: close its physical socket while keeping
  the descriptor/directory entry; a later mode-2 STAT arms it again.

`SK_MODE` is one global byte, so no other process may make a socket call
while it is nonzero. None can:

- every syscall enters with I set (`src/kernel/ffpage.s`, `FFP_SYSC_ENT`:
  `php` / `sei`), and `SYS_NET` sets and clears `SK_MODE` inside one call
  (`ksockctl.s`, `SK_SYS`: `stz KSK_MODE` on entry and at every return);
- the driver's `sk_entry` runs with `cli`, but an interrupt taken there goes
  through `BULK_IRQ` (`bulkio.s`, `irq`) to `MAIN_IRQ_SHIM` (`timer.s`),
  which counts the tick and runs its hook and never calls `SCH_TICK`: the
  task switch waits for the syscall to exit;
- no interrupt handler calls the driver.

Code that sleeps or yields inside `SK_SYS`, or switches tasks from a
main-context interrupt, breaks this and must give the mode its own owner.

A mode-0 driver call is the legacy path. Drivers that do not know `$E0FA`
ignore it and behave as mode 0.

Status bits: `$01` IN (a read, or accept, would not wait), `$02` OUT, `$04` HUP,
`$08` ERR, `$10` connected, `$20` timed out.

Errors: `$E4` would wait (the kernel sleeps and calls again, or `EAGAIN`; from
ACCEPT always `EAGAIN`, and the SDK waits with `poll`), `$E1` bad buffer, bad
handle for the operation, or datagram too long, `$E5` the peer is gone, `$27`
the connection failed, `$E9` no socket or listener free, `$E2` not implemented.
With no driver the kernel answers `$2F` (`ENODEV`).

## Rules

- The buffer must lie in `$0200-$BFFF`. Copy straight into the caller's bank:
  bank in `$C073`, `80STORE` off, `RAMWRT` or `RAMRD` auxiliary only around the
  copy. Code and variables stay in the Language Card, which neither moves.
- Bound a call. `w5100.drv` moves at most 512 bytes for TCP, and one whole
  UDP datagram up to 2048 bytes (A2-1296: a2flash DATA is 1034; the chip's
  2 KiB socket ring bounds what can be queued). A UDP read points the
  socket's destination registers at the datagram's sender, so a write
  replies to whoever sent last, not only to the peer given at open.
  `w5100.drv` is resident at `$E200` and must end by `$F000` (`cogs.drv`'s
  page; `build-direct-drivers.sh` enforces it): at 3,582 B it has 2 bytes
  of size headroom, so prefer register tricks over new storage. It keeps exclusive
  ownership of its indirect pointer and scratch across each call. IRQs run
  during the copy through the Main IRQ path, which defers task switches and
  restores the active bank and mapping. The socket and diagnostic entries
  share the ownership guard.
- Never block: answer "would wait". The kernel retries on a timer (1, 2, 4 ...
  16 ticks); no interrupt handler calls the driver.
- CLOSE must free the socket whatever the chip says. The kernel calls it from
  system calls only: a process killed through `SYS_KILL` closes all of its
  descriptors in that syscall, before its parent reaps it; a tick-context
  death (`^C` or a user BRK) closes them when the process is reaped.
- A program that pokes the chip itself must keep interrupts off around each
  address-then-data sequence, as `w5100ctl` does: another process's socket call
  moves the address register.

## Who has the hook

Drivers load in link-address order, and the first that finds its hardware takes
a free hook: `w5100.drv` (`$E200`) before `cogs.drv` (`$F000`). A machine with
both uses the W5100. There is no second table: a socket belongs to one driver,
and `cogs.drv` has no socket operations yet (it answers `ENOSYS`).

## Listeners on the W5100

The chip has no accept queue: a socket in `LISTEN` becomes the connection. So a
listener is a port and whichever socket is listening for it. ACCEPT hands that
socket to the caller and listens on another free one; with none, the listener is
deaf until a later STAT or ACCEPT finds a socket that is closed, or whose data
has all been acknowledged. A handshake that fails puts the socket back to
listening. A2-3525 adds explicit arm/disarm and no-auto-arm via `SK_MODE`;
an arm request while a socket is already armed is idempotent and frees
nothing. `w5100.drv` is 3,582 B and ends near `$EFFE`.

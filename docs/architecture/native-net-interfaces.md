# Native networking under maux: minimal kernel interfaces

Status: **proposed integration contract** (2026-12-01,
`integration/maux-system`). Answers the handoff questions in
[native-packet-adapter.md](native-packet-adapter.md) §"Handoff
boundaries". The evidence classes and measurements are in
[netd-evaluation.md](../integration/netd-evaluation.md). Nothing here is
implemented yet. Syscall numbers come from the ranges in
[syscalls.md](syscalls.md).

## 0. Principles

1. **One owner of the packet core.** Agent 1's core is a single
   non-reentrant instance. Exactly one execution context calls
   `net_input` and `net_tick`.
2. **No asynchronous copies into process banks.** An interrupt handler
   writes only to main-memory rings it owns. Bytes reach a process
   bank only inside that process's own system call. A process that
   exits with I/O outstanding therefore can't have its freed bank
   written later.
3. **Every request completes exactly once**, including on cancel,
   device reset and process exit (the VirtIO-65 rule, tested in
   `internal/vio65`).
4. **Small, numbered, multiplexed calls.** One dispatch entry per family
   with an op byte, as `SYS_POOL`, `SYS_NET` and `SYS_KSTAT` already do.

## 1. Execution context for the packet core

| Question from Agent 1 | Answer |
|---|---|
| Core-owned execution context | a long-lived process, `netd`, started by init or the shell; its own bank; built with the maux cc65 SDK (the core is ca65 code) |
| Five zero-page bytes | `netd`'s private zero page (every process bank has its own ZP and stack). Declare them in the SDK link's ZEROPAGE segment; no kernel ZP is used |
| Resident packet and work queues | in `netd`'s bank; optional extra buffers from `SYS_POOL` banks. The kernel keeps only device rings (§2) and socket rings (§4) |
| Monotonic time | `SYS_TICK` (60 Hz). `net_tick` wants deciseconds: pass `ticks / 6`, carry the remainder. **Caveat:** ticks are lost while interrupts are masked; a `fork` was measured stopping the clock for about 1.5 s (§5) |
| Safe sleep and wake | `SYS_DEVQ` WAIT (§2) blocks until any of device completion, socket activity or deadline |
| Process exit notification | the kernel's final close of a socket fd marks it closed and wakes `netd` (§4.3) |
| Bank switching rules | `netd` never writes `$C073` or RAMRD/RAMWRT itself; all cross-bank movement is a kernel copy inside a syscall |

The service-process choice is provisional; netd-evaluation.md compares
it with the alternatives using measured costs.

## 2. Buffered device queue: `SYS_DEVQ` (proposed number 40)

One minimal abstraction for every link that buffers, so the same
`netd` code drives:
- the SSC (receiver-paced);
- Uthernet frames;
- an A2Pico FIFO (VirtIO-65 V2);
- later asynchronous request/completion devices.

It is the VirtIO-65 request/completion model expressed as a system
call.

| Op | Arguments | Result |
|---|---|---|
| `OPEN` | device number, wanted features | handle, negotiated features, queue depth, MTU |
| `SUBMIT` | handle, tag, flags (`RX`/`TX`), buffer in caller's bank, length | accepted, or `EAGAIN` when the queue is full (backpressure) |
| `WAIT` | handle, event mask, deadline in ticks | ready events: completion, socket activity, deadline |
| `REAP` | handle, record buffer, max records | completions `{tag, status, length}`; RX data is copied into the caller's buffer **here**, in the caller's syscall |
| `CANCEL` | handle, tag | the request later completes as `CANCELLED` if it had not started |
| `CLOSE` | handle | outstanding requests complete as `CANCELLED`; the device is released |
| `STAT` | handle | bytes, frames, errors, overruns, queue high-water marks (for `netstat`/`iostat`) |

**Backends.** Each is a small driver with the same entry points:
`open`, `submit`, `poll`/`isr`, `reap`, `cancel`, `reset`, `stat`.

| Backend | RX path | TX path | Notes |
|---|---|---|---|
| SSC (first) | the 0005 ISR fills the main-memory ring; the driver frames packets (SLIP-like, CRC) and completes RX requests | polled TDRE writes in the submitting syscall, bounded per call | must keep receiver pacing: one-byte 6551 |
| Uthernet CS8900A | frame-at-a-time from card RAM, polled on tick or IRQ | write frame to card | chip identity to be confirmed on hardware |
| Uthernet II W5100 MACRAW | 16 KB card buffer | card buffer | removes the 6551 loss problem |
| A2Pico FIFO / VirtIO-65 V2 | `$C0nX` registers + `$C800` window, `/IRQ` | same | measured 12–15 cycles/byte to any bank |

**Reset:** a device reset completes every outstanding request with
`RESET`; `netd` turns that into connection resets.

## 3. Packet path through `netd`

```
loop:
  WAIT(link | sockets | deadline = next TCP timer)
  REAP link completions -> for each RX packet: net_input(len) -> maybe TX packet -> SUBMIT
  service socket rings: app bytes -> TCP send queue; TCP receive queue -> app rings
  elapsed = (ticks now - last) / 6 -> net_tick(elapsed) -> maybe TX packet -> SUBMIT
  keep one RX request outstanding per free workspace
```

The 576-byte workspace contract holds: `netd` copies the reaped frame
into the workspace, calls the core, and submits the output from the
workspace before reusing it.

## 4. Sockets between applications and `netd`

### 4.1 Object

A **socket file kind** in the kernel, like a pipe pair plus a small
control block:
- an RX ring and a TX ring (256 bytes each, annex or pool bank);
- the state (`CONNECTING`, `OPEN`, `RX_EOF`, `TX_SHUT`, `RESET`,
  `CLOSED`);
- the owning `netd` record number;
- a generation counter.

`dup` and `fork` share the open-file entry; the final close is the
release point. This is the "per-open connection identity, reference
counts, final-close notification" that networking.md already requires.

### 4.2 Calls (networking range, proposed 32–33)

| Call | Op | Meaning |
|---|---|---|
| `SYS_SOCK` (32) | `CONNECT` | allocate a socket fd and post a connect request to `netd` (address, port, deadline) |
| | `LISTEN` / `ACCEPT` | reserved; API decision pending (Agent 1 handoff) |
| | `SHUTDOWN` | half-close (FIN after the TX ring drains) |
| | `STATUS` | state, ring occupancy, last error |
| | `SERVE` | `netd` only: take posted requests, bind them to core records |
| `SYS_POLL` (33) | | readiness over a set of fds (pipes, ttys, sockets), with a deadline; sleeps on the fds' channels |

Applications use `read`/`write`/`close` on the socket fd. `net.h`
becomes a thin wrapper; the offloaded gateway can serve the same
socket kind, so `anc`, `nget` and `netstat` don't change.

### 4.3 Cleanup

| Event | Kernel | `netd` |
|---|---|---|
| final close of a socket fd (including process exit) | marks `CLOSED`, wakes `netd` | sends FIN (or RST if data is unread), frees the record after TCP close |
| `netd` exits or crashes | every socket goes to `RESET`; blocked readers and writers wake with `ECONNRESET` | — |
| device reset | `SYS_DEVQ` completes everything as `RESET` | resets affected connections |
| process exit while blocked in `SYS_DEVQ` | outstanding requests complete as `CANCELLED` before the bank is freed (principle 2 makes this safe) | — |

## 5. What is measured, and what must change before this performs

See [netd-evaluation.md](../integration/netd-evaluation.md):
- **IPC latency:** one pipe round trip between processes takes one tick
  idle and one full quantum (67 ms) under CPU load. The mechanism is
  still being traced; changing run-queue order alone didn't help.
- **Lost ticks:** `fork` stops the timer interrupt for about 1.5 s.
  TCP timers and `top` see compressed time.
- **Copy rates:** about 50 µs/byte for pool copies, 110–120 µs/byte
  for pipes, against 12–15 cycles/byte for a FIFO device read.

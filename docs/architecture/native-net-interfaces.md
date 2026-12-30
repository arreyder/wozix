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

## 6. Review against Agent 1's `f3bb442` and the minimum kernel additions

2026-12-01. `f3bb442` runs the packet core in a `netd` process.
- **Clients:** each client spawns a **private** `netd` instance and
  talks to it over two pipes, with a one-record-per-direction protocol
  of at most 242 bytes.
- **Footprint:** a 12,784-byte executable, 2,175 B BSS, 31 ZP bytes and
  a 2 KB C stack, in one bank.
- **Timers:** advance only when a client calls, because an idle `netd`
  blocks in a pipe read.

The process-service direction is confirmed. The resident kernel has
**42 free bytes** on 0001–0008 (scheduler.md §4), so the question is the
minimum kernel support and where its bytes come from.

| Need | Exists today | Minimum addition | Resident size [E] |
|---|---|---|---:|
| timed wakeup | `SYS_SLPUNTIL` (absolute deadline, one sleeper) | combined with readiness in `SYS_POLL` | — |
| client request readiness | none: `SYS_FDSTAT` returns only the object kind; blocking `read` covers one fd | `SYS_POLL` (33): a bitmap of the caller's fds plus a deadline; returns the readable or EOF set. Sleeps on one "any I/O" channel woken by pipe writes and closes, then rechecks | ~180 |
| device completion readiness | `SYS_NET` AVAIL (0005), not waitable | one `SYS_POLL` bit for the SSC receive ring (`SER_NEW`) | ~20 |
| cancellation | pipe close gives EOF/EPIPE to the peer | none for the private-instance model | 0 |
| socket lifecycle, **shared** `netd` | none: maux can't pass descriptors between processes, so clients can't reach a shared service | `SYS_SVC` (34): `REGISTER` (service id), `CONNECT` (kernel creates a pipe pair and queues the far ends), `ACCEPT` (the service takes them); the generation changes when the service restarts | ~250 |
| service restart | private instances: client sees EOF, respawns | shared: `REGISTER` again bumps the generation; old connections see EOF | in `SYS_SVC` |
| process cleanup | final close at exit (exists) | none | 0 |
| bounded buffering | 255-byte pipe rings; `netd`'s own bank | none (fix SDK short writes, S1) | 0 |

**Plan:**
1. **Now, no kernel change:** keep the private-instance model. It
   gives multiple sessions (one `netd` each, about 46 KB per session
   bank) at the price of one link owner per instance. That's fine for
   the emulator acceptance with the pipe device, **not** for a single
   physical link.
2. **Next:** reclaim 1 KiB (ProDOS I/O buffers 5 → 4, measured
   against file-heavy workloads), then add `SYS_POLL` (~200 B) so a
   service can wait on clients, a device and timers in one call.
3. **Then** `SYS_SVC` for one shared `netd` that owns the physical
   link; about 450 B resident in total.
4. **Defer** `SYS_DEVQ` and a kernel socket file kind (§2, §4): the
   pipe-based service covers their function at no resident cost until
   a buffered device exists.

Syscall numbers stay within the registered networking range (32–39);
`SYS_POLL` and `SYS_SVC` are proposals, not allocations, until a patch
merges.

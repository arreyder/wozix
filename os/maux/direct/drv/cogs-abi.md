# A2CoGS micro-driver interface

`cogs.drv` is linked at `$F000`, above `w5100.drv`, and requests resident space. Its header's
entry field is a kernel-call entry; the word after the 24-byte header points to its mailbox in
the same LC image. No userland syscall exposes the entry. A kernel caller maps main LC RAM for
reading and writing, holds exclusive access to the card and provides main-memory buffers. Calls
are not reentrant and interrupt handlers must not touch the card. The entry keeps the caller's
interrupt and decimal flags, masks nothing and borrows no zero page.

The contract is the card's Technical Reference (`docs/hardware/a2cogs/techref.md` in the lab
directory): sixteen registers at `$C080 + slot*16`, and frames of `opcode, LEN_LO, LEN_HI,
payload` over two FIFOs, host to card at most 2,048 bytes of payload.

## Detection

At boot the driver looks in slot 3 first (its ROM is hidden by the 80-column firmware; its
registers are not), then in the slots a2boot classified as SmartPort, which a CoGS card's ROM
is. It reads only `+1` (STATUS), `+5` (ID) and `+6` (VERSION), eight times each, and writes
nothing: ID must read `$A2`, VERSION a steady value other than `$00`, `$FF` and `$A2`, STATUS
not `$FF`. An empty slot's floating bus, a bus stuck at one value and a W5100 (whose `+5` is its
address high byte) all fail that. Only a card that passes is sent a `PING`. `nodrv=cogs` keeps
the driver from loading at all.

`w5100.drv` probes slot 3 with writes; it first reads `+5` and leaves alone anything that says
`$A2` there, since on a CoGS the write would reach CONTROL and soft-reset it.

## The FIFOs are not trusted to be at a frame boundary

After `__init` the kernel's `TIMER_PROBE` looks for an AppleMouse in **slot 5** by writing
`$FF` to `$C0D0`, reading it back and writing `$C0D2`. On a CoGS `+0` is DATA: the write lands
in the card's frame parser and the read can take a byte of a queued frame. So the first
operation after `init`, and the first after a timeout, resynchronizes: CONTROL bit 3 (flush
host-to-card, reset the parser), bit 2 (flush card-to-host), then wait for SYNC to change.
Frames queued at that moment are lost. Other software that writes `$C0n0` must be followed by
operation 3. The owner's bench has its boot disk in slot 5; a CoGS does not go there anyway.

## Mailbox

| Offset | Size | Meaning |
|---|---:|---|
| 0 | 1 | slot, 0 if no card was found |
| 1 | 1 | why the last call failed, 0 after a success |
| 2 | 1 | the VERSION register |
| 3 | 4 | from PING: firmware major, minor, protocol, capability bits |
| 7 | 1 | command opcode |
| 8 | 1 | reply opcode to wait for; 0 means the opcode with bit 7 set |
| 9 | 2 | payload bytes to send, 0 to 2,048 |
| 11 | 2 | their address (main memory, little-endian) |
| 13 | 2 | receive buffer |
| 15 | 2 | its capacity |
| 17 | 1 | opcode of the frame received, 0 for none |
| 18 | 2 | its whole payload length (may exceed the capacity) |
| 20 | 1 | frames skipped while waiting |
| 21 | 1 | wait budget in units of 65,536 polls (about 2 s each at 1 MHz), 0 means 1 |
| 22 | 1 | the card's code when the reason is R_CARD |
| 23 | 1 | STATUS, from operation 4 |

A buffer must lie in `$0200` to `$BFFF` inclusive. A length of zero is not checked (nothing is
read or written).

## Operations

A = operation. A=0 and carry clear: success. A=1 and carry set: failure, byte 1 says why.

| A | Operation |
|---|---|
| 0 | PING: refresh bytes 3 to 6 |
| 1 | send the command and receive its reply; other frames are skipped by their length, and an `ERROR` with socket `$FF` is taken as the card refusing this command |
| 2 | receive one pending frame (an event, a late reply), or none (byte 17 = 0) |
| 3 | resynchronize, as above |
| 4 | read STATUS into byte 23 |

| Reason | Meaning |
|---|---|
| 1 | no card |
| 2 | no such operation |
| 3 | a buffer is not main memory, or more than 2,048 bytes to send |
| 4 | the card never had room for a byte |
| 5 | no reply, or a byte of a frame, within the budget; or 254 frames that were not it |
| 6 | the reply was longer than the buffer: the first part is there, the rest was consumed |
| 7 | the card refused the command (byte 22: its error code) |
| 8 | SYNC did not move on a resynchronize |

Commands whose answer comes as an event (CONNECT, SEND, CLOSE, HTTP) name it in byte 8;
everything before it, including the data events, is skipped, so a caller that wants a stream
uses operation 2 after sending. Matching on the socket or handle byte is the caller's.

## The kernel's socket hook

If it finds a card and the [socket hook](sock-abi.md) is free, `init` takes it.
Every socket operation answers `ENOSYS`; nothing goes to the card. A data path
needs two things this driver does not have: the card has four client sockets and
no listen or accept, and what arrives is pushed as `DATA` frames on one FIFO for
all of them, so a read of one socket must park the others' bytes somewhere.

## Speed

Payload bytes move in unrolled loops of absolute accesses: 11.5 cycles a byte each way on the
W65C02 harness (a 2,048-byte echo, 47,255 cycles), about 88 KB/s of bus time at 1.02 MHz.
A2-1360 page-aligns the `send` and `rx_payload` routines so the `tx_loop`/`rx_loop` back
edges do not cross a page: each crossing cost one cycle a turn, and the emitted-65C02 gate
now reports 0 warnings on `cogs.drv`. Bytes
the card has queued (`RXLO/RXHI`) are popped without a STATUS poll. TX_READY is read before a
frame and before each page of it; the card's FIFO holds 4 KB.

## The kernel's hardware capability map (A2-1384)

`SYS_KSTAT` op 3 returns the 16-byte record in `sdk/maux/include/kstat.h`
(`struct maux_kstat_hw`): a capability byte, the probed aux-bank count, the
60 Hz timer source, a resident-driver count and one slot class per slot
0..7. Kernel patch `0039` (`src/kernel/ksthw.s`, KSEG) builds it without
touching a card: every bit is either a kernel cell the boot already measured
(`SER_PRESENT`, `K_TIMER_MODE`, `KST_BNK_TOT`) or a micro-driver image it
finds resident in the LC arena (`$E200-$FEFF`, magic `A2DV`, name at +16).

So **a resident driver image _is_ the capability**: a card whose driver
failed its init is never advertised, and no probe of any kind runs inside a
syscall. A driver that publishes a mailbox at header + 24 names its own slot
in mailbox + 0 (this driver and `w5100.drv` do; `nsc.drv` is
slot-independent). Keep `mailbox + 0` the slot -- the map's per-slot class
comes from there -- and keep the images' names `cogs` / `w5100` / `nsc`.

`maux_kstat_hw()` is the SDK wrapper; kernels without patch 0039 answer
`-1/ENOSYS`, which is a caller's cue to fall back to one read-only presence
probe per slot (what `cogsctl` does).

## The owned asynchronous FIFO service (A2-1384 Phase B)

`sdk/maux/include/cogs.h` (state machine `sdk/maux/common/cogs_async.c`,
Wozix transport `sdk/maux/common/cogs_port.c`) turns the two FIFOs into one
owned session:

| call | what it does |
|---|---|
| `cogs_aq_open` | takes the exclusive lease (Wozix: an atomic `mkdir` of `/var/run/cogs.lck`); a second owner gets `EBUSY`, no card gets `ENODEV` |
| `cogs_aq_submit` | writes one request frame and records its deadline and the terminal opcode; never polls |
| `cogs_aq_poll` | reads at most one pending frame with a zero wait budget: `1` event, `0` nothing yet |
| `cogs_aq_write` | a raw frame, refused `EBUSY` while a transaction is in flight |
| `cogs_aq_close` | drops the lease (also on error/exit) |

The events the driver's op 2 already receives are preserved as they arrive:
`DATA` (`$91`) never ends a transaction (it is the stream), `HTTP_DONE`
(`$95`) or the awaited reply opcode ends it, `ERROR` (`$93`) fails it and
carries the card's own code, and an event that belongs to nobody is counted
(`skipped`) rather than dropped. A deadline produces one `COGS_AQ_TIMEOUT`
event. Nothing in the service spins: a caller inside `msh`, `httpd` or any
`select`/`poll` loop returns immediately and comes back.

A killed process leaves `/var/run/cogs.lck` behind; `cogs_port_break_lease()`
is the operator escape hatch, the same shape as `cogsctl resync` for a stuck
parser. The port layer is LLVM-MOS only (inline asm with operands for the
absolute DATA/STATUS accesses), the same constraint `cogsctl` has.

Nothing in this section has been exercised on a card by A2-1384, which was
HOST-only: the state machine is covered by
`sdk/maux/common/test/cogs_async_host_test.c` (59 checks) and the record by
`sdk/maux/common/test/kstat_hw_host_test.c` (29 checks), both driven by
`scripts/test-cogs-async.py`.

## `/bin/cogsctl`

`cogsctl [--slot 1..7] VERB [args]`; with no verb, registers, PING and STATUS. The verbs are
`regs`, `ping`, `status`, `resync`, `cmd OP [BYTE...]`, `wifi scan`, `wifi join SSID`,
`wifi save SSID`, `netinfo`, `cardinfo`, `tlsinfo`, `time`, `rand [N]`, `sha256 [TEXT...]`
and `watch [SECS]`. The slot is the driver's, from `/var/log/dmesg`. `cmd`, `resync`,
`wifi join` and `wifi save` need root. `wifi join` and `wifi save` read the passphrase from
the console a byte at a time with echo off, so the key never reaches the screen, the shell's
history or a log; the tool keeps it only until the round trip finishes, then wipes it.

The tool does its own port access (the driver has no userland entry), with the same presence
test first, interrupts masked for a round trip and a resynchronize before its first command.
Immediate commands give up after about a second; the deferred Wi-Fi commands wait far longer,
because the card scans or associates before it replies and the protocol has no timeout. The
request framing, reply parsing, RSSI meter and secret-line reader live in `cogsctl_core.h`
(A2-1360) and are unit-tested on the host in `cogsctl_host_test.c`.

## Not proven on hardware

The card model is written from the Technical Reference. No CoGS has been on the bench.

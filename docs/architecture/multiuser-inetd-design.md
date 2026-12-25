# RFC: bounded multi-user inetd on Wozix

**A2-3481, proposed decision (Peer Review #6), 2026-12-23.** Source baseline
`1bd7a3c2cdd54980904dad249d5146d6c1d8fd1d`. Target is a2e0, Enhanced //e,
65C02 at 1.023 MHz, 4 MiB RAMWorks, W5100, local console and serial login.
This RFC changes zero guest bytes. Source inventory is HOST evidence; the
idle inventory and synchronous second-client symptom are PHYSICAL observations
supplied by the assignment. All new performance figures below are MODEL budgets
pending implementation and measurement (Peer Review #7).

## 1. Present system and constraints

`apps/maux/inetd.c:main` polls each configured listener, accepts one connection,
closes its chip listener, and calls synchronous `serve()` until disconnect.
Only then does `relisten()` retry binding (16 one-tick attempts). Port 23
gets a PTY via `pty_open_any`, a login or shell via `maux_spawn`, and an
utmp entry. The slave is duplicated to child fd 0/1/2 and the parent's slave
closed. The master is bidirectional. Non-telnet services use two pipes.
The existing relay has per-call local IAC/CR state, a shared 512-byte TX
batch, 128-byte reads, up to 16 drain reads, and blocking write-all loops.
The adaptive chip cadence is 2/6/18 ticks (33/100/300 ms) for active/recent/quiet
sessions and 12 ticks for idle listeners. PTY readiness can wake earlier.
A second client cannot make progress while the first occupies serve().
Stock configuration is one TCP service on 23; retain login policy and
telnet semantics, including `-1`, `--direct`, `--netd`, and `-f`.

| Resource | Ceiling and implementation | a2e0 idle inventory (brief) |
|---|---|---:|
| Hardware sockets | 4, `os/maux/direct/drv/w5100.s:SK_SOCKETS`, TCP transfers capped at 512 B | 1 assumed inetd listener |
| OFT | 16, `inc/mm.annex2.equ:OFT_COUNT`; sockets and PTY ends each cost one entry | 7 |
| Pipes | 8, `inc/mm.annex.equ:PIPE_COUNT`, 256 B storage per ring (255 usable) | 4 |
| ProcBanks | 48 × 64 KiB = 3072 KiB, `PCB_COUNT`; remaining RAMWorks assigned to data pool/reserved purposes (see physical deployment guide) | 10–11 |
| PTY pairs | 4 fixed pairs, `sdk/maux/include/pty.h:PTY_PAIRS`; two lazily allocated ordinary pipes and two OFT ends per pair | console uses pair 0; serial may use another pair |
| Per-process fds | 8, 0–7, `inc/mm.annex2.equ:PCB_FDTABLE` | 3 conventional stdio in inetd |

Constants are in the pinned maux patch stack and direct build:
[`0039-A2-1381-kernel-ptys.patch`](../../os/maux/direct/kernel/0039-A2-1381-kernel-ptys.patch)
(PTY_S2M/M2S, OFT_PTYM/PTYS) and
[`0015-A2-982-direct-sock.patch`](../../os/maux/direct/kernel/0015-A2-982-direct-sock.patch)
(OFT_SOCK, last-reference close).
PTY allocation and master writes are in
[`bank1_pty.inc`](../../os/maux/direct/bank1_pty.inc). Slave stdio aliases
share one OFT entry and the two rings, even when inherited by additional
processes. Pair allocation is exclusive and fails if fewer than two pipes
are free. Closing a master gives the slave EOF but does not force its
foreground job to exit. Pair reuse requires both endpoint references gone.
Do not count three stdio aliases as three open files.

`sdk/maux/common/net_listen.c` returns chip ids encoded as 0x100 XOR fd
(`NET_FD` decodes), gateway ids 1–255 scoped to the PID. `net_set_conn`
selects the one process-global connection; `net_listen_poll` saves/restores
it. `net_poll` uses `ksock_status` for chip (IN/OUT/HUP/ERR) and a gateway
transaction otherwise. `net_accept` tries once, returns 0 or EAGAIN on no
pending data. Set O_NONBLOCK on every accepted chip fd, and use direct
read/write or select the correct conn before each net operation. No gateway
connection id may be handed to a forked worker without a new gateway ownership
protocol. Gateway exchange may block despite stream nonblocking mode, so retain
the current gateway path until bounded transport latency is separately proven.

The driver has logical listeners (`ls_live`, `ls_sock`) backed by a physical
socket. A LISTEN socket becomes ESTABLISHED/CLOSE_WAIT; there is no backlog.
`ls_accept` transfers that socket and immediately calls `ls_arm` to obtain
another, even if the application's session quota is reached. A deaf listener
also re-arms on status/accept (`ls_pending`). Thus keeping a logical listener
open without polling it is insufficient to guarantee a physical reservation.
A listener/accepted fd each costs an OFT entry; a deaf logical listener
still consumes an OFT and a process fd.

`sdk/maux/common/poll.c:maux_poll(mask, deadline)` wraps SYS_POLL 30, with
an 8-bit fd mask, absolute 32-bit 60 Hz deadline (0 = no timeout), ready
bitmask (0 = expired), EINTR or error. Direct kernel `procpoll.s:PRC_POLL_PTY`
reports master output or slave EOF, slave canonical committed input/EOF or
raw bytes. Pipe writes readiness uses PIPE_BUF space; PTY readiness is
**readability only**. Chip `SK_POLL` uses status and arms 1/2/4/.../16 tick
backoff; it cannot wake on network IRQ. Never include idle chip sockets in
the sleep mask since kernel status/backoff defeats the slower adapter cadence.
Clock-only timerless fallback `POLL_VBL_WAIT` busy-waits VBL transitions,
and cannot meet a real idle-CPU guarantee. a2e0 qualification must confirm
the 60 Hz IRQ timer (`uptime`, advancing ticks, mb-via or mouse timer).
Timerless support needs a separately qualified idle/wake mechanism.

`apps/maux/httpd.c` already has a fixed three-client slab, nonblocking
accepted sockets, short-write offsets, timeouts, per-client step and
`direct_fd_room()`; its independent listener can compete for sockets.
Use its bounded step pattern; HTTP raw file streams must bypass PTY text
normalization. A single reserved physical slot permits one HTTP connection
with a temporarily deaf HTTP listener, or one outbound probe. Simultaneous
HTTP plus a DNS/ICMP/HTTP client needs additional free capacity or serialized
work; it cannot be guaranteed by one reserved socket.

## 2. Decision and admission policy

Implement A, a single bounded event-driven relay with one spawned login/shell
per remote. Compile for three table slots, deploy `--max-sessions 2
--reserve-sockets 1` (configuration equivalent may follow). Reject invalid
or unsupported quotas before binding. Reserve is a physical socket budget,
including listeners and handshakes, not a connection counter. Stock 2-user
mode uses at most three inetd sockets (two connections plus one listening
socket). Default two is a ceiling: admission must account for actual resource
use, including other services and active jobs. One remote is the conservative
operating mode when shell pipelines must remain available at all times.

| Sessions n | A banks (idle + n) | A OFT (7 + 3n, listener retained) | Pipes (4 + 2n) | inetd occupied sockets if listening | inetd fds (3 + 1 + 2n) |
|---:|---:|---:|---:|---:|---:|
| 0 | 10–11/48 | 7/16 | 4/8 | 1/4 | 4/8 |
| 1 | 11–12/48 | 10/16 | 6/8 | 2/4 | 6/8 |
| 2 | 12–13/48 | 13/16 | 8/8 | 3/4 | 8/8 |
| 3 | 13–14/48 | 16/16 | **10/8, impossible** | 4/4, reserve violated | **10/8** |

Assume 7 idle OFT includes inetd's listener; 4 idle pipes are unavailable
to new connections; no additional opens or subprocesses. If the reported
idle sample lacks a listener, add one OFT to every row. Each telnet adds
one socket OFT, two PTY OFTs and two pipe slots. Two free pipes are needed
even if four PTY names exist. At n=2, temporarily close the listener (or
disarm its hardware and drop its fd) to leave 12 OFT, seven daemon fds
and two hardware sockets. A third client's SYN receives refusal/timeout
until capacity returns; no hidden queue or orphan process. At n=2 all pipes
are consumed, so pipelines and other PTYs may get ENFILE/EAGAIN; reserve
two pipes if a single concurrent pipeline is required (n<=1). With listener
retained, a standalone HTTP listener + accepted fd + one open file adds
3 OFTs, exactly 16/16 at n=2, leaving zero extra OFT; with inetd listener
closed it leaves one. With HTTP concurrently accessing files, further open
calls must fail cleanly or admission must be reduced. Sample KSTAT before
accept and recheck allocations; snapshots alone cannot prevent races.

The third remote is a planned extension requiring at least 10 shared
pipes, >=3 free PTY pairs, at least 9 daemon fd slots with stdio and no
listener, and OFT headroom for HTTP/file work (e.g. 20 entries with a
2-entry transient reserve; 7+9-1+3+2=20). Alternatives for fds include
closing redundant stdio after startup with explicitly remapped diagnostics
and spawn actions; a larger fd table requires widening SYS_POLL and all
ABI/layout audits. If three are active, suspend the telnet listener and
use three hardware sockets, leaving only one reserved. Keep four PTY pairs
only if measured baseline uses <=1 pair; with console plus serial PTY,
need >=5 pairs or a different serial arrangement. These capacities
require kernel layout, stack, bank and ABI review before any PR. They are
not part of stock acceptance.

### Enforcing the socket reservation

Add a quota-aware direct listener API before enabling concurrent service.
Preferred driver operation: accept without re-arm, explicit arm/disarm,
with a kernel-serialized quota check counting all sockets controlled by
the service (including pending handshake and closing states). Existing
ksock callers retain legacy auto-arm behavior by default. During admission
arm only if inetd sockets < (4-reserve), there is an unoccupied session
slot and minimum transient fd/OFT/pipe capacity. Accept transfers ownership
without increasing socket count; disarm on cap, and arm again after actual
close/settle. An owner/token or quota registration must identify sockets
across listener/accepted handles and process exit; reject duplicate claims
and invalid reserve settings. A temporary excess during accept would
violate the reservation even if userspace immediately closes the listener.
Use an atomic driver test for the fourth socket remaining available when
HTTP or outbound clients are absent. If multiple competing daemons need
guaranteed shares, apply shared kernel quotas to their arms/opens; an
inetd cap alone only guarantees inetd's consumption. For baseline
implementation before that API, explicit legacy mode may close/reopen
after each transfer, but cannot advertise the hard reservation. W5100
closing state can delay reuse; a closing socket is charged until free.
No silent gateway fallback for --direct; no chip slot accounting for
--netd. Restrict initial concurrent mode to one configured telnet service,
keeping multi-service legacy behavior until independent listener quotas
and raw-pipe admission are tested.

## 3. Event loop and session lifetime

Fixed records, no per-session malloc. Each record tracks slot generation,
service index, encoded connection/fd, PTY index and master fd, PID,
utmp line/path, IAC state (`telnetd_iac.h`), input relay state
(`pty_relay_core.h`), text output CR state, last progress/next chip check,
close/reap deadlines, RX/TX head/count, EOF flags and phase. Shared scratch
only while a single step executes. State transitions:

| State | Bounded actions and transition |
|---|---|
| FREE | At eligible listener readiness, reserve record before taking socket. |
| STARTING | Accept once, open unused PTY, set nonblocking, spawn login or shell using current fd actions and close slave; append utmp and queue negotiation. Publish ACTIVE only after all required allocations. Any failure rolls back reverse order, with child reaping if spawned. |
| ACTIVE | Check due socket status once; transfer bounded RX/TX into per-session queues; read only that session's ready master. Update activity only on positive byte progress. EOF/HUP/ERR or child exit enters DRAIN or CLOSING. |
| DRAIN | Stop accepting new input after peer FIN; consume already buffered network bytes first, flush queued output with a finite deadline (e.g. 30 ticks). Chip shutdown-write is ENOSYS, so close after drain/deadline. No infinite PTY input EOF emulation; close master once pending input is delivered or deadline expires. After a peer FIN, input the child does not take (still in the socket or queued) closes the session after 4 s without input progress; child output does not extend this. The 30-tick quiet window does not count while such input is queued for a live child. A SIGINT/SIGTERM drain keeps its 30-tick bound. A raw (non-telnet) service's stdin pipe is closed once the peer's input has been delivered, so a read-to-EOF service can reply; its quiet window is then 4 s. |
| CLOSING | Drop utmp, close connection and master once, clear readiness bit before close, terminate child after 2 ticks grace (SIGTERM), SIGKILL at 30 ticks. Do not wait synchronously. |
| REAP | waitpid(pid,WNOHANG) per session, bounded per round. Retry EINTR; distinguish ECHILD and live children; retain record until child and descendant PTY references are reclaimed, then FREE. Track timeouts and quarantined leaked resources, avoid reusing PID/fd without generation check. |

On abrupt reset or hard error skip drain; graceful FIN with IN must read
pending bytes first. On child EOF flush TX while writable or deadline,
then close. Detect abandoned sessions by FIN/RST, socket errors, a proposed
configurable 15-minute inactivity timeout, and bounded no-progress timeout
(30 s for nonempty queues). Monotonic subtraction of unsigned 32-bit ticks
handles wrap, with deadline 0 reserved for infinity. A quiet interactive
user can opt for longer idle timeout. No keepalive assumption.

No SIGCHLD exists in the base SDK (`signal.h`, NSIG=16); use periodic
specific-PID waitpid(WNOHANG), and on caught EINTR dispatch held signals
through SDK hook. A future child-exit event may replace the periodic reap
check; never define an unsupported signal in userland. SIGTERM daemon
drains all sessions concurrently, SIGKILL cannot execute userspace cleanup:
kernel last-reference close handles own socket/master, but the login/shell
and its descendants may survive. Require a kernel-supported session
ownership/revocation or bounded supervisor cleanup before claiming
SIGKILL reclamation. Inspect process2.s reparent/reap rules, add a
session-scoped descendant termination/revocation contract (PID generation,
PTY identity, permission checks, no unrelated PID kill). Do not free the
PTY record while an orphan holds the slave. Reconcile stale utmp on daemon
restart only after confirming a dead owner/session. Test master-only
close, foreground child that never reads, TERM-ignore, stop, daemon death,
and PID reuse. Existing login gating and utmp record ownership are preserved.

### Nonblocking requirements and fairness

The base master write in `bank1_pty.inc:b1_pty_wrms` returns short when
M2S fills but blocks at entry if already full. O_NONBLOCK must be verified
and, where necessary, fixed in the kernel for PTY writes and echo side
effects; fcntl alone is insufficient. Add explicit EAGAIN when zero
progress, plus short-count semantics when some bytes consumed; preserve
canonical echo, erase, ^C, ^D and wakeup ordering. Verify no dropped
characters under a full echo/output ring. Until this lands, a synchronous
master write can stall all sessions and A is not safe to enable.

Use circular rotation of starting session index each round, maximum one
socket status and one read/write per direction per due session, total <=128
raw RX and <=128 raw child bytes per session per round. Allow one TX write
up to 256 wire B per round (including escape replies). RX queue 256 B,
TX 512 B each; leave space for worst-case double expansion and 4-byte
IAC response before consuming raw bytes. If expansion would exceed
space, stop reads, keep source bytes in bounded scratch/queue, and retry
later. Preserve partial sends/PTY writes by advancing only actual counts.
No write-all loops; EAGAIN/EINTR makes no progress, zero write cannot spin.
Serialize IAC response after pending data (never insert into split CRLF
or IAC escape). Flush partial batches on each ready turn, so typing never
waits for 512 B. Apply per-session text normalization and existing raw
vs NVT transformation; never share parser state across clients.
PTY output may exceed wire capacity: omit its read bit while TX is full;
re-enable on space. For full PTY input queue stop reading socket, continue
other sessions. TCP/pipe backpressure then constrains memory. Every round
checks lifecycle deadlines and at most one admission attempt; if a flood
is still runnable after a round, explicitly yield/schedule before next
round. Reduce quantum to 64 bytes if measured maximum round exceeds two
60 Hz ticks (34,100 cycles), retest throughput and tails. Bounded bytes
alone do not bound device syscall time; profile the per-call worst case,
including W5100 command timeout and FS scheduler delays.

### Readiness and idle budget

Build one mask of readable PTY masters with TX room only. At the top of
each round, process due chip statuses (ksock_status/net_poll) and queued
nonblocking operations, and reap due children. Schedule the smallest of
next per-session chip probe, listener probe, next reap and cleanup deadline.
If no runnable bounded work, call maux_poll(mask, earliest_deadline).
On return handle *only* the ready bits, check due deadlines using fresh
ticks; on EINTR dispatch signals and recompute. Never poll with mask=0
and deadline=0 unless intended infinite sleep, never wake on always-ready
files or idle writable sockets. If a write remains EAGAIN, arrange a
future retry rather than re-enter immediately. Use 2/6/18 tick active
cadence from base, but extend truly quiet sessions and listener to a
shared 30-tick (500 ms) cadence if budget below requires it. PTY readiness
remains immediate; coalesce quantum/reap work into the same sleep.
As built (A2-3623, bar 3): while a session is occupied the listener is
checked every 60 ticks (1 s); at 30 one quiet session cost 16% more
cycles than the one-session relay it replaced.
Reap at each chip quiet scan and whenever PTY EOF observed. With no
clients 12-tick listener cadence is allowed if measured idle meets target.
Timerless stock kernel cannot achieve the sleep target; gate mode on
timer and report unsupported instead of a VBL spin. For the A2-3525
implementation the timer gate applies to the multi-session event mode:
a timerless kernel keeps a single-session fallback driven by the kernel's
VBL-bounded SYS_POLL deadline (the deadline low byte is a frame count),
and makes no idle-CPU claim on that path.

Cycle accounting at 1,023,000 cycles/s, 60 Hz (~17,050 cycles/tick).
Source A2-2215 reports ~3,500 cycles per old empty poll/wake and A2-2430
reports 89.3% idle for quiet single telnet in sim; these are historical
HOST/sim anchors, not measurements of this RFC. Allocate up to 3,500
cycles per status plus 3,500 per batched wait/reap pass, including ordinary
switch work; budget explicit extra scheduler switches below. At quiet
2 scans/s and n+1 sockets (keep listener for pessimistic model):
2*3500*(n+2) = 14k/21k/28k/35k cycles/s for n=0/1/2/3.
Reserve 100k cycles/s for existing serial, console, idle timer and other
daemons; verify this measured base allowance before enabling. At n=3,
135k/1,023k = 13.2% active, 86.8% idle before extra switches.
At 3.33 scans/s instead, ~58.3k at n=3 exceeds 15% total with that
background. Measure empty scan cost and adjust quiet tick cadence
(minimum 18, maximum 30 proposed; if 30 fails investigate base overhead).
No 85% claim on active file transfer or a tickless machine. First keystroke
after deep idle can take up to 500 ms + scheduling/transfer time; warm
typing probe at 33 ms. Qualification caps idle first echo p99 at 650 ms,
warm p95 200 ms/p99 350 ms under flood, with no loss. Lower quiet cadence
only if idle CPU and tails both pass.

## 4. Fork-per-connection alternative (B)

Parent accepts and forks one relay worker per socket, worker opens its PTY
and spawns login/shell, parent closes accepted fd promptly and reaps
workers. Child must close inherited listener and unrelated fds immediately;
fork shares OFT references (not new OFTs) but inherited references can
pin all other sessions, so explicit child close and rollback mandatory.
Gateway PID-scoped connections block this design until ownership transfer
exists. Workers need the same quota and lifecycle mechanism; per-worker
stall harms its own session but all workers still share CPU and pipe pool.
The parent must retain session/worker identity for subtree cleanup.
Passing an accepted descriptor directly to a shell loses telnet filtering
and PTY semantics. Comparing equivalent relays:

| Metric | A: event-driven relay | B: fork-per-connection |
|---|---|---|
| Accept + shell startup | one spawn, no fork; historical max masked stall ~25 ms (~25.6k cycles) | one full-bank fork plus spawn; historical ~1.33 s masked stall (~1.36M cycles) plus spawn |
| Teardown | close 2 relay descriptors, one asynchronous child reap; model <=3 status/close/reap operations ×3.5k = 10.5k cycles per pass, plus signals/deadlines | same work + worker exit and parent reap (2 more operations ×3.5k = 7k extra/pass) |
| Banks at n=1/2/3 | 11–12 / 12–13 / 13–14 of 48 (1 ×64 KiB/session) | 12–13 / 14–15 / 16–17 of 48 (2 ×64 KiB/session) |
| OFT at n=1/2/3 | 10 / 13 / 16 of 16 with listener (third leaves no file room) | same steady state; any inherited leaked ref postpones reclamation |
| Pipes at n=1/2/3 | 6 / 8 / **10 of 8**, third fails | same, third fails |
| PTY pairs | baseline pairs + n, max 4 | same |
| Socket quota | 3 of 4 including listener; at cap disarm | same, driver quota needed across worker processes |
| Relay fds | 6/8, 8/8, 10/8 with listener; 3rd fails | parent <=5 with temporary accept; worker 3 stdio + socket + master + temporary slave=6 (inherited extras closed) |
| Response under load | bounded round-robin explicit budgets, shared relay failure affects all | scheduler quantum fairness, more wakeups/IRQ blackout; blocked worker can isolate a slow peer |
| Disconnect/SIGKILL | parent tracks per-child cleanup, shared relay crash affects every session | worker crash isolates connection, parent must supervise orphaned shell and leaked references |

Fork/spawn stall anchor is A2-956 in [optimization playbook](maux-optimization-playbook.md);
[scheduler investigation](../integration/scheduler.md) reports an older
fork timer gap of 1,632,942 cycles and >30k cycles after a draft fix,
so masked stall is neither total accept cost nor a present-day measurement.
Historical timer IRQ median 482 cycles/p99 2,534 cycles
([maux architecture](../research/maux-architecture.md)); model 500 cycles
per extra switch, sensitivity at 2,500. Assume two switches per sleep/wake,
quiet 2 scans/s per relay process, plus two per serial scan at 2/s
(common illustrative serial cost, included in the 100k background).
Parent probe plus n independent workers in B; each worker separately
pays wait+status at 3.5k each. For A include pessimistic listener even
when disarmed. At n=1/2/3 + one idle serial:

| n | A relay scans/s / extra switches/s | A relay cycles/s incl switches | B relay scans/s / extra switches/s | B relay cycles/s incl switches | Total modeled idle A / B (100k background) |
|---:|---:|---:|---:|---:|---:|
| 1 | 2 / 4 | 23,000 | 4 / 8 | 32,000 | 88.0% / 87.1% |
| 2 | 2 / 4 | 30,000 | 6 / 12 | 48,000 | 87.3% / 85.5% |
| 3 (capacity extension) | 2 / 4 | 37,000 | 8 / 16 | 64,000 | 86.6% / 84.0% |

At 2,500 cycles/switch, A n=3 uses 45k relay cycles/s (85.8%
idle); B uses 96k (80.8% idle). At active 30 probes/s, switch cost
alone is modeled 30k cycles/s A vs 30k×(n+1) B; for n=1/2/3
B 60k/90k/120k respectively, in addition to status and copying. The
serial session's cost is common. Sleeping workers may coalesce wakes,
and successful I/O adds child handoffs in both designs; instrument
actual scheduler counts, CPU ticks and cycle profiles before ratifying.
The accept/teardown figures are operation budgets plus historical stall
anchors, excluding cold disk-load time, not measured elapsed costs.

## 5. Binary and soft-stack budget

Use the existing LLVM-MOS -Oz rule (Makefile inetd) and raw open/read
configuration, static allocation and tiny formatting. Seeded baseline
local artifact is 36,086 B, loaded end $94F6, __heap_start $B08A,
__stack $BF00, 3,702 B of room; check-tool-stack reports 552 B main
frame, 2,894 B spare after 256 B guard. This is an inspected HOST
seed, not a new card build. Loaded ceiling $BE00-$0800 = 46,592 B,
so 10,506 B to file ceiling (strictly below). Runtime BSS/stack is
the tighter budget. Proposed incremental code <=1,500 B (37,586 B,
loaded end $9AD2) after replacing blocking loops and formatters; static
three records <= 3×(512+256+64)=2,496 B, reclaim base 512 TX buffer,
use <=256 additional shared scratch (net +2,240 B). Worst modeled
heap start $B08A+1500+2240=$BF26, exceeding stack even before guard.
Therefore budget must reclaim >=1,062 B to fit a 1,024 B runtime
frame+guard region ($BB00), or >=2,086 B to preserve full 2 KiB
reserve ($B700). Prefer two compiled records initially, saving 832 B;
reuse startup config text as scratch after parsing where lifetime permits,
reduce linked stdio/error formatting, outline helpers and reduce
buffers only with throughput proof. Require __heap_start <= $B700,
<=768 B maximum measured soft-stack frame, 256 B guard, zero
allocator dependency/heap wrap, check-tool-stack PASS and no
KNOWN-OVER. Three-record build is conditional on measured shrinkage.
Build exact cold and warm paths, pin BIN bytes/hash, .bss, map and stack
frame; check-tool-stack plus real stack canary on spawn, negotiation,
reap and all three simultaneous states. No LC overlay shortcut.
No guest binary or kernel change is delivered by this RFC.

## 6. Implementation slices and verification gates

1. **Capacity and transport contracts.** Add host model for OFT/pipe/fd
   arithmetic, quota parsing and transactional rollback. Direct driver
   explicit no-rearm accept/arm/disarm + reservation accounting and
   lifecycle tests; legacy socket regression. Validate kernel
   segment budgets and ABI at each change. Fault each allocation
   separately; inspect hardware states with 0–4 opens, including
   closing, failed handshake, and HTTP/direct DNS/ICMP competitors.
2. **PTY nonblocking and session cleanup contract.** Fix master full
   at entry, partial writes and canonical echo; prove pipe/OFT
   release on child exit, TERM-ignore and session-scoped descendant
   revocation; add generation-safe cleanup and owner death tests.
   Preserve 4-pair limits and current single-user behavior.
3. **Single-session event-loop conversion.** Extract pure step/state
   core and run host differential with fragmented IAC/CRLF, high-bit
   and EOF, partial writes/EAGAIN/EINTR, wraparound ticks, malformed
   input, login and utmp, plus gateway legacy path and -1 behavior.
   Fault each rollback stage; one adversarial peer cannot indefinitely
   hold a step. Build -Oz, check-tool-stack and emitted code gates.
4. **Two sessions, fair rotation, admission and observability.** Enable
   configurable cap only after above gates. Add per-session byte,
   round, retry, wake, refusal, EOF/kill/reap and high-water counters
   (bounded, snapshot on demand). Compare same-image single-session
   baseline, measure exact cycle budget, lower cadence/quantum as
   needed. Verify first echo from idle and during output flood.
5. **Peer Review #7 qualification.** Extend the existing
   `scripts/host-tests.d/test-workstation-concurrency-bench-host.py`
   harness and [tail-latency protocol](workstation-tail-latency.md)
   to independent concurrent remote TCP channels. Stock acceptance
   n=0,1,2; n=3 must be refused cleanly while two active and reconnect
   once a slot frees. Three simultaneous remote plus serial requires
   separate capacity PRs and repeats all gates. No promotion until
   the measured sustained idle target and reclamation pass.

### Exact later EMU and PHYSICAL protocol

Bind candidate SHA, deterministic workstation HDV bytes/hash, kernel,
driver and inetd binary pins, ROM/profile, 4 MiB bank map, timer mode,
clock and SSC baud. MAME bounded approved run(s) use supported W5100
profile or report hardware path unsupported; a gateway sim is useful
for alternate transport but cannot qualify chip socket admission.
Run on a2e0 with owner lease only after MAME/host prerequisites.
Use independent host TCP clients on the LAN plus one actual SSC
serial client (and local console idle); avoid sequential reconnect
masquerading as concurrency. Synchronize starts with barriers after
each distinct login prompt. Each channel has unique nonce/sequence
tokens, capture raw directional bytes and monotonic timestamps,
assert matching token from intended channel and no cross-session data.

For each n=0,1,2 (and separately n=3 extended profile), after 30 s
warmup measure 120 s fully idle, 3 repetitions, timer/KSTAT delta
and wall clock, verify >=85% idle per repetition (no monitor sampling
during interval beyond endpoints). Then 300 echo round trips per
remote and serial per workload, 3 repetitions (900 samples/channel),
randomized fixed seed 100–250 ms inter-command gaps, distinguish first
keystroke after >=10 s quiet, warm typing, prompt-to-prompt. Workloads:
(a) all typing concurrently, (b) one remote repeatedly `ls /bin`
and a sustained output generator while other channels type; rotate
flooding role, (c) one slow reader with tiny receive buffers, (d)
simultaneous HTTP direct fetch of a known 16 KiB+ file (verify hash)
and serial/local filesystem create/read/hash/delete of distinct
files; use staged directory and read-only fixture for HTTP. For
outbound ping/httpget check reservation with HTTP stopped or freed,
then stress competing attempts; record exact capacity refusals.
At two remotes use file operations without pipelines since all 8
pipes are consumed; run pipeline workload at cap one and assert
explicit resource exhaustion/recovery when attempted at cap two.
HTTP may hold only its quota; no promise of HTTP plus outbound
client with one reserved slot. Capture HTTP status/bytes/elapsed,
FS hashes, transfer throughput and each channel p50/p95/p99/max,
timeouts, fairness by per-channel successful samples and latency.
Require no lost/misrouted tokens, no starvation, warm p95<=200 ms,
p99<=350 ms, idle first p99<=650 ms, report maxima and all misses
as failures. Compare to one-client reference for throughput and
serial degradation; require all 300 replies and successful HTTP/FS
without corruption. Profile round duration and syscall/wake counts
via emu traces; retain raw samples including failed connections.

Run 100 cycles alternating orderly logout, FIN with data, abrupt RST,
silent client timeout (test shorter configured time), child exit/kill,
TERM-ignore child, foreground job, daemon SIGTERM and SIGKILL/restart,
with second client staying connected. After each batch of 10 and after
last close, await bounded cleanup (2 s after grace, or configured
timeout plus 2 s), compare free/ups/ps/who/netstat and W5100 states
to same boot idle baseline: OFT, pipes, ProcBanks (distinguish
reclaimable warm cache), PTY availability, no zombies/stale utmp,
all four socket states accounted for, reusable listener. After final
batch repeat concurrent connect and exact echo. Include forced
resource-full/open/spawn failures with no incremental loss, record
refused third connection under stock cap, clean shutdown and disk
fsck. Preserve host logs, emu result.json (complete), timestamps,
profile counters, physical serial transcript, raw latency CSV and
card hashes. Report HOST, EMU and PHYSICAL separately. Any timerless,
gateway-only or incomplete run leaves corresponding claims unverified.

## Decision summary

A gives the simplest bounded stock relay (two remote sessions with
the given idle inventory, one when guaranteeing pipeline headroom).
Three is a capacity extension gated on pipe, PTY, OFT, fd and socket
ownership work. The hard reservation, PTY nonblocking and session
reclamation contracts are required implementation dependencies.
All quantitative new targets are design estimates until exercised on
the exact candidate by the later qualification tasks.

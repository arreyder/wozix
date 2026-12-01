# Native TCP service process under maux

The prototype uses the existing cc65 SDK on the committed networking
baseline `e47b303`. The guest runs maux v1.0 at `599db10` with local
patches 0001–0007. The input `maux-patched.po` had SHA-256
`677db23e73510a00f0b6b60cffcaca997b29a0a9e675d40ed8ccfc1c842c00ab`.
MAME 0.285 runs the enhanced `apple2ee` profile at 1,021,800 Hz
with RAMWorks and the Mockingboard timer. The physical SSC and the
other agents' worktrees are outside this fixture.

Build or restore the pinned patched play image using
`os/maux/build.sh patched`, then run `make maux-netd-test`. The target
copies that image and installs three programs. It validates an
isolated run and a run overlapping a shell directory/sort pipeline.

1. **netprobe** uses the committed C SDK to start a service, exchange
   bytes over private pipes, verify them, and supervise the service.
2. **netd** is an ordinary native process. Its SDK build links the
   portable ca65 IPv4/TCP core, a private socket-like request handler
   and the packet device adapter. It opens native TCP from
   `10.77.0.1:49201` and owns the sender, receive and retry state.
3. **netpeer** runs in a separate bank and owns the peer TCP state
   for `10.77.0.2:8002`. The test device moves complete raw IPv4
   packets in guest pipes. The two guest processes own both TCP
   endpoints and construct the replies.

The gate verifies the TCP handshake, byte-exact echo across multiple
segments, accepted prefixes, partial reads, would-block and readiness
responses, an injected packet loss followed by timed retransmission,
and graceful FIN/EOF. It kills the service with an active connection,
reaps it, observes EOF and opens a fresh connection on new pipes. A
final process listing checks that both fixture processes have exited.

[MAME report](../../build/reports/maux-netd.json) ·
[Native service source](../../apps/maux/netd/service.c) ·
[Packet adapter contract](native-packet-adapter.md)

## Measured overhead

The probe runs eight 128-byte echoes through each path, sending a
135-byte write request each time to exercise a short write and reading
the 128 accepted bytes in two calls. The pipe control uses the same
client RPCs and private service but echoes from its receive buffer.
The TCP case also crosses the raw packet device. Both ranges begin
after native open and exclude process startup, the timer test and
restart. The harness records marks 101–102 for the pipe control and
103–104 for TCP. Multiply the elapsed emulated seconds by
`cpu_clock` to reproduce system-cycle counts.

| Workload | Pipe control | Native TCP through the device fixture |
| --- | ---: | ---: |
| Isolated, emulated seconds | 3.295 | 4.226 |
| Isolated, elapsed system cycles | 3,367,257 | 4,318,189 |
| Isolated, application B/s per direction | 311 | 242 |
| With `ls /bin \| sort \| wc -l`, emulated seconds | 3.453 | 7.538 |
| With pipeline, elapsed system cycles | 3,528,410 | 7,702,821 |
| With pipeline, application B/s per direction | 297 | 136 |

The isolated TCP path took 0.931 seconds more than the pipe
control. The increase includes TCP in both endpoints, the extra
pipe copies and scheduler decisions. The mixed shell pipeline
completed and printed 87. These are elapsed system cycles,
including time waiting for processes to run. Neither the pipe
peer nor the isolated control models a physical line rate.

The frame lengths account for 2,264 app-channel bytes and an
additional 3,072 raw device-channel bytes in the measured TCP
case, including both directions, control and ACKs. Each pipe
transfer copies once into its ring and once out. Agent 2's
approximately 39 cycles per cross-bank byte is a sizing estimate
for these transfers. The end-to-end measurement includes the
syscall setup and other costs as well.

The service executable is 12,784 bytes with 2,175 bytes of BSS,
31 zero-page bytes (five for the packet core), and a reserved
2,048-byte C stack. Its code and workspaces occupy one ordinary
maux process bank. The test-only peer uses another bank and a
9,797-byte executable. The test consumes four pipes and their
kernel rings. A real device could remove the two fixture pipes
and the peer bank.
[Isolated timing marks](../../build/emu/maux-netd/result.json) ·
[Mixed-load timing marks](../../build/emu/maux-netd-mixed/result.json) ·
[Machine-readable overhead report](../../build/reports/maux-netd-overhead.json) ·
[Service linker map](../../build/netd/netd.map)

## Service behavior and integration trade-offs

| Area | Prototype and next shared decision |
| --- | --- |
| Scheduling | The service blocks in a pipe read while idle. Each exchange runs in user space and can be preempted. A single client owns one synchronous request and each packet turn is serialized. A full service needs one wakeup surface for client requests, RX/completions and an absolute timer deadline. |
| IPC and socket API | The private header has operation or status and byte count. Commands implement open, write, read, readiness snapshot and FIN. The benchmark's pipe control and drop injection are fixture operations. Keep `net.h` and the existing offload provider intact. A future socket file kind can map operations to service records with owner, generation and completion. Coordinate number and descriptor changes with the architecture owner. |
| Blocking and readiness | A short accepted prefix is reported separately from current send readiness. `AGAIN` reports TCP backpressure. IPC and the device turn use blocking pipe calls, and readiness is available as a snapshot. A waitable descriptor, wait/recheck and exactly-once cancellation remain shared-interface work. |
| Ownership | A client gives the service a bounded copy, at most 128 active TX bytes. A raw device exchange holds one 576-byte workspace with a 240-byte link limit in this fixture. The service retains one 200-byte RX segment and retransmission data until ACK. Make the production receive window reflect free storage and support partial peer acknowledgments before offering general streams. |
| Timers | Existing `clock()` reports 60 Hz ticks. Service calls carry elapsed deciseconds into the shared core at request boundaries. The loss test waits using existing `sleep` and then issues a readiness query, which advances the clock and causes retransmission. Unsolicited packets and timers during indefinite idle still need asynchronous event delivery. |
| Failure | A failed link clears retained TCP and application state and yields `LINK_DOWN`. Client EOF exits this private service instance. On this baseline external `SIGKILL` leaves descriptors referenced until reap. Reap first, then drain EOF, and bind new sessions to new pipes or a new generation. A shared service needs process-exit and device-reset events plus owner-scoped connection cleanup. |

An early prototype needed nine descriptors during nested pipe
creation. The committed kernel has eight per process and only
allocates ordinary pipe descriptors from 3 through 7. Both daemon
inputs now map to fd 0 with spawn file actions and use the existing
raw MLI READ ABI through the C SDK, preserving binary bytes.
Separate reads of a record header and body stalled in the emulator.
The private protocol now requires one writer and one outstanding
record per direction, with a single write and read per record.
Each record is at most 242 bytes and fits the ring's 255-byte
usable capacity. A short or malformed record ends the channel.
This is a fixture constraint rather than a general pipe message API.

The prototype needed the peer window from SYN-ACK before its first
active write. That correction is enabled only in the service build.
The standalone monitoring images keep their qualified byte hashes.
Compared with a kernel IP stack, the service avoids resident kernel
image growth and keeps the existing ca65 implementation. It spends a
process slot and adds IPC, cross-bank copies and scheduling latency.
Per-application stacks would avoid one service IPC crossing at the
cost of independently owning TCP state and contending for one device.
For this target, measure batched bounded IPC before investing in
shared packet pages or adding kernel mechanisms.

## Original SSC and buffered devices

Agent 2 observed up to 22,088 cycles of interrupt masking under
its MAME shell workload. Its arrival analysis places 9.2% of
arrivals more than one 9600 character time from service. That is
a latency-risk measurement. Continuous receive on the stock SY6551
cannot use the fixture's packet-sized transfer assumption.
[Architecture measurement](../../../apple2-lab-arch/docs/research/maux-architecture.md#51-measured-constraints) ·
[Integration risks](../../../apple2-lab-arch/docs/research/integration-readiness.md)

- **Original SSC.** Keep a receiver-granted single-byte credit unless
  a real buffered receiver can accept a larger grant. Grant after
  the previous byte is consumed, bound partial frames, and resync on
  loss or timeout. Schedule between complete work units. This
  prototype leaves the USART untouched and does not qualify physical
  maux serial receive. Agent 2's analysis puts a 16 ms adapter near
  60 B/s before scheduler and protocol overhead.
- **Buffered devices.** Expose link type, MTU, usable RX capacity,
  completion status and generation. Grant a bounded batch against
  free capacity. A device retains completed packets until consumed
  and returns each buffer exactly once on success, cancellation,
  timeout or reset. Size capacity against measured worst-case
  latency and include time to wake and drain. At 115200 8N1 the
  measured mask interval alone spans about 250 byte arrivals.
- **A2Pico and Uthernet.** An A2Pico channel may advertise framed
  raw IP or an explicit Ethernet type. A raw Ethernet adapter owns
  MAC addresses, EtherType, ARP, next hop and RX release before
  passing IPv4 to the stack. A peripheral socket provider bypasses
  raw IP through its own completion interface and shares the
  coordinated application-facing API.

Agent 2 owns the next shared interface decisions for timed event
wakeups, packet descriptors, service discovery and file lifetimes.
Agent 3 can use the private client as a test case while the Unix
SDK closes. Integrate the native provider behind the coordinated
socket API after those contracts are agreed. Existing offloaded
applications and their gateway are unchanged.

The restarted fixture also creates a fresh packet peer. For a
physical link, use independent service/device generations and a
fresh TCP connection identity. Protect against delayed traffic
from the previous connection when the remote endpoint survives.

## Regression evidence

Go tests, vet, sim65, mos-sim, all 61 default MAME cases, the
benchmark and SHA gates, and the eleven-workload offloaded
network performance gate passed. The established recovery and
standalone networking images matched their qualified hashes.
[Full regression log](../../build/reports/maux-netd-regression.log)

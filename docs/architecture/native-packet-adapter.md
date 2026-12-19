# Native packet interface for maux

The prototype links the production NMOS IPv4 and TCP assembly
without A2MON. It was developed on `exp/native-tcp-streams`
from the local `f0ef921` checkpoint. The packet ABI simulator
test verifies input bounds, ICMP reply generation, TCP SYN-ACK
and byte-exact timer retransmission. Run `make packet-adapter-test`.
The prototype uses the lab stream application. A process-facing
native socket provider still needs the receive and send adapter
described below.

## Packet core contract

| Symbol | Inputs and outputs |
| --- | --- |
| `net_reset` | Initialize or clear the core from its exclusive owner. Changes the TCP initial sequence epoch. |
| `net_address` | Four writable local IPv4 octets. Assign before enabling traffic. |
| `net_packet_ptr` | Linker-assigned zero-page pointer to one contiguous, writable 576-byte workspace. Caller owns it and loads the pointer before each turn. The pointer is preserved on return. |
| `net_input` | A/X supply length low/high. A returns disposition. When A is zero, X/Y supply the output length and the workspace contains a complete raw IPv4 datagram. Other dispositions return zero output length. |
| `net_tick` | A supplies elapsed deciseconds. It returns the same result as `net_input`, including at most one outbound packet. A zero tick can service the other slot without advancing time. |

The core runs in binary arithmetic mode with caller-saved A, X,
Y and flags. Its five linker-assigned zero-page bytes cover the
packet pointer and checksum scratch. The prototype has one
non-reentrant instance with two connection records. Linker data
contains the records, timers, working copy and replay blocks.
There is no polling loop or device register inside the packet core.
Consume the output or transfer ownership before reusing the
workspace. Clamp receive lengths before passing a pointer, then
advertise only actual upper-layer capacity. Preserve explicit
drop and would-block results across the device boundary.

The sim65 map reports about 2.6 KiB of core and fixture-service
code, 535 bytes of persistent data, five zero-page bytes and a
caller-supplied 576-byte workspace. These are linker sizes for the
prototype. Device buffers, kernel queues and process-side socket
buffers add to that budget.

The current implementation supports an unfragmented 576-byte
datagram for ICMP and UDP. A TCP packet must fit 240 bytes,
including headers. The upper layer controls its transmit MSS and
must eventually honor a smaller peer-supplied MSS as well. There
is one outstanding TCP segment per connection, exact cumulative
ACK handling, no out-of-order reassembly and no congestion
control. The lab services consume or echo data in the packet
turn. A socket provider needs buffering, reliable readiness and
receive window updates based on actual free space. The fixed
listener set and HTTP callback do not belong in the kernel.

## Link adapters

| Link | Receive and validation | Transmit and backpressure |
| --- | --- | --- |
| Original SSC | One framed raw IP packet or bounded chunks. Validate link CRC before accepting each fragment. SSC IRQ enqueues bytes or signals the worker. | Receiver grants one transfer credit. Ring and error ownership stay in the SSC adapter. Use 9600 recovery outside maux. |
| A2Pico USB or buffered FIFO | Length-delimited raw IPv4 or explicitly advertised Ethernet frames. Validate and preserve transport type when opening the device. | Explicit buffers, negotiated credit and completions. Publish a descriptor only after copying bytes and capturing a generation. |
| Ethernet | Validate Ethernet header and type. A separate adapter handles link MAC, broadcast, ARP cache and IPv4 routing to a next hop. Negotiate supported frame bounds and drop overflow. | Prepend Ethernet header when ARP resolves. Bound pending resolution work. Test the card's actual mode and frame ownership independently. |
| Offloaded sockets | A provider for the same application operations with its own status and protocol. No raw-IP receive path is required. | Completion comes from the peripheral or gateway. Preserve its destination policy, TLS verification and per-connection cancellation. |

This contract permits future asynchronous descriptor delivery with
a completion and buffer-release boundary. Device interrupts should
record bounded work and wake the single packet owner. They should
avoid entering the packet core or calling ProDOS. For a first maux
prototype, retain one main-memory workspace and postpone banked
receive buffers until the copy, latency and memory budget require
them. Bank selection and return must remain within the current
kernel conventions. Feed elapsed time from an existing monotonic
kernel tick source outside per-process I/O calls. Charge only
elapsed ticks to TCP timers, including time spent waiting for disk.

## Minimal provisional maux provider

The committed `net.h` SDK is the current application interface.
It has an implicit connection per process. The existing `SYS_NET`
28 owns and arbitrates the SSC and its receive ring. It does not
offer kernel sockets, a receive notification primitive for sockets
or file descriptor lifecycle. Preserve the transport and syscall
for the v3 offloaded provider. Start with an explicit backend
selection for native IPv4 literal TCP. Add a small operation
adapter after the kernel and SDK owners agree on a location for it.

| Application operation | Provisional native behavior |
| --- | --- |
| `net_open` | Reserve a record keyed by PID and generation, issue active open, then wait for connected, error, cancel or deadline. Refusal and exhaustion are distinct. |
| `net_read` / `net_status` | Deliver available bytes first. Successful short reads are normal. Report EOF after RX drains. Nonblocking read returns a would-block status when no bytes or EOF are ready. |
| `net_write` / `net_poll` | Accept a bounded prefix. Preserve existing zero-on-full write semantics at the SDK boundary. Report writable only when buffering can accept data. |
| `net_shutdown_write` | Drain application bytes and pending ACK state, then send FIN. Maintain read side and report the FIN readiness bit separately. |
| `net_cancel` / `net_close` | Invalidate waiters and release owned queues on cancel, reset or process exit. Graceful close may retain bounded protocol state after the application releases its handle. |

For a first proof use a single worker queue. Publish readiness and
wake the blocked process only after committing state. Recheck the
generation and readiness after wakeup, timeout and signal delivery.
Use the committed release path for process cleanup after the
kernel audit identifies the right hook. If socket file descriptors
follow, attach the native record to the shared open file entry.
Use the final reference release across fork and dup for close.
Binding, listening, accepting and UDP endpoint operations need
new application API decisions. Keep them provisional.

## Handoff boundaries

- **Agent 2.** Identify a core-owned execution context, five
  available zero-page bytes, resident packet/work queues, a
  monotonic time source, safe process sleep/wake, process exit
  notification, and bank switching rules. Test raw-device ownership
  and 6551 IRQ service under long kernel calls before using the
  foreground engine's rate. The stock diskless NMOS IIe has
  qualified A2MON transport. Physical maux still needs an enhanced
  CPU/ROM configuration, bootable storage and RAMWorks banks. Verify
  the timer and SSC IRQ paths for the physical deployment profile.
- **Agent 3.** The current `anc` supplies netcat-like transfer,
  `nget` supplies client HTTP, and `ntperf` and `ctcp` cover
  byte-exact echo, latency, counters and lifecycle on the offloaded
  provider in MAME. Keep those calls and test programs usable with
  the provisional native provider. Native process-side listeners,
  UDP datagram semantics, HTTP server and descriptor integration
  depend on the shared API decisions. The benchmark-only firmware
  ports stay in the standalone test image.

[Current maux networking API](networking.md) ·
[SDK header](../../sdk/maux/include/net.h) ·
[Prototype](../../firmware/net/packet-adapter.s) ·
[Sustained benchmark](../hardware/native-tcp-streams.md)

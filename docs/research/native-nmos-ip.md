# Initial stock NMOS IPv4 experiment

The original IIe runs the packet handler in main RAM. Linux supplies
a point-to-point interface and carries complete IP packets over the
exclusive SSC connection. The core handles ICMP Echo and UDP port 7.
The existing maux gateway remains the reference for host-offloaded
TCP and TLS. The [stock IIe runbook](../hardware/native-ipv4.md)
records the implementation, results and test commands.

## Candidates and references

| Candidate | Applicable work | First experiment |
| --- | --- | --- |
| IP65 | 6502 assembly, Apple II Ethernet drivers, IP, ICMP, UDP and TCP | Leading candidate for later native protocols. Measure its RAM and zero-page use, and identify where receive and transmit can accept IP packets directly without Ethernet or ARP. [Project documentation](https://cc65.github.io/ip65/), [source](https://github.com/cc65/ip65) |
| uIP 1.0 | Small C stack with an event loop and shared packet buffer | Reference for bounded state and later interoperability. Build with the NMOS compiler targets and measure state, zero page and per-packet cycles before choosing it. [Author's source](https://github.com/adamdunkels/uip), [design paper](https://www.usenix.org/legacy/event/mobisys03/tech/full_papers/dunkels/dunkels.pdf) |
| GeckOS | André Fachat's TCP over SLIP supplies a working architecture reference on 6502 systems | Study the serial delivery and small daemon. Its OS and device assumptions need adaptation for diskless ROM Applesoft entry. [SLIP documentation](https://github.com/fachat/GeckOS-V2/blob/master/doc/slip.7.adoc), [source](https://github.com/fachat/GeckOS-V2) |

## Datagram and link boundary

The core takes a mutable packet pointer and an 8-bit byte count and
returns a disposition. The same byte count describes an in-place
reply. A2MON handles framing, replay, UART and the dashboard. An
A2Pico serial adapter can use the same frames. An A2Pico FIFO or
FPGA DMA can present buffer and length descriptors. Uthernet II
needs an Ethernet and ARP adapter for native IP. Its socket offload
mode can remain a separate maux provider. A FujiNet backend may
supply offloaded sockets or a packet interface if firmware supports
it. Hardware registers live outside the IP core.

The 240-byte MTU leaves room for status and disposition in one
A2MON reply. Fragments and IP options return a disposition. Larger
datagrams will need larger buffers or bounded link segmentation
with total length, offsets, ownership and expiry. A serial reset
must invalidate any partial buffer. IPv4 fragmentation has its own
rules and is outside the present link framing.

## Serial ownership and channels

One serial owner shares one link credit between A2MON management and
IPv4. Existing management IDs are preserved. The bridge polls
counters in-band after at most four IP exchanges. Trace observers
and Prometheus follow the host recording independently of the wire.
Native CALL and physical MCP retain exclusive serial sessions.

For later multiplexing, negotiate a capability and give MCP, IP,
console and telemetry separate bounded queues. Start with one
link credit and reserve management turns. Carry console output
and telemetry in responses to host polls. Measure latency before
adding independently outstanding transactions. Preserve the
watchdog and explicit EXIT to ROM Applesoft.

## Minimal TCP and maux follow-up

IP65 has a ca65 stack, separate Ethernet buffers, Apple II drivers
and an HTTP server. Its normal input path expects Ethernet. Test
injecting an IP datagram before adapting its TCP state machine and
preserve applicable MPL terms if importing a pinned version.
uIP's BSD-style headers and shared-buffer event model provide a
comparison candidate. GeckOS shows SLIP and delivery scheduling
around its own OS interfaces. The current handler uses the RFCs
and A2MON. It imports no candidate stack source.
[IP65 source and license](https://github.com/cc65/ip65),
[uIP API and license](https://github.com/adamdunkels/uip/blob/master/uip/uip.h),
[GeckOS SLIP](https://github.com/fachat/GeckOS-V2/blob/master/doc/slip.7.adoc)

Start TCP with one listening socket, one outstanding segment and
a timer for retransmission and TIME-WAIT. The 240-byte MTU
allows at most 200 TCP data bytes before TCP options. An initial
allocation model reserves 64 bytes of state and one 200-byte
transmit and receive buffer per active connection. This is 464
bytes per connection or 1,856 bytes for four. These are proposed
allowances. TCP state transitions, copies and timers need their
own profile. Exercise retransmission, lost ACKs, flow control and
close before adding an HTTP server on the isolated link.
[TCP specification](https://www.rfc-editor.org/rfc/rfc9293.html)

Keep the [maux gateway backend](../architecture/networking.md)
and add a kernel packet adapter for native ingress and egress.
The eventual socket interface should share descriptor and readiness
semantics across providers. The foreground experiment has no
kernel scheduler or descriptor table.

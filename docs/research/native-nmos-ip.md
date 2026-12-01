# Initial stock NMOS IPv4 experiment

The original IIe runs the packet handler in main RAM. Linux supplies
a point-to-point interface and carries complete IP packets over the
exclusive SSC connection. The experiment starts with ICMP Echo.
The existing maux gateway remains the reference for host-offloaded
TCP and TLS. This document specifies the experiment and its tests.

## Candidates and references

| Candidate | Applicable work | First experiment |
| --- | --- | --- |
| IP65 | 6502 assembly, Apple II Ethernet drivers, IP, ICMP, UDP and TCP | Leading candidate for later native protocols. Measure its RAM and zero-page use, and identify where receive and transmit can accept IP packets directly without Ethernet or ARP. [Project documentation](https://cc65.github.io/ip65/), [source](https://github.com/cc65/ip65) |
| uIP 1.0 | Small C stack with an event loop and shared packet buffer | Reference for bounded state and later interoperability. Build with the NMOS compiler targets and measure state, zero page and per-packet cycles before choosing it. [Author's source](https://github.com/adamdunkels/uip), [design paper](https://www.usenix.org/legacy/event/mobisys03/tech/full_papers/dunkels/dunkels.pdf) |
| GeckOS | André Fachat's TCP over SLIP supplies a working architecture reference on 6502 systems | Study the serial delivery and small daemon. Its OS and device assumptions need adaptation for diskless ROM Applesoft entry. [SLIP documentation](https://github.com/fachat/GeckOS-V2/blob/master/doc/slip.7.adoc), [source](https://github.com/fachat/GeckOS-V2) |

## First vertical slice

1. Load a standalone, NMOS assembly packet handler into free main RAM
   through A2MON. Host-side framing sends one complete IPv4 packet as
   a request and reads back one packet or a rejection. Keep the initial
   MTU at 240 bytes. The A2MON status byte and payload fit one reply.
2. Validate the IPv4 version, header bounds, total length, destination,
   checksum, protocol and fragmentation fields on the 6502. Accept
   IHL 5 and unfragmented ICMP Echo Requests addressed to the Apple.
   Validate the ICMP checksum, build a reply with swapped addresses
   and recomputed checksums, and preserve identifier, sequence and
   payload. Test odd lengths and every payload byte value.
   [IPv4 specification](https://www.rfc-editor.org/rfc/rfc791.html),
   [ICMP specification](https://www.rfc-editor.org/rfc/rfc792.html)
3. Attach Linux TUN in a private local network namespace. Route a
   single test /32 to the Apple address using the 240-byte interface
   MTU. Disable forwarding and keep the host and Apple addresses
   within the local test scope. Pass packets verbatim and capture
   both directions locally. Test positive and negative checksum
   cases directly on the application protocol first. Then verify
   Linux `ping` from the namespace.
4. Compare with MAME using the same handlers and packet fixtures.
   Check the serial wire bytes, exact echo replies, assembler
   instruction counts, clocks, A2TOP-on/off behavior, throughput
   and recovery after a truncated request. Capture a native CALL
   returning the expected registers as an independent indication
   that the 6502 handled the packet.

## Serial ownership and channels

Keep one POSIX serial owner. Reuse the A2MON CRC, escaping, replay
and bounded request/response framing for the first tests. Reserve a
packet command range after reviewing assigned management IDs. The
management client can use its existing command path between IP
transactions. The host already records telemetry outside the wire.

For later multiplexing, negotiate a capability and define separate
logical queues for MCP, IP, console and telemetry. Use one link
credit initially and bound each queue. Give management one turn
between IP packets under load. Carry console output and telemetry
only in replies to host polls. Measure latency before adding
independent outstanding transactions or fragmentation. Preserve
the watchdog and explicit EXIT to ROM Applesoft. Move to larger
packets and TCP after the small ICMP path passes on physical hardware.

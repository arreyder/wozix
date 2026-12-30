# Native TCP and HTTP on the stock IIe

The optional slot 3 NMOS monitor at `$8400` hosts native IPv4, ICMP,
UDP echo and TCP in an isolated experiment. Linux TUN carries complete
IPv4 packets. The NMOS endpoint owns sequence numbers, checksums,
windows, state changes and retry decisions. The HTTP service listens
on port 80 and builds a text response on the Apple. The host only
forwards the bytes.

## Run the physical demonstration

Build with `make firmware tools SSC_SLOT=3`. Ensure the routed ROM
Applesoft console is available and the physical serial lease has been
released. From the repository root run:

```sh
port=/dev/serial/by-id/usb-SERIAL-if00-port0
sudo unshare --net -- scripts/native-ipv4-netns.sh "$port" serve-tcp
```

The helper prints the private namespace's PID. After `TUN ready`,
substitute the actual PID in a second terminal:

```sh
sudo nsenter -t PID -n -- curl --noproxy '*' http://198.51.100.2/
```

The Linux peer remains `198.51.100.1`. The helper creates only the
temporary peer route, disables forwarding inside the namespace and
keeps all traffic local. The serial owner runs without root privileges
after setup. A2TOP shows TCP slots, last scheduler-selected TCP state,
ports, advertised peer window, pending response bytes, retransmissions,
segment counts, packet drops, checksum failures and datagram staging.
The spectator and existing loopback Prometheus exporter receive the
same target counters. The experimental image is backed up, uploaded
and verified under the serial lease. At the end the helper restores
the high-RAM backup and verifies the 9600-baud Applesoft prompt.

For a repeatable test, use `verify-tcp` in place of `serve-tcp`. The
script checks Apple-initiated open to a Linux listener, maximum-size
ICMP, Linux curl and concurrent curl requests. It saves a raw-IP
capture, response bodies, declared-route snapshot, timing and monitor
counters in `build/reports/native-ipv4-tun.*`. The direct serial
fixture runs via `scripts/physical-observability.sh tcp "$port"` and
tests packet loss with byte-exact retransmission, unexpected sequence
numbers, split HTTP headers, checksum failure, zero-window backpressure,
reset, simultaneous peers, datagram staging and serial recovery.

## Limits and resource ownership

- Two fixed TCP connection records, one outstanding TCP segment per
  connection, a 200-byte receive window and an advertised MSS of 200.
  The HTTP response fits one TCP segment and the service snapshots its
  dynamic text per connection for byte-exact retries.
- The monitor implements active and passive IPv4 opens, orderly close
  and in-window reset. The experiment uses one configured peer for
  active opens and waits two seconds in TIME-WAIT. Its isolated-service
  design has no general stream API, congestion-control algorithm,
  out-of-order queue, partial-ACK retransmission or zero-window probes.
  It drops excess peers and holds back a response that exceeds the
  advertised window. A window update can release that response.
- The host feeds monotonic elapsed time in 100 ms units. The target
  expires or retransmits segments and rotates between connection slots.
  Timer service produces at most one outbound packet per poll. The
  HTTP uptime field reports the session's link-provided tick count.
  A2TOP does not measure whole-machine CPU utilization.
- A single 576-byte buffer stages extended ICMP and UDP datagrams.
  The default 240-byte path is kept for TCP and small packets. The
  transport accepts configurable Linux MTUs from 240 to 576. IPv4
  fragmentation and options remain unsupported. Large datagrams
  need at most three 192-byte writes and three reads. Each accepted
  chunk releases the frame credit. The bridge can poll TCP timers or
  management between chunks. Linux queues at most four packets.
- A2MON's CRC must pass before a datagram chunk can copy into the
  bounded staging buffer. Transfer ID, total length, expected offset
  and range are checked before each copy. A new start abandons an
  incomplete packet. Only one buffer can be owned at a time, and a
  completed packet is released after the last reply chunk. TCP slot
  concurrency shares that link credit. External MCP retains exclusive
  serial access between bridge sessions.
- IP core inputs are packet bytes and length. TCP also accepts elapsed
  time and yields a packet. SSC registers, port setup, baud and USB
  latency live in the link adapter. These are suitable boundaries for
  a future A2Pico USB, Ethernet or maux adapter. The host-offloaded
  maux socket gateway remains available.

## Protocol and integration

The established A2MON `$0F` and `$10` commands remain available.
The optional HELLO extension byte after the existing flags has bit 0
for native TCP and bit 1 for staged IPv4. This leaves HELLO flag bit 6
and command bytes `$11`–`$12` for the high-speed SSC branch.
Disposition 9 means a valid exchange had no outbound packet.
Disposition 10 counts a packet refused because the TCP slots are full.

| Command | Request | Successful response after status |
| --- | --- | --- |
| `$18` | elapsed deciseconds, or opcode 1 and two nonzero network-order ports for active open | disposition and optional raw TCP/IP packet |
| `$19` | empty | last selected TCP slot, ports, peer window, pending bytes, counters, staging phase/offset/total and both slot states |
| `$1A` | transfer ID, little-endian offset and total length, 1–192 bytes | disposition and little-endian reply length |
| `$1B` | transfer ID and little-endian reply offset | up to 192 contiguous bytes |

The baseline `$6000`, `$7000` and `$9000` IPv4 image hashes are
unchanged. [SSC integration plan](../research/ssc-network-integration.md)

## Profiles and test scope

`make native-wire-profile` records NMOS MAME pprof data, annotated
assembly and summaries. The in-memory checksum fixture covers
28, 84, 239 and 240-byte IPv4 packets. The wire fixture feeds the
production receive parser without RX wait, then lets an emulated 6551
transmit the native response. The ADC checksum loop and bitwise CRC
are actual CPU work. `ready` polling in that fixture occupies CPU
while the emulated peripheral shifts bytes. No NMOS IRQ cost or
physical Apple CPU utilization is inferred from those wall times.
The initial physical 19200 TUN run of the single-slot image had an
Apple-initiated open and four Linux curl successes. Their connect
times were 75.9–76.4 ms and total times 332.6–396.3 ms for 139-byte
bodies. [Initial native capture](../../build/reports/native-ipv4-tun.wJljFk/tun-ipv4.pcap)

## Two-slot physical results

At 19200 with FTDI latency at 16 ms and A2TOP on, Linux completed
four ordinary and two concurrent curl requests. Each returned the
139-byte target-generated body. The four timed requests connected
in 75.0–89.4 ms and completed in 347.1–364.7 ms. This is 381–400
body bytes per second over each complete transaction. The capture
shows overlapping passive handshakes, one Apple-initiated SYN,
24 target TCP segments and six native HTTP payloads. Independent
checksum computation verified all target replies.

The 576-byte, DF-set ICMP test returned all four Linux pings.
Mean host RTT was 1.232 s at 0.9 s launch spacing. That includes
queueing behind the preceding datagram and management turns.
Management p95 was 64 ms over direct queries and 288 ms when
measured from the active link turn. No UART errors, overruns or
replays occurred during the TUN test. Both TCP slots and staging
were free at the final snapshot.

The separate physical serial fixture passed 14 checks, including
byte-exact SYN/HTTP retransmission, zero-window handling, wrong
sequence, duplicate data, two simultaneous peers, 576-byte ICMP
and UDP, transfer ownership, malformed A2MON recovery and EXIT.
The native image occupied 10,240 bytes at `$8400–$ABFF`. The whole
image range was restored by readback and UART settings returned to
`$0B/$1E`.
[Direct checks](../../../apple2-lab/build/reports/physical-observability.qoMjBB/tcp-selftest.json),
[physical capture](../../../apple2-lab/build/reports/native-ipv4-tun.Jklq4J/tun-ipv4.pcap),
[independent checksum audit](../../../apple2-lab/build/reports/native-ipv4-tun.Jklq4J/packets-verified.json),
[TCP and TUN measurements](../../../apple2-lab/build/reports/native-ipv4-tun.Jklq4J/tun.json)

## Matched NMOS MAME profiles

Cycles at the 1,021,800 Hz stock `apple2e` clock. Both TCP builds
have the same features. The optimized build checks for an odd
Internet-checksum tail once per region. The qualified IPv4 monitor
keeps its original checksum implementation and binary hash.

| In-memory workload | Reference cycles | Optimized cycles |
| --- | ---: | ---: |
| 84-byte ICMP packet | 5,724 | 5,368 |
| 240-byte ICMP packet | 15,016 | 13,880 |
| TCP SYN and generation of SYN-ACK | 6,281 | 6,150 |
| Initial GET and generation of HTTP/FIN | 28,213 | 27,664 |

The optimized TCP GET core used about 199 cycles per delivered
HTTP body byte in this one-response fixture. It excludes wire time.
The UDP wire fixture used 28,284 cycles for the receive parser and
CRC without UART waiting. Packet dispatch and the 9600-baud
emulated reply consumed another 104,117 cycles, including TDRE
polling. The matched TCP SYN framing fixture used 14,246 cycles
on receive and about 61,000 for dispatch and the emulated reply.
The latter intervals are CPU cycles spent partly waiting on the
peripheral. An A2TOP rotation took 9,558 emulated cycles for 32
fields. On the standalone physical TCP image, the matched
dashboard-on and -off four-curl runs averaged 359.5 and 360.5 ms
respectively. This difference is below the observed run-to-run
latency variation.
[Physical dashboard-off control](../../../apple2-lab/build/reports/native-ipv4-tun.l7GmsV/tun.json)
[Reference core pprof](../../../apple2-lab/build/prof/native-tcp-reference-tcp-core/profile.pb.gz),
[optimized core pprof](../../../apple2-lab/build/prof/native-tcp-tcp-core/profile.pb.gz),
[UDP wire profile](../../../apple2-lab/build/prof/native-wire-ipv4/summary.json),
[TCP wire profile](../../../apple2-lab/build/prof/native-wire-tcp/summary.json),
[dashboard profile](../../../apple2-lab/build/prof/a2top-tcp/summary.json)

# Native IPv4 on the stock IIe

The optional diskless image at `$9000` receives complete IPv4
datagrams over A2MON. The original NMOS 6502 validates them and
builds ICMP Echo and UDP port 7 Echo replies. The stock slot 3 SSC
starts in routed 9600 8N1 Applesoft. The experiment negotiates 19200
through the existing reversible protocol after entering the monitor.
It borrows the CRT text page for A2TOP and restores it on exit.

The `$6000` recovery image and `$7000` streaming-CRC A2TOP image
remain available. The physical test takes the serial lease, checks the
BASIC memory boundaries, saves the high-RAM range, uploads and
verifies the experiment, and restores the saved bytes on completion.

## Interfaces and isolation

The Apple address is `198.51.100.2` and the Linux peer is `198.51.100.1`.
The commissioning host's assigned IPv4 addresses and specific
routes did not include either peer. The Linux helper creates an
unnamed private network namespace with only loopback and `a2iie`.
Its only nonloopback route is the 240-byte MTU point-to-point peer
`198.51.100.2/32`. The helper disables forwarding in the fresh
namespace and runs the serial bridge as the original UID
with the FTDI group. The namespace disappears when its last process
exits.

The bridge forwards exact bytes in both directions and records its
exchanges in a raw-IP pcap. A direct serial fixture provides
independent negative cases and compares target replies to an oracle.
The bridge holds one link credit and uses the bounded four-packet TUN
queue. It polls target management after at most four IP transactions
and every five seconds when idle. Console access and an external
physical MCP session require the serial owner to release the device.

## Commands

Build the experiment and host tools from the repository root.

```sh
make firmware tools SSC_SLOT=3
port=/dev/serial/by-id/usb-SERIAL-if00-port0
scripts/physical-observability.sh ipv4 "$port"
```

Run the direct test with serial permissions. It writes a raw-IP pcap
and separate dashboard-on and dashboard-off reports under
`build/reports/physical-observability.*`. It uses the established
BASIC routing and preserves the original 9600 UART setup.

For interactive pings, run the isolated helper with permission to
create a transient network namespace. The shell prints its namespace
PID. Once it prints `TUN ready`, use that PID from another terminal.
The bridge exits after two minutes and restores the IIe to BASIC.

```sh
sudo unshare --net -- scripts/native-ipv4-netns.sh "$port" serve
sudo nsenter -t PID_PRINTED_ABOVE -n -- ping -4 -c 4 198.51.100.2
```

The same helper's `verify` mode checks regular pings at four sizes,
UDP echo with a normal Linux socket, a deliberately saturated
queue, and post-burst ping. It saves the route table, capture,
kernel link counters, ping results and management latency summary in
`build/reports/native-ipv4-tun.*`.

## Observability and recovery

A2TOP shows the peer address, baud and link status, IP and UDP/ICMP
counters, rejected packets and checksums, IP bytes, the last native
disposition, and the monitor's zero waiting-datagram queue.
Monitor packet counters are 16-bit and byte counters 32-bit. The
foreground monitor has no CPU utilization counter. The existing
VBL count samples video transitions while polling.

`a2watch` follows the shared physical recording. Its existing
Prometheus endpoint publishes target counters as
`apple2_monitor_snapshot{counter="ip_..."}`, recorded IPv4
dispositions as `apple2_native_ipv4_packets_total`, and management
transaction latencies in `apple2_serial_operation_seconds`.
Kernel TUN drops are reported by `ip -s link`. Monitor drops count
datagrams specifically rejected by the Apple. The target TX counter
counts replies built for the serial transmitter.
[Physical Prometheus scrape](../../build/reports/native-ipv4-prometheus.txt)

Normal EXIT, Escape at the physical keyboard, or the existing
idle watchdog restores 9600 Applesoft. In an interrupted physical
test, the saved `original-9000.bin` can be reloaded from the
`$6000` recovery monitor using the
[diskless runbook](stock-iie-serial.md#diskless-a2mon-workflow).

## Packet handling

The experiment accepts fixed 20-byte IPv4 headers and complete,
unfragmented datagrams from 28 to 240 bytes. The core verifies total
length, destination, TTL, fragmentation flags and IPv4 checksum.
It validates ICMP Echo Request type/code and checksum. UDP echo
requires destination port 7, a nonzero source port and consistent
lengths. The UDP checksum uses the IPv4 pseudo-header. A zero UDP
checksum is accepted on input as specified for IPv4 and a computed
zero is encoded as all ones on output. The core preserves payloads
and recomputes the checksums it sends. Unknown protocols, wrong
addresses and malformed frames are covered by direct fixtures.
[IPv4](https://www.rfc-editor.org/rfc/rfc791.html),
[ICMP](https://www.rfc-editor.org/rfc/rfc792.html),
[UDP](https://www.rfc-editor.org/rfc/rfc768.html)

The core owns one writable packet pointer, three checksum bytes in
zero page, and two length bytes. The A2MON adapter reuses the RX
and reply buffers. There is no per-packet allocation or platform I/O
inside the packet handler.
[Transport and next steps](../research/native-nmos-ip.md)

## Physical measurements

At 19200 with A2TOP on, direct driver tests produced 113 exact ICMP
and 49 exact UDP replies from 177 datagrams. The Apple rejected all
15 malformed datagrams, including incorrect addresses, length and
IPv4, ICMP and UDP checksums. It accepted the next request after a
truncated serial transmission. Seven sampled 64-byte RAM regions,
including the lower stack, both monitor entries and unrelated RAM,
matched before and after. A2TOP off produced identical packet counts
and nearly identical latency. Neither run reported UART errors,
overruns, A2MON CRC errors or cached retransmissions. Each run moved
18,785 IPv4 reply bytes. The helper restored and verified all 5,888
bytes of the high-RAM image range and returned to the original
`$0B/$1E` UART settings.

| ICMP application bytes | Direct RTT p50 | Direct RTT p95 | Payload B/s per direction |
| ---: | ---: | ---: | ---: |
| 0 | 48.00 ms | 48.07 ms | 0 |
| 1 | 48.01 ms | 48.03 ms | 20.8 |
| 31 | 80.00 ms | 80.03 ms | 387.5 |
| 56 | 112.01 ms | 112.09 ms | 499.9 |
| 147 | 208.01 ms | 208.19 ms | 706.6 |
| 211 | 288.00 ms | 288.22 ms | 732.6 |
| 212 | 288.01 ms | 288.13 ms | 736.1 |

Each row covers 16 host-clock measurements with A2TOP enabled.
The interleaved 64-byte management read was 47.96 ms p50 and
48.01 ms p95. A 212-byte application UDP echo ran at 738.7 B/s
per direction. The direct pcap records packets immediately before
sending and after decoding the Apple reply.
[On results and CRT readback](../../build/reports/physical-observability.ZOfcgh/19200-on.json),
[off results](../../build/reports/physical-observability.ZOfcgh/19200-off.json),
[direct raw packet capture](../../build/reports/physical-observability.ZOfcgh/direct-ipv4.pcap)

The first isolated TUN run got 32/32 Linux pings across 0, 1, 56
and 212 bytes of ICMP payload, plus five exact Linux UDP socket
echoes. Linux measured 116.90 ms mean RTT for 56-byte payloads
and 290.63 ms for 212-byte payloads. There were no losses at that
pacing. A flood overfilled the host queue. The kernel recorded
481 transmit drops in its burst snapshot, while the Apple accepted
all 62 datagrams it received in the session. All four pings
succeeded after the burst. A management counter request took
31.96 ms p50 and 34.81 ms p95. Including the in-flight IP exchange
ahead of it, management took 311.81 ms p50 and 321.79 ms p95
during the mixed traffic and flood. These figures use host time.
[TUN capture](../../build/reports/native-ipv4-tun.vOgdmc/tun-ipv4.pcap),
[bridge and target counters](../../build/reports/native-ipv4-tun.vOgdmc/tun.json),
[recovery check](../../build/reports/native-ipv4-tun.vOgdmc/recovered.txt)

The bounded repeat reproduced 32/32 regular pings and all five UDP
echoes. Linux measured mean RTTs of 116.36 ms for 56 bytes and
291.30 ms for 212 bytes. The 40-packet burst got three replies
within the ping window and the kernel reported 34 transmit drops
at the burst snapshot. All four subsequent pings succeeded.
All 47 TUN requests and 47 responses in the full capture matched
the decoded serial datagrams byte-for-byte. Every returned IPv4
and transport checksum verified independently.
[Bounded TUN capture](../../build/reports/native-ipv4-tun.1MdVZn/tun-ipv4.pcap),
[serial comparison](../../build/reports/native-ipv4-tun.1MdVZn/serial-capture-match.json),
[MCP and prompt postcheck](../../build/reports/native-ipv4-mcp-check.jsonl)

## Emulator cycles

`make ipv4-profile` runs the same production core in MAME 0.285
stock `apple2e` at 1,021,800 Hz. The measured intervals cover
the core call and timing markers, excluding the UART and host.
The four packet sizes 28, 84, 239 and 240 consumed 2,195, 5,685,
14,981 and 14,977 cycles (roughly 2.1, 5.6, 14.7 and 14.7 ms
at the emulated clock). One dashboard rotation took 8,546 cycles
for 24 fields, or about 356 cycles per field. Rendering is split
across UART idle windows. Physical dashboard-on/off packet timing
showed no measurable difference at this test's resolution.
The checksum routine accounted for 93.9% of the four in-memory
profiles. The 84-byte in-memory case took about 5.6 ms against a
112 ms median direct physical serial round trip.
[Core profile](../../build/prof/native-ipv4/profile.pb.gz),
[annotated assembly](../../build/prof/native-ipv4/annotated.txt),
[dashboard profile](../../build/prof/a2top-ipv4/summary.json)

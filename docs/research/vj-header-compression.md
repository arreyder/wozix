# Van Jacobson TCP/IP header compression on the serial link

Status (2026-11-30): **host-side prototype**, `internal/vjhc`. It is
standalone and does not touch the native TCP work. The prototype
round-trips byte-exact on synthetic traces and resynchronizes after link
errors. No 6502 implementation exists yet; cycle costs below are
estimates and are labeled as such.

References: [RFC 1144](https://www.rfc-editor.org/info/rfc1144/)
(Jacobson, 1990, "Compressing TCP/IP Headers for Low-Speed Serial
Links") and [RFC 2507](https://www.rfc-editor.org/info/rfc2507/) (IP
header compression, including IPv6, UDP and lossy-link negotiation). The
prototype implements RFC 1144 for IPv4/TCP. RFC 2507's extra machinery
(IPv6, UDP contexts, CRC-checked generations) is not needed for one
IPv4 serial link with its own CRC-16 framing.

## What it does

RFC 1144 keeps the last header of each TCP connection on both ends of
the link and sends only what changed. A one-byte change mask says which
fields follow. Deltas take one byte, or three when they are larger than
255. The TCP checksum is always carried. Two special codes cover the
common shapes:
- **Echoed interactive traffic:** sequence and ack numbers both advance
  by the last data length.
- **Unidirectional data:** only the sequence number advances by the last
  data length.

Anything unusual goes uncompressed and refreshes the receiver's state.
Unusual means SYN/FIN/RST, missing ACK, fragments, option or TOS
changes, large jumps, duplicate ACKs or retransmissions. Packets above
the link remain standard IPv4/TCP, and the receiver rebuilds the full
header, including a fresh IP checksum.

## Prototype results (unit tests, `go test ./internal/vjhc -v`)

| Trace | Packets | Header bytes per packet on the link | Uncompressed |
|---|---:|---:|---:|
| Telnet-style: keystroke with PSH, 1-byte echo, pure ACK | 600 | **4.79** | 40 |
| Bulk: 200-byte segments, ACK every second segment | 450 | **5.82** | 40 |

Figures include the link's packet-type byte and the uncompressed first
packet of each connection. For bulk transfer the link carries 0.80 of
the IP bytes. Round trips are byte-exact for every packet. Loss recovery
was tested too. After a damaged frame (`LinkError`) the decompressor
discards compressed packets. TCP's retransmission repeats a sequence
number the compressor already sent, so it goes uncompressed and
resynchronizes the context.

## Cost and benefit per packet

The wire time per character comes from `docs/research/ssc-115200.md`.
The current framing adds about 10 bytes per frame (flags, SEQ/CMD/LEN,
CRC, an occasional escape).

| | 9600 | 19200 | 115200 |
|---|---:|---:|---:|
| Wire time of the 35 header bytes saved | 36 ms | 18 ms | 3.0 ms |
| Keystroke echo round trip, wire only, uncompressed (2 × 51 bytes) | 106 ms | 53 ms | 8.9 ms |
| Same with RFC 1144 (2 × ~17 bytes) | 35 ms | 18 ms | 3.0 ms |
| Estimated 6502 decompress cost (below) | ~0.9 ms | ~0.9 ms | ~0.9 ms |

**6502 cost (estimate, not measured).** Counted from the operations
RFC 1144 decompression needs:
- parse the change mask and slot: ~30 cycles;
- apply up to four 16/32-bit deltas: ~150;
- update the IP length and ID: ~40;
- recompute the 20-byte IP header checksum: ~250;
- place the 40-byte header before the data: ~450, or 0 if the IP layer
  reads it from the context.

That is roughly 0.5–1 ms per packet on the 1.02 MHz NMOS 6502.
Compression for sending is similar, plus field comparisons: about
0.8–1.2 ms.

**Memory per context:** the last header (40 bytes, more with options) and
a few bytes of state, about 48 bytes per connection per direction. Sixteen
slots in each direction take about 1.5 KB, which fits one RamWorks bank
easily. A single interactive connection needs 96 bytes.

**Conclusion.** The wire saved per packet is worth 30–40 times the CPU
it costs at 9600 and 19200, and about 3 times at 115200. ACK-only
packets drop from 40 to about 4 bytes, which matters most for
interactive Telnet/SSH-style traffic and for any rate below 115200. It
is worth building for the serial link; it is irrelevant on Ethernet.

## Integration proposal (for the native networking work; not done here)

1. **Placement:** keep it a link-layer filter, below IP and above the
   serial framing. The IP/TCP stack is unchanged, and both ends see
   standard packets.
2. **Negotiation:** add a capability bit to the link's hello
   exchange. Without it both sides send plain IP, the same idea as
   IPCP's Van Jacobson option in PPP.
3. **Frame type:** carry the packet type (IP, uncompressed TCP,
   compressed TCP) in the existing frame command byte, so no extra byte
   is needed.
4. **Error path:** call `LinkError()` on any CRC, length or overrun
   rejection by the serial engine. TCP's retransmission then
   resynchronizes. On reconnect, clear all contexts on both sides,
   which the epoch mechanism already in the v3 gateway can signal.
5. **6502 side:** decompress into the receive buffer's header area in
   front of the data, and keep contexts in a RamWorks bank. Measure the
   real cycle cost with the deterministic profiler before tuning.

The host side would live in the gateway (or a TUN bridge) as
`internal/vjhc`. It stays independent of Agent 1's branch until its
owner decides to integrate.

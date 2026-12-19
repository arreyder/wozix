# Sustained native TCP on the stock Apple IIe

The test image uses the original SY6551 in slot 3, the FT232R and
software pacing. The stock NMOS 6502 owns TCP state and the data
generator, sink and echo service. Linux runs ordinary TCP
clients on an isolated TUN peer. Ports 8000, 8001 and 8002 serve
the sink, source and echo fixtures. Port 80 retains the native
HTTP demo. The stream fixture never connects to a non-lab network.

## Reproduce

From the networking worktree, build with
`make firmware tools stream-firmware hs-guard packet-adapter-test`.
Check the shared serial lease and the routed 9600 Applesoft
prompt. A session installs the stream image with readback from
the existing recovery monitor, saves the TUN capture, restores
RAM, and checks UART control at 9600.

```sh
main="$(cd ../apple2-lab && pwd)"
port=/dev/serial/by-id/usb-SERIAL-if00-port0
rate=115200
sudo env A2_IP_RATE="$rate" A2_IP_ENGINE=true A2_IP_DURATION=90s \
  A2_SERIAL_LOCK="$main/build/run/physical-ttyUSB0.lock" \
  A2_TRACE="$main/build/run/apple2-spectator.jsonl" \
  unshare --net -- scripts/native-ipv4-netns.sh "$port" bench-tcp
python3 scripts/native-tcp-audit.py build/reports/native-ipv4-tun.REPORT \
  "$rate" "$main/build/run/apple2-spectator.jsonl"
```

Set `A2_IP_FTDI=1` on the `sudo env` line for the 1 ms A/B.
The physical helper records the original 16 ms setting and
restores it under the same lease using `a2hs latency restore`.
After a forced host crash, use that same command under the shared
lease and recover the session's saved `original-8100.bin` using
the documented Applesoft recovery monitor. For 19200 allow at least
115 seconds for the benchmark traffic.

The Linux fixture uses `TCP_NODELAY` and requests quick ACKs.
Each bulk direction transfers 8,192 application bytes (the byte
sequence 0–255 repeated 32 times, at least 41 payload segments).
Elapsed time includes the final EOF and avoids the connection
setup for single-client bulk rates. Two readers start together
for the parallel test. The mixed test opens a real echo socket
with fixed four-byte messages while a second socket downloads.
The independent audit verifies captured IP and transport checksums,
reassembles and validates acknowledged payload in both directions,
and confirms actual overlap on the wire. It estimates wire
occupancy from timestamped escaped serial bytes at 8N1.

## Physical measurements

All rates are useful application bytes per second. Latencies are
Linux wall-clock milliseconds.

| Workload | 19200 / FTDI 16 ms | 115200 / FTDI 16 ms | 115200 / FTDI 1 ms |
| --- | ---: | ---: | ---: |
| Apple receives | 994 | 3,325 | 4,802 |
| Apple transmits | 923 | 2,272 | 3,298 |
| Bidirectional echo, per direction | 591 | 1,818 | 2,458 |
| Two concurrent downloads, aggregate | 912 | 2,223 | 3,236 |
| Download with interactive peer | 705 | 1,694 | 2,649 |
| Interactive alone, p50 / p95 | 128 / 141 | 45 / 61 | 18 / 31 |
| Interactive during bulk, p50 / p95 | 349 / 384 | 117 / 168 | 58 / 105 |
| Management queries, p50 / p95 | 64 / 64 | 32 / 32 | 9 / 9 |
| Management queued behind IP, p50 / p95 | 256 / 368 | 104 / 124 | 66 / 85 |
| 84-byte ping, mean | 111 | 36 | 23 |
| 576-byte ping, mean | 1,207 | 296 | 187 |
| Bulk receive wire occupancy, host TX | 66% | 36% | 53% |
| Bulk transmit wire occupancy, host RX | 64% | 26% | 38% |
| Duplex serial wire occupancy, host TX / RX | 40% / 42% | 20% / 21% | 27% / 29% |

Both download flows carried application data concurrently for
17.06, 6.98 and 4.81 seconds in the three runs. Each peer was
within 2% of the other at 115200. All sixteen mixed echo requests
completed while the bulk flow remained active at each link
setting. Sixteen samples make the observed interactive p99 the
same as the maximum. The raw sample arrays are retained.

Each run completed all eight pings and reported zero target
TCP retries, target packet rejections, physical UART errors,
overruns, CRC failures or serial replays. The capture found zero
retransmitted payload segments. Linux reported zero link drops.
A2TOP stayed enabled. At 115200 the host refreshes its fields
in granted quiet windows. The wire engineering ceiling at
115200 8N1 is 11,520 wire bytes per direction per second.
Escaping, TCP/IP headers, management and idle intervals account
for the difference from useful payload. The four-packet TUN
queue and one link credit stayed in place. The capture measured
200 bytes of peak unacknowledged Apple TCP payload per flow.
The kernel's instantaneous queue depth was not sampled.

The longest host packet turns, including the staged 576-byte
datagram path and intervening management, were 1,024, 304 and
195 ms. These values include serial and host waiting. They
measure elapsed turns from the adapter, separate from on-CPU
polling or the maux scheduler.

[19200 measurement](../../build/reports/native-ipv4-tun.gbmPGM/streams.json) ·
[115200 at 16 ms](../../build/reports/native-ipv4-tun.2eJdH4/streams.json) ·
[115200 at 1 ms](../../build/reports/native-ipv4-tun.Y19rtx/streams.json) ·
[Independent packet and wire audit](../../build/reports/native-ipv4-tun.Y19rtx/packets-verified.json) ·
[Raw packet capture](../../build/reports/native-ipv4-tun.Y19rtx/tun-ipv4.pcap)

The first 19200 capture and its byte audit passed. Editing the
running shell helper disrupted its exit status after the traffic
finished. RAM readback and the 9600 UART check still passed. The
table uses the clean rerun, which reproduced the bulk rates
within 0.2%.

## Physical peer-window and fault checks

The direct serial test used a synthetic TCP peer with one ACK per
segment. It timed the same 8,192-byte target source at 115200 with
the 16 ms FTDI setting. It verified each segment's sequence and
payload. The test omits the Linux TCP/TUN scheduler from the path.

| Peer receive window | Payload segments | Elapsed | Useful B/s |
| --- | ---: | ---: | ---: |
| 37 bytes | 222 | 8.209 s | 998 |
| 200 bytes | 41 | 3.045 s | 2,690 |
| 4,096 bytes | 41 | 3.045 s | 2,690 |

The physical fault fixture also passed zero-window reopening,
byte-exact source retransmission, echo buffer pressure, remote
reset cleanup and half-open slot reclamation after the four-retry
budget. Run the direct fixtures with `A2_IP_RATE=115200` and
`scripts/physical-observability.sh ssc-streams "$port"` under
the same lease and serial group.
[Physical direct test and RAM recovery](../../build/reports/physical-observability.PVsJXs/session.txt)

## CPU time and connection scaling

MAME 0.285 stock `apple2e` uses an NMOS 6502 at 1,021,800 Hz.
The in-memory fixture measured 5,907 cycles for SYN receive and
SYN-ACK construction, and 27,839 cycles for accepting and
constructing a 200-byte echo reply. The latter is roughly 139
cycles per echoed byte, excluding link framing and waiting.
Checksum, replay storage, packet construction and state movement
are accounted in the annotated assembly and cycle-weighted
profile. Across both core operations, checksum accounted for
41% of flat cycles, packet emission for 21%, receiving and
copying echo data for 13%, and per-byte replay loads for 10%.
Generate it with `scripts/profile-tcp-core.sh ssc-streams`.
[Cycle-weighted profile](../../build/prof/native-ssc-streams-tcp-core/profile.pb.gz) ·
[Annotated assembly](../../build/prof/native-ssc-streams-tcp-core/annotated.txt)

The separate deterministic 115200 SSC MAME fixture observed
178 cycles at most from the first RX poll to a data read and
110 cycles from the first TX poll to a data write. RX includes
waiting between frames. These are the longest completed intervals
in that fixture. The physical serial counters are the separate
overrun evidence, and the CPU remains in a foreground monitor
while idle. No physical CPU utilization or maux scheduling
latency is inferred from the emulator trace.
[SSC poll results](../../build/reports/streams-hs-profile.log) ·
[SSC cycle-weighted profile](../../build/prof/hs/profile.pb.gz)

- Each additional connection at this design point needs at
  least 236 bytes (36-byte saved record and 200-byte replay slot).
  One 36-byte working record, device RX/TX, and the 576-byte
  IPv4 workspace are shared. In the benchmark image the guarded
  load is 13,824 bytes at `$8100–$B6FF`. The 9600 recovery and
  A2TOP images occupy disjoint ranges. Reusing the existing
  HTTP storage for stream replay required 15 more bytes per slot.
  The benchmark image omits ZX02. Both original SSC images
  retain it.
- One pending segment imposes a per-flow goodput ceiling of
  one MSS per ACK turn. The physical window test showed flat
  goodput once the peer offered at least 200 bytes. Two peers
  make progress together and share nearly the same aggregate
  capacity as one peer. A wider transmit flight and a larger
  Apple receive window remain separate experiments.
- A second pending segment would add at least another
  200-byte replay buffer per flow plus sequence/timer state,
  partial ACK processing and bounded queue rules. A shared
  buffer pool could reclaim idle allocations. For two active
  transmitters it still needs two immutable replay blocks.
  Sharing with frame RX/TX or the live datagram staging buffer
  would violate replay ownership. In the current implementation,
  lookup and timeout rotation explicitly handle two records.
  Enlarging the table also needs replacing the signed-byte
  initialization loop and validating offset width and starvation.
- The direct fixture verifies zero window, byte-exact timeout
  retransmission and reset cleanup. The existing TCP fixture
  also checks malformed checksums, sequence rejection,
  retransmission fairness and refusal of a third peer. For use
  by application processes, size the advertised receive window
  to real free storage and add write wakeups, partial ACK
  handling and longer production-oriented timeout policy.

[Working adapter and maux boundary](../architecture/native-packet-adapter.md) ·
[Guarded integration](ssc-native-memory.md) ·
[Native HTTP baseline](native-tcp.md)

## Regression gates

Go tests, vet and targeted race checks passed. Both simulator
suites, the standalone packet adapter test, all 59 default
MAME cases, the benchmark and SHA gates, and the eleven-workload
maux network gate passed. The recovery, dashboard, 19200 and
guarded integrated binaries retained their qualified hashes.
After expanding the TCP fault fixture, the new stream case and
both established TCP cases passed again in MAME.
[Full regression](../../build/reports/streams-regression.log) ·
[Final TCP fixtures](../../build/reports/stream-mame-final.log)

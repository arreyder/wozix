# Integrating the independent SSC and native networking work

The native networking and SSC experiments developed independently.
Keep the local `main` and `exp/ssc-highspeed` histories intact and
practice integration in a separate worktree and branch after freezing
both tested revisions. Keep `feat/maux-unix` out of this integration.

## Observed results and source audit

Agent 2's initial eleven commits ran from `a04bfa6` through
`ab50122` on top of `e6a0a4d`. The final review and lease release
added `fbeb950` and `4ed0d58`. Agent 2 measured 115200 8N1 on the
original slot 3 SY6551. The 1 ms FTDI setting reduced a one-byte
115200 echo from 16.0 to 2.2 ms. In its separate 19200 engine
comparison that exchange went from 16.0 to 9.0 ms. Software credits
were required for bursts. The stock cable routes SSC RTS to host
DCD, and the FTDI adapter cannot use it as CTS. ZX02 improved
compressible provisioning at 9600 and 19200. Decoding generally
outweighed the saved wire time at 115200. RFC 1144 remains a local
host prototype. Its 6502 feasibility numbers are estimates.
[Agent 2 handoff](../../../apple2-lab-ssc-hs/docs/handoff-ssc-highspeed.md),
[SSC mechanism and timings](../../../apple2-lab-ssc-hs/docs/research/ssc-115200.md),
[ZX02 comparison](../../../apple2-lab-ssc-hs/docs/research/compression-6502.md),
[RFC 1144 prototype](../../../apple2-lab-ssc-hs/docs/research/vj-header-compression.md)

The networking build's normal RX path waits for RDRF in `ready`
before the data read and tests only the error bits from that status
sample. The pending baud path also waits only for RDRF. A physical
SY6551 can retain parity, framing and overrun status after a data
read. Software must never treat a remaining error bit as a waiting
byte. New chunk offsets are applied after the entire A2MON frame CRC
passes. The 19200 transport and its recovery handshake remain the
networking qualification baseline.

| Physical finding | Networking disposition |
| --- | --- |
| Sticky parity, framing and overrun flags | Receive and pending-baud loops require RDRF before a data read. |
| Overrun may preserve a newer start flag | The conservative one-credit path rejects error-marked bytes and recovers at the next clean frame flag. The high-speed engine has a separate between-frame guard exception. |
| Corrupt header may direct an early store | Staged IP copies require a verified frame CRC and an exact bounded offset. |
| RTS wired to DCD, host CTS always asserted | The qualified 19200 path uses one protocol credit and assumes no hardware flow control. |
| 115200 baud and physical write drain | The networking benchmark stays at 19200, where baud changes follow an acknowledged handover. Explicit drain belongs in the combined host adapter before every rate change. |
| FTDI 16 ms and 1 ms latency | The TCP baseline used the observed 16 ms setting. Future comparisons must restore it after the test. |
| Transient Applesoft character loss | Bootstrap requires exact echoes and verifies uploaded RAM. A failed echo stops provisioning. |

## Integration outcome

The isolated branch `integration/ssc-native-tcp` uses the
networking checkpoint `cee138d` and the SSC handoff `4ed0d58`.
The memory conflict was resolved in the linker layout and
foreground dispatch contract. The combined image passed physical
19200 packet tests, 115200 streaming tests and interleaving of
TCP, IP datagram staging and streamed WRITE at 115200. The host
drains queued serial bytes before switching baud and leaves the
adapter at its existing latency setting. The FTDI 1 ms A/B and
RFC 1144 remain separate experiments. Retain the original
9600 recovery image and both independently buildable images.
[Layout and evidence](../hardware/ssc-native-memory.md)

## Integration sequence and follow-up

1. Record exact branch tips, firmware hashes and hardware owner.
   Reproduce both test suites independently. Run the two qualified
   recovery-image hash gates. Retain direct wire captures and raw
   19200 Linux traffic as the comparison set.
2. For a future FTDI latency experiment, share the device-wide
   physical lease and preserve the original adapter setting.
   Exercise normal exit, signals and crash recovery before enabling
   it for network sessions. Measure 16 ms and 1 ms at 19200 using
   the same packet sizes and curl fixture.
3. Reconcile the monitor serializer and HELLO decoder explicitly.
   Preserve hardware command bytes `$11`–`$12` and the SSC flag bit
   6. The networking extension uses `$18`–`$1B` and a separate
   HELLO byte. Both builds presently consume their available zero
   page and their load ranges overlap. Reuse only scratch bytes
   whose live ranges are disjoint, pin layout and keep the
   9600 fallback. Start with distinct transport profiles.
4. Add the byte-time engine behind the frame and packet boundary.
   Confirm it finishes all frame bookkeeping before the host can
   transmit the next burst. Verify the header and range before
   any destination store, and validate with deliberate corrupt
   header, guard and CRC cases, stale offsets, partial bursts,
   wrong-rate rollback and independent readback. Keep the bulk
   memory mode and raw networking opt-in until combined physical
   tests pass. Sample the dashboard only in explicitly granted
   quiet windows at 115200.
5. Evaluate ZX02 for provisioning and RFC 1144 for serial IP
   independently after correctness gates pass. An RFC 1144 filter
   belongs below IP and must invalidate both directions' state
   on link loss and monitor reentry. Leave raw packets available
   for diagnostics and Ethernet. Check the exact base identity
   before any delta transfer and verify the final image.
6. Prepare maux with one shared packet API and separate raw and
   offloaded socket providers. An original SSC backend can give
   bounded, receiver-granted bursts. A2Pico can supply buffered
   descriptors, and Uthernet can provide raw Ethernet with its own
   ARP/device adapter. Preserve the existing native and offloaded
   socket behavior above this boundary. Research asynchronous
   descriptor ownership separately from this implementation.

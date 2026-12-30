# Combined SSC and native TCP memory ownership

This integration branch is based on networking checkpoint `cee138d`
and the transferred SSC tip `4ed0d58`. The 19200 standalone TCP and
115200 standalone SSC images each remain independently buildable.
The combined load sits above the qualified `$7000` monitor. Switching
images uses the `$6000` recovery monitor with a verified RAM backup.

## Stock slot 3 combined image

The linker restricts zero page to `$06–$1F` and the combined image
to `$8100–$B7FF`. The unenhanced IIe runs the 14,080-byte image in
main RAM. The physical installer checks the BASIC variable-table end,
HIMEM and exact binary length before any upload. The screen backup,
packet buffer and both TCP records are inside the protected monitor
range.

| Region | Range | Owner and lifetime |
| --- | --- | --- |
| Zero page | `$06–$1F` | Saved to main RAM at entry, restored on EXIT or watchdog. |
| 6502 hardware stack | `$0100–$01FF` | Applesoft owns the entry frame. The foreground monitor borrows the current stack. It saves S and the caller's flags before dispatch and restores both on leave. |
| Main 40-column text page | `$0400–$07FF` | A2TOP borrows visible cells. Original bytes live in the combined SCREEN segment while displayed. |
| Compressed input scratch | `$1000–$1EFF` | Host-provisioned DECOMP source for combined tests. Clear of current BASIC program data and decoded output. |
| Bulk write and decoded output scratch | `$2000–$5FFF` | Qualification buffer; preserve the initial bytes and verify them after tests. |
| Recovery monitor | `$6000–$6692` | Outside the combined image and test scratch. |
| Qualified A2TOP image | `$7000–$80FF` | Outside the combined image and test scratch. |
| CODE | `$8100–$A401` | NMOS command dispatcher, UART engine, packet core, HTTP, ZX02 and diagnostics. |
| RODATA | `$A402–$A958` | Constant templates, tables and labels. |
| DATA | `$A959–$AE28` | Frame replay, UART and rate state, TCP records and staged-packet metadata. |
| HSTAB | `$AF00–$B0FF` | Two page-aligned 256-byte CRC lookup tables. |
| PACKET | `$B100–$B33F` | Single 576-byte staged datagram, independent of the UART frame and compressed-input buffers. |
| SCREEN | `$B400–$B7FF` | Saved text page. |

The original SSC-only provisioning convention `$8100–$8FFF` for
compressed input overlaps the combined **code**. Its standalone
variant keeps that convention. The combined CLI selects `$1000` for
its host staging buffer and checks BASIC before touching it. WBEGIN
and DECOMP reject writes into the active image and into zero page or
stack. DECOMP also checks input/output overlap and range before decoding.
The on-wire write header check precedes the first direct store. Final
whole-range VERIFY retains its role after a data or header error.

The UART RX and TX frame buffers are distinct 256-byte objects at
`$A983` and `$AA83`. The TCP working record is 36 bytes at `$ABE5`,
the two 36-byte saved records start at `$AC09`, and the independent
185-byte HTTP replay buffers start at `$AC60` and `$AD19`. A staged
IP packet can remain live across a streamed memory write or TCP timer
poll. The saved frame reply remains in TX for same-sequence replay.

## Scratch aliases and dispatch contract

- `$08–$09` is `ptr`, aliased as `ip_ptr` and ZX02's `zb_dst`.
  An IP transaction establishes it at entry. The decoder establishes
  its own destination after validation. Streamed writes persist the
  validated window in DATA and build the pointer for each data frame.
  No completed operation requires this pointer on the next frame.
- `$1D–$1E` is the SSC transmit/ZX02 source pointer in UART or
  compression work. It is the IP one's-complement accumulator
  during packet processing. The SSC sender reloads its own source
  immediately before starting a reply. `$1F` holds the UART poll
  divider or the IP checksum limit. The combined sender resets
  the divider before writing the first reply flag.
- The 6502 executes one foreground stack at a time with IRQs masked.
  The dispatcher runs after the UART engine verifies a control
  frame. TCP does not yield or invoke transport routines while it
  owns the aliases. Streamed WRITE data are the dedicated pre-CRC
  store path with a checked header and range. Raw control and IP
  frames always use the ordinary CRC-checked dispatcher.
- TCP and ZX02 are iterative. They use fixed main-RAM state rather
  than allocating the packet and decode buffers on the stack.
  Separate MAME profiles showed stack high-water marks of 23 bytes
  below `$FF` for the TCP core and 20 for the SSC profile, including
  the respective fixture entry frames. The shared stack is
  deliberately saved and restored rather than made reentrant.

## Automated checks

`make hs-guard ssc-net-layout` verifies the known-good image hashes
and checks the combined labels and linker map. It verifies
alignment, bounds, equal scratch aliases, independent buffers
and accepted scratch ranges. The physical installer reruns this
check before opening the serial device. Combined HELLO has base flags
`$7E` and extension byte `$03`. SSC commands `$11–$12` and native
network commands `$0F–$10`, `$18–$1B` remain distinct.

The positive MAME fixtures test native networking and the SSC engine
separately before interleaving a live TCP connection, a 576-byte IP
packet and a streamed memory write. The third test has the TCP
peer waiting while the first staged IP chunk is committed, sends an
escaped streamed-write header and polls both subsystems before the
native HTTP response. A real stock SSC is required to validate
sticky flags, overruns, wrong-rate input and adapter behavior.

## Reproduce the physical tests

Build with `make firmware tools hs-guard ssc-net-layout SSC_SLOT=3`.
Use the main worktree's lock and spectator file when testing from
a linked worktree. The independent direct suites and the coexistence
fixture run with a local ZX02 compressor:

```sh
main="$(cd ../apple2-lab && pwd)"
port=/dev/serial/by-id/usb-SERIAL-if00-port0
A2_SERIAL_LOCK="$main/build/run/physical-ttyUSB0.lock" \
A2_TRACE="$main/build/run/apple2-spectator.jsonl" \
  scripts/ssc-native-physical.sh "$port" /path/to/zx02
```

The isolated Linux packet tests use the byte-time engine at 19200.
Substitute `serve-tcp` to use the same interface for a manual
demonstration. From a second terminal enter the namespace PID
printed by the helper to run ping or curl.

```sh
sudo env A2_SERIAL_LOCK="$main/build/run/physical-ttyUSB0.lock" \
  A2_TRACE="$main/build/run/apple2-spectator.jsonl" \
  A2_IP_VARIANT=ssc-net A2_IP_ENGINE=true \
  unshare --net -- scripts/native-ipv4-netns.sh "$port" verify-tcp
```

## Physical qualification (2026-12-01)

The standalone `fbeb950` binary passed the physical 115200 suite
with both escaped write-header checks (`$7D` and `$7E`), 128
byte-exact echoes and zero UART errors or host retries. A host
abandoned a write after 24 of 67 frames. The watchdog restored
9600 Applesoft after that write, a truncated frame and wrong-rate
input. A separate test on the same binary left a real WBEGIN
active and verified the next entry cleared it. Both 115200 and
19200 handovers cleared a seeded write-session flag. The entry
helper and its scratch bytes were restored and read back.
[Standalone qualification log](../../../apple2-lab/build/reports/ssc-fbeb950.Icdgi1/driver.log),
[Session-state log](../../build/reports/ssc-write-state.dcxOqK/session.txt)

The combined image (SHA-256
`e6393e29c779d3ece6ddc88cd65cbf076bda2b2c8beaed560339255865b16746`)
passed 14 direct network checks at 19200, 17 SSC/ZX02 checks at
115200 and three interleaving checks at 115200. The interleaving
fixture kept a native TCP connection and WBEGIN open across a
576-byte staged ICMP exchange, checked an escaped write header
and read back the streamed bytes before finishing native HTTP.
The 115200 SSC suite recorded 247 frames and one intentionally
rejected frame. The engine counted one recoverable overrun at a
frame delimiter. A2TOP recorded zero UART payload errors or
overruns, and the host recorded zero retries. A2TOP was active
during the direct network and SSC tests. The installer restored
the 14,080-byte image area with readback and compared both lower
scratch snapshots byte for byte. UART readback was `11,30` and
Applesoft returned `4` at 9600.
[Physical combined session](../../build/reports/ssc-native.9eMFcr/session.txt)

With A2TOP enabled and the byte-time engine at 19200, the combined
image opened a TCP connection to a Linux listener and handled
four of four DF-set 576-byte pings. Mean host RTT was 1.230 s at
0.9 s ping spacing. It returned six native HTTP responses, two
with overlapping handshakes. Four timed requests connected in
76.1–89.6 ms and completed in 348.6–364.7 ms with a 140-byte body
each. An independent pass over the capture checked 28 IPv4,
24 TCP and four ICMP checksums. Management p95 was 64.0 ms for
direct queries and 288.2 ms including the active link turn.
The run recorded zero UART errors, CRC failures, replays or
receive-queue drops. Both TCP slots were free at shutdown.
The helper verified all 14,080 restored bytes and read back
`11,30` from routed Applesoft.
[Packet capture](../../build/reports/native-ipv4-tun.2vOoUi/tun-ipv4.pcap),
[Checksum audit](../../build/reports/native-ipv4-tun.2vOoUi/packets-verified.json),
[Timing and counters](../../build/reports/native-ipv4-tun.2vOoUi/tun.json),
[Session and restore log](../../build/reports/native-ipv4-tun.2vOoUi/session.txt)

The first TUN attempt exposed a listener deadline shorter than
combined provisioning and an interrupted serial drain during
shutdown. The test now budgets listener time across provisioning,
waits for the bridge's restore on errors, and retries an interrupted
drain before changing rate. The original RAM backup from the failed
run was restored with readback before the successful rerun.
[Failed-run restore log](../../build/reports/native-ipv4-tun.zI3dUX/ram-recovery.txt)

MAME 0.285 passed 59 supported cases, including reruns of two
stock maux cases after their local disk fixture became available.
All three final combined image tests passed. The opt-in RTS/CTS
emulation test recorded one UART overrun. The physical wiring
does not supply host CTS, and the tested hardware profiles use
software flow control.
[Full MAME run](../../build/reports/combined-full-emulator.log),
[Stock maux rerun](../../build/reports/combined-stock-maux.log),
[Final combined MAME cases](../../build/reports/combined-final-cases.log)

Go, vet, targeted race tests, sim65 and mos-sim passed. The
benchmark and SHA gates passed. The existing eleven-workload
maux TCP and scheduler performance gate also passed.
[Go results](../../build/reports/combined-final-go.log),
[Simulator results](../../build/reports/sim.json),
[Benchmark and SHA results](../../build/reports/combined-benchmark.log),
[maux network performance gate](../../build/reports/combined-netbench.log)

[Network integration plan](../research/ssc-network-integration.md),
[Physical SY6551 findings](../research/sy6551-physical-findings.md),
[Native TCP runbook](native-tcp.md)

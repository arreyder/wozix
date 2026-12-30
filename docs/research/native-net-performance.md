# Native TCP performance and scheduler responsiveness

The measurements below are from MAME 0.285 `apple2ee`, its W65C02 at
1,021,800 Hz, a Mockingboard VIA, the emulated SSC at 9600 8N1, and slot 7
`a2sd` storage. The emulator ran at 4× throttle so the host-side serial
and TCP peers could make progress. The E9 shift/rotate timing discrepancy
still applies to instruction-level attribution. No physical IIe was run.

## Reproduce

```sh
os/maux/build.sh patched
make build disks
listing=third_party/src/maux-patched/build/MAUXPLAY.SYSTEM_Output.txt
A2_TIMELINE=$(python3 scripts/net-profile.py --watch --listing "$listing") \
  build/tools/a2test netbench -j 4 -report build/reports/netbench.json
build/tools/a2test netbench-check -json build/reports/netbench.json

# Sample a two-second window during the transfer, with serial and VIA events.
A2_TIMELINE=$(python3 scripts/net-profile.py --watch --listing "$listing") \
  A2_NET_PROFILE=2100:2220 A2_PROFILE_IO=c404:1,c40d:1 \
  build/tools/a2test netbench -only duplex -j 1 -report build/reports/netbench-profile.json
# Use the capture path from that report.
python3 scripts/net-profile.py CAPTURE --listing "$listing" \
  --native 'aux.b*=build/bin/maux-llvm/ntperf.bin.elf'
go tool pprof -top CAPTURE/profile.pb.gz

build/tools/a2test netbench -soak -repeat 2 -j 4 -report build/reports/netbench-soak.json
```

Use `-disk` with a scratch play image containing the same native programs
to compare kernel builds. `-only` selects workload names, and the report
records the image hash, byte counts, guest cycles and workload overlap.
Each case cold-boots from a private disk copy and uses new loopback ports.
The image and capture commands retain the per-checkout lease. For lower
host scheduling variation use `-j 1` and repeated runs on the same host.

Each short transfer uses 384 generated binary bytes per direction per
client. The native client checks every inbound byte, and the independent
TCP peer checks SHA-256 of uploads. Both sides wait for half-close/EOF.
The interactive case sends 12 sequential one-byte requests. Parallel
echo fixtures delay echo until all clients have connected. The sequential
I/O cases issue 128 requests of 1 KiB each against real allocated blocks
in the scratch ProDOS volume. The sorting cases use the same 1,200 lines
with RAMWorks or a disk temporary file and check the sorted file.

`A2_NET_PROFILE=transfer` traces the full measured exchange. It can take
several minutes on the host. Use a frame range for a shorter capture.

Guest goodput uses timing marks around the native transfer, including
open, close, and fork overhead in the multi-client case. Host capture time
includes boot, the transfer, and the fixed post-run budget. The report
also records the peer connection's host elapsed time. Guest cycles per
payload byte include sleeping and CPU work in other processes. They are
an elapsed cost, and the instruction profile separates active and idle
cycles. Debugger tracing changes host speed and can affect serial pacing.
Use untraced runs for goodput comparisons. Guest tick-derived client
rates are used for the Jain fairness
index. They can differ from wall-clock rates when timer events coalesce.

The scheduler probe collects 300 one-tick sleeps and marks entry and
return from user space. The sparse timeline observes sleep-channel state,
the current PID, timer ticks, syscall dispatch, SSC ownership and ring
occupancy. A cleared sleep-channel entry marks a wake, and the next
selection of that PID marks dispatch. The interval from dispatch to the
second user mark also includes restoring and retrying the sleep syscall.
Sleeps that complete without a matching wake and dispatch are excluded
from that distribution. Values use nearest-rank percentiles.

## Scheduler finding and changes

The old two-client sort case reproduced a 126-tick wake gap. Its worst
sample spent 2,108 ms runnable after the timer woke the probe, with 127
serviced ticks in the sample. Separate sequential-write baselines
reached 6.5–7.3 seconds, and the final matched reference reached 10.03
seconds across 602 serviced ticks. That 10.03-second sample was delayed
before the probe entered the sleep queue. The hosted IRQ shim serviced the timer
inside ProDOS calls but left scheduling to a later process-context
interrupt. A process running consecutive syscalls could repeatedly hit
the hosted path and stretch the current quantum indefinitely.

Patch 0007 charges each hosted tick against the running quantum, with
the count saturating at zero. At the completed syscall boundary, a
pending wake or an expired quantum can run the normal scheduler. This
leaves the ProDOS reentrancy bracket, interrupt masks and I/O semantics
intact. Wake-only scheduling initially left the same starvation possible
when another runnable process was ahead of the just-woken process.
Charging the quantum prevents that case from depending on a second wake.

The first exit-hook candidate exposed a separate correctness defect.
`COPYIN_ENTRY` clobbered X on the switched return path after X had been
loaded with the caller's stack index. The resulting frame writes corrupted
syscall results, and concurrent file writes truncated. Reloading X after
the copy restored byte-exact I/O. The final patch adds 46 bytes to the
flat kernel, from 32,720 to 32,766, with two bytes left below the current
32 KiB boundary. It adds checks to syscall exit and hosted timer service.

The change schedules between completed calls. Whole-kernel operations
such as program load and fork still retain their existing atomicity.
Longer copies can mask interrupts and miss VIA ticks, and a single syscall
can still keep a runnable process waiting longer than 100 ms. Reducing
load or fork latency requires a separate resumable design. Existing
filesystem operations remain synchronous. Each production disk read or
write still uses the caller's requested size and existing durability
semantics. Caching or raw SmartPort changes would need separate evidence.

## Measured one-credit behavior

| Workload | Before TX/RX B/s | After TX/RX B/s | After sleep-to-return median/p95/p99/max ms |
| --- | ---: | ---: | ---: |
| Idle scheduler | — | — | 15.3 / 15.3 / 15.3 / 15.3 |
| Upload | 53.1 / — | 58.1 / — | 15.3 / 15.8 / 16.4 / 17.9 |
| Download | — / 25.5 | — / 30.7 | 15.3 / 15.8 / 15.9 / 17.9 |
| Duplex | 22.8 / 22.8 | 26.2 / 26.2 | 15.3 / 15.8 / 15.9 / 16.0 |
| Two streams, aggregate | 18.3 / 18.3 | 17.8 / 17.8 | 15.3 / 16.6 / 20.4 / 23.6 |
| TCP and CPU loop | 14.2 / 14.2 | 12.9 / 12.9 | 79.0 / 81.9 / 82.1 / 82.1 |
| TCP and sequential reads | 15.2 / 15.2 | 16.1 / 16.1 | 15.8 / 82.0 / 82.4 / 116.8 |
| TCP and sequential writes | 14.2 / 14.2 | 14.6 / 14.6 | 15.8 / 101.4 / 101.7 / 123.4 |
| TCP and RAM-backed sort | 12.9 / 12.9 | 11.3 / 11.3 | 78.9 / 103.2 / 110.0 / 134.2 |
| TCP and disk-backed sort | 11.8 / 11.8 | 11.3 / 11.3 | 79.0 / 103.9 / 110.7 / 203.0 |
| One-byte echo | 0.9 / 0.9 | 1.0 / 1.0 | 15.3 / 15.8 / 15.9 / 16.0 |

Both sides of this table use the final benchmark and SDK on the
32,720-byte reference and 32,766-byte patched kernels. The values in
the after column use the first of two runs. Sequential writes reached
10.03 seconds maximum before the patch and 122–123 ms after. Duplex
elapsed cycles per byte dropped from 22,440 to 19,534. Shorter tails
can increase the number of wake samples taken during active disk work.
The two-stream Jain fairness index rounded to 1.000. The standard
fixture reached 128 bytes in each gateway queue and one byte in the
guest ring. In the two final verification runs, the duplex workload used
14.67–14.68 guest seconds and 23.28–23.31 host capture seconds. The
SSC saw 1,334 guest data-register writes and 672 reply bytes per run.
The 768 payload bytes account for roughly 38% of counted wire traffic,
including connect, close, escaping and credits.
[Initial baseline](../../build/reports/netbench-before.json),
[matched reference matrix](../../build/reports/netbench-reference-matched.json),
[matched reference disk-write timeline](../../build/emu/netbench-1552203117/disk-write-1/scheduler.json),
[two final verification passes](../../build/reports/netbench-complete.json)

Measured runnable-to-dispatch latency after the patch, in median/p95/p99/max
milliseconds, was 1.6/1.7/1.7/1.7 for duplex TCP alone, 66.7/67.4/67.4/67.4
with a CPU loop, 1.8/87.4/87.8/110.6 with sequential writes, and
66.7/89.7/97.9/184.1 with disk-backed sorting. Two final sequential-write
runs had 122–123 ms maximum sleep-to-return and an 88 ms run-queue p95.
The application sleep distribution includes the original timer wait and
therefore runs higher. The final two-client sort regression reached 114
ticks with a 1,899 ms runnable delay. The shell stayed inside a single
`SYS_SPAWN` call for 1,847 ms of that sample. That operation crosses the
completed-syscall boundary only after loading the application image.
The two streams took 9,400 and 9,221 maux ticks, or 4.9–5.0 B/s each per
direction, versus about 5.7 B/s before. Shorter reads increased the
request counts from 41 and 44 to 53 and 52. This is a throughput cost
of the contention cap in the original mixed workload.
[Sequential-write timeline](../../build/emu/netbench-2664404048/disk-write-1/scheduler.json),
[disk-sort timeline](../../build/emu/netbench-2664404048/disk-sort-1/scheduler.json),
[final original mixed timeline](../../build/prof/netbench-original-after/scheduler.json)

## Where the cycles went

A two-emulated-second window in the old sequential-write case attributed
54.7% of executed cycles to ProDOS, 19.4% to SmartPort code, 23.1% to
the maux kernel, 2.4% to IRQ frames and 0.5% to application code. The
largest kernel component was the stack-page copy trampoline. Accounting
for instructions beginning with I set gave 44.9% of the window, with a
longest observed masked run of 9,821 cycles. There were 840 cycles of
hardware IRQ entry. IRQ class includes traced handlers and returns where
the stack can be followed. The masked-cycle tally overlaps the execution
classes and excludes synthetic IRQ entry. The percentage totals are
rounded. SmartPort attribution measures CPU instructions in the device
path, which includes polling. It does not measure physical storage or
network I/O completion time.

In the earlier mixed case, the separately measured SSC handler body was
0.38% of sampled cycles. The copy trampolines accounted for 7.1% and
the scheduler tick and wake routines for 4.1%. `SCH_SWITCH` itself took
1.8%. ProDOS and SmartPort code together took 9.6%. These categories
describe locations within the trace and may overlap IRQ-frame attribution.

The final duplex instruction trace recorded 14.93 million cycles with
61.1% in the kernel, 32.3% in application code, 2.6% idle, 2.4% in IRQ
frames and 1.7% in ProDOS/SmartPort. `exchange` used 8.0% flat, the
transmit function `putb` 4.6%, the copy trampolines 11.2%, the syscall
entry/exit routines 8.1%, and `SCH_WAKEUP` plus `SCH_SWITCH` 9.7%.
The SSC ISR body used 0.57%. The trace recorded 32,379 RAMWorks bank
register writes, 10,730 reported bank changes and 10,822 cycles of
IRQ entry. It measured about 18,942 non-idle cycles per payload byte
including the probe and kernel work. The debugger slowed the host
enough to expire the original peer deadline at close. Both directions
delivered all 384 bytes, so this capture provides CPU attribution but
does not count as a successful lifecycle run. The capture deadlines
were extended for subsequent full-profile runs.
[Duplex profile](../../build/emu/netbench-3224536621/duplex-1/profile.json),
[annotated assembly](../../build/emu/netbench-3224536621/duplex-1/annotated.txt),
[pprof](../../build/emu/netbench-3224536621/duplex-1/profile.pb.gz)

The bounded two-second duplex capture completed with its checksum and
FIN checks, one byte of ring high water and 1.99% IRQ-frame cycles.
[Bounded trace summary](../../build/emu/netbench-1455939788/duplex-1/profile.json),
[bounded trace pprof](../../build/emu/netbench-1455939788/duplex-1/profile.pb.gz)

When the TCP peer is ready, the one-byte
reply protocol still requires the Apple to send a credit, check the ring,
and sleep if the response has not arrived. The elapsed gap between wire
bytes includes host servicing, guest waits and scheduling. Those gaps
limit receive throughput independently of how quickly the ISR copies a
byte. Each interactive echo requires two full request/response exchanges.
The matched reference measured 1,003 ms p95 for those one-byte echoes.
The two final captures measured 851–882 ms p95.
A native SSH terminal remains premature at that latency.
[Disk-write profile](../../build/emu/netbench-2872993891/disk-write-1/profile.json),
[old mixed annotated profile](../../build/prof/netbench-original-before/annotated.txt),
[old mixed pprof](../../build/prof/netbench-original-before/profile.pb.gz)

The SDK experiment sends up to eight existing credits before waiting again.
It adds a bounded burst with the same wire protocol. On frame timeout it
returns to one credit for the retry and subsequent frames. Sending four
credits caused ACIA overruns in nine of the eleven initial MAME cases.
Most affected transfers recovered through a retry, but the run failed the
zero-overrun requirement. Single credit is still the production setting
and the first setting to qualify on hardware. Hardware flow control would
need evidence from the original 6551 and the adapter before changing this
default. Shorter frames, combined readiness/data requests, and faster
interruptible receive waits remain possible paths to lower round-trip
latency.
[Four-credit experiment](../../build/reports/netbench-window4.json)

## Extended resilience

The initial eight-client binary soak exposed a limit beyond connection
establishment. A 128-byte reply kept the SSC for as long as 13 guest
seconds while other clients waited. With eight contenders, three reached
the 60-second lock deadline before their turn in both runs. Each client
had uploaded 128 bytes before timing out. The gateway reclaimed all
connections, and the peer checksums made the three partial transfers
observable.

The SDK now limits subsequent reads to 48 bytes after any SSC lock wait
of at least four nominal seconds. The cap lasts for that connection.
Idle and lightly loaded connections retain 128-byte reads. This reduces
the longest ownership intervals in heavy contention at the cost of more
headers and credits per delivered byte. The credit count, retry ceiling
and lock timeout stay unchanged.

| Case | MAME result |
| --- | --- |
| Eight simultaneous slow-peer streams | 2,048 bytes per direction per run, SHA-256 and native byte checks pass twice. Guest transfer time was 428 and 425 seconds, with 138 seconds of host capture each. Jain index 1.000 and 0.9999 |
| Sustained single stream | 3,072 bytes per direction twice, around 86 guest seconds each |
| Same-process open/close churn | 24 connections per run, 32 bytes per direction per connection, twice. The native descriptor limit is lower than the run's connection count |
| Slow streams with CPU and disk-backed sort | Two clients, 1,024 bytes per direction each, twice. The guest checked overlap with both background workloads and exact sorted output |
| Injected lost OPEN reply | One exact replay per run, one actual connection per run and no duplicated application payload. Passed twice |
| Capacity recovery, interrupts and restart | The standard MAME cases exercise refusal of a ninth open, successful subsequent connection, repeated cancellation across runs, abandoned-owner reap, and gateway replacement during a read |

All successful stream captures left zero gateway connections and showed
zero receive overruns or drops. The tracked SSC owner returned to zero,
the ring peaked at one byte and all 80 pool banks were free after the
native jobs had been reaped. Churn exercises descriptor reuse through
the normal SDK path. Global kernel descriptor high-water accounting and
multi-hour tests remain open. The LLVM-MOS benchmark executable is
26,342 bytes. `anc` is 23,882 bytes with cc65 and 24,623 bytes with
LLVM-MOS, up 252 and 340 bytes from the first TCP release.
[Eight-client reproduction and other soak results](../../build/reports/netbench-soak.json),
[fixed eight-client results](../../build/reports/netbench-complete.json)

## Gates and commissioning

`make netbench-check` exercises the short emulated workload matrix and
compares it with the initial bounds in
[netbench-thresholds.json](../../benchmarks/netbench-thresholds.json).
The gate covers payload goodput, elapsed cycles per byte, scheduler
tails, interactive p95, fairness, gateway queues, native binary size,
pool restoration and correctness. `scripts/net-profile.py` can check
ring occupancy and IRQ share with `--max-ring` and `--max-irq-percent`
against matched captures. The extended `-soak` cases are separate from
this gate and the standard MAME suite. The gate rejected a planted
1,000 ms sequential-write wake maximum.

The final Go suite, gateway race tests and vet passed. Both ROM-free
simulators matched their oracle. The standard MAME suite passed 43/43,
and `make benchmark-check` kept all twelve MAME and ten SHA simulator
cycle rows at baseline. The maux host sweep passed 25 gates, including
NAS self-build and KLEDGER. Its four known failures were unchanged.
[MAME regressions](../../build/reports/emulator.json),
[benchmark gate](../../build/scratch/netperf-benchmark-check.log),
[maux host sweep](../../build/scratch/netperf-host-gates-final.log)

Follow [the hardware commissioning matrix](../hardware/target-config.md#serial-performance-commissioning-matrix)
for PR#5 boot, supported baud rates, recovery and mixed storage tests.
Current profiles use the emulated slot-7 controller. They leave the
behavior of physical A2retroNET, FujiNet and USB reconnection open. The
file-descriptor, terminal readiness, SSC ownership and SSH work retains
the boundaries in [the networking design](../architecture/networking.md).

# CoGS Concurrency Benchmark — gh#76 (A2-4166)

Decision record for the `gh#76` adoption benchmark comparing three identical-workload
client structures over one deterministic scripted mock transport:

1. **Sync** — blocking request/response loop; interactive control only after transfer.
2. **Variant B (Direct Event Loop)** — explicit nonblocking state machine polling the
   CoGS transfer and interactive control fd without fiber stacks (RFC 001 / Opus 5.6
   preferred baseline).
3. **Cooperative Fibers** — merged `#75` `<pthread.h>` + `<pthread_wait.h>` /
   `libmaux_wait.a` transfer probe fiber plus interactive control fd fiber.

The benchmark lives in `tests/cogs_bench/` and adds **0 bytes** to the Wozix kernel
(`os/maux/`) and **0 bytes** to the shipped `/bin` manifest. No guarded files
(`sdk/maux/common/cogs_async.c`, `sdk/maux/include/cogs.h`, `apps/maux/httpget.c`,
`os/maux/src/kernel/*`) were edited.

## Reproduce

```sh
python3 -I -B tests/cogs_bench/run_bench.py --json /tmp/wozix-4166-cogs-bench.json
```

The checked-in snapshot is `tests/cogs_bench/results/a2-4166-results.json`. The script
compiles and runs the host benchmark in plain C and ASan+UBSan (`detect_leaks=1`),
requires both JSON results to match exactly and all checks to pass, then builds the
three standalone 65C02 guest fixtures with the pinned `mos-maux-clang -Oz` and runs
`scripts/check-tool-stack.py`.

## Workload and Method (identical across all 3 variants)

- Fixed deterministic 4096-byte binary response, 32 x 128-byte chunks; request
  `GET 4096` (8 B CoGS payload, 11 B wire frame); `HTTP_DONE` payload carries status
  200 and LE32 `total_len = 4096`. All received bytes are compared against the shared
  payload formula and `total_len` is required to match exactly.
- Interactive control channel carries fixed 4-byte frames `C00\n`..`C09\n` ->
  `R00\n`..`R09\n`. The mock enforces a 1-tick response turnaround and supports
  configurable FIFO capacities, read/write byte budgets, and TX drain/tick.
- Simulated 60 Hz ticks; **5 trials per scenario per variant** (45 trial rows per
  variant, 135 host trial runs total). Scenarios: `no_load_control`,
  `single_transfer_baseline`, `slow_peer`, `partial_reads_writes`, `backpressure`,
  `unexpected_disconnect` (ERROR after 8 chunks / 1 KiB), `request_timeout` (stall
  after 4 chunks, 40-tick deadline), `simulated_device_reset` (recv error after
  8 chunks + release/reacquire/retry), `concurrent_control`.
- Checks: byte-exact full transfers, byte-exact prefixes on failed transfers (no
  corrupt bytes), bounded fault recovery, interactive fairness/non-blocking under
  transfer, CoGS lease release, control fd open/close, wrapped heap allocations and
  LeakSanitizer, plain == ASan deterministic JSON equality.
- Host variant wiring: all three compile the same `host_bench.c` driver, same
  `bench_scenario_cfg`, same mock transport, and the shipped `cogs_async.c` +
  `pthread.c` + `pthread_wait.c` under `PTHREAD_HOST_SIM`.

## HOST Results (HOST mock transport, simulated 60 Hz ticks)

`p50 / p95 / max` are interactive command latency in simulated ticks (sample count in
parentheses). `served/before` = control responses completed during transfer / commands
injected before transfer terminal tick. `Block` = transfer blocks unrelated
interactive input (`served = 0` for commands issued during transfer). Bus bytes are
`cogs_tx + cogs_rx + control_rx + control_tx = total`.

| Scenario | Variant | Outcome | Sim ticks | Xfer B/s | n | p50 / p95 / max ticks | served/before | Block | Bus bytes | Fault onset->recover (ticks, bound) |
|---|---|---|---:|---:|---:|---|---|---:|---|---|
| no_load_control | sync | no_transfer | 24 | 0.0 | 40 | 1 / 1 / 1 | 0/0 | no | 0+0+32+32=64 | - |
| no_load_control | event_loop | no_transfer | 24 | 0.0 | 40 | 1 / 1 / 1 | 0/0 | no | 0+0+32+32=64 | - |
| no_load_control | fiber | no_transfer | 25 | 0.0 | 40 | 1 / 1 / 1 | 0/0 | no | 0+0+32+32=64 | - |
| single_transfer_baseline | sync | ok | 34 | 7228.2 | 0 | n/a | 0/0 | no | 11+4234+0+0=4245 | - |
| single_transfer_baseline | event_loop | ok | 34 | 7228.2 | 0 | n/a | 0/0 | no | 11+4234+0+0=4245 | - |
| single_transfer_baseline | fiber | ok | 34 | 7228.2 | 0 | n/a | 0/0 | no | 11+4234+0+0=4245 | - |
| slow_peer | sync | ok | 132 | 1890.5 | 50 | 67 / 127 / 127 | 0/50 | yes | 11+4234+40+40=4325 | - |
| slow_peer | event_loop | ok | 130 | 1890.5 | 50 | 1 / 1 / 1 | 50/50 | no | 11+4234+40+40=4325 | - |
| slow_peer | fiber | ok | 130 | 1890.5 | 50 | 1 / 1 / 1 | 50/50 | no | 11+4234+40+40=4325 | - |
| partial_reads_writes | sync | ok | 145 | 1820.4 | 50 | 78 / 133 / 133 | 0/50 | yes | 11+4618+40+40=4709 | - |
| partial_reads_writes | event_loop | ok | 135 | 1820.4 | 50 | 1 / 1 / 1 | 50/50 | no | 11+4618+40+40=4709 | - |
| partial_reads_writes | fiber | ok | 135 | 1820.4 | 50 | 2 / 2 / 2 | 50/50 | no | 11+4618+40+40=4709 | - |
| backpressure | sync | ok | 68 | 6642.2 | 40 | 30 / 38 / 38 | 0/30 | yes | 11+4234+32+32=4309 | - |
| backpressure | event_loop | ok | 47 | 6642.2 | 40 | 3 / 3 / 3 | 30/30 | no | 11+4234+32+32=4309 | - |
| backpressure | fiber | ok | 48 | 6642.2 | 40 | 3 / 3 / 3 | 30/30 | no | 11+4234+32+32=4309 | - |
| unexpected_disconnect | sync | disconnect | 18 | 0.0 | 30 | 2 / 10 / 10 | 0/20 | yes | 11+1061+24+24=1120 | 11->11 (0t, <=20) |
| unexpected_disconnect | event_loop | disconnect | 18 | 0.0 | 30 | 1 / 1 / 1 | 15/20 | no | 11+1061+24+24=1120 | 11->11 (0t, <=20) |
| unexpected_disconnect | fiber | disconnect | 19 | 0.0 | 30 | 1 / 1 / 1 | 15/20 | no | 11+1061+24+24=1120 | 11->11 (0t, <=20) |
| request_timeout | sync | timeout | 44 | 0.0 | 35 | 22 / 39 / 39 | 0/35 | yes | 11+528+28+28=595 | 7->40 (33t, <=60) |
| request_timeout | event_loop | timeout | 40 | 0.0 | 35 | 1 / 1 / 1 | 35/35 | no | 11+528+28+28=595 | 7->40 (33t, <=60) |
| request_timeout | fiber | timeout | 40 | 0.0 | 35 | 1 / 1 / 1 | 35/35 | no | 11+528+28+28=595 | 7->40 (33t, <=60) |
| simulated_device_reset | sync | reset_recovered | 76 | 5120.0 | 50 | 8 / 46 / 46 | 0/30 | yes | 22+5290+40+40=5392 | 12->48 (36t, <=120) |
| simulated_device_reset | event_loop | reset_recovered | 76 | 5120.0 | 50 | 1 / 1 / 1 | 30/30 | no | 22+5290+40+40=5392 | 12->48 (36t, <=120) |
| simulated_device_reset | fiber | reset_recovered | 77 | 5120.0 | 50 | 1 / 1 / 1 | 30/30 | no | 22+5290+40+40=5392 | 12->48 (36t, <=120) |
| concurrent_control | sync | ok | 36 | 7228.2 | 50 | 18 / 33 / 33 | 0/50 | yes | 11+4234+40+40=4325 | - |
| concurrent_control | event_loop | ok | 34 | 7228.2 | 50 | 1 / 1 / 1 | 50/50 | no | 11+4234+40+40=4325 | - |
| concurrent_control | fiber | ok | 34 | 7228.2 | 50 | 1 / 1 / 1 | 50/50 | no | 11+4234+40+40=4325 | - |

### Fault, partial-I/O, and leak assertions (all variants, all 5 trials)

- **Byte-exact success**: `single_transfer_baseline`, `slow_peer`,
  `partial_reads_writes`, `backpressure`, `concurrent_control`, and
  `simulated_device_reset` each receive all 4096/4096 bytes byte-exact.
- **Partial reads/writes**: 4 fragments of 7+17+40+64 B per 128 B chunk (128 DATA
  events instead of 32), 2-byte request upload quanta, 2-byte control read/write
  budgets -> request partial TX, control partial RX/TX and split DATA exercised.
- **Backpressure**: 5 B RX FIFO / 2 B TX FIFO draining 1 B/tick -> partial
  accepts/EAGAIN retries observed on every variant (per-trial throttled attempts:
  sync 106, event_loop 32, fiber 16, identical in all 5 trials; all transfers still
  byte-exact).
- **Unexpected disconnect**: ERROR after 8 chunks; outcome `disconnect`, received
  1024-byte prefix byte-exact (`partial_prefix_exact=true`), no destination/success
  rename; all leases released; recovery 0 ticks (same tick cleanup), bound 20.
- **Request timeout**: peer stalls after 4 chunks; outcome `timeout`, received
  512-byte prefix byte-exact; deadline/fault recovery at tick 40 (33 ticks after stall
  onset tick 7) <= 60; no body success; leases released.
- **Simulated device reset**: recv error after 8 chunks; one release/reacquire/reset +
  full retry (`attempts=2`, `retries=1`), final 4096/4096 byte-exact;
  recovery 12->48 = 36 ticks <= 120; bus doubles request and data traffic
  (`cogs_tx=22`, `cogs_rx=5290`).
- **Leaks/fairness**: every scenario/variant/trial reports `protocol_errors=0`,
  `lease_held=false`, `lease_acquires==lease_releases`, `ctrl_fd_open=false`,
  `fd_opens==fd_closes`, `fd_leaks=0`, `heap_allocations==heap_frees`,
  `heap_outstanding=0`. No-load and single-transfer controls match across variants
  (fiber adds 1 simulated tick on no-load, backpressure, disconnect, and reset due to
  its extra scheduling pass; single-transfer timing is identical).
- **Plain + ASan/UBSan**: both runs PASS 100%, JSON outputs are exactly equal
  (deterministic), ASan+LSan `detect_leaks=1` and UBSan `halt_on_error=1` emit zero
  diagnostics (only the expected Linux `makecontext/swapcontext` ASan support warning).

**Interactive blocking conclusion (HOST):** Sync blocks unrelated interactive input
whenever a transfer is in progress: `slow_peer` p50 67 / p95 127 / max 127 ticks
(1.12 s / 2.12 s at 60 Hz, 50 samples), `partial_reads_writes` 78 / 133 / 133 ticks,
`concurrent_control` 18 / 33 / 33 ticks; served-during-transfer is 0 for every sync
row with commands issued before terminal. Both `event_loop` and `fiber` serve control
during transfer (p50/p95/max 1 tick on slow/concurrent/timeout/reset; 1 tick event /
2 ticks fiber on partial; 3 ticks both under backpressure) and never block unrelated
input (`blocks_interactive=false`).

## 65C02-BUILD Results (LLVM-MOS `-Oz`, compile/map/stack only)

Fixtures: `tests/cogs_bench/guest_bench.c`, compiled three times with the same
`mos-maux-clang -Oz` (variant macro only; fiber additionally links
`build/sdk/maux/libmaux_wait.a`). These are build-only size fixtures, not added to
`/bin` and not run under MAME/hardware. `$BE00 headroom` = `$BE00 - __heap_start`
(conservative: includes `.bss`/`.noinit` and maux's post-image save/zeroing space).
Stack frame from `scripts/check-tool-stack.py` (passes for all 3).

| Variant | Total image (`.bin`) | `.text` | `.rodata` | `.data` | `.bss` | `.noinit` | `__heap_start` | `$BE00` headroom | Tightest frame | Stack spare |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| sync | 6769 | 6594 | 168 | 4 | 6244 | 13 | `$3AE6` | 33562 | 22 B (`main`) | 33540 |
| event_loop | 6857 | 6682 | 168 | 4 | 6244 | 13 | `$3B3E` | 33474 | 21 B (`main`) | 33453 |
| fiber | 10046 | 9868 | 169 | 6 | 9514 | 13 | `$547C` | 27012 | 14 B (`pw_wait`) | 26998 |

**Fiber vs event_loop delta:** total image **+3189 B**, `.text` **+3186 B**,
`.rodata` +1 B, `.data` +2 B, `.bss` **+3270 B**, static RAM end `__heap_start`
**+6462 B**, `$BE00` headroom **-6462 B**, tightest single-frame metric -7 B (the
fiber variant's dedicated soft-stack slices live in `.bss`, already counted in the
+3270 B BSS / +6462 B static RAM delta).

**Event loop vs sync delta:** total image **+88 B**, `.text` **+88 B**, `.rodata`
0 B, `.bss` 0 B, `$BE00` headroom -88 B, frame -1 B. No dynamic fiber stacks.

## Decision Table

| Criterion | Sync | Variant B direct event loop | Cooperative fibers (`libmaux_wait.a`) |
|---|---|---|---|
| HOST slow-peer interactive p50 / p95 / max ticks (n=50) | 67 / 127 / 127 (blocks) | **1 / 1 / 1 (served 50/50)** | 1 / 1 / 1 (served 50/50) |
| HOST partial-I/O p50 / p95 / max ticks (n=50) | 78 / 133 / 133 (blocks) | **1 / 1 / 1 (served 50/50)** | 2 / 2 / 2 (served 50/50) |
| HOST backpressure p50 / p95 / max ticks (n=40) | 30 / 38 / 38 (blocks) | **3 / 3 / 3 (served 30/30)** | 3 / 3 / 3 (served 30/30) |
| HOST timeout / reset recovery | timeout 33t / reset 36t, but blocks input | timeout 33t / reset 36t, served all control | timeout 33t / reset 36t, served all control |
| 65C02-BUILD total image size | 6769 B (baseline) | 6857 B (+88 B vs sync) | 10046 B (+3189 B vs event loop) |
| 65C02-BUILD `.text` | 6594 B | 6682 B | 9868 B (+3186 B vs event loop) |
| 65C02-BUILD `.bss` | 6244 B | 6244 B | 9514 B (+3270 B vs event loop) |
| `$BE00` headroom | 33562 B | 33474 B (-88 B vs sync) | 27012 B (-6462 B vs event loop) |
| Soft-stack frames / runtime | 22 B / none | 21 B / none | 14 B reported + fiber stacks in BSS; links `libmaux_wait.a` |
| Verdict | **Rejected** for concurrent CoGS workloads: blocks interactive input on every transfer | **Recommended**: captures full responsiveness benefit at +88 B total image, 0 B BSS, no fibers | **Not justified now**: matches event-loop responsiveness (only 1 tick worse on partial I/O) at +3189 B image / +3270 B BSS / -6462 B `$BE00` headroom |

## Recommendation and Follow-Up

Adopt **Variant B direct event loop** as the pattern for new CoGS + interactive
clients (per `gh#76` guidance: prefer the explicit event loop unless fibers add a
decisive responsiveness benefit). The fiber variant provides no decisive latency win
in this identical-workload benchmark and costs materially more 65C02 image/BSS RAM;
keep `libmaux_wait.a` as an opt-in library for workloads with many independent
blocked operations or long linear call chains.

**Nominated small production follow-up path (out of scope for A2-4166):** apply the
event-loop pattern incrementally to one small CoGS-using userland client (or shared
helper) when the owning PR is free, with a deterministic host test plus a 65C02
`$BE00` fit check. Defer broad `httpd` and SSH migrations until that pilot lands and
is measured in MAME; no kernel/SDK changes are proposed by this decision.

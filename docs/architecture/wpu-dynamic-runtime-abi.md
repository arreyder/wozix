# Dynamic WPU Runtime ABI v1 — Audit and Frozen RFC (gh#17, A2-3773)

**Status:** frozen v1.0 ABI RFC for implementation; **audit + documentation only** (0
firmware/SDK/kernel bytes changed, 0 MAME boots, 0 hardware/flash actions).
**Base:** `dadd8231b26fe9acf808cb85fab4f6d2084a9e70` (`git-host/main`, 2026-12-26).
**Companion documents:** `docs/hardware/wpu/wpu-offload-runtime-architecture.md`
(`wpu_mod_v1`), `docs/architecture/slot1-wpu-streaming-ownership.md` (Slot-1
streaming ownership), `docs/hardware/wpu/rp2350-bsp-architecture.md`,
`docs/architecture/mame-rp2350-hil-bridge.md`,
`docs/hardware/wpu/spare-a2pico2-preflash-packet.md`.

This document is normative for the future Slot-1 dynamic WPU runtime implementation
and its Wozix SDK client. Sections 1 and 2 distinguish **measured facts** from
**required v1 behavior**. Section 3 freezes the capability descriptor, register
semantics, command state machine, error/status model, safety invariants, and the
first demonstration contract and benchmark matrix. Section 4 records rejected
options and trade-offs.

---

## 1. Audit of the existing implementation

### 1.1 Measured evidence (HOST, A2-3773)

All commands below were run on the HOST against the exact base SHA
`dadd8231b26fe9acf808cb85fab4f6d2084a9e70`, with the worktree seeded from the pinned
local toolchain. They are reproducible with the worktree's `firmware/` Makefiles and
`scripts/`. No card, emulator, serial port, or flash operation was used.

#### Firmware test suites — plain build

`make -C firmware/wpu-rp2350 -j4 test` → exit 0. Verbatim check lines (all
0 failures):

```text
test_wpu: 2151 checks, 0 failures
test_wpuctl_loopback: 959 checks, 0 failures
test_wpu_profile: 176 checks, 0 failures
wpu_usb_cdc: 730 checks, 0 failures
trace-wsp: 797 checks, 0 failures
PASS
test_wpu_gpio_safe: 40 checks, 0 failures
test_wpu_spare_a2pico2_slot1: 75 checks, 0 failures
test_wpu_a2pico2_slot1: 82992 checks, 0 failures
test_wpu_a2pico2_slot1_fw: 280 checks, 0 failures
test_wpu_a2pico2_slot1_fw_armed: 1257 checks, 0 failures
test_wpu_a2pico2_slot1_fast: 2226 checks, 0 failures
test_w5500_spi: 51 checks, 0 failures
test_w5500_independence: 100 checks, 0 failures (digest=67c2c9b5)
slot1 bench: PASS
test_wpu_slot1_stream65: 7 checks, 0 failed
```

The slot1 bench also prints the verbatim summary line:

```text
full A2BENCH report present/absent PASS (413/413 bytes <= 512)
```

and passes its COUT scramble and five fault cases. Its timing table is:

```text
slot1 bench: crc32    64 total=  1758 [feed=  731 ctrl= 143 poll= 760 drain=124] sw=    5396 net=    +3638
slot1 bench: crc32   256 total=  3878 [feed= 2851 ctrl= 143 poll= 760 drain=124] sw=   19852 net=   +15974
slot1 bench: crc32  1024 total= 12371 [feed=11344 ctrl= 143 poll= 760 drain=124] sw=   78984 net=   +66613
slot1 bench: crc32  4096 total= 46343 [feed=45316 ctrl= 143 poll= 760 drain=124] sw=  315520 net=  +269177
slot1 bench: PASS
```

#### Firmware test suites — ASan/UBSan build

`make -C firmware/wpu-rp2350 -j4 test-asan` → exit 0. The same suites repeat the
same check counts verbatim with sanitizers active:

```text
test_wpu: 2151 checks, 0 failures
test_wpuctl_loopback: 959 checks, 0 failures
test_wpu_profile: 176 checks, 0 failures
wpu_usb_cdc: 730 checks, 0 failures
trace-wsp: 797 checks, 0 failures
PASS
test_wpu_gpio_safe: 40 checks, 0 failures
test_wpu_spare_a2pico2_slot1: 75 checks, 0 failures
test_wpu_a2pico2_slot1: 82992 checks, 0 failures
test_wpu_a2pico2_slot1_fw: 280 checks, 0 failures
test_wpu_a2pico2_slot1_fw_armed: 1257 checks, 0 failures
test_wpu_a2pico2_slot1_fast: 2226 checks, 0 failures
test_w5500_spi: 51 checks, 0 failures
test_w5500_independence: 100 checks, 0 failures (digest=67c2c9b5)
slot1 bench: PASS
test_wpu_slot1_stream65: 7 checks, 0 failed
```

#### Dynamic runtime verifier/VM/bridge suites

`make -C firmware/wpu-runtime -j4 test` and `test-asan` → exit 0, identical counts:

```text
wpu-runtime: 57 checks, 0 failures
wpu-bridge: 41174 checks, 0 failures
test_wpu_workloads: 1129 checks, 0 failures
```

The mutation sweeps run 300 cases per helper (0 crashes):
`adler32: 10 verified`, `rle_compress: 8 verified`, `rle_decompress: 9 verified`.
The benchmark smoke lines are:

```text
bench smoke: 6 rows, verify+exec ok
bench stream: 10 rows, staged output ok
```

The staged-stream example verbatim for `sum` 1024 B is:
`load_frames=3 exec_frames=5 read_frames=5 wire_bytes=2308 overhead=1284 fuel=1028`.

#### Cortex-M33 cross-check and footprint

`make -C firmware/wpu-rp2350 -j4 crosscheck` → exit 0:

```text
crosscheck: 20 objects compiled, 0 warnings (-mcpu=cortex-m33 -mthumb -Os)
WPU-PICO-SKIP: full .uf2 link not qualified (PICO_SDK_PATH is not set)
```

The generated cross size aggregate is:

```text
crosscheck sizes: .text=17588 .rodata=1536 .data=0 .bss=36904 (sum=56028 B)
```

(`build/cross/sizes.txt` Total is 56860 B including `.comment` 780 B and
`.ARM.attributes` 52 B; the 56028 B figure is the loadable aggregate.)

Representative Cortex-M33 function sizes from `sizes.txt`:

```text
.text.wpu_verify 812
.text.wpu_vm_exec 1716
.text.bridge_hook 1482
.text.wpu_a2pico2_slot1_fast_write 418
.text.wpu_a2pico2_slot1_fast_read 140
.text.wpu_a2pico2_slot1_fast_worker_step 408
.text.wpu_a2pico2_slot1_fast_poll 190
```

Largest static objects are the verifier scratch:
`.bss.work.0 16384`, `.bss.depth.1 16384`, `.bss.boundary.2 4096` (36,864 B total;
non-reentrant verifier state). Worst Cortex-M33 stack frame is 496 B
(`a2f_trace_check`).

`bash scripts/check-wpu-cross.sh` → exit 0:

```text
PASS=15 FAIL=0
```

and reports SRAM static accounting: sections 36904 B + CDC 2400 B + bridge 17984 B +
arena 65536 B = **122824 B of 532480 B**, free **409656 B**; `make pico` is skipped
with rc 0 (`PICO_SDK_PATH` absent) and `pico-check` is non-zero by design; linked-ELF
stack gates are skipped. Note: existing prose in `firmware/wpu-rp2350/README.md` and
some older hardware docs still quote an earlier 17-object/51,036 B footprint or
older check counts; the figures above are the exact A2-3773 measurements.

### 1.2 What exists today

| Layer | Current implementation | What it actually provides |
|---|---|---|
| Module format / verifier | `firmware/wpu-runtime/include/wpu_mod.h`, `src/wpu_verify.c` | `wpu_mod_v1`: 48 B header, magic `WPU1`, version 1, ≤4096 B code, ≤65536 B memory ceiling, ≤256 operand stack, ≤1,000,000 fuel, ≤8 imports, caps bits 0..6, code CRC-32; load-time structural/opcode/stack-depth verification. |
| Interpreter | `firmware/wpu-runtime/src/wpu_vm.c` | Deterministic stack VM over offsets only; host calls CRC32, XOR_FOLD, MEM_READ, MEM_WRITE, REDUCE_SUM, INPUT_LEN (`WPU_CAP_OUT_LEN` returns variable output length). One `wpu_vm_exec`/`wpu_vm_run` invocation; VM state and `fuel_left` start fresh per call; no resumable/streaming state. |
| Framed RP2350 bridge | `firmware/wpu-runtime/src/wpu_rp2350_bridge.c`, `include/wpu_rp2350_bridge.h` | `wpu_proto` framed opcodes `0x20..0x2A`: LOAD_BEGIN/CHUNK/END (`0x20..0x22`), EXEC (`0x23`), UNLOAD (`0x24`), RESET_ALL (`0x25`), LIST_MODULES (`0x26`), EXEC_BEGIN/CHUNK/END/READ (`0x27..0x2A`); 256 B max frame payload; 3 module slots; 250/248 B framing chunks; 4096 B max staged EXEC input and staged output. Its multi-frame EXEC chunks stage a whole input (explicit offset), then run the VM once at EXEC_END; it is not resumable streaming. Zero dynamic allocation; attaches through the proto command-hook plane over USB/WSP, not the Slot-1 fast plane. |
| Slot-1 fast plane | `firmware/wpu-rp2350/include/wpu_a2pico2_slot1_fast.h`, `src/wpu_a2pico2_slot1_fast.c`, `pico/main_a2pico2_slot1.c` | Live `$C090-$C09F` register window on firmware `412f79da`: ID0/ID1/SLOT/CAPS `0x1F`, STATUS/CTRL/FIFO/OP/IN_LEN/RESULT/OUT_LEN. Fixed ops 1..8: CRC-32/SHA-256 one-shot and streaming INIT/UPDATE/FINAL. Dual-core generation-tagged handoff, reset_gen invalidation, two 4096 B input banks, 32 B output buffer. No module load/verify/VM path and no runtime capability bit. |
| Wozix ownership/stream client | `docs/architecture/slot1-wpu-streaming-ownership.md`, `sdk/maux/include/wpu_slot1_stream.h`, `sdk/maux/common/wpu_slot1_stream.c` | Whole-plane lease `/var/run/wpu-stream.lck` + `.rlk` reclaim lock, `O_EXCL`, PID liveness via `SYS_KSTAT`/`kill` fallback, fork guard (`owner_pid`), bounded STATUS polls, `CTRL.RESET` before first START on reclaim, SW/CONTENTION fallback, `WOZIX_NO_OFFLOAD` gate. Applies only to legacy fixed ops 3..8. |
| Profile decoder | `sdk/maux/include/wpu_profile.h` | Decodes framed `FRAMED_V1` and `MMIO_V1` profiles only; has no Slot-1 fast-plane/runtime profile enum. |

### 1.3 Gap register (scaffold vs live Slot-1 + ownership)

Every gap that must be closed for the dynamic runtime to become a live Wozix
capability is listed below. “ABI §” is the section of this document that closes it.

| ID | Gap (observed evidence) | Impact | Required closure |
|---|---|---|---|
| G1 | No runtime capability bit or versioned descriptor on the Slot-1 fast plane: `CAPS` is `0x1F`; bit5 is unused; no `INFO` opcode. | Guest cannot distinguish dynamic-runtime firmware from `412f79da` fail-closed. | ABI §3.1: `CAPS` bit5 + `INFO` selector table with signature, ABI version, limits, feature flags. |
| G2 | Bridge opcodes `0x20..0x2A` live only on the framed `wpu_proto` transport (USB/WSP), not in the `$C090-$C09F` register window. | No way to load or execute `wpu_mod_v1` from a Wozix userland process on the live Slot-1 card. | ABI §3.2–3.4: Slot-1 opcode namespace `0x10..0x1A` mapped onto existing FIFO/IN_LEN/OP/CTRL/RESULT/OUT_LEN registers. |
| G3 | No module storage/runtime integration in `wpu_a2pico2_slot1_fast`; no module slot table, staging/verify publication, or module generation tagging. | A dynamic module cannot be uploaded, verified, atomically published, or isolated from legacy stream state. | ABI §3.3, §3.6: 3 RAM slots, staged load, mandatory `wpu_verify` at LOAD_END, atomic publish, reset_gen invalidation. |
| G4 | `WPU_S1F_MAX_OUTPUT` is 32 B (`out_buf[32]`) and `RESULT` is a scalar only. | Cannot return bridge-parity staged output up to 4096 B or compact/non-4-byte outputs. | ABI §3.1/§3.4: advertise `MAX_OUTPUT_BYTES=4096`; runtime output served through FIFO from a 4096 B runtime output area or arena-backed output; `OUT_LEN` supplies actual length. |
| G5 | `wpu_vm_exec` runs to completion in one call; VM stack/fuel reset per call; no resumable or chunked execution session. | Streaming input (e.g. substring count over a 64 KiB file) cannot preserve state/fuel across chunks; no bounded worker quantum. | ABI §3.4/§3.5: `EXEC_BEGIN/CHUNK/END` session, persistent arena state above a 4096 B input window, total fuel carried across chunks, cooperative worker quanta. |
| G6 | No `CANCEL` bit/opcode in the fast plane; `CTRL.START`/`CLEAR` while BUSY are ignored; only `CTRL.RESET`/GPIO abort can stop a job. | Guest cannot distinguish cancel-and-preserve-modules from destructive reset; cancellation latency is only bounded by existing worker checked points. | ABI §3.5: `CTRL.CANCEL` (bit2, accepted while BUSY) + `RT_CANCEL` idle command; module-preserving abort semantics; bounded cancel latency. |
| G7 | No `INFO`/`LOAD`/`EXEC`/`UNLOAD`/`CANCEL` lease integration. Existing `wpu_slot1_stream.c` lease only gates legacy SHA/CRC streaming ops. | Concurrent runtime user and stream user could corrupt shared FIFO/OP/IN_LEN state; no multiprocess ownership for modules. | ABI §3.7: single whole-plane lease for **all** runtime commands; acquisition/reclaim RESET; fork guard; contention returns SW/CONTENTION. |
| G8 | `CTRL.RESET` bumps reset_gen for stream contexts but keeps no module state; no module invalidation/crash-recovery rule. | A dead owner could leak a loaded module or leave partial output visible to a reclaimed owner. | ABI §3.6/§3.7: every lease acquisition/reclaim and reset increments reset_gen; module slots are generation-tagged and logically invalidated; no stale output/result across reset. |
| G9 | Bridge slot eviction/load/exec code is not shared with the fast-plane struct; no single runtime context/session state machine spanning LOAD/EXEC/UNLOAD. | Divergent behavior (error codes, slot policy, output invalidation) between framed and fast-plane paths. | ABI §3.3: one state machine and slot policy defined once; bridge behavior remains reference for parity. |
| G10 | `wpu_slot1_stream.c` has no runtime client, no `wpu_rt` API, no runtime route/trace, and no run-time `INFO` validation. | SDK users cannot consume the ABI; fail-closed fallback is not implemented. | Future SDK `wpu_rt.h/.c` per ABI §3.8; no kernel changes; reuse lease rules. |
| G11 | `wpu_profile.h` only recognizes `FRAMED_V1`/`MMIO_V1`; no fast-plane/runtime profile identity or parser. | Tools/profilers cannot classify a capture as Slot-1 dynamic runtime. | Future SDK/profile extension adds a distinct fast-plane runtime profile enum/trace tag; no wire-format change to legacy profiles. |
| G12 | Existing fast-plane `CTRL.RESET` is O(1) because it only clears scalar control/generation. Module buffers cannot be memset in reset/ISR. | Naive reset that clears module RAM would violate Core-1 bus O(1) and ISR latency invariants. | ABI §3.6: reset only bumps generation/tags; stale slots unreadable; memory lazily overwritten on next load. |
| G13 | `wpu_verify` uses 36,864 B static `.bss` scratch (`work.0`, `depth.1`, `boundary.2`) and is non-reentrant; bridge already carries large static RAM; 64 KiB arena is statically reserved. | Runtime cannot invoke verifier/execution reentrantly or from multiple contexts; static SRAM headroom is finite. | ABI §3.3/§3.6: verify only on Core-0/worker path, serialized by single in-flight load; no verifier in ISR/bus core; static budget remains ≤ current check-wpu-cross headroom. |
| G14 | Existing `wpu_a2pico2_slot1_fast` active job ignores FIFO/OP/IN_LEN writes while BUSY; writes are not queued. | Runtime load/exec commands must wait for idle (except RESET/CANCEL) and guest must poll DONE/ERR; naive clients race. | ABI §3.2/§3.5: strict BUSY rules; command only issued while BUSY=0; tests must assert ignored writes do not corrupt state. |
| G15 | No deterministic host timeout or cancel/reset-fallback proof for dynamic commands; existing stream client uses modeled poll budget (`max(4 * modeled_polls, 512)`). | A looping/misbehaving module could stall a guest without bounded fallback; stale result could be mistaken for valid. | ABI §3.5: firmware fuel cap + worker quantum; guest finite poll budget; timeout → RESET/release/SW and re-run native from input start. |
| G16 | No capability/limit validation at execution: bridge checks `hdr.fuel_budget <= b->fuel_cap`, `mem_ceiling <= mem_cap`, input/output ≤ ceiling, but fast plane has no descriptor or equivalent checks. | Guest could attempt oversized module/chunk/fuel on a future firmware with lower limits. | ABI §3.1/§3.3: guest MUST validate module header fields and chunk sizes against discovered limits before load/execute; firmware re-checks and fails closed. |
| G17 | No crash-recovery test for mid-stream SIGKILL/reset in the runtime scaffold; ownership tests cover legacy stream only. | Leaked module or corrupt partial output across owner death is unproven. | ABI §3.7 + future tests: kill between LOAD chunks, during verify/publish, during EXEC chunk/finalize, during output drain; next lease owner sees clean reset state. |
| G18 | No first demonstration fixture/module image or benchmark harness for dynamic literal substring count; existing workloads are `sum`/`xor`/`crc32`/adler/RLE. | No measured evidence that dynamic loading beats native 65C02 while remaining safe. | ABI §3.9: exact module/data/benchmark contract and 3-way HOST/EMU/HIL matrix. **HOST closure landed in A2-3803 (§3.9.4): module builder/0xA270, host runtime model, 3,499-check test suite, and 3-way HOST/a2emu65 benchmark; device EMU/HIL rows remain follow-up.** |
| G19 | Legacy `412f79da` has no runtime support; `ID0/ID1/SLOT/CAPS` probe is read-only and `CAPS=0x1F`. | New client must never write on old firmware/stock machines. | ABI §3.1: fail-closed gate on CAPS bit5 before any register write or lease creation. |
| G20 | Existing documentation/README footprint and test counts drift from current crosscheck (README cites 17 objects/51,036 B; current is 20 objects/56,028 B). | Audit trail ambiguity. | Section 1.1 records exact current measurements; follow-up docs refresh tracked as non-blocking. |

---

## 2. Scope and terminology

**Normative terms:** MUST, MUST NOT, SHOULD, MAY follow RFC 2119 conventions.

- **Fast plane / Slot-1 window:** the 16-byte `$C090-$C09F` DEVSEL register
  window implemented by `wpu_a2pico2_slot1_fast` and driven by the Wozix userland
  client.
- **Guest:** Wozix on the Apple //e 65C02 (or its EMU model). **Device:** the
  RP2350 firmware. **HOST:** workstation-side deterministic harness/model.
- **Module image:** a complete `wpu_mod_v1` image (`48 + 8*import_count +
  code_len` bytes; max 4208 B).
- **Runtime context:** SDK object binding one process to one acquired lease and its
  runtime generation/session.
- **Arena:** the device-side bounded linear memory (`0..mem_ceiling-1`) used by
  the VM; guest sees only offsets and copied input/output bytes.
- **Legacy ops:** fast-plane `OP` values `1..8` (CRC-32, SHA-256 one-shot and
  streaming). Their semantics are frozen and MUST NOT change.
- **ABI version:** the runtime descriptor value `WPU_RT_ABI_VERSION = 0x00000100`
  (major 1, minor 0; see §3.1). Do not confuse with the module format version
  (`WPU_VERSION = 1`) or the framed board ABI (`WPU_ABI_VERSION = 0x0001`).

---

## 3. Frozen Dynamic Runtime ABI v1.0

### 3.1 Capability bit, versioned discovery, and fail-closed gate

#### 3.1.1 Fast-plane CAPS bit

The existing `$C093 CAPS` layout is preserved:

| Bit | Name | Meaning |
|---|---|---|
| 0 | `WPU_S1F_CAP_MAILBOX` | Legacy mailbox/status plane |
| 1 | `WPU_S1F_CAP_FIFO` | Legacy single FIFO byte port |
| 2 | `WPU_S1F_CAP_CRC32` | Legacy CRC-32 ops |
| 3 | `WPU_S1F_CAP_SHA256` | Legacy SHA-256 ops |
| 4 | `WPU_S1F_CAP_STREAM` | Legacy streaming INIT/UPDATE/FINAL framing |
| **5** | **`WPU_S1F_CAP_RUNTIME` (`0x20`)** | **Dynamic runtime ABI v1 present** |
| 6–7 | reserved | MUST read 0; guest MUST ignore |

`WPU_S1F_CAPS_RUNTIME = 0x3F` (bits 0..5) on a v1 runtime build. The ID bytes
`ID0='W' (0x57)`, `ID1='P' (0x50)`, `SLOT=1` are unchanged so legacy probes and
`412f79da` continue to work.

#### 3.1.2 Discovery gate (read-only first, then lease-guarded INFO)

A runtime client MUST execute the following gate in order:

1. Respect `maux_offload_enabled()` / `WOZIX_NO_OFFLOAD` (`1` forces software).
2. **Read-only probe** (no register writes, no lease creation):
   read `$C090..$C093`; require `ID0=0x57`, `ID1=0x50`, `SLOT=1`, and
   `(CAPS & WPU_S1F_CAP_RUNTIME) != 0`. If any check fails — stock 65C02
   (no card/open bus), older firmware `412f79da` (`CAPS=0x1F`, bit5=0), or any
   non-WPU card — the client MUST stop using the fast plane, MUST NOT issue any
   fast-plane write, MUST NOT create/open the lease file, and MUST return the
   software route (`WPU_OFFLOAD_SW`/native implementation).
3. Acquire the **whole-plane lease** (§3.7) and the in-process gate. On
   contention/lock error, return `WPU_OFFLOAD_CONTENTION` or `SW`; do not touch
   FIFO/OP/IN_LEN/CTRL/STATUS.
4. Issue `CTRL.RESET` (0x01) once after acquisition (also on reclaimed dead
   leases; see §3.7), clearing any stale session/output and invalidating
   modules via generation bump.
5. Query the `INFO` descriptor under the lease (§3.1.3), validate signature,
   ABI major/minor, and limits; on any mismatch release the lease and return
   `SW` fail-closed. No runtime command may be issued before this passes.

This ordering is mandatory because `INFO` writes `OP`/`IN_LEN`; those writes
must not race a legacy stream owner or corrupt a live SHA/CRC stream.

#### 3.1.3 `INFO` descriptor table

`OP = 0x10 (WPU_RT_OP_INFO)`. To query selector `i`, the guest writes
`OP=0x10`, then `IN_LEN=i` (u16 LE), then reads `RESULT` as u32 LE at
`$C09A-$C09D`. The query is evaluated synchronously when the `IN_LEN` selector
write completes with `OP==0x10`; clients MUST write `OP` before `IN_LEN`.
`INFO` does not stage or consume FIFO bytes, does not start a job, does not set
`BUSY` or `DONE`, and does not change `STATUS`, `OUT_LEN`, `FIFO` contents,
active load/exec-session state, pending output, or any module/stream/output
state; it updates only `RESULT` (and the `OP`/`IN_LEN` selector registers). It is
only accepted while `STATUS.BUSY == 0` (including between streaming chunks or
with pending output, which are preserved); while BUSY, writes are ignored
(legacy BUSY rules). `RT_INFO` is not gated on `CTRL.START`. Writing
`CTRL.START` while idle with `OP=0x10` is an explicit no-op for command
execution: `CTRL` readback still reflects the last written value per
`last_ctrl`, but it MUST NOT set `BUSY`/`DONE`/`ERR` or change `STATUS`,
`RESULT`, `OUT_LEN`, `FIFO`, module, session, or output state. Unknown selectors
return 0 (clients ignore unknown fields for minor additions).
All selector values are frozen for major 1; new fields may be appended at indices
≥14 in minor versions only.

| Selector | Name | v1.0 value (u32) | Constraint / meaning |
|---:|---|---:|---|
| 0 | `WPU_RT_INFO_SIGNATURE` | `0x54525057` (`"WPRT"` LE bytes `57 50 52 54`) | Must match exactly |
| 1 | `WPU_RT_INFO_ABI_VERSION` | `0x00000100` | Major in bits 15..8 (`1`), minor in bits 7..0 (`0`), upper 16 MUST be 0. Guest accepts same major and `minor >= required_minor`; unknown major → fail closed. |
| 2 | `WPU_RT_INFO_MAX_MODULE_BYTES` | `4208` | `48 + 8*8 + 4096` (`WPU_BRIDGE_MOD_MAX`). Max size of one complete module image. |
| 3 | `WPU_RT_INFO_MAX_ARENA_BYTES` | `65536` | `WPU_MEM_MAX`. Max module `mem_ceiling`; device arena capacity. |
| 4 | `WPU_RT_INFO_MAX_INSTRUCTION_BUDGET` | `1000000` | `WPU_FUEL_MAX`. Max module header `fuel_budget` per execution (total across streaming chunks). |
| 5 | `WPU_RT_INFO_MAX_STACK_ENTRIES` | `256` | `WPU_STACK_MAX`. Max module `stack_ceiling`. |
| 6 | `WPU_RT_INFO_MAX_LOAD_CHUNK_BYTES` | `4096` | Max raw bytes in one `RT_LOAD_CHUNK` staged payload. |
| 7 | `WPU_RT_INFO_MAX_STREAM_CHUNK_BYTES` | `4096` | Max raw bytes in one `RT_EXEC_CHUNK` staged payload (also `STAGE_BYTES`). |
| 8 | `WPU_RT_INFO_MAX_EXEC_ONESHOT_BYTES` | `4088` | Max input bytes in one `RT_EXEC` (stage 4096 minus 8-byte command header). |
| 9 | `WPU_RT_INFO_MAX_OUTPUT_BYTES` | `4096` | Max actual output length returned by an execution (`WPU_BRIDGE_EXEC_OUT_STREAM_MAX`). |
| 10 | `WPU_RT_INFO_MAX_MODULES` | `3` | Co-resident published module slots (`WPU_BRIDGE_SLOTS`). |
| 11 | `WPU_RT_INFO_STREAM_WINDOW_BYTES` | `4096` | Streaming chunk input window `[0, 4096)`; persistent module state MUST live at offsets `>= 4096`. |
| 12 | `WPU_RT_INFO_FEATURE_FLAGS` | `0x00000007` | Bit 0 `STREAM_EXEC`; bit 1 `VARIABLE_OUTPUT` (`WPU_CAP_OUT_LEN`); bit 2 `CANCEL`. Unknown bits MUST be ignored by same-major clients; required bits missing → fail closed. |
| 13 | `WPU_RT_INFO_STAGE_BYTES` | `4096` | Total staged FIFO payload ceiling per command (`WPU_S1F_MAX_INPUT`), including any command header. |
| 14+ | reserved | `0` | Future append-only minor fields; v1 clients MUST ignore. |

Frozen constants:

```text
WPU_S1F_CAP_RUNTIME                 = 0x20
WPU_RT_SIGNATURE                    = 0x54525057   /* bytes W P R T */
WPU_RT_ABI_MAJOR                    = 1
WPU_RT_ABI_MINOR                    = 0
WPU_RT_ABI_VERSION                  = 0x00000100   /* (major << 8) | minor */
WPU_RT_INFO_SELECTOR_COUNT          = 14
WPU_RT_MAX_MODULE_BYTES             = 4208
WPU_RT_MAX_ARENA_BYTES              = 65536
WPU_RT_MAX_INSTRUCTION_BUDGET       = 1000000
WPU_RT_MAX_STACK_ENTRIES            = 256
WPU_RT_MAX_LOAD_CHUNK_BYTES         = 4096
WPU_RT_MAX_STREAM_CHUNK_BYTES       = 4096
WPU_RT_MAX_EXEC_ONESHOT_BYTES       = 4088
WPU_RT_MAX_OUTPUT_BYTES             = 4096
WPU_RT_MAX_MODULES                  = 3
WPU_RT_STREAM_WINDOW_BYTES          = 4096
WPU_RT_FEATURE_STREAM_EXEC          = 0x01
WPU_RT_FEATURE_VARIABLE_OUTPUT      = 0x02
WPU_RT_FEATURE_CANCEL               = 0x04
WPU_RT_FEATURE_FLAGS_V1             = 0x07
WPU_RT_STAGE_BYTES                  = 4096
```

Guest fail-closed rules for discovered limits:

- `module_len` MUST be `1..MAX_MODULE_BYTES` and MUST equal the image header's
  computed length; otherwise do not load.
- Module header `mem_ceiling` MUST be `1..MAX_ARENA_BYTES`;
  `stack_ceiling` MUST be `1..MAX_STACK_ENTRIES`; `fuel_budget` MUST be
  `1..MAX_INSTRUCTION_BUDGET`; `code_len` MUST be `1..4096`; `import_count <= 8`;
  `caps` MUST have only known bits 0..6; `reserved word` MUST be zero. The
  device MUST re-check all of these at `LOAD_END` and again at `EXEC*`.
- Per-command chunk sizes MUST be `<=` the advertised chunk limit and total
  staged bytes MUST be `<= STAGE_BYTES`.
- `OUT_LEN`/`max_out_len` MUST be `<= MAX_OUTPUT_BYTES` and `<= mem_ceiling`.
- Feature flags: `STREAM_EXEC` and `CANCEL` are required for the v1 first
  demonstration; if missing, the client MUST fail closed to SW (or use only
  one-shot if the workload allows and the caller opted in).

#### 3.1.4 Reserved alignment for the framed transport

The framed `wpu_proto` bridge (`0x20..0x2A`) is not the Slot-1 fast-plane
transport and is not changed by this v1 spec. If a future firmware exposes the
dynamic runtime over the framed transport, it MUST carry the same versioned
descriptor values and limits; `WPU_CAP_DYNAMIC_RUNTIME` (next free framed
capability bit after existing bits; exact bit assigned in that transport's
spec) is reserved for that purpose. Existing framed CAPS values remain valid and
fail open only for legacy framed ops, never for Slot-1 runtime clients.

### 3.2 Register map and command encoding

The 16-byte map at `$C090-$C09F` is unchanged. Legacy ops 1..8 retain their exact
register/status behavior.

| Offset | Name | Dir | Runtime v1 use |
|---:|---|---|---|
| `$0` | `ID0` | RO | `0x57` ('W') |
| `$1` | `ID1` | RO | `0x50` ('P') |
| `$2` | `SLOT` | RO | `1` |
| `$3` | `CAPS` | RO | bit5 `RUNTIME`; legacy bits 0..4 unchanged |
| `$4` | `STATUS` | RO | bit7 DONE, bit6 BUSY, bit5 ERR, bits4..0 code (§3.2.2) |
| `$5` | `CTRL` | RW | bit7 START, bit2 **CANCEL (new)**, bit1 CLEAR, bit0 RESET; read=last_ctrl; bits3..6 reserved write 0 |
| `$6` | `FIFO` | RW | write: append staged input byte; read: pop next output byte, or 0 if none/unavailable/while BUSY |
| `$7` | `OP` | RW | legacy 1..8; runtime `0x10..0x1A` (§3.2.1); while BUSY writes ignored |
| `$8-$9` | `IN_LEN` | RW | u16 LE staged input/selector length; while BUSY writes ignored |
| `$A-$D` | `RESULT` | RO | u32 LE scalar result or `INFO` field; reads 0 while BUSY |
| `$E-$F` | `OUT_LEN` | RO | u16 LE total output length; reads 0 while BUSY |

`FIFO` staging is reset/cleared per accepted `CTRL.START` for legacy ops (the
double-bank behavior in `wpu_a2pico2_slot1_fast` MUST be preserved for legacy ops
1..8). For runtime commands other than `RT_INFO` (which uses `IN_LEN` as a
selector and requires neither staged payload nor `CTRL.START`, §3.1.3), the
client MUST stage exactly the command's declared payload bytes and MUST write
`OP`, then `IN_LEN`, then `CTRL.START` while `STATUS.BUSY == 0`; `IN_LEN` MUST
equal staged payload length. The device consumes the staged payload at accepted
`START`; starting such a runtime command with a length mismatch MUST fail with
`RT_ERR_LENGTH` without executing and without corrupting a published module.

While `STATUS.BUSY == 1`: FIFO/OP/IN_LEN writes are ignored; `CTRL.START` and
`CTRL.CLEAR` are ignored; FIFO reads return 0; `RESULT`/`OUT_LEN` read as 0.
**Exceptions:** `CTRL.RESET` and `CTRL.CANCEL` are accepted while BUSY; a
GPIO_RESET/bus reset behaves as reset. There is no command queueing.

#### 3.2.1 Runtime opcode namespace

Legacy fixed values 1..8 are frozen. Runtime commands append at `0x10`:

| OP | Name | Staged FIFO payload (IN_LEN) | Action |
|---:|---|---|---|
| `0x10` | `RT_INFO` | none (`IN_LEN = selector`, 0..13) | Synchronous descriptor query; no START/BUSY; evaluated on `IN_LEN` write while `BUSY==0`; updates `RESULT` (selector writes go to `OP`/`IN_LEN`) only; preserves `STATUS`, `OUT_LEN`, `FIFO`, module/session and pending-output state; `CTRL.START` is a no-op. |
| `0x11` | `RT_LOAD_BEGIN` | 6 B: `module_id u32 LE`, `total_len u16 LE` | Begin load: validate `total_len` 1..MAX_MODULE_BYTES, no active load/exec; reserve staging; does not alter published slots. |
| `0x12` | `RT_LOAD_CHUNK` | `1..MAX_LOAD_CHUNK_BYTES` raw image bytes | Append bytes at implicit sequential offset; reject overflow; limited by `total_len`. |
| `0x13` | `RT_LOAD_END` | 0 B | Require received == total; mandatory `wpu_verify` (§3.3); on success atomically publish/replace slot with current generation; on failure discard staged only and leave published set unchanged. |
| `0x14` | `RT_LOAD_ABORT` | 0 B | Abort/discard any in-flight load; published slots unchanged; idempotent. |
| `0x15` | `RT_EXEC` | 8 B header + `0..MAX_EXEC_ONESHOT_BYTES` input bytes | One-shot execute; `STAGE=8+in_len <=4096`; require no active load/exec; zero arena; run VM once; publish result/output. |
| `0x16` | `RT_EXEC_BEGIN` | 8 B header (`IN_LEN=8`, no input) | Start streaming exec session: zero arena, initialize module/fuel/session state, no VM call; `RESULT=0`, `OUT_LEN=0`. |
| `0x17` | `RT_EXEC_CHUNK` | `1..MAX_STREAM_CHUNK_BYTES` raw input bytes | Active session only: copy chunk to arena window, zero `[len, window)`, run module once from entry, preserve arena state above window and remaining fuel; publish per-chunk `RESULT`, `OUT_LEN=0`. |
| `0x18` | `RT_EXEC_END` | 0 B | Active session only: zero input window, run module once with `INPUT_LEN=0` as finalization pass; publish final `RESULT` and `OUT_LEN` (≤ max_out_len/output ceiling); clear active session; keep output drainable via FIFO until invalidated. |
| `0x19` | `RT_CANCEL` | 0 B | Idle-state cancel/cleanup: abort in-flight load or active exec session, discard pending output/output-length/result, preserve published modules; OK/idempotent. If BUSY, guest uses `CTRL.CANCEL` bit instead. |
| `0x1A` | `RT_UNLOAD` | 4 B: `module_id u32 LE` | Idle and no active exec session required; if loading same id, abort load and clear published copy; else clear published slot; invalidate pending output; `NO_MODULE` if neither loaded nor loading. |

Reserved v1 opcodes `0x1B..0x1F` and legacy gaps `0x09..0x0F` MUST fail with
`RT_ERR_UNSUPPORTED` (or `NO_OP` for legacy path only) and MUST NOT mutate state.
`0x20..0x7F` are reserved for future append-only minor commands; unknown values
fail closed.

Runtime command header (8 B, used by `RT_EXEC` and `RT_EXEC_BEGIN`):

| Offset | Field | Type | v1 rule |
|---:|---|---|---|
| 0 | `module_id` | u32 LE | Must match a module published in the current reset epoch |
| 4 | `max_out_len` | u16 LE | `0..MAX_OUTPUT_BYTES`, `<= module mem_ceiling`; `0` means no output bytes (scalar RESULT only) |
| 6 | `flags` | u16 LE | MUST be `0` in v1; nonzero → `RT_ERR_BAD_PAYLOAD` |

`RT_LOAD_BEGIN` header is 6 B (`module_id u32`, `total_len u16`); `module_id` is
opaque and may be 0, matching `wpu_mod_v1` (slot lookup is by published slot, not
a non-zero sentinel). A load in progress for any id blocks another load
(`RT_ERR_BAD_STATE`). To match bridge replace-in-place semantics, a published
module with the same id remains usable until the new image successfully verifies
and publishes; on successful `RT_LOAD_END`, same-id replacement is atomic, and a
failed verify leaves the previous image unchanged. If the id is not already
published, the deterministic slot policy matches the bridge: first empty slot,
else the round-robin eviction cursor advancing only on successful publication.
No active exec session may exist during any `LOAD_*` or `UNLOAD`;
`EXEC_BEGIN` blocks `LOAD_BEGIN`/`UNLOAD`/`EXEC*` until `EXEC_END`/`CANCEL`/
reset, so eviction cannot affect a module mid-execution.

#### 3.2.2 Status and error codes

`STATUS` bits are unchanged: bit7 `DONE`, bit6 `BUSY`, bit5 `ERR`, bits4..0
`code`. Legacy codes 0..5 are frozen. Runtime codes append at 6:

| Code | Symbol | Meaning |
|---:|---|---|
| 0 | `WPU_S1F_ERR_OK` (legacy OK) | DONE with no error |
| 1 | `WPU_S1F_ERR_NO_OP` | Legacy invalid/no op |
| 2 | `WPU_S1F_ERR_LENGTH` | Legacy length mismatch |
| 3 | `WPU_S1F_ERR_TOO_BIG` | Legacy size over cap |
| 4 | `WPU_S1F_ERR_OVERFLOW` | Legacy output overflow |
| 5 | `WPU_S1F_ERR_NO_STREAM` | Legacy update/final with no matching stream |
| 6 | `WPU_RT_ERR_NO_MODULE` | Module id not published in current reset epoch |
| 7 | `WPU_RT_ERR_BAD_STATE` | Command not legal in current state (load/exec busy, active session, etc.) |
| 8 | `WPU_RT_ERR_BAD_OFFSET` | Reserved for future offset/sequencing commands; not emitted by v1 fast-plane commands |
| 9 | `WPU_RT_ERR_TRUNCATED` | Loaded total shorter than header/image length or incomplete end |
| 10 | `WPU_RT_ERR_VERIFY` | `wpu_verify` rejected the image; `RESULT = WPU_ERR_*` detail |
| 11 | `WPU_RT_ERR_FUEL` | Instruction/scan fuel exhausted (or header fuel > runtime cap); detail in `RESULT` |
| 12 | `WPU_RT_ERR_BOUNDS` | VM linear-memory bounds violation (defence in depth); detail in `RESULT` |
| 13 | `WPU_RT_ERR_TRAP` | VM stack/divide-by-zero/pc trap; detail in `RESULT` |
| 14 | `WPU_RT_ERR_CAP` | Missing/denied module capability; detail in `RESULT` |
| 15 | `WPU_RT_ERR_CANCELLED` | Operation aborted by `CTRL.CANCEL`/`RT_CANCEL` |
| 16 | `WPU_RT_ERR_BAD_PAYLOAD` | Malformed command header/flags/chunk length/unsupported selector shape |
| 17 | `WPU_RT_ERR_UNSUPPORTED` | Unknown/reserved runtime opcode or command unsupported by this minor |
| 18–31 | reserved | Future append-only codes |

On any `ERR`, `OUT_LEN` MUST be 0, `RESULT` MUST carry the detail subcode
(`WPU_ERR_*` where applicable, else 0), and no partial output may be drainable
(reads return 0). On success `STATUS` clears `BUSY` and sets `DONE|OK`; on error
or cancellation it clears `BUSY` and sets `ERR|code` with `DONE=0` (matching
legacy `s1f_fail`). The status convention is therefore mutually exclusive
`DONE` vs `ERR`. Clients MUST check `ERR` before treating any `RESULT`/`OUT_LEN`
as valid. `INFO` leaves `STATUS` untouched.

### 3.3 Load / Verify lifecycle

A module is executable only after an atomic publish from `RT_LOAD_END`. There is
no separate "load without verify" path.

```text
IDLE --LOAD_BEGIN--> LOADING --LOAD_CHUNK*--> LOADING --LOAD_END(verify OK)--> IDLE (published)
  |                    |                          |
  |                    +--LOAD_CHUNK overflow/len--> ERR (staging discarded, published unchanged)
  |                    +--LOAD_ABORT/RT_CANCEL----> IDLE (staging discarded, published unchanged)
  +--LOAD_END (verify FAIL)--> ERR VERIFY (staging discarded, published unchanged)
```

Rules:

1. `RT_LOAD_BEGIN` requires idle (no active load, no active exec session),
   `STATUS.BUSY==0`, `total_len` in `1..MAX_MODULE_BYTES`, and `STAGE_BYTES`
   geometry valid. It validates only command legality/length; it does not run
   the verifier and does not alter published slots.
2. `RT_LOAD_CHUNK` carries raw image bytes; the device appends at the implicit
   offset tracked by the load state. Chunk length MUST be `1..` discovered
   `MAX_LOAD_CHUNK_BYTES`, MUST not exceed `total_len - received`, and MUST fit
   in one staged command (`IN_LEN=chunk_len <= STAGE_BYTES`). Any violation
   terminates the load with `BAD_PAYLOAD`/`LENGTH`/`TOO_BIG` and discards staged
   bytes; published modules remain unchanged.
3. `RT_LOAD_END` requires `received == total_len` (truncation → `RT_ERR_TRUNCATED`
   or verify `FORMAT`, details in `RESULT`), then runs the full `wpu_verify`
   (header/CRC/length/opcode/jump/import caps/stack dataflow) on the staged
   image in firmware-owned work storage. Verification MUST run on the worker/Core-0
   execution path, never in the Core-1 ISR/bus path; there is only one load in
   flight, so the non-reentrant verifier scratch is serialized. Verification
   failure returns `RT_ERR_VERIFY` with `RESULT = WPU_ERR_FORMAT|VERIFY|CAP...`,
   discards only the staged image, and leaves all published slots and pending
   output untouched.
4. On verification success, the device atomically publishes the image into the
   chosen slot tagged with the current reset generation (`reset_gen`) and marks
   it loaded. A same-id replacement becomes visible only at this commit point;
   a failure never evicts or corrupts the previously published id. `RESULT=0`,
   `OUT_LEN=0`, `STATUS=DONE`.
5. Module storage is RAM-only and owned by the firmware, copied from staged
   bytes; the module is never executed directly from guest memory, FIFO memory,
   or bus-visible SRAM. No firmware flash/EEPROM writes are part of any command;
   loading/unloading requires no reflash and does not persist across device
   reboot/reset.
6. `RT_LOAD_ABORT`/`RT_CANCEL` discard in-flight load staging only; published
   modules are preserved. `UNLOAD` behavior is defined in §3.4.

### 3.4 Execute lifecycle: one-shot, streaming, compact output, unload

Module entry starts at the verified `entrypoint` with a fresh operand stack
(`sp=0`), `pc=entrypoint`, and the module's declared `mem_ceiling` (≤ arena
capacity). All VM memory accesses and host-call offset/len pairs are
bounds-checked against `mem_ceiling` and actual arena capacity; raw host pointers
never cross the boundary (the existing `wpu_mod_v1` host-call ABI already
enforces offsets; this ABI makes it a MUST for all runtime paths). The device
MUST zero the relevant arena range before exposing data so prior jobs/owners
cannot leak through padding or stale state.

#### 3.4.1 One-shot `RT_EXEC`

1. Guest stages 8-byte header + `in_len` input bytes (`IN_LEN = 8 + in_len <=
   STAGE_BYTES=4096`, so `in_len <= 4088`), then writes `OP=0x15`, `IN_LEN`,
   `CTRL.START`.
2. Device requires idle, no active load/exec session, module id published in
   current reset generation, `max_out_len <= min(MAX_OUTPUT_BYTES, mem_ceiling)`,
   flags=0. It zeroes `[0, mem_ceiling)`, copies the input to arena offset 0,
   validates module header limits still hold, and runs `wpu_vm_exec` once with
   `vm->in_len = in_len` (fresh stack/fuel = header `fuel_budget`).
3. On `WPU_OK`: `RESULT` = VM return value. Let `max_out_len` be the command
   header field. If module header `caps` has
   `WPU_CAP_OUT_LEN` (bit6), `actual = result`; otherwise `actual = max_out_len`.
   If `actual > max_out_len` → `RT_ERR_OVERFLOW` (no output published). If
   `actual > MAX_OUTPUT_BYTES` → `RT_ERR_OVERFLOW`. On success `OUT_LEN=actual`,
   output bytes are arena `[0..actual-1]` readable one byte at a time via FIFO
   reads (up to `actual` reads; subsequent reads return 0). Compact workloads use
   scalar `RESULT` (and may set `max_out_len=0`/write no bytes) or a small
   `OUT_LEN` such as 4 bytes. Fixed-output modules such as the §3.9.1 `0xA270`
   substring-count module MUST clear `WPU_CAP_OUT_LEN` (bit6) and supply output
   at arena `[0..max_out_len-1]`; their scalar `RESULT` is independent of
   `OUT_LEN`, so a count larger than `max_out_len=4` is valid and does not
   trigger `RT_ERR_OVERFLOW`.
4. On VM error (`FUEL/BOUNDS/TRAP/CAP`), set `ERR` with corresponding
   `WPU_RT_ERR_*`, `RESULT=WPU_ERR_*`, `OUT_LEN=0`, no output drainable; module
   remains published. On invalid module id → `NO_MODULE`; invalid state →
   `BAD_STATE`.

#### 3.4.2 Streaming input `EXEC_BEGIN / EXEC_CHUNK / EXEC_END`

Streaming is the normative path for inputs larger than the 4088 B one-shot
ceiling and for the first demonstration. It preserves module state across chunks
without staging the whole input. **Intentional divergence from the framed
bridge:** the bridge's `EXEC_BEGIN/CHUNK/END` (`0x27..0x29`) stages an entire
≤4096 B input using explicit offsets and runs the VM once at `EXEC_END`; the
fast-plane runtime `RT_EXEC_CHUNK` invokes the VM once per chunk with persistent
arena state and carried-over fuel. This is required to support arbitrary input
lengths and bounded per-chunk work; only observable result/output and error
semantics are shared with the bridge.

1. `RT_EXEC_BEGIN` (payload 8 B header, `IN_LEN=8`): requires idle, no active
   load/exec, published module, flags=0, `max_out_len <= min(MAX_OUTPUT_BYTES,
   mem_ceiling)`, `mem_ceiling <= MAX_ARENA_BYTES`. Zeroes `[0, mem_ceiling)`,
   records the session (`module_id`, `max_out_len`, `fuel_left = header
   fuel_budget`, `total_in = 0`, `chunk_count = 0`), and returns `DONE` with
   `RESULT=0`, `OUT_LEN=0`. No VM code executes at BEGIN. Any previous pending
   output is invalidated.
2. `RT_EXEC_CHUNK` (payload `len` raw bytes, `1 <= len <= MAX_STREAM_CHUNK_BYTES`
   and `len <= mem_ceiling`; chunks larger than `mem_ceiling` fail `TOO_BIG` and
   abort/clear the active session per error-termination rule 8, so a module with
   a tiny ceiling may use smaller chunks): the device copies the
   chunk to arena `[0..len-1]`, zeroes
   `[len, min(STREAM_WINDOW_BYTES, mem_ceiling))`, leaves
   `[STREAM_WINDOW_BYTES, mem_ceiling)` untouched (persistent module state),
   and runs one VM invocation from `entrypoint` with a fresh operand stack,
   `in_len = len`, and `fuel_left = session.fuel_left`. On `WPU_OK`, subtract
   consumed fuel from `session.fuel_left`, add `len` to `total_in`, increment
   `chunk_count`, publish `RESULT = return`, `OUT_LEN=0`; session stays active.
   The module is responsible for placing any cross-chunk state at offsets
   `>= STREAM_WINDOW_BYTES`; bytes below the window are guaranteed zero after
   the chunk copy beyond `len`, and are not preserved. Per-chunk scratch below
   the window is legal within a single chunk.
3. `RT_EXEC_END` (payload empty): requires active session. Device zeroes
   `[0, min(STREAM_WINDOW_BYTES, mem_ceiling))`, leaves persistent state
   untouched, runs one final VM invocation from `entrypoint` with fresh stack,
   `in_len = 0`, remaining `session.fuel_left`, to allow the module to flush
   partial matches/finalize output. It applies the same `result`/`OUT_LEN`
   rules as §3.4.1 (`max_out_len` from BEGIN, `WPU_CAP_OUT_LEN` semantics,
   output bytes written by the module at arena offset 0; `OUT_LEN` is actual
   length, ≤ `max_out_len` and `MAX_OUTPUT_BYTES`). On success, it clears the
   active session; pending output remains drainable via FIFO until invalidated
   by a new `RT_EXEC`/`RT_EXEC_BEGIN`, `RT_CANCEL`, `UNLOAD`, or reset. Any error
   from the finalization pass (including overflow) terminates the session per
   error-termination rule 8 and publishes no output.
4. Fuel is **total across the streaming session**: an instruction costs 1 fuel;
   scanning host calls (`CRC32`, `XOR_FOLD`, `REDUCE_SUM`) charge their `len`
   against the same budget (matching existing VM accounting), and `MEM_READ`/
   `MEM_WRITE`/`INPUT_LEN` cost 1 instruction each. Exhaustion at any chunk
   sets `RT_ERR_FUEL` and aborts/clears the session and any pending output per
   error-termination rule 8, and preserves published modules. A module's header
   `fuel_budget` MUST be ≤ discovered `MAX_INSTRUCTION_BUDGET`; stream chunk
   count is not capped by arena size but total fuel bounds work deterministically.
5. Zero-chunk stream: `EXEC_BEGIN` followed immediately by `EXEC_END` is legal
   and represents an empty input stream; the finalization pass sees `in_len=0`.
   Empty chunks are not allowed for `EXEC_CHUNK` (`len=0` → `BAD_PAYLOAD/
   LENGTH`, aborting/clearing the session per rule 8); use `EXEC_END`.
6. A module with `mem_ceiling < STREAM_WINDOW_BYTES` has no persistent-state
region above the zeroed window; it is legal for per-chunk/empty-stream work
only if chunks are ≤ `mem_ceiling`, and its below-ceiling bytes are zeroed each
chunk. Modules intending cross-chunk state MUST declare
`mem_ceiling >= STREAM_WINDOW_BYTES + state_size`.
7. Output drain protocol: after `DONE` with `OUT_LEN=N>0`, each read of FIFO
   pops one byte in order and returns it; reading more than N returns 0. The
   guest MUST read exactly N bytes if it needs output; compact scalar output in
   `RESULT` does not require FIFO reads. Pending output is invalidated (reads
   become 0, `OUT_LEN` resets on next job) by `RT_EXEC`, `RT_EXEC_BEGIN`,
   `RT_CANCEL`, any `UNLOAD`, `CTRL.CANCEL`, `CTRL.CLEAR`, and all reset paths.
8. **Error termination (normative):** any error outcome from an active
   `RT_EXEC_CHUNK` or `RT_EXEC_END` **aborts and clears the active session**
   (matching the bridge `clear_exec` error path). This includes VM errors
   `WPU_RT_ERR_FUEL` (11), `WPU_RT_ERR_BOUNDS` (12), `WPU_RT_ERR_TRAP` (13),
   and `WPU_RT_ERR_CAP` (14); output publication overflow
   `WPU_S1F_ERR_OVERFLOW` (code 4, `RT_ERR_OVERFLOW`); and payload/length/size
   errors `WPU_RT_ERR_BAD_PAYLOAD` (16), `WPU_S1F_ERR_LENGTH` (2), and
   `WPU_S1F_ERR_TOO_BIG` (3) (including zero-length or oversized chunks and
   malformed `RT_EXEC_END` payloads). On such an error the device aborts any in-flight
   worker, clears the active session and all pending output, sets terminal
   `STATUS=ERR|code`, `RESULT=WPU_ERR_*` detail when defined (otherwise 0), and
   `OUT_LEN=0`; published modules are preserved and no partial output is
   drainable. The device is then idle with no active session, so `LOAD_*`,
   `RT_EXEC`, `RT_EXEC_BEGIN`, and `RT_UNLOAD` are legal without a prior
   `RT_CANCEL`; a subsequent `RT_EXEC_CHUNK`/`RT_EXEC_END` without a new
   `RT_EXEC_BEGIN` returns `RT_ERR_BAD_STATE`. `RT_ERR_BAD_STATE` observed when
   no session is active leaves state unchanged. `CTRL.CANCEL`/`RT_CANCEL`
   terminate an active session with `RT_ERR_CANCELLED` (or perform idle cleanup)
   as specified in §3.4.3.

#### 3.4.3 Cancel / Unload

- **`CTRL.CANCEL` (CTRL bit2 = 0x04):** accepted at any time (idle or BUSY).
  If a runtime job is active (LOAD/verify/EXEC/EXEC_CHUNK/EXEC_END), the device
  requests abort and stops it at the next bounded worker quantum; result is
  terminal `ERR|RT_ERR_CANCELLED` with `RESULT=0`, `OUT_LEN=0`, no output
  drainable, load staging/session discarded, **published modules preserved**.
  If idle, `CTRL.CANCEL` behaves like `RT_CANCEL` (below): it clears any active
  session/pending output and sets `STATUS=DONE|OK` with `RESULT=0`, `OUT_LEN=0`;
  no module changes and no `ERR` is emitted.
  CANCEL never performs a destructive module invalidation; reset is separate.
- **`CTRL.RESET` (bit0) / GPIO_RESET / RESET line:** highest priority
  (`RESET > CANCEL > CLEAR > START`); always accepted; aborts any job,
  discards staging/session/output/result, bumps `reset_gen`, **invalidates all
  published modules logically** (no O(N) memset), clears legacy stream shadow.
  See §3.6/§3.7.
- **`RT_CANCEL` (opcode 0x19):** idle-only cleanup equivalent to idle
  `CTRL.CANCEL`; aborts any active session/unfinished load, discards pending
  output/staging, preserves published modules; idempotent.
- **`RT_UNLOAD` (opcode 0x1A, payload module_id u32):** requires no active
  exec session. If a load with the same id is in progress, it MUST abort the
  load and clear any published copy of that id (matching bridge behavior); if a
  load with a different id is in progress, return `BAD_STATE`. Otherwise remove the published slot (tag invalid/clear
  metadata) and invalidate all pending output (bridge parity: any UNLOAD clears
  pending output). If the id is neither loading nor published → `NO_MODULE`.
  Published other modules remain. Unload is logical (no need to zero full image
  storage; invalid slot becomes reusable and is overwritten on next load).
- **`CTRL.CLEAR` (bit1):** legacy semantics for legacy ops; for runtime, if
  idle, clears staged input/status/result/pending output and aborts any active
  session (same cleanup as `RT_CANCEL` when idle), preserving published modules;
  ignored while BUSY.
- Every Cancel/Unload/Reset path must leave `FIFO` reads returning 0 until a
  new valid `DONE` publishes output, and must never publish `DONE` for a
  generation that was cancelled/reset.

### 3.5 Deterministic execution budgets, worker quanta, and host timeout

1. **Instruction/fuel cap (device):** each module header declares
   `fuel_budget = 1..MAX_INSTRUCTION_BUDGET` (1,000,000 in v1). One-shot gets
   that budget once; streaming gets it once at `EXEC_BEGIN` and shares it across
   all chunks/finalization. Fuel exhaustion sets `RT_ERR_FUEL` deterministically
   before/at the instruction that would exceed the budget; no partial result is
   ever published. The verifier and VM MUST enforce bounds/stack/trap checks
   independent of fuel (defence in depth).
2. **Worker quantum and cancellation latency:** the Core-0 worker executes at
   most `WPU_RT_WORKER_QUANTUM = 64` VM instructions (or an equivalent bounded
   work slice, e.g. one partial host scan bounded by <=64 bytes per slice) between
   cooperative checks of `abort_pending`, `generation`, `reset_gen`, and
   `session` validity. `CTRL.CANCEL`/`CTRL.RESET`/GPIO_RESET MUST become visible
   to Core-0 within one quantum plus the handoff poll; the Core-1 bus path MUST
   remain O(1) and MUST NOT run VM/verify/memset work. The exact quantum is
   frozen at 64 VM instructions for v1 so cancellation timing and emulator/HIL
   modeling are comparable; future minor versions may expose it in INFO only
   with a new selector (not changing v1 behavior).
3. **Host timeout (guest):** every runtime command waits with a bounded STATUS
   poll loop. The SDK MUST support an explicit finite timeout argument and MUST
   have a deterministic default derived from the module header fuel budget:
   `default_poll_budget = max(4096, 4 * ceil(fuel_budget / 64))` STATUS reads
   (so fuel 1,000,000 → 62,500 polls; fuel 64,000 → 4,096 polls). `INFO`,
   `LOAD_BEGIN/CHUNK/END`, and control commands use the minimum 4,096 polls or
   the caller's larger finite bound; a caller override MUST be finite (capped by
   a compile-time maximum `WPU_RT_POLL_LIMIT_MAX = 0x7FFFFFFF`). The guest MUST
   count only its own STATUS reads (not wall-clock), making HOST/EMU/HIL runs
   deterministic. On timeout the guest MUST issue `CTRL.RESET` (preferred over
   CANCEL because it guarantees teardown even if the worker is wedged), release
   the lease, mark the context failed/SW, and re-run the native 65C02
   implementation from the beginning of the logical input (caller retains or
   replays input records). It MUST NOT accept any late/stale RESULT/OUT_LEN as
   valid and MUST NOT reuse the timed-out session. This mirrors the legacy
   stream client's bounded-poll fail-closed teardown.
4. **Deterministic fault policy:** on `CTRL.RESET`/GPIO abort, generation-tagged
   checking ensures no result/DONE from an aborted generation can ever be
   published, even if Core-0 finishes after the abort. A late worker completion
   for an old generation is ignored/acknowledged, never exposed.

### 3.6 Memory isolation and resource limits

- **Arena isolation:** the VM sees only integer offsets into an arena owned by
  firmware. `LOAD8/STORE8/LOAD32/STORE32` and all host calls (`CRC32`,
  `XOR_FOLD`, `MEM_READ`, `MEM_WRITE`, `REDUCE_SUM`, `INPUT_LEN`) are checked
  against `mem_ceiling` and actual arena capacity; a single out-of-bounds access
  fails `RT_ERR_BOUNDS`/`WPU_ERR_BOUNDS` with no partial output. No host pointer,
  guest address, bus address, or hardware register is representable in module
  operands. Capability imports (`required_cap`) are checked at load and host
  calls without the corresponding header cap fail `RT_ERR_CAP`/`WPU_ERR_CAP`.
- **Module separation:** module images live in firmware-owned slots (3 max);
  guest input/output crosses only via FIFO copies. One module cannot read or
  write another module's image or the runtime/verifier state; module code cannot
  access registers or flash.
- **Zero/dirty state:** `RT_EXEC` and `RT_EXEC_BEGIN` zero `[0, mem_ceiling)`;
  each stream chunk zeroes the unused part of the 4096 B input window; final
  pass zeroes the window. No stale bytes from a prior module/owner are exposed
  to a new execution. Output is read only from the published `OUT_LEN` range.
- **Resource limits (v1):** modules ≤ 4208 B; arena ≤ 65536 B; stack ≤ 256
  entries; fuel ≤ 1,000,000 per execution/session; load chunk ≤ 4096 B; stream
  chunk ≤ 4096 B; one-shot input ≤ 4088 B; output ≤ 4096 B; modules ≤ 3;
  one load in flight; one exec session in flight; one worker job in flight.
  Exceeding any limit fails closed with the mapped error and no partial publish.
- **Static footprint discipline:** the future firmware implementation MUST stay
  within the measured `check-wpu-cross.sh` SRAM budget (current 122,824 B static
  of 532,480 B; 409,656 B free) and add a crosscheck gate for its new objects;
  it MUST NOT add dynamic allocation or move verifier scratch to the 4 KiB
  stack.

### 3.7 Multi-process ownership, lease, fork guard, and crash recovery

The dynamic runtime reuses the exact ownership contract of
`docs/architecture/slot1-wpu-streaming-ownership.md` (A2-3696/A2-3706/A2-3724),
extended from legacy stream ops to **all** fast-plane commands:

1. **Single whole-plane lease:** `/var/run/wpu-stream.lck` (created with
   `O_RDWR|O_CREAT|O_EXCL`, PID text + newline), protected by the reclaim lock
   `/var/run/wpu-stream.lck.rlk`. All runtime commands (including INFO/LOAD/
   EXEC/CANCEL/UNLOAD and legacy ops 1..8) require this one lease and the
   in-process `s1_gate` (`s1_gate_open`). A legacy stream owner and a runtime
   owner therefore exclude each other; contention returns
   `WPU_OFFLOAD_CONTENTION` (never spins/steals), and the caller falls back to
   native software while the other process owns the device.
2. **Acquire/reclaim rules:** as implemented in `wpu_slot1_stream.c`: `.rlk`
   is acquired first, created with `O_EXCL`, PID written and read back; an
   existing `.rlk` that is live, unreadable, or empty is contention (never
   broken); only dead or stale-self `.rlk` is unlinked. Lease PID liveness uses
   the existing `SYS_KSTAT`/`kill(pid,0)` contract (`0xE7` unknown semantics);
   unreadable/empty lease is contention except safe stale-self handling; a dead
   lease is unlinked/recreated under `.rlk`. Only after PID write+readback and
   reclaim-lock release verification does the client proceed.
3. **Always reset on acquisition:** every runtime context acquisition issues
   `CTRL.RESET` after taking the lease (fresh or reclaimed), before INFO or any
   other write. This makes module/stream ownership epoch-scoped: a new owner can
   never execute a previous owner's module, and a stale job cannot publish
   output. Normal context close SHOULD issue `CTRL.RESET` (if the caller still
   owns the lease) before releasing it; crash leaves reset to the next owner.
   The in-process gate and lease fd are held for the whole lifetime of the
   runtime context (from discovery/open through load/exec/unload/close); there
   is no per-chunk lease release/reacquire race.
4. **Fork guard (`owner_pid`):** the runtime context records the acquiring
   `getpid()` (same guest PID rules as `wpu_slot1_stream.c`; host tests use the
   same synthetic PID encoding). A forked child that inherits a context/lease fd
   MUST reject every operation (`EXEC*`, `LOAD*`, `CANCEL`, `UNLOAD`, `close`,
   and any hardware write/reset) without touching the hardware, closing the
   inherited fd, unlinking the lease, or mutating the parent's output. Only the
   original owner PID may operate or release. `maux_offload_enabled()` and
   `WOZIX_NO_OFFLOAD=1` gate all paths before any hardware access.
5. **Release ordering:** close the lease fd first, then unlink the lease path
   only if its recorded PID still equals self (the existing safe
   `s1_lock_release`/`s1_lease_release` pattern); **never unlink another owner's
   lockfile**. Reclaim-lock (`.rlk`) release follows the same
   close-then-check-unlink rule: close the `.rlk` fd, then unlink `.rlk` only if
   its recorded PID still equals self; never unlink a `.rlk` or lease file owned
   by another PID.
6. **Crash recovery invariants:** if the owner is `SIGKILL`ed mid-load, during
   verify, during publish, mid-`EXEC_CHUNK`, or during output drain:
   - the kernel closes the lease fd; the PID is dead (or PID-reused slot is
     proven stale through the in-process gate/readback rules);
   - the next process acquires `.rlk`, reclaims the lease with readback, and
     issues `CTRL.RESET`; the device bumps `reset_gen`, aborts the in-flight
     worker, clears staging/session/output/status, and tags all published module
     slots invalid for the new generation;
   - a mid-load image never became published (atomic LOAD_END commit); a
     mid-exec result never publishes because completion generation ≠ live
     generation; no partial FIFO output is readable because `OUT_LEN=0` and FIFO
     reads return 0;
   - the next owner sees `NO_MODULE` for any old id, must re-load/verify its own
     module, and cannot observe the dead owner's arena/module/output bytes;
   - `GPIO_RESET`/bus reset and device reboot follow the same invariant (MCU
     reboot clears RAM/static state; guest must re-probe and re-discover via
     INFO before use). No leaked module, no corrupted state, no firmware flash.
   There is no persistent module storage across reset/reboot/lease epochs by
   design.
7. **Framed bridge ownership:** the framed proto bridge is a separate transport
   with its own stream multiplexing; it is out of scope for this Slot-1 lease
   contract. A future shared firmware must not share the same Slot-1 window
   concurrently; the fast-plane lease is authoritative for `$C090-$C09F`.

### 3.8 SDK API contract and fail-closed fallback

Future SDK implementation lives in userland (`sdk/maux/include/wpu_rt.h`,
`wpu_rt.c`), reusing existing maux file/PID/syscall interfaces and sharing the
lease helper logic with `wpu_slot1_stream.c` (no kernel modifications):

```c
/* Illustrative normative surface; exact C spelling may follow maux style. */
int wpu_rt_probe(void);                  /* read-only: maux gate + ID/CAPS bit5; 0 writes */
int wpu_rt_open(wpu_rt_ctx *ctx);        /* lease+gate+RESET+INFO validate; 0 or WPU_OFFLOAD_* */
void wpu_rt_close(wpu_rt_ctx *ctx);      /* owner-only reset + close/unlink lease */
void wpu_rt_caps(const wpu_rt_ctx *ctx, wpu_rt_caps_t *out); /* discovered limits/features */
int wpu_rt_load(wpu_rt_ctx *ctx, const uint8_t *image, size_t len);
int wpu_rt_unload(wpu_rt_ctx *ctx, uint32_t module_id);
int wpu_rt_exec(wpu_rt_ctx *ctx, uint32_t module_id,
                const uint8_t *in, size_t in_len,
                uint8_t *out, size_t out_cap, size_t *out_len,
                uint32_t *result, unsigned poll_budget);
int wpu_rt_exec_begin(wpu_rt_ctx *ctx, uint32_t module_id,
                      size_t max_out_len, unsigned poll_budget);
int wpu_rt_exec_chunk(wpu_rt_ctx *ctx, const uint8_t *in, size_t len,
                      unsigned poll_budget);
int wpu_rt_exec_end(wpu_rt_ctx *ctx, uint8_t *out, size_t out_cap,
                    size_t *out_len, uint32_t *result, unsigned poll_budget);
int wpu_rt_cancel(wpu_rt_ctx *ctx);
```

Normative behavior:

- **Zero mandatory accelerator dependencies:** every consumer has a native
  65C02 implementation with identical observable results. `wpu_rt_probe`/open
  returning SW or CONTENTION MUST lead the caller to run the native routine;
  the default wrapper returns the native result and MUST NOT fail just because
  the card is absent/old/busy. `_st`-style status APIs surface
  `WPU_OFFLOAD_OK|SW|CONTENTION|TIMEOUT|ERROR` for tests/benchmarks;
  `WOZIX_NO_OFFLOAD=1` forces the SW path; no consumer binary may require the
  accelerator at load time.
- **Fallback matrix (fail-closed):**

| Condition | Probe/writes | Lease | Result path |
|---|---|---|---|
| Stock 65C02 / no WPU card | Read-only ID probe fails; **0 writes** | Not created | Native 65C02 SW |
| Older firmware `412f79da` (`CAPS=0x1F`, bit5=0) | Read-only ID+Caps probe; **0 writes** | Not created | Native 65C02 SW; legacy SHA/CRC streaming remains available via existing API |
| New firmware, `WOZIX_NO_OFFLOAD=1`/disabled | No hardware access | Not created | Native SW |
| Lease held by live other process / in-process gate | Read-only CAPS may be read; no FIFO/OP/IN_LEN/CTRL writes | Existing lease untouched | `CONTENTION` → native SW |
| Corrupt/stale INFO signature, unknown major, missing required features/limits | Stop before load; release lease (reset if owned) | Acquired then released | `SW` fail-closed |
| Module verify failure / header over limits | `LOAD_END` fails; published set unchanged | Held for context cleanup | `ERROR` to caller; caller may SW; no device result claims |
| VM fuel/bounds/trap/cap failure | Terminal `ERR`; no partial output | Held until close/cancel | Caller may SW from logical input start; never accept partial result |
| Guest poll timeout / Cancel | `CTRL.RESET` (timeout) or `CTRL.CANCEL`; release lease | Released | `TIMEOUT`/`SW` restart; no stale result accepted |
| Mid-stream SIGKILL/reset | Next owner RESET invalidates generation/modules/output | Reclaimed under `.rlk` | Next owner loads fresh; no leak |
| `fork` child inheriting ctx | Rejected; zero hardware/fd/lease touch | Parent's lease untouched | Child must run SW or own new context |

- **Zero resident kernel-byte growth:** no new syscalls, no kernel changes, no
  resident TSR, no kernel ABI/kernel image modification. Guest client code and
  buffers live in the consumer process/userland only; module images are staged
  from caller memory/file streams (no kernel caching). Future implementation
  PRs MUST show `git diff --stat <base> HEAD -- os/ third_party/ sdk/ src/`
  empty for kernel paths (or an explicit 0-B kernel ledger proof) and no new
  resident kernel bytes; the firmware footprint is reported via crosscheck and
  `check-wpu-cross.sh` SRAM gates.
- **Route/trace:** a `WOZIX_OFFLOAD_TRACE=1`-style diagnostic reports the ABI
  major/minor, caps/limits read, command outcomes, fallback reason
  (`no-card`, `old-firmware`, `no-offload`, `contention`, `info-mismatch`,
  `timeout`, `verify-fail`, `fuel`, etc.), and route `slot1-rt-vm`, without
  changing normal output bytes.

### 3.9 First demonstration contract and 3-way benchmark matrix

**Workload:** dynamically loaded **literal substring-count** accelerator
(`gh#17` first demo, Owner 2026-12-26).

#### 3.9.1 Exact functional contract

- **Input:** a byte stream of arbitrary length `N >= 0`; all 256 byte values may
  appear. The stream is fed through the runtime ABI in fixed-size `EXEC_CHUNK`
  pieces; chunk boundaries are arbitrary and MUST NOT change the result.
- **Literal pattern:** a non-empty byte literal `P` of length `L` (`1..16`).
  The first demonstration module image encodes one literal `P` as constant data
  used by its bytecode (loading a different module image selects a different
  literal without reflashing). Primary fixture literal:
  `"WPU-RT1"` (7 bytes: `57 50 55 2D 52 54 31`). Edge patterns for matrix coverage: `00` (1 byte),
  `AA AA` (overlap), and a pattern absent from the input.
- **Count semantics:** number of **overlapping** occurrences of `P` in the
  byte stream, including occurrences straddling chunk boundaries. Example:
  `P = AA`, stream `AAA` → count 2. Empty pattern is invalid/not offered.
- **Module:** a `wpu_mod_v1` image, module id `0xA270` (new demo id, not
  0xA250–0xA262 workload ids), code ≤4096 B, `mem_ceiling` e.g. 8192 B
  (stream window `[0,4096)` input, persistent state at `[4096,8192)` for
  `count`, partial-match tail up to 16 B, tail length), `stack_ceiling` ≤256,
  `fuel_budget` sized so all matrix input sizes complete within
  `MAX_INSTRUCTION_BUDGET=1,000,000` (the fixture task MUST verify fuel usage;
  if 64 KiB cannot fit, report the exact fuel limit and use 4/16 KiB for the
  3-way table while recording the 64 KiB fallback honestly rather than raising
  the ABI cap silently).
- **Output:** compact 32-bit count always returned in `RESULT`. The module
  header **MUST clear `WPU_CAP_OUT_LEN` (bit6)**: with that bit clear §3.4.1/
  §3.4.2 use `actual = max_out_len`, so output length is controlled by the
  guest and is independent of the 32-bit count. The module writes the same
  count as 4-byte little-endian at arena offset 0. The frozen compact-output
  fixture uses `max_out_len=4`, so `EXEC_END` publishes `OUT_LEN=4` (the 4-byte
  LE count at arena `[0..3]`) while `RESULT` independently carries the full
  count (a count > 4 is valid and does not trigger `RT_ERR_OVERFLOW`). With
  `max_out_len=0` the same module is scalar-only: `OUT_LEN=0`, no FIFO drain,
  and the count remains in `RESULT`. The frozen fixture uses only
  `max_out_len ∈ {4, 0}`; guest validates that the count in `RESULT` and the
  4-byte output (when `OUT_LEN=4`) agree with the host oracle.
- **Oracle:** host C reference (and simple Python cross-check) computing
  overlapping count over the exact fixture bytes; must match byte-for-byte and
  count-for-count for every chunking, size, and tier. Include expected values
  in the fixture manifest; all-zero/random/incompressible, sparse, dense, and
  boundary-split vectors.
- **Matrix input sizes/chunks:** `N ∈ {0, 4096, 16384, 65536}` B; primary
  chunk size 512 B plus boundary cases 1 B (small vector), 7 B (pattern-1
  split), 4096 B (max); primary pattern `"WPU-RT1"` plus edge patterns. Each
  output must be chunk-size invariant.

#### 3.9.2 Three execution variants (same observable behavior)

1. **`native-65c02`** — stock Wozix native implementation of the same streaming
   overlapping substring-count over the same input/chunking, built with the
   pinned LLVM-MOS toolchain (no WPU/accelerator calls). Reports guest cycles
   and wall/user time per environment.
2. **`wpu-vm`** — the dynamically loaded `wpu_mod_v1` module image streamed
   through the runtime ABI (§3.4.2) and executed by the interpreted WPU VM
   (`wpu_vm` interpreter) on the RP2350/device model. Reports module load
   cost/chunks separately from stream execution, plus VM steps and fuel used.
3. **`native-rp2350`** — a **benchmark-only** compile-time firmware measurement
   variant (`WPU_RT_BENCH_NATIVE=1`, module id `0xA270`) that serves the same
   `EXEC_BEGIN/CHUNK/END` command lifecycle and same input/output contract with
   a native C/RP2350 implementation instead of bytecode interpretation. It is
   not a shipping ABI capability; its output and result must be bit-identical
   to `wpu-vm` and the oracle. It isolates VM interpreter overhead from native
   device arithmetic/data-movement cost.

All three variants use the **same guest-side streaming client shape, lease
acquisition, chunk sizes, and output validation**; only device-side compute and
loading differ. Module load time/chunks are reported separately and never hidden
inside exec time.

#### 3.9.3 Environment matrix

Every cell MUST record: exact base/head SHAs, hardware/firmware image SHA-256
(HOST model version / EMU build / HIL firmware artifact), ABI `INFO` readback
(signature, version, caps, limits), fixture hashes, tier, size, chunk size,
repeat count, all output counts/digests (must match oracle), guest cycles (or
unavailable marker), host wall ms, VM steps/fuel used, chunk count, route/fallback
status, and any setup/load cost separately. Reports list verbatim raw values
before derived ratios; no extrapolated numbers.

| Environment | Substrate (exact definition) | What is measured | Gates |
|---|---|---|---|
| **HOST** | Workstation deterministic harness (no MAME/device): host-built `wpu_vm` interpreter + native reference + guest register-model/protocol harness and cycle-accurate `a2emu65`/host model for the native 65C02 row; exercises every command/state/error/fallback path. | Exact output oracle, deterministic VM instructions/fuel/steps, protocol/staging byte counts, modeled guest cycles and host wall, load vs exec split. | All sizes/chunkings/patterns exact; 412f79da CAPS=0x1F model proves zero writes + SW; error/cancel/fuel/lease/crash tests pass. |
| **EMU** | Emulated Wozix guest on the lab's MAME/vrEmu6502 direct-workstation path with a Slot-1 fast-plane register model implementing this ABI (transport/tap named in the demo task; MAME boots are future-task only, not part of A2-3773). | Emulated 65C02 guest cycles (`totalcycles` or documented equivalent), guest wall/CPU time, exact outputs across guest file streaming; all 3 tiers (native-65c02 guest, wpu-vm modeled device, native-rp2350 modeled bench variant). | Same oracle; chunk invariance; guest cycles and timing reproducible across repeats; no host-only shortcuts. |
| **spare-Pico HIL** | Owner-authorized real spare RP2350/A2Pico2 target running the candidate runtime firmware image once separately approved/flashed (no flash/device action in this RFC; `REDACTED_DEVICE_ID` identity per pre-flash packet; the current bench card `412f79da` is immutable and must remain non-writing/fail-closed). Guest driver + HIL link as specified by the demo runbook; device firmware SHA-256 recorded. | Real guest cycles/timing over the HIL link, device firmware timing/cycle counters if exposed, exact outputs; native-65c02 (guest) vs wpu-vm (device) vs native-rp2350 (bench firmware) on the same fixture set. | Exact oracle across all matrix cells; `INFO` values match build; zero stale result after forced reset; older `412f79da` probe row shows read-only fail-closed; no kernel/toolchain drift. |

Minimum matrix: three environments × three tiers × primary pattern over `{0,
4096, 16384, 65536}` B at 512 B chunks, plus chunk-boundary sweep `{1, 7, 512,
4096}` on `{64, 4096}` B vectors; at least 5 runs per cell (report all raw runs,
min/median/max), with load cost and execution cost separated. The same table
must include a `wozix-no-offload` control row proving the native-65c02 results
and a `412f79da` / stock control proving fail-closed fallback.

**Optional future cap check:** all six ABI operations (LOAD/VERIFY/EXEC
one-shot/streaming/CANCEL/UNLOAD) and crash-recovery choreography must be
covered by HOST tests before any EMU/HIL demo; HIL is only accepted with exact
firmware image hash and owner authorization.

#### 3.9.4 HOST implementation and benchmark evidence (A2-3803)

- **Dynamic module builder:** `firmware/wpu-runtime/include/wpu_substr_mod.h`
  (`wpu_substr_build`) emits a fresh `wpu_mod_v1` image per literal
  (`L=1..16`, including embedded literal data) with module id `0xA270`,
  `mem_ceiling=8192`, `stack_ceiling=16`, `fuel_budget=1,000,000`, and caps
  `0x21` (`CRC32 | INPUT_LEN`; `OUT_LEN` bit6 clear). Primary `"WPU-RT1"`
  image: 1,386 B total / 1,322 B code, 2 imports (CRC32, INPUT_LEN), one load
  chunk, code CRC32 `0x95bb795c`. The bytecode keeps the persistent count,
  up-to-15-byte partial-match tail, and scan state above the 4096 B stream
  window at `[4096..8192)`, uses a CRC32 prefilter plus byte-exact comparisons
  (collision-proof), counts overlapping matches across arbitrary chunk
  boundaries, and writes the 32-bit LE count to arena `[0..3]`.
- **VM fuel extension:** `firmware/wpu-runtime/src/wpu_vm.c` adds
  `wpu_vm_exec_fuel()` (header `include/wpu_mod.h`) so the runtime host model
  can invoke the interpreter once per chunk while carrying total session fuel
  exactly as §3.4.2 requires; existing `wpu_vm_exec()`/`wpu_vm_run()`
  behavior and the frozen `wpu_mod_v1` format/limits are unchanged.
- **HOST runtime model:** `include/wpu_rt_host.h` + `src/wpu_rt_host.c`
  implement the ABI v1 register model (INFO selectors 0..13, fail-closed
  `CAPS=0x1F`/stock probe with zero writes/leases, LOAD/VERIFY, one-shot and
  streaming BEGIN/CHUNK/END, FIFO, CANCEL, UNLOAD, reset generation, fuel
  carry, input-window zeroing, and the fixed-output `OUT_LEN` rule).
- **HOST tests:** `test/test_wpu_substr.c` (Makefile `test` and `test-asan`,
  also run by `scripts/test-wpuctl-host.sh`) reports `checks=3631 failures=0`
  including 240 randomized differential cases and ASan/UBSan clean. It covers
  the builder/verifier, all matrix sizes/chunkings, boundary/edge patterns
  (`00` dense 64 KiB, `AA` 16 KiB complete + 64 KiB honest fuel failure,
  `ABAB` overlaps, absent pattern, 16-byte dense), state/error/cancel/FIFO
  rules, probe gates, INFO readback, one-shot vs stream parity, and
  bit-identical native-reference comparison.
- **3-way benchmark:** `test/bench_substr_host.c` + `test/substr_native65.c`
  (stock LLVM-MOS C, no WPU calls) + `test/bench_substr_3way.py` implement
  §3.9.2/§3.9.3 on HOST with native-65c02 guest cycles from `a2emu65`. Run:
  `python3 -I -B firmware/wpu-runtime/test/bench_substr_3way.py --reps 5`.
  The default matrix executes 16 cells × 3 variants × 5 reps = 240 runs
  (primary sizes 0/4096/16384/65536 at chunk 512; boundary vectors 64/4096 at
  chunks 1/7/512/4096; edge patterns at 4096/512), and validates every result
  and 4-byte output against the host oracle and bit-for-bit across variants.
  Module load cost (1 chunk, ~25–45 µs HOST) is recorded in `load_ns`
  separately from exec timing; VM `steps` and `fuel_used` are tracked per run.
- **Deterministic fuel/steps (all reps identical):** primary `"WPU-RT1"`:
  N=0 8/8; N=4096 45,336 fuel / 45,154 steps; N=16384 182,568 / 181,762;
  N=65536 731,496 / 728,194. Boundary N=4096: chunk 1 → 571,038 / 546,435;
  chunk 7 → 219,430 / 206,959; chunk 512 → 45,336 / 45,154; chunk 4096 →
  41,766 / 41,766. N=64 fuel at chunks 1/7/512/4096: 9,578 / 4,285 / 808 /
  808. Edge N=4096/512 fuel: `00` 34,104; `AA` dense 66,969; `ABAB` 42,390;
  absent `NOTHERE!` 43,332; 16-byte dense 52,208. Honest 64 KiB fuel limit:
  primary/zero1/absent/L16 complete (`731,496`/`545,544`/`696,372`/`843,008`
  fuel); dense `AA` exceeds the frozen 1,000,000 fuel cap at 64 KiB, completing
  prefixes through 61,059 B and returning `WPU_RT_ERR_FUEL (11)` on the next
  byte, while the 16 KiB dense `AA` case completes with 268,209 fuel / 268,147
  steps and result 16,383. No ABI cap was raised. (A2-3868 judge rework: the
  L=1 SWAR scanner `sb_emit_l1` now uses a borrow-free zero-byte detector
  (`~(((x&0x7f7f7f7f)+0x7f7f7f7f)|x|0x7f7f7f7f)`); Mycroft's borrow-propagating
  test false-positived on a `(p0^1)` byte after a match. Regression cases
  (`'0'` in `"0123"`, `'B'` in `"BCCC"`, `0x00` in `[00 01 01 01]`) cover this;
  the +2-instruction-per-word cost moves zero1 64 KiB fuel from `512,776` to
  `545,544`. Bench helper now rejects `max_out>4` and derives `base_sha` via
  `git merge-base` instead of a stale constant.)
- **Cross-build and controls:** `src/wpu_substr_native.c` compiles for
  Cortex-M33 with `arm-none-eabi-gcc 14.2.1 -mcpu=cortex-m33 -mthumb -Os
  -DWPU_RT_BENCH_NATIVE=1` to 296 B text / 0 B data / 0 B bss. Controls verify
  stock and legacy `412f79da` (`CAPS=0x1F`) routes return `SW` with zero register
  writes/leases; the `wozix-no-offload` row reuses the exact native-65c02
  output/cycles (`result=63`, `out=3f000000`, cycles `546,245` at N=4096/512)
  matching the oracle.
- **Scope:** HOST model + `a2emu65` guest row only; no physical card flash,
  no `/dev/ttyUSB0`, no device firmware change, and no change to the frozen
  `wpu_mod_v1` format or ABI limits. Remaining device EMU/HIL matrix rows are
  follow-up as listed in §5.

---

## 4. Rejected design options and trade-offs

| Rejected option | Why rejected | Chosen trade-off |
|---|---|---|
| Reuse framed `wpu_proto` opcodes `0x20..0x2A` verbatim on the Slot-1 fast plane | The fast plane is a 16-byte register window with no frame parser/IRQ/DMA ring; inserting a wire-frame layer would add latency, state, and code to Core 1. | Keep the proven register mailbox; map runtime commands into the existing FIFO/IN_LEN/OP/CTRL/RESULT/OUT_LEN lanes with new opcodes `0x10..0x1A`, reusing bridge state-machine semantics. Framed bridge remains separate and unchanged. |
| Introspect `WPU_ABI_VERSION` / CAPS record in flash as discovery | Flash is immutable until owner-approved reflash; dynamic runtime must work without reflashing; older `412f79da` lacks the record. | Put `CAPS` bit5 + `INFO` field table in live fast-plane registers; fail closed on old firmware/stock. |
| Fresh ID bytes (`ID1='R'`) or new slot window / IOSEL page | Breaks legacy probes and Slot-1 non-booting/non-IOSEL constraint; would require bus decoder changes and risk legacy 412f79da compatibility. | Preserve ID0/ID1/SLOT and legacy CAPS bits; add bit5 only. |
| Disable legacy ops when runtime is present, or use separate lease | Legacy CRC/SHA streaming and runtime share the same FIFO/OP/IN_LEN state; separate leases would race. Disabling legacy breaks existing users. | One whole-plane lease + in-process gate for both; legacy ops unchanged; contention falls back to SW. |
| Store modules in flash/EEPROM or persistent SRAM across reset | Requires flashing (owner-gated) and leaks executable images across owners/crashes; contradicts no-reflash and "no leaked module". | RAM-only 3-slot module store, generation-tagged; logical invalidation on every reset/lease epoch; reload required. |
| Clear/zero all module slots and arena inside `CTRL.RESET`/ISR | Would violate Core-1 O(1) bus/ISR and add multi-KiB memory work while the 65C02 polls; also stacks with verifier static scratch. | Bump `reset_gen` + invalidate tags; lazy zero on next exec/load; stale slots are unreachable (`NO_MODULE`). |
| Stage whole 64 KiB stream in the arena for one VM run | Exceeds 4096 B staged input bank; requires 64 KiB staging buffering and one long execution; violates bounded per-command latency/timeout and prevents streaming files. | Streaming session with 4096 B input window + persistent state above window, per-chunk VM invocation, total fuel carried across chunks. |
| One-shot only, or one-shot 4096 B input | Cannot demonstrate streaming input or arbitrary file lengths; bridge scaffold already flags 4096 input ceiling. | Freeze both: one-shot ≤4088 B for small work; streaming as normative for large/demo workloads. |
| Reset VM state and fuel per chunk (stateless chunk calls) | Changes total work/budget semantics, prevents cross-chunk partial-match state unless hidden elsewhere, and makes fuel bound chunk-count-dependent. | Preserve arena state above window and carry remaining fuel across the session; fresh operand stack per chunk invocation is explicit and verified. |
| Let module read raw pointers/guest addresses or DMA | Violates memory isolation and portability; guest addresses aren't meaningful to RP2350 and could escape arena. | Existing offset-only host calls and operand model; firmware copies input/output prefixes; bounds-check against `mem_ceiling`/arena. |
| Put VM/cancel/verify cancellation in a hardware timer ISR or run VM on Core 1 | Core 1 must remain O(1) for bus access; VM/verify are long-running; existing `wpu_verify` has 36 KiB non-reentrant static scratch and 4 KiB stack. | Serialize verify/VM on Core-0 worker under one in-flight load/session; cooperative 64-instruction quantum checks abort/gen; ISR only sets abort/generation flag. |
| Expose raw native ARM modules/signed ELF modules | Needs relocations, executable-memory isolation, ABI/signing, and much larger verifier; out of scope for v1 bytecode VM. | Keep `wpu_mod_v1` sandboxed bytecode; native-RP2350 variant is a benchmark-only compile-time reference, not a module format. |
| Module signing/authentication in v1 | Adds key management/provenance not requested for the first demo; current threat model is capability/bounds containment, not untrusted-image authenticity. | Load-time structural verifier + caps + resource bounds; signing/authenticated load remains future work. |
| Repurpose existing `$C095 CTRL` or read `OUT_LEN` for version/limits | Would collide with legacy `last_ctrl` semantics, stream staging, and BUSY read rules; no room for 14 fields. | Keep CTRL bits 0,1,7 and add only bit2 CANCEL; add `INFO` selector opcode using existing `OP`/`IN_LEN`/`RESULT` lanes under the lease. |
| Use `CTRL.RESET` as cancel | Reset invalidates modules and resets generation; cancellation should preserve loaded modules so a caller can retry chunks/timeout without reloading. | Separate `CTRL.CANCEL`/`RT_CANCEL` (module-preserving, terminal ERR CANCELLED) from RESET (destructive, invalidates modules). |
| Silently extend `INFO` limits in place or renumber legacy error/OP codes | Breaks frozen ABI/clients and fail-closed validation; major/minor rules exist precisely to avoid silent drift. | Append-only INFO selectors ≥14 and runtime error codes ≥18 for minor versions; legacy values frozen; major bump for incompatible changes. |
| Idle lease expiry / steal after a timeout | Would allow two owners to touch the window if a slow but live worker is still draining; corruption risk. | Never steal from live PIDs; guest timeout does `CTRL.RESET` and releases own lease; stale dead-PID reclaim only under `.rlk`. |
| Kernel lease/syscall or kernel-side module cache | Violates zero resident kernel-byte growth; kernel does not need to understand modules. | Userland SDK lease using existing files/PIDs/syscalls; kernel unchanged. |
| Separate DMA/block path for module load | Unneeded for ≤4208 B images; adds second data path and ownership/arbitration complexity. | Chunked FIFO staging (2 chunks at max 4096) under the same lease/state machine. |
| Make `WPU_PICO_SKIP` or missing SDK a silent success | Existing host CI must stay honest: `pico-check` fails loudly; `make pico` skip is explicit only when SDK absent. | Keep `make pico` skip rc=0 / `pico-check` non-zero behavior; report full UF2 qualification separately when pinned SDK is present. |
| Bump `wpu_mod_v1` `WPU_FUEL_MAX` or `WPU_MEM_MAX` to fit demo | Would change the existing verified module format and bridge caps without a migration path; masks fuel issues. | Freeze `WPU_FUEL_MAX=1,000,000` and `WPU_MEM_MAX=65536`; size demo module within limits or document honestly; future major change only via owner-approved revision. |

---

## 5. Follow-up handoff (next task, not A2-3773)

A2-3773 changes **documentation only**. The implementation task that consumes
this frozen ABI must include, at minimum:

1. Firmware: add `WPU_S1F_CAP_RUNTIME`, `INFO` descriptor, runtime opcodes
   `0x10..0x1A`, staged load/verify/publish, 3 generation-tagged module slots,
   streaming session + 4096 B output serving, `CTRL.CANCEL`, cooperative
   Core-0 quanta, reset-generation module invalidation; preserve all legacy ops
   1..8 and `412f79da`-equivalent fields unchanged. Update crosscheck/SRAM gates.
2. SDK userland: `wpu_rt.h/.c` client with lease/fork/crash logic, discovery,
   bounded polling, fail-closed SW wrapper; no kernel changes; route/status trace.
3. Tests: HOST register-model tests for every command/state/error/fallback,
   zero writes on `CAPS=0x1F`/stock, chunk-boundary invariance, fuel/cancel/
   timeout, SIGKILL mid-load/mid-stream/reclaim, fork guard; then EMU and
   owner-authorized spare-Pico HIL matrix per §3.9.
4. Evidence: exact-log captures, `check-wpu-cross.sh` PASS count and SRAM
   footprint, 0-kernel-byte diff proof, and the 3-way benchmark reports with raw
   values.

No implementation gate is claimed by this RFC beyond the measured audit evidence
in §1.

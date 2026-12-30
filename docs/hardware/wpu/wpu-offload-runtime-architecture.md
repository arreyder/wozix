# WPU P1 — Bounded Dynamically Loadable Offload Runtime (GitHub #17)

Status: v1 foundation, HOST-only. Portable C11 loader, verifier, and
interpreter in `firmware/wpu-runtime/`; 0 MAME boots, 0 production
guest/kernel bytes. This document is the normative `wpu_mod_v1`
specification that the host implementation follows, written so the
same module images can later run unchanged on RP2350/WPU firmware.

## Goals and non-goals

Goals: dynamically loadable offload modules for RP2350/WPU
coprocessors; deterministic termination; bounded memory, stack, and
fuel; no raw host pointers; zero dynamic allocation in the loader,
verifier, and VM execution path; clean, stable error codes.

Non-goals for P1: native RP2350 binary compilation, a 65C02 guest
loader/carrier protocol, pricing or scheduling of offload requests,
and any change to `os/` or `apps/`. Untrusted-module signing is out
of scope: the v1 trust boundary is load-time verification plus
capability gating, not provenance.

## Module format `wpu_mod_v1`

All multi-byte fields are little-endian and encoded explicitly; no
struct is cast onto the image. Total image length must be exactly
`48 + 8*import_count + code_len` (truncation or trailing bytes are
`ERR_FORMAT`).

Header (48 bytes):

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | magic `WPU1` (`0x31555057`) |
| 4 | 2 | version (`1`) |
| 6 | 2 | header length (`48`) |
| 8 | 4 | module ID (informational) |
| 12 | 4 | code length in bytes (1..4096) |
| 16 | 4 | linear-memory ceiling (1..65536) |
| 20 | 4 | operand-stack ceiling in entries (1..256) |
| 24 | 4 | instruction fuel budget (1..1000000) |
| 28 | 4 | capability bitmask (only known bits set) |
| 32 | 4 | entrypoint (code offset of an instruction boundary) |
| 36 | 4 | CRC-32 (IEEE) of the code bytes only |
| 40 | 4 | import count (0..8) |
| 44 | 4 | reserved (must be 0 in v1) |

Import table: `import_count` entries of 8 bytes each, immediately
after the header: `{host_id u32, required_cap u32}`. Each `host_id`
must be a known host call, each `required_cap` must be exactly that
call's capability bit, duplicate imports are rejected, and every
imported cap must be granted in the header bitmask (`ERR_CAP`
otherwise).

Code: `code_len` bytes of bytecode (below), immediately after the
import table. The CRC covers only these bytes, so header tampering
is caught by the field checks and code tampering by the CRC.

## Capability bits and host calls

| Bit | Cap | Host id | Signature (stack) |
|---|---|---|---|
| 1<<0 | `CAP_CRC32` | 1 | `(addr,len) -> crc32` |
| 1<<1 | `CAP_XOR_FOLD` | 2 | `(addr,len) -> xor-fold` |
| 1<<2 | `CAP_MEM_READ` | 3 | `(addr) -> mem8[addr]` |
| 1<<3 | `CAP_MEM_WRITE` | 4 | `(addr,val) -> ()` |
| 1<<4 | `CAP_REDUCE` | 5 | `(addr,len) -> byte sum` |

Host calls receive offsets into the caller's bounded linear memory,
never host pointers. `(addr,len)` ranges are bounds-checked against
the module ceiling before any byte is read, and the scan charges
`len` fuel in addition to the call instruction itself.

## Bytecode

Operand stack of u32 values. Binary ops pop rhs, then lhs, and push
one result. Stores pop addr, then val. Instructions carrying an imm32
operand are 5 bytes; all others are 1 byte.

| Op | Name | Semantics |
|---|---|---|
| 0x00 | NOP | nothing |
| 0x01 | PUSH imm32 | push immediate |
| 0x02 | DROP | discard top |
| 0x03 | DUP | duplicate top |
| 0x04 | SWAP | swap top two |
| 0x05-0x0C | ADD SUB MUL XOR AND OR SHL SHR | shifts mask count to 5 bits; SHR logical |
| 0x0D | LOAD8 | `(addr) -> mem8[addr]` |
| 0x0E | STORE8 | `(val,addr) -> ()` |
| 0x0F | LOAD32 | `(addr) -> le32 at addr` |
| 0x10 | STORE32 | `(val,addr) -> ()` |
| 0x11 | JMP imm32 | absolute code offset |
| 0x12 | JZ imm32 | pop; jump if zero |
| 0x13 | JNZ imm32 | pop; jump if nonzero |
| 0x14 | CALL_HOST imm32 | sandboxed host call (above) |
| 0x15 | RET | return top of stack, or 0 if empty |
| 0x16-0x18 | EQ LT GT | unsigned comparisons push 1/0 |
| 0x19 | DIV | unsigned; divisor 0 traps |
| 0x1A | MOD | unsigned; divisor 0 traps |
| 0x1B | ROT | `(a,b,c) -> (b,c,a)` |

## Safety invariants (load-time verification)

`wpu_verify()` rejects a module unless all of the following hold.
There is no dynamic allocation: work buffers are fixed-size arrays
bounded by `WPU_CODE_MAX` (4096).

1. Format: magic, version, header length, reserved word, exact total
   length, ceiling/fuel ranges, known-capability bits only, and the
   code CRC-32 (`ERR_FORMAT`).
2. Imports: known host ids, exact required caps, no duplicates, all
   granted (`ERR_CAP` for an ungranted cap, `ERR_VERIFY` otherwise).
3. Locking decode: the whole code region tiles exactly into valid
   instructions starting at offset 0; truncated operands and unknown
   opcodes are rejected (`ERR_VERIFY`).
4. Jumps: every JMP/JZ/JNZ target is in bounds and lands on an
   instruction boundary; the entrypoint is a boundary.
5. Host calls: every CALL_HOST names a known, imported, granted host
   call (`ERR_CAP` when the cap bit is missing).
6. Stack depth: a dataflow pass from the entrypoint assigns one
   consistent depth to every reachable instruction and proves no
   reachable underflow, no depth above the stack ceiling, no
   inconsistent depth at a join, and no fall-through off the end of
   the code. Unreachable instructions are still decode-, jump-, and
   host-call-validated by pass 1, but carry no depth obligation.

## Runtime invariants

`wpu_vm_run()` verifies, then executes with `wpu_vm_exec()`. The
interpreter re-enforces every invariant at runtime as defence in
depth (so `wpu_vm_exec()` on an unverified image still traps safely):

- Fuel: 1 per instruction plus `len` per scanning host call; a zero
  balance is `ERR_FUEL`. Termination is therefore guaranteed.
- Memory: every LOAD/STORE and host-call range is checked against
  both the module ceiling and the caller's buffer capacity
  (`ERR_BOUNDS`). No dynamic allocation occurs at runtime.
- Stack: pushes past the ceiling and pops from an empty/short stack
  are `ERR_TRAP`.
- Traps: divide/modulo by zero, unknown opcode, truncated operand,
  and a pc outside the code are `ERR_TRAP`; a host call without its
  cap or import is `ERR_CAP` even on the unverified path.
- RET returns the top of stack, or 0 on an empty stack.

## Error codes

| Code | Name | Meaning |
|---|---|---|
| 0 | `OK` | success |
| 1 | `ERR_FORMAT` | malformed header/length/CRC/ceilings |
| 2 | `ERR_VERIFY` | unsafe code: opcode, jump, stack depth, imports |
| 3 | `ERR_FUEL` | fuel budget exhausted |
| 4 | `ERR_BOUNDS` | linear-memory access out of bounds |
| 5 | `ERR_TRAP` | stack, divide-by-zero, or pc trap |
| 6 | `ERR_CAP` | capability not granted for a host call |

## $C0nX slot-window profiles and discovery (A2-1824, GH16)

The fast-MMIO path and the framed wire protocol share one 16-byte window
per slot (`$C080 + (slot << 4)` .. +15) but are **different register
maps**, mutually exclusive per flashed firmware image:

| offset | framed v1 (`wpu_abi.h`) | fast MMIO v1 (`wpu_mmio.h`) |
|---|---|---|
| `$0` | ID0 `'W'` (0x57) | ID (0x57) |
| `$1` | ID1 `'P'` (0x50) | STATUS (bit7 READY, bit0 ERR) |
| `$2` | ABI u16 (0x0001) | CTRL (START bit7 \| OP bits2..0) |
| `$3` | (ABI high byte) | FEED |
| `$4..$7` | STATUS, CTRL(w), TX(w), RX(r) | A0..A3 |
| `$8..$B` | RXCNT, TXFREE, IRQ, (pad) | B0..B3 |
| `$C..$F` | (pad), (pad), (pad), SCRATCH | R0..R3 |

Because byte 0 is `'W'` in both maps, an ID read alone does not identify a
card, and an MMIO transaction written to a framed card would land on
ABI/STATUS/TX (for example MMIO CTRL `$2` -> framed ABI, MMIO A2 `$6` ->
framed TX) and corrupt the frame stream. The SDK therefore identifies the
profile with the read-only probe in `sdk/maux/include/wpu_profile.h` and
binds a decoder that gates every write:

- probe (no writes): byte 0 must be 0x57; byte 1 `'P'` plus ABI 0x0001 is
  framed; byte 1 0x80/0x81 (READY, only ERR in the low bits) is MMIO;
  anything else is NONE.
- decode: `wpu_profile_framed_read/write` and
  `wpu_profile_mmio_read/write` refuse a device bound to the other
  profile, and NONE refuses everything. The SDK's `wpu_mul32_st` /
  `wpu_udivmod32_st` / `wpu_crc*_update_st` return
  `WPU_OFFLOAD_NOT_MMIO` (with the software result) instead of writing a
  framed card; `wpu_svc.c`'s POSIX cksum path probes the same way.

MMIO transactions also carry an explicit status: `WPU_OFFLOAD_OK`,
`WPU_OFFLOAD_SW` (no cap / small op / short buffer), `TIMEOUT` (READY
never asserted), `STALE` (CTRL readback mismatch), `CONTENTION` (the
`wpu_offload_txn_begin/end` gate is held), `NOT_MMIO`. On any failure the
result falls back to the 65C02 software path and partial hardware CRC
state is discarded (the software recompute uses the caller's crc), so a
failed transaction can never leak into the next call.

## Host implementation and tests

`firmware/wpu-runtime/` builds with `-std=c11 -Wall -Wextra -Werror`:

- `make -C firmware/wpu-runtime test` — plain build tests.
- `make -C firmware/wpu-runtime test-asan` — ASan/UBSan build
  (`ASAN_OPTIONS=detect_leaks=0`, matching sibling firmware cores
  under sandbox ptrace; the runtime allocates nothing to leak).
- `scripts/test-wpu-host.sh` — SDK `wpu_offload` dispatch plus the
  profile/SKIP contracts: 35 checks covering wide/small math, fresh and
  chunked CRC streams, explicit OK/SW/TIMEOUT/STALE/CONTENTION/NOT_MMIO
  status, framed-card write refusal, and the `WPU-PICO-SKIP` verdict.
- `firmware/wpu-rp2350/test/test_wpu_profile.c` — 176 checks including
  both firmware maps at once, pinned constants, read-only discovery,
  map-declared write gating, and a real MUL through the decoder.
- `apps/maux/wpuctl_slot_host_test.c` — 591 checks: 7x16 slot address
  table, invalid slot/reg rejection, and a mapped `$C000-$C0FF` fake that
  traps every `$C000-$C08F` motherboard access while the real guest
  transport talks to a framed stub at `$C0D0`.

The deterministic suite (57 checks) covers: CRC-32 known vector;
host CRC/XOR-fold/reduce-sum and MEM_WRITE/MEM_READ workloads; a
pure-bytecode sum loop and an in-place descending delta transform;
fuel exhaustion (loop and host-scan charging); out-of-bounds LOAD8
and straddling LOAD32; stack overflow/underflow at load time and as
runtime traps; inconsistent depth at a join; bad magic, version,
CRC, truncation, and trailing bytes; ceiling/fuel header bounds;
invalid opcode; out-of-bounds and mid-instruction jump targets;
fall-off-end; a mid-instruction entrypoint; missing-cap (`ERR_CAP`,
load and runtime), unimported host call, and wrong import cap;
divide-by-zero; every code-byte flip failing the CRC; and a
500-case deterministic mutation sweep asserting only known error
codes (no crash) under both plain and ASan/UBSan builds.

## RP2350 wire bridge (A2-1564)

`firmware/wpu-runtime/src/wpu_rp2350_bridge.c` connects the runtime to
the RP2350 BSP wire/register ABI (`firmware/wpu-rp2350/`, ABI v0.1):
CRC-16/CCITT-FALSE frames over bounded SPSC rings. The bridge attaches
to a `wpu_proto_t` through the proto command hook (`hook`/`hook_mask`
in `wpu_bsp.h`); legacy PING/CAPS/ECHO/RESET dispatch is unchanged and
keeps working on the same rings. The bridge is zero-allocation: three
slot module buffers plus one in-flight staging image (4 x 4208 bytes,
A2-1823), the VM, and all framing state live in the caller-owned
`wpu_bridge_t`, and the linear-memory arena is caller-supplied at
`wpu_bridge_init()`.

A wire frame carries at most 256 payload bytes while a `wpu_mod_v1`
image can be 4208 bytes, so loads are chunked. All multi-byte fields
are little-endian. Responses set the `0x80` bit on the request type
and echo the request sequence.

### Wire opcodes (requests; append-only in the free 0x20 range)

| Type | Name | Request payload | Success response |
|---|---|---|---|
| 0x20 | `LOAD_BEGIN` | `module_id u32, total_len u16` | empty, `OK` |
| 0x21 | `LOAD_CHUNK` | `offset u16, data[0..250]` | empty, `OK` |
| 0x22 | `LOAD_END` | empty | empty, `OK` (image verified) |
| 0x23 | `EXEC` | `module_id u32, in_len u16, out_len u16, input[in_len]` | `result u32` + `out_len` bytes from linear memory offset 0 |
| 0x24 | `UNLOAD` | `module_id u32` | empty, `OK` |
| 0x25 | `RESET_ALL` | empty | empty, `OK` (all slots unloaded, arena zeroed, load aborted) |

### Bridge status codes (frame status byte)

`OK=0x00` (same value as `WPU_ST_OK`), then an append-only block:
`NO_MODULE=0x20`, `BAD_STATE=0x21`, `BAD_OFFSET=0x22`,
`TRUNCATED=0x23`, `VERIFY=0x24`, `OVERFLOW=0x25`, `FUEL=0x26`,
`VM_FAULT=0x27`, `BAD_PAYLOAD=0x28`. Error responses carry a 1-byte
payload with the `wpu_mod.h` `WPU_ERR_*` subcode (`OK` when not
applicable). Frame-level corruption (bad CRC, version, type, or
length) never reaches the bridge: the proto layer answers
`WPU_T_FAULT` with the `WPU_ST_*` status and resynchronizes, exactly
as for legacy commands. An unknown opcode is a proto `BAD_TYPE` fault.

### Load/execute state machine and error propagation

Idle --LOAD_BEGIN--> Loading (target slot reserved: a published copy of
the id, else first empty slot, else deterministic round-robin eviction)
--LOAD_CHUNK (offset must equal bytes received)--> Loading --LOAD_END
with all bytes received and `wpu_verify()` passing--> **atomic publish**
into the reserved slot --> Loaded.

- **Atomic stage/verify/publish (A2-1823, GitHub #17):** chunks
  assemble into a dedicated staging image inside `wpu_bridge_t`; the
  reserved slot is untouched until `LOAD_END` both has all bytes and
  passes `wpu_verify()`, and only then is it cleared, filled, and made
  executable (exec counter reset, eviction cursor advanced). A
  malformed or aborted upload of a *replacement* therefore leaves the
  published module loaded and runnable, and a failed upload that would
  have *evicted* a module never evicts it -- nor does it advance the
  cursor, so the next successful load replaces the same slot. The
  stage buffer costs one extra `WPU_BRIDGE_MOD_MAX` (4,208 B) image in
  the caller-owned struct.
- `BAD_OFFSET` chunks are rejected and the in-flight load is kept;
  the correct chunk can follow. A chunk overrunning `total_len`,
  or `LOAD_END` before `total_len` bytes (`TRUNCATED`), aborts the
  load and discards only the staged image. Verifier rejection
  (`VERIFY` + subcode) likewise discards only the staged image; no
  unverified image is ever executable and the published set is
  unchanged.
- `LOAD_BEGIN` while a load is in flight is `BAD_STATE` (the rejected
  request does not disturb the staging). `UNLOAD` of the in-flight
  `module_id` cancels that load and also clears a published copy of
  the id, so after `UNLOAD(id)` the id is not executable.
- `EXEC` requires a loaded module (`NO_MODULE` otherwise; an evicted
  or replaced-away id is stale by construction). The header fuel
  budget must fit the bridge cap from `wpu_bridge_init()` (`FUEL`
  before anything runs); `in_len` **and** `out_len` must fit the
  module's `mem_ceiling`, the arena, and one response frame
  (`OVERFLOW`, max output 252 bytes); the input is copied to arena
  offset 0 over a zeroed ceiling. `out_len > mem_ceiling` is rejected
  before the VM runs, so a response can never read arena bytes a
  previous job left above this module's ceiling. VM failure reports
  `VM_FAULT` (or `FUEL` when the subcode is `ERR_FUEL`) with the
  `WPU_ERR_*` subcode. A failed `EXEC` never unloads the module.
- A rejected command changes neither the published set nor the
  reserved target, emits at most one whole frame (an over-full TX ring
  drops it whole and counts `tx_dropped`, never splits), and leaves
  every loaded module executable by the next valid request.

### Host verification

`make -C firmware/wpu-runtime test` and `test-asan` now also build
`test/test_wpu_bridge.c`: multi-module load/exec/unload interleaving
over the shared rings, corrupted-chunk `BAD_CRC` recovery mid-load,
truncated and overrunning loads, bad-offset rejection, verifier
rejection with subcode, fuel exhaustion and the bridge fuel cap,
A2-1823 ceiling isolation (a 64 B-ceiling module refused 65 output
bytes while a prior job's marker byte stays outside the response) and
atomic lifecycle (rejected/truncated/overrunning replacements and
would-be evictions keep every published module, the victim stays
executable while a replacement is staged, the eviction cursor advances
only on publish, duplicate ids stay single, `RESET_ALL`/`UNLOAD`
mid-load publish nothing, and every rejection echoes the request type
and sequence),
input/output overflow, unknown-opcode fault, `RESET_ALL`, and a
deterministic seeded fuzz loop (2000 iterations of garbage bytes,
random-type and random-payload frames, post-CRC mutations, and
truncated frames) asserting a PING/PONG recovery after every
iteration and a clean valid load+exec at the end.

## Multi-frame `EXEC` staging (A2-1598/1602/1607)

A single WSP frame carries at most 256 payload bytes, so the legacy
`EXEC` (0x23) input stays capped at 248 B. Full disk blocks and 4 KiB
buffers use the staged form, which keeps the single-frame command 100%
backward compatible:

| request | response | payload |
|---|---|---|
| `EXEC_BEGIN` `0x27` | `0xA7` | `module_id u32`, `in_len u16` (1..4096), `max_out_len u16` (0..4096) |
| `EXEC_CHUNK` `0x28` | `0xA8` | `offset u16`, `data[1..250]` |
| `EXEC_END` `0x29` | `0xA9` | empty; `max_out_len <= 252`: `result u32` + `actual_out_len` bytes; larger: `result u32` + `actual_out_len u16` (output staged) |
| `EXEC_READ` `0x2A` | `0xAA` | `offset u16`, `req_len u16` (1..248) -> `offset u16` echo + data |

Rules: `EXEC_BEGIN` requires no load or other exec staging in flight,
requires the module to be loaded, `in_len <= 4096`, `max_out_len <= 4096`,
and both `<= the module's mem_ceiling`; it zeroes the arena window and
starts staging (nothing executes). Chunks must arrive in strictly
increasing offset order (`offset == bytes staged so far`) and may not run
past `in_len`. `EXEC_END` requires exactly `in_len` bytes staged, then
runs `wpu_vm_run()` over the full staged length. Any error clears the
staging state immediately (`bad-state` for orphan chunk/end or
interleaving with `LOAD_*`/`UNLOAD`, `bad-offset` for an out-of-order
chunk, `overflow` for an oversize declaration/chunk, `truncated` for an
early end, `no-module` for an unknown id, `vm-fault`/`fuel` with the
runtime subcode); a fresh `EXEC_BEGIN` always recovers, and `RESET_ALL`
aborts staging.

Output staging (A2-1602) is symmetric: when `max_out_len > 252` the
`EXEC_END` response carries `result u32` + the produced length and the
arena window stays readable through `EXEC_READ`, which must be drained in
strictly increasing offset order (`offset == bytes read so far`) with
`1 <= req_len <= 248`; the response echoes the offset so the caller can
detect drift, and the read that reaches the produced length clears the
exec state.
A rejected read (`bad-offset` for a wrong offset or an offset at/past
`out_len`, `bad-payload` for `req_len` 0 or >248) leaves the staged
output intact so the caller can retry. Pending output is invalidated by a
new `EXEC_BEGIN` (which re-zeroes the arena), a single-frame `EXEC`, any
`UNLOAD`, and `RESET_ALL`; `EXEC_READ` with nothing staged answers
`bad-state`. `out_len <= 252` keeps the legacy inline response
byte-for-byte, and the single-frame `EXEC 0x23` path is unchanged.
`LOAD_BEGIN`/`LOAD_END` do not disturb pending output.

Variable-length output (A2-1607): a module that advertises
`WPU_CAP_OUT_LEN` (header cap bit 6) returns its **actual produced
length** as the `EXEC_END` result, which may be smaller than the declared
`max_out_len` (it is rejected with `overflow` when larger).  The response
shape still follows the declared max — `max_out_len <= 252` gives the
inline `result` + actual bytes, `> 252` gives the staged `result` +
`actual_out_len u16` — so the wire stays byte-for-byte compatible with
A2-1602 and the single-frame `EXEC 0x23` path.  Fixed-length modules
(no cap) keep returning exactly `max_out_len` bytes.  The RLE workloads
advertise the cap: `rle_compress` (1008 B raw -> 126 B) and
`rle_decompress` (host-compressed 3072 B -> 3072 B) round-trip unpadded,
with `actual_out_len != in_len` in both directions.

The bridge opcode mask is now a single shared macro
(`WPU_BR_HOOK_MASK` in `wpu_rp2350_bridge.h`), and the trace service
exports `WPU_TRACE_HOOK_MASK` (`wpu_trace_svc.h`); composite hooks OR the
two instead of copying the lists, so new opcodes cannot drift out of the
proto header gate (the A2-1598 harness had a stale local copy).

Length awareness: the new host call `WPU_HOST_INPUT_LEN` (6, capability
`WPU_CAP_INPUT_LEN` bit 5) returns the staged input length, so a module
can reduce/checksum exactly the payload it was given instead of a fixed
window. The `sum`/`xor`/`crc32` reference images now read it
(`PUSH 0; CALL_HOST INPUT_LEN; CALL_HOST <reduce>; RET`, mem_ceiling
4096); older length-prefixed modules are unaffected.

Guest side: `wpuctl exec --file <path>` streams 249..4096 B through the
staging commands (<=248 B still uses one `EXEC` frame), rejects larger
files with `(too large)` before any frame, and reads the file in bounded
250-byte chunks. `wpuctl exec <id> --out <path> [--out-len N] --file
<path>` (the `--out`/`--out-len` options precede the input source)
writes the actual produced output to a file: `--out-len` declares
`max_out_len` (default `in_len`, capped at 4096) and the CLI writes
exactly the length the module reports — `max_out_len <= 252` comes
straight from the inline `EXEC_END` response, larger outputs are drained
with `EXEC_READ` (<=248 B per frame) and written as they arrive, so the
guest holds no output buffer. Oversized `wpuctl load` files again report
`(too large)` before any wire traffic. Module files and exec inputs are
streamed the same way: `wpuctl` no longer holds a 4 KiB image buffer.
The per-command payload buffers share one 252-byte BSS buffer (A2-1607),
which reclaimed 1,280 B of `$BF00 - __heap_start`; the final image is
43,386 B, `$BE00` margin 3,206 B, and `check-tool-stack.py` reports
1,052 B of spare above the frame + 256 B headroom.

## Wire/gas budget (`wpu-bench`, A2-1597/1598/1607)

`firmware/wpu-runtime/build/wpu-bench` (built by `make test`; `--smoke`
runs the 64/256 sizes and is part of `make test`/`test-asan`) verifies and
executes the `sum`/`xor`/`crc32` reference `.wmod` images across payload
sizes 64/256/512/1024/4096 and accounts the real `WSP_SVC_MOD` wire cost:
single-frame `EXEC` (8-byte header + input) for <=248 B, and the
`EXEC_BEGIN` (8 B) + `EXEC_CHUNK` (2+<=250 B) + `EXEC_END` (0) staging for
everything larger, plus a 4-byte-result response frame, each frame +10 B
header/CRC overhead. The modules are **length-aware** (`WPU_HOST_INPUT_LEN`
returns the staged length; the reduction runs over `mem[0..in_len)`), so
one image covers every size. Payload pattern `mem[i]=i*7+1`; every row is
checked against an independent reference and repeats across runs. Measured
(deterministic; image 80 B = 3 load frames / 116 B, response 14 B,
`steps=4` for every row):

| size | `exec_fits` | `exec_frames` | `exec_bytes` | `wire_bytes` | `fuel_used` |
|---|---|---|---|---|---|
| 64 | 1 | 1 | 82 | 212 | 68 |
| 256 | 0 | 2 | 294 | 424 | 260 |
| 512 | 0 | 3 | 560 | 690 | 516 |
| 1024 | 0 | 5 | 1092 | 1222 | 1028 |
| 4096 | 0 | 17 | 4284 | 4414 | 4100 |

Results: `sum` `0x00001c60/0x00007f80/0x0000ff00/0x0001fe00/0x0007f800`,
`xor` `0x80` then `0` for every larger size, `crc32`
`0x7806812c/0xd48ddfe9/0x5faf1107/0x0e00d889/0x8d1fe65a` (64/256/512/1024/
4096 respectively). `--json` emits one deterministic JSON object per row.

A2-1607 adds a staged-transform section (`--smoke` runs the 252/1024
rows; the full run adds 4096 and, when a workloads directory is passed,
the unpadded RLE round-trip).  Each row reports the input staging
frames, the `EXEC_READ` frames, the total wire bytes, the transport
overhead (`wire_bytes - in_len`), VM steps and fuel:

| module | in_len | max_out | actual | exec_frames | read_frames | wire_bytes | overhead | steps | fuel |
|---|---|---|---|---|---|---|---|---|---|
| sum/xor/crc32 | 252 | 252 | 252 | 2 | 2 | 704 | 452 | 4 | 256 |
| sum/xor/crc32 | 1024 | 1024 | 1024 | 5 | 5 | 2308 | 1284 | 4 | 1028 |
| sum/xor/crc32 | 4096 | 4096 | 4096 | 17 | 17 | 8692 | 4596 | 4 | 4100 |
| rle_compress | 1012 | 1024 | 126 | 5 | 1 | 1721 | 709 | 59110 | 59110 |
| rle_decompress | 388 | 3072 | 3072 | 2 | 13 | 4083 | 3695 | 91425 | 91425 |
| rle_compress | 4096 | 4096 | 512 | 17 | 3 | 5331 | 1235 | 239920 | 239920 |
| rle_decompress | 516 | 4092 | 4092 | 3 | 17 | 5281 | 4765 | 121793 | 121793 |

The RLE rows are the unpadded variable-length proof: the compress rows
produce 126 B from a 1012 B input and 512 B from the full 4 KiB input
(4096 B staged), and the decompress rows produce 3072 B from a 388 B
input and 4092 B from a 516 B input, all byte-for-byte against the host
reference.  `--smoke` runs the 252/1024 staged rows and the 1008/3072
RLE rows; the full run adds 4096 and the 4 KiB RLE round-trip.

## `.wmod` packing and inspection (A2-1596)

The bridge holds **three** module slots (A2-1597): loading an id that is
already resident replaces it in place (no duplicate entries), the first
empty slot is used next, and only then does round-robin eviction kick
in; `WSP_SVC_MOD` `LIST_MODULES` reports the resident set. Since
A2-1823 the replacement is atomic (chunks stage into a separate image,
`LOAD_END` verifies it, and only then is the slot cleared and filled),
so a rejected or aborted upload can neither evict nor corrupt the
module it was meant to replace.
The reference images are length-aware (A2-1598): they call
`WPU_HOST_INPUT_LEN` first, so `sum`/`xor`/`crc32` reduce exactly the
staged input (64..4096 B) rather than a fixed window.  The RLE workloads
(A2-1610) use a 12,288-byte ceiling with their scratch copy above the
4 KiB input window (scratch base 4096, variables at 8192+), so staged
inputs up to 4,092 B never overlap scratch memory; the in-place output is
bounded below the scratch base and traps `ERR_BOUNDS` otherwise.
`firmware/wpu-runtime/build/wpu-pack` (built by `make -C firmware test`)
is the reference host packer/inspector for `wpu_mod_v1` images: `build
<sum|xor|crc32> <out.wmod>` emits a module that is passed through
`wpu_verify()` and executed once against a zeroed arena as a self-test
before it is written; `inspect <file.wmod>` prints the header, import
table and verifier verdict; `bad <magic|crc|truncated|oversize>` emits
deterministic rejection fixtures for loader tests. `build sum` is
byte-identical to the SDK's built-in image, so host-packed and guest-built
modules share one encoding. The guest side is the existing `wpuctl load
<file.wmod>` / `list` / `exec <id> --hex <bytes>` path over
`WSP_SVC_MOD`; bad magic/CRC/verifier failures surface as `load
rejected: verify (0x24, sub <n>)` and an oversize file fails the loader's
4208-byte bound with `(too large)`.

## Workload modules (A2-1586)

`firmware/wpu-runtime/workloads/` holds two realistic offload workloads
authored in `wpuasm` and assembled by `tools/wpuasm.py`:

| Module | ID | Input (arena offset 0) | Result | Output |
|---|---|---|---|---|
| `adler32.wpuasm` | 0xA260 | `u32 len`, payload | Adler-32(payload) | none |
| `rle_compress.wpuasm` | 0xA261 | `u32 len`, payload | compressed length | `(count u8, byte u8)` pairs at 0 |
| `rle_decompress.wpuasm` | 0xA262 | `u32 clen`, pairs | expanded length | payload at 0 |

All three are pure bytecode (no host calls, `caps 0`, no imports) and
declare tight caps: `stack_ceiling 8`; `adler32` uses `mem_ceiling
2048`, the RLE pair `mem_ceiling 4096` with the scratch copy placed
above the output region. A length prefix above the module's scratch
capacity traps `ERR_BOUNDS` up front, and a decompression whose output
would reach the scratch base traps the same way, so a malformed request
can never corrupt the module's own working set. Fuel is 100000
(`adler32`) and 200000 (RLE); the bridge checks the header fuel against
its cap before anything runs.

Conventions: the input is length-prefixed because the VM exposes only
the arena, not the request length; the output length is returned in
`result` because the EXEC response carries a caller-chosen `out_len`
slice of the arena from offset 0. The RLE format is the obvious one:
runs of 1..255 identical bytes encoded as `count, byte`, longer runs
split; an empty payload compresses to zero bytes.

### Differential and end-to-end tests

- `firmware/wpu-runtime/test/test_wpu_workloads.c` (built and run by
  `make -C firmware/wpu-runtime test` / `test-asan`) compares every
  result and output byte against independent host references over
  empty, 1-byte, 255/256/300-run, alternating, incompressible, and
  max-payload vectors; checks the fault cases (oversized length, fuel
  starvation, decompression past the scratch base, structural rejects);
  and runs a 300-mutation deterministic sweep per image.
- `firmware/wpu-rp2350/tests/test_wpuctl_loopback.c` drives the same
  three images through the real client core (`wpuctl_core.h`) ->
  `wpu_proto` -> `wpu_rp2350_bridge` -> VM over the bounded rings, and
  covers the fault-isolation contract: bridge fuel cap (`BST_FUEL`),
  in-VM bounds fault (`BST_VM_FAULT`/`ERR_BOUNDS`) with the module
  still loaded, verifier rejection with the slot freed, and a PING
  recovery after each.
- `scripts/test-wpuctl-host.sh` assembles each workload, checks
  asm -> dis -> asm byte identity, and runs both suites plain and under
  ASan/UBSan.

## RP2350/WPU follow-on (carrier)

Port `wpu_verify.c`/`wpu_vm.c` and the bridge unchanged to RP2350
firmware (they use only `<stdint.h>`, `<stddef.h>`, `<string.h>`),
supply linear memory from a static arena sized by the module
ceiling, and map the five host calls onto RP2350 helpers. A 65C02
guest-side carrier that streams `wpu_mod_v1` images over the WPU
link is a separate, owner-authorized assignment (0 guest bytes here).

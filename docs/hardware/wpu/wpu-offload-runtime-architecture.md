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

## Host implementation and tests

`firmware/wpu-runtime/` builds with `-std=c11 -Wall -Wextra -Werror`:

- `make -C firmware/wpu-runtime test` — plain build tests.
- `make -C firmware/wpu-runtime test-asan` — ASan/UBSan build
  (`ASAN_OPTIONS=detect_leaks=0`, matching sibling firmware cores
  under sandbox ptrace; the runtime allocates nothing to leak).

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

## RP2350/WPU follow-on (not P1)

Port `wpu_verify.c`/`wpu_vm.c` unchanged to RP2350 firmware (they
use only `<stdint.h>`, `<stddef.h>`, `<string.h>`), supply linear
memory from a static arena sized by the module ceiling, and map the
five host calls onto RP2350 helpers. A 65C02-side carrier that
streams `wpu_mod_v1` images over the WPU link is a separate,
owner-authorized assignment.

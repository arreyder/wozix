# Cooperative C call boundary on the maux 65C02

This is a measured two-fiber contract for a **voluntary, external, void
function call** in one process and one unchanged RAM mapping. It is a
diagnostic, not a production scheduler. Never use this save set at an
arbitrary instruction, from an IRQ, or across a bank change. A fiber can
be suspended only where the compiler expects an ordinary call to return.
A/X/Y, arithmetic flags and caller temporaries may all change. Require
binary mode and a common interrupt policy. Preserve the return chain and
all C callee-saved state. Do not mix compiler ABIs on one switch path.

## Linked zero page

| SDK | Bytes | Meaning at the call |
|---|---|---|
| cc65 | $80–81 | c_sp (legacy sp), downward C stack pointer, save both |
| cc65 | $82–83, $84–87 | sreg and regsave, result and helper scratch |
| cc65 | $88–8F | ptr1..ptr4, two bytes each, scratch |
| cc65 | $90–93 | tmp1..tmp4, one byte each, scratch |
| cc65 | $94–99 | regbank, six bytes preserved for register variables |
| LLVM-MOS | $00–01 | __rc0..1 (__rs0), downward C stack pointer, save both |
| LLVM-MOS | $02–13 | __rc2..19 (__rs1..9), argument and caller scratch |
| LLVM-MOS | $14–1F | __rc20..31 (__rs10..15), twelve callee-saved bytes |

cc65 maux.cfg grants $80–BF. The maux.lib runtime consumes 26 bytes
through $99, leaving $9A–BF outside that runtime block. See the installed
cc65 asminc/zeropage.inc and the probe's cc.lbl. Its interrupt save
constant describes a different boundary. The ordinary call must retain
regbank even if a particular build uses no register variables. Only a
closed build proven to have no live register variables could drop it.

LLVM-MOS link.ld and link-lc.ld place the imaginary register file at
$00–1F via imag-regs.ld. The SDK's remaining linker ZP region $60–FE
holds optional .zp.data, .zp.bss and .zp noinit, separate from those
registers. The probe has zero initialized and BSS ZP bytes there.
Neither ABI grants the scheduler unused address ranges. Audit additional
ZP globals or compiler allocations in each final image for sharing and
ownership. Leave $FF to the kernel. Both SDKs initially set the C stack
top to $BF00. Switching only this pointer would lose live registers and
hardware return addresses.

## Measured switch

Run `bash scripts/test-maux-reentrancy.sh` with the installed toolchains
and a2emu65 at ../tools/a2emu65 or set A2EMU65. This also runs from
test-host-scripts.sh. Generated assembly, labels, ELF and traces are in
build/reentrancy. The generator emits the same unrolled instructions for
ca65 and the LLVM assembler. See swap_context in cc.s and mos.s.

| Build | ZP bytes N | Parked state N+S | Stub bytes | Entry through RTS | With JSR |
|---|---:|---:|---:|---:|---:|
| maux-cl65 -Oirs | 8 | 9 | 58 | 124 cycles | 130 cycles |
| mos-maux-clang -Os -freentrant -fno-static-stack -fno-lto | 14 | 15 | 94 | 202 cycles | 208 cycles |

Each LDA zp / PHA costs 6 cycles. PLA / STA zp in reverse order costs
7. TSX / LDA absolute / STX absolute / TAX / TXS exchanges S with a
single parked S byte in 14 cycles. JSR and RTS add 6 each. Total
13N + 26, constant across all 65 transfers per build. The code costs
6N + 10 bytes excluding the calling JSR. Each suspended stack also
contains the two-byte JSR return address and the prior call chain.
The first RTS consumes a synthetic peer entry minus one. Each later
RTS resumes the other pending call. The test verifies entry via JSR,
elapsed cycles through the next instruction after RTS, exact transfer
count, hardware slice bounds, linked addresses and a completion marker.

The LLVM path exceeds 200 cycles by eight even before run-queue choice,
IRQ protection, guards or thread-local state. Do not discard ABI bytes
to reach a target. This probe uses SEI once before launch, no interrupts
during the exchange, no system calls, and a fixed peer. The seeding and
checking wrapper is outside the timed JSR. The standalone harness reuses
$0600–01 and $0700 in the unused argv area for result, saved S and halt.
A real runtime needs owned storage and an audited critical section
covering S, registers and current-fiber publication. It must account for
IRQ/NMI stack use and preserve the caller's interrupt policy. No evidence
here establishes preemption safety or a real machine latency bound.

## Activation lifetime

- Build **every potentially overlapping activation** with dynamic locals,
  including parents below a yield and callback paths. With cc65 avoid
  static-local optimization and shared scratch across yields. With LLVM
  use the flags above through the whole yielding path. Keep an opaque
  assembly call boundary, inspect final code after optimization, and
  isolate prebuilt libraries outside that path unless independently
  qualified. The probe disables LTO for the yielding C translation unit.
- LLVM static frames can assign an automatic object a single fixed address.
  noinline controls inlining only. A noinline leaf using a volatile
  24-byte indexed array emitted STA $0F13,X in a local default -Os build.
  With the probe flags the same leaf subtracted 24 from __rc0/1.
  A passing default build of one particular call graph gives no general
  guarantee. Inspect the linked ELF for frame storage and spills.
- Each fiber needs a disjoint hardware stack slice in page one for JSR,
  spills and the saved ZP bytes. This test splits at $0180, with initial
  S values $FF and $7F. Lowest sampled S was $E9/$69 for cc65 and
  $DA/$59 for LLVM. These are probe observations only. S wraps in
  hardware, so budget worst-case depth separately from the C stack.
- Initialize maux_slab once over two 512-byte blocks plus two link bytes.
  The probe sets each C stack pointer to block + 512 and reserves a
  canary at the bottom. Use two 1024-byte blocks plus two link bytes
  if a measured workload needs more. Account for the 10-byte descriptor,
  exclude heap overlap, keep the mapping stable and never free an active
  stack. Reclaim only from another stack after all references are dead.
  Serialize slab operations. Fixed blocks prevent external fragmentation
  but provide no overflow protection.
- The wrapper saves the caller's original registers, seeds every preserved
  register with a distinct per-slice pattern and poisons scratch. Each
  fiber completes 32 checked calls through the same nested C code. The
  test checks local addresses, contents, ordering and bottom canaries.
  A final transfer parks the first fiber so the second can finish.
- Treat errno as shared unless explicitly saved per fiber. Snapshot it
  before yield or add a measured TLS swap. Copy results such as strerror's
  unknown-error buffer before yielding. getopt's parser position, the
  environment, allocator metadata and ministdio's stdout buffer and
  FILE state are shared. Complete these operations without yielding,
  serialize them, or provide per-fiber state. No switch inside arbitrary
  libc, assembly helpers, signal handlers, banked operations or locks
  required by another runnable fiber.

# a2forth — HOST Forth reference and 6502 guest design (A2-2154)

Status: HOST-only prototype (`tools/a2forth.py`, `tools/test-a2forth.py`).
This task adds **zero guest bytes** (`os/`, `apps/`, `sdk/`, `src/`,
`third_party/` untouched); the guest mapping below is the implementation
contract for a later Apple II / Wozix port.

## 1. Host reference model

`tools/a2forth.py` is a small, deterministic Forth interpreter used as the
behavioral oracle for the guest. It has no emulator, serial, network, or
filesystem side effects.

- **Cells:** 16-bit unsigned bit patterns on the stack and in memory.
  Arithmetic wraps modulo 65536; signed words (`<`, `/`, `2/`, `MIN`, ...)
  interpret two's complement. Booleans are `TRUE = $FFFF (-1)` and
  `FALSE = 0`.
- **Memory:** 64 KiB byte-addressed array, little-endian 16-bit cells.
  Reference data space (`HERE`) starts at `$8000`.
- **Numbers:** parsed in `BASE` (decimal by default; `HEX` sets 16).
  `$FF`, `0xFF`, and `%1010` prefixes are accepted independent of `BASE`.
- **Division:** quotient truncates toward zero; `MOD` has the dividend's
  sign (`-7 3 /MOD` -> `-1 -2`).
- **Definitions:** case-insensitive names; `: name ... ;` compiles colon
  words. `VARIABLE` allocates a zeroed cell; `CONSTANT` pushes a fixed cell.
  `IMMEDIATE` marks the most recently defined word.
- **Control flow:** `IF/ELSE/THEN`, `BEGIN/UNTIL`, `BEGIN/AGAIN`,
  `BEGIN/WHILE/REPEAT`, `DO/LOOP` with `I`, `J`, `LEAVE`, plus `EXIT` and
  `RECURSE`. `DO` takes `( limit start -- )`, so `10 0 DO I . LOOP` prints
  `0 .. 9`.
- **Word set:** stack (`DUP DROP SWAP OVER ROT -ROT NIP TUCK ?DUP DEPTH PICK
  ROLL 2DUP 2DROP 2SWAP`), arithmetic/logic (`+ - * / /MOD MOD */ */MOD
  NEGATE ABS 1+ 1- 2+ 2- 2* 2/ MIN MAX AND OR XOR INVERT LSHIFT RSHIFT`),
  comparisons (`= <> < > <= >= 0= 0<> 0< 0> U< U>`), return stack (`>R R> R@`),
  memory (`@ ! +! C@ C! HERE ALLOT , C, CELLS CHARS ALIGN VARIABLE CONSTANT`),
  output/base (`EMIT TYPE CR SPACE SPACES . U. DECIMAL HEX WORDS ." CHAR`),
  and definitions/control (`: ; IMMEDIATE IF ELSE THEN BEGIN UNTIL AGAIN WHILE
  REPEAT DO LOOP LEAVE EXIT RECURSE I J`).
- **Comments:** `\` to end of line and `( ... )`; `." text"` compiles a
  string print (or prints immediately while interpreting).

```sh
python3 tools/a2forth.py -e ': SQUARE DUP * ; 9 SQUARE .'   # -> 81
python3 tools/a2forth.py program.fs
python3 tools/test-a2forth.py                               # 30 tests
```

Exit status: `0` success, `1` Forth error, `2` usage/file error.

## 2. Guest mapping: Wozix `maux` indirect-threaded Forth

The target runs as a normal `maux` process in its private 64 KiB RAMWorks
auxiliary bank (see `docs/lc-overlays.md`). It uses the SDK/process memory
rules rather than taking over the machine: no kernel or syscall changes,
no direct ProDOS/softswitch access from threaded code, and no writes to
`$FF00-$FFFF`.

### Memory map (proposed guest image)

| Range | Size | Use |
|---|---:|---|
| `$0000-$00FF` | 256 B | Process zero page. Reserve a 20-byte app ZP slice for VM registers (below); do not touch LLVM-MOS `$00-$1F`, kernel `$FF` (`K_LCBANK`), or other SDK/app ZP allocations. Record the slice in the maux ZP ledger before guest work. |
| `$0100-$01FF` | 256 B | 6502 hardware stack. Leave to `JSR`/`RTS` and IRQ entry. **Do not** alias with the Forth return stack in `maux`: 60 Hz IRQs and syscall wrappers use page 1. |
| `$0200-$03FF` | 512 B | Forth data stack: 256 cells, grows down. `SP` points at the top cell; empty `SP = $0400`. Check underflow/overflow. Reuses the `maux` argv/env staging block after startup has copied arguments (forks/retained staging must allocate `.bss` space instead). |
| `$0400-$04FF` | 256 B | Forth return/loop stack: 128 cells, grows down; empty `RP = $0500`. Holds return addresses, loop frames (`limit`, `index`, leave target), and `>R` data. |
| `$0500-$05FF` | 256 B | Terminal input buffer (`TIB`) for the outer interpreter; `>IN` indexes bytes. |
| `$0600-$06FF` | 256 B | `PAD` / number conversion / `WORD` scratch and filename staging. |
| `$0700-$07FF` | 256 B | I/O buffers: `$0700-$077F` output buffer (128 B, flushed on CR/full), `$0780-$07FF` input/filename scratch. |
| `$0800-$BDFF` | 46 KiB | Flat ProDOS BIN load region for the Forth VM code + dictionary (`DICT_BASE` aligned after the VM image; `HERE` grows up; `DICT_TOP = $BE00`). If hosted with a C runtime, respect its `$B700-$BEFF` soft stack and cap `DICT_TOP` at `$B700`. |
| `$BE00-$BEFF` | 256 B | `maux` `BC_ZPAGE` spawn-zero page: leave untouched. |
| `$C000-$CFFF` | 4 KiB | Apple IIe I/O softswitches/slot ROM window: never used as storage. |
| `$D000-$FEFF` | 12 KiB | Optional future read-only LC Bank 2 overlay (outer interpreter/parser) following `maux` LC rules (`$C08B` only, read-only, no self-modifying code); not required for the first guest port. |
| `$FF00-$FFFF` | 256 B | `maux` kernel trampoline page and vectors: never touched. |

**Proposed VM zero-page slice (`$80-$93`, 20 bytes; reserve in app ZP):**

| Address | Name | Purpose |
|---|---|---|
| `$80-$81` | `W` | Current execution token / indirect jump pointer for `NEXT` (`JMP (W)`). |
| `$82-$83` | `IP` | Threaded instruction pointer (inline xts/literals/offsets). |
| `$84-$85` | `SP` | Data stack pointer (top cell, grows down from `$0400`). |
| `$86-$87` | `RP` | Return/loop stack pointer (grows down from `$0500`). |
| `$88-$89` | `BASE` | Numeric base (default 10; `HEX` sets 16). |
| `$8A-$8B` | `>IN` | Current offset in `TIB` for `WORD`/outer interpreter. |
| `$8C-$8D` | `STATE` | `0` interpreting, `1` compiling. |
| `$8E-$8F` | `DP` | Dictionary pointer / `HERE` cell (starts at `DICT_BASE`). |
| `$90-$91` | `TMP` | Primitive scratch (address/loop arguments). |
| `$92-$93` | `TMP2` | Secondary scratch (e.g. `(DO)`/`(LOOP)` and MLI args). |

If a C-hosted build already owns `$80-$93`, place these fields in the
linker-assigned `.zp.bss` window instead; addresses must remain zero-page
for `(zp)`/`(zp),Y` addressing.

### Dictionary layout and indirect-threaded inner interpreter

Every dictionary entry is byte-aligned, little-endian, with a header
followed by an execution token (`xt`) that points at a **code field**:

```
header at H:
  +0   link      u16   previous header (0 terminates the name chain)
  +2   flags/len u8    bits 0-4 name length (1..31); bit6 smudge (hidden);
                       bit7 immediate
  +3   name      n B   ASCII, case-insensitive lookup, padded to even
  +... code field u16  address of the code routine (DOCOL, DOLIT, DOVAR,
                       DOCON, EXIT, or a primitive's assembly entry)
  +... body            depending on code routine:
         colon:        inline xt cells terminated by EXIT xt;
                       LIT: inline u16 cell; 0BRANCH/BRANCH: inline signed
                       byte/word offset; (DO)/(LOOP): inline back-offset
         constant:     inline u16 value
         variable:     inline u16 data cell (body address = xt + 2)
```

`NEXT` fetches the inline `xt` at `(IP)`, advances `IP` by 2, and performs
`JMP (W)` through the code field (indirect threading). Routine stubs:

- **`DOCOL`** pushes `IP` onto the return stack, sets `IP = xt + 2`, and
  jumps to `NEXT`.
- **`DOLIT`** copies the inline cell at `IP` to the data stack, advances
  `IP` by 2, and jumps to `NEXT`.
- **`0BRANCH`** pops a flag; if zero it adds the inline signed offset to
  `IP`, otherwise skips the offset; **`BRANCH`** adds the offset
  unconditionally. Offsets are relative to the cell following the offset.
- **`(DO)`** pops `limit` then `start`, pushes a loop frame on the return
  stack, and jumps to `NEXT`. **`(LOOP)`** increments the frame index; it
  either unwinds the frame on `index == limit` or branches back to the
  first body xt. `I`/`J` read the top/next loop index; `LEAVE` unwinds the
  frame and branches past `(LOOP)`; `EXIT` unwinds any loop frames opened
  in the current colon call before returning.
- **`DOVAR`** pushes `xt + 2`; **`DOCON`** pushes the inline cell.
  Primitives are normal assembly routines ending in `JMP NEXT` (no `JSR`
  on the inner-interpreter hot path).

`: name` allocates a smudged header (bit 6 set; lookup skips it), sets
`STATE = 1`, and compiles xts until `;` appends the `EXIT` xt and clears
smudge. `IMMEDIATE` sets bit 7 so the compiler executes the word instead
of compiling its xt; `RECURSE` emits the current word's xt immediately.
The compiler's control-flow stack holds `HERE` values and jump-target
addresses; `IF` patches `0BRANCH`, `ELSE` patches `BRANCH`, `BEGIN` saves
`HERE`, `WHILE`/`REPEAT`/`UNTIL`/`AGAIN` emit `0BRANCH`/`BRANCH`, and
`DO`/`LOOP` emit `(DO)`/`(LOOP)` with a negative back offset. Shared words
(`DUP`, `@`, `+`, ...) live once in the runtime code segment; their
headers appear in the dictionary chain.

## 3. Wozix VFS / terminal I/O hooks

Threaded Forth must not poke Apple II screen holes, `$C000-$CFFF`
softswitches, or ProDOS MLI directly. All I/O goes through `maux`'s
process syscall/file-call boundary, so Forth works under `msh`,
redirection, pipes, and serial terminals:

| Forth hook | maux boundary | Buffering / error contract |
|---|---|---|
| `EMIT`, `TYPE`, `."`, `CR`, `SPACE`, `SPACES` | `write(1, ...)` (`SYS_WRITE`/`$CB`) | Append to 128 B output buffer at `$0700-$077F`; flush on `CR`, full buffer, or `FLUSH`. Handle short writes/EINTR in a loop; return/raise Forth error on failure. |
| `KEY`, `ACCEPT`, `REFILL` | `read(0, ...)` (`SYS_READ`/`$CA`) | Fill `TIB` (`$0500-$05FF`), reset `>IN`, parse lines on `CR`; treat EOF cleanly (`BYE`/exit) and report I/O errors. |
| `OPEN`, `CLOSE` | ProDOS-MLI-numbered `maux` file calls `$C8` / `$CC` | Forth handle table (small fixed array in VM data); translate MLI error/carry to `ior` or abort; paths in `PAD`/TIB. |
| `READ-FILE`, `WRITE-FILE`, `FLUSH-FILE` | `$CA` / `$CB` / `$CD` | Bounded buffers in the process aux bank; chunk large transfers; check partial counts and propagate `ior`. |
| `INCLUDE` / `LOAD` | `$C8` -> `$CA` chunks -> `$CC` | Read source lines into TIB/PAD, run the outer interpreter/compiler, and always close the fd on EOF or error. |
| error/exit reporting | stderr fd 2 and `SYS_EXIT` | Print a short message via fd 2; return nonzero status to `msh`. |

All buffers and stacks are in the process's private aux bank; kernel
syscalls copy/validate across the boundary. Forth code never changes
`ALTZP`/`RAMRD`/`RAMWRT`, LC banks, or `$FF00-$FFFF`; it keeps `$C000-$CFFF`
hardware access out of the dictionary. This keeps the guest portable across
serial, PTY, and redirected `msh` sessions.

## 4. Host verification and next steps

Host gate for this task:

```sh
python3 -I -B tools/test-a2forth.py    # 30 tests
make -C tools test -j12                # full HOST tools gate
```

A later guest task should implement `NEXT`/`DOCOL`/`DOLIT`/branches and the
core primitives in 6502 assembly, then compare its outputs and stack effects
against `tools/a2forth.py` on the same test programs before any MAME
qualification.

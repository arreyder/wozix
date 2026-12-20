# a2forth — HOST Forth reference and 6502 guest design (A2-2154, hardened A2-2281)

Status: HOST-only bounded reference/validator (`tools/a2forth.py`,
`tools/test-a2forth.py`, 50 tests) wired into `scripts/test-trunk-ci.sh
--host-only` by A2-2281. Both tasks add **zero guest bytes** (`os/`, `apps/`,
`sdk/`, `src/`, `third_party/` untouched); the guest mapping below is the
implementation contract for a later Apple II / Wozix port.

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
python3 tools/a2forth.py --json -e ': SQUARE DUP * ; 9 SQUARE .'
python3 tools/a2forth.py --json --script tests.fs.json
python3 tools/test-a2forth.py                               # 50 tests
```

Exit status: `0` success, `1` Forth error/limit or validator failure,
`2` usage/file/input error.

### Bounded runner, `--json` and `--script` validator (A2-2281)

Execution is deterministically bounded; limit violations raise
`ForthLimitError` (an `ForthError` subclass), print `a2forth: ...` and exit
`1` without hanging, crashing with `RecursionError`, or growing memory
without bound:

| Flag | Default | Range | Bound |
|---|---:|---:|---|
| `--max-steps N` | `1000000` | 1..10000000 | Interpreted tokens and threaded instructions executed per machine |
| `--max-depth N` | `128` | 1..200 | Colon/recursion call depth (below Python recursion ceiling) |
| `--max-stack N` | `256` | 1..65535 | Forth data stack cells (matches guest 512 B/256-cell budget) |
| `--max-rstack N` | `128` | 1..65535 | Return stack + loop frames combined (matches guest 256 B/128-cell budget) |
| `--max-output N` | `65536` | 1..1048576 | Output characters accumulated in memory (`SPACES` prechecks) |
| `--max-source-bytes N` | `65536` | 1..1048576 | UTF-8 bytes per source file, stdin, `-e` string or validator case |
| `--timeout SECONDS` | none | 0.001..300 | Optional wall-clock guard per single-run invocation or validator case, checked on every step/token tick |

`ForthMachine` accepts the same limits as constructor arguments plus an
optional injectable `clock`, and validates them as positive ints (depth
capped at 200). Numbers are range-checked during digit accumulation (no
huge bignum for long tokens) and error tokens are shortened to <=32 chars.

`--json` emits one deterministic compact JSON object (`sort_keys=True`,
separators `(',', ':')`) instead of raw stdout/stderr text. The
`a2forth-result-v1` schemas for normal runs and `--words` contain:
`schema`, `status` (`ok` or `error`), `exit_code`, `mode` (`run` or `words`),
`error`, `error_kind` (`null`, `forth`, `limit`, `input`), `output`,
`stack`, `base`, `here`, `steps`, and sorted `dictionary`. Forth/limit
errors still emit a valid JSON result with partial output/stack/state and
exit `1`; source/input errors emit JSON with `error_kind: "input"` and
exit `2` (no stderr in JSON mode). Plain mode keeps the original output
and stderr behavior. `--words --json` sets `mode: words` and `output` to
the same space-joined word line as plain mode.

`--script FILE` runs a bounded scriptable validator manifest (max 1 MiB
file, max 256 cases, schema `a2forth-script-v1`):

```json
{"schema":"a2forth-script-v1","cases":[
  {"name":"square","source":": SQ DUP * ; 9 SQ .",
   "expect":{"output":"81 ","stack":[]}},
  {"name":"underflow","source":"DROP",
   "expect":{"error":"stack underflow"}},
  {"name":"bounded","source":": S BEGIN AGAIN ; S",
   "expect":{"error_contains":"step limit"}}
]}
```

Each case gets a fresh `ForthMachine` (fresh dictionary, memory, stacks,
base and limits) and source size is checked against `--max-source-bytes`.
Allowed `expect` keys are `output`, `stack` (0..65535 ints), `base` (2..36),
`here` (0..65535), or the negative pair `error` / `error_contains` (exact
message or substring; mutually exclusive with each other and with state
expectations). Omitting `expect` or using `{}` requires the case to succeed.
Unknown keys, duplicate/control-character names, bad types, empty/large
case lists and malformed JSON fail closed as exit `2` (`error_kind: input`).

Plain validator output prints `PASS <name>` / `FAIL <name>: <mismatches>` and
`<passed> passed, <failed> failed`; exit `0` iff all pass, `1` on any case
mismatch, `2` on manifest/input error. With `--json`, the result schema is
`a2forth-script-result-v1` with `schema`, `status` (`ok`, `failed` or
`error`), `exit_code`, `total`, `passed`, `failed`, `error`, `error_kind`,
and `cases` (each with `name`, `status`, `ok`, `error`, `error_kind`,
`output`, `stack`, `base`, `here`, `steps`, `mismatches`).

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

Host gates (A2-2154/A2-2281):

```sh
python3 -I -B tools/test-a2forth.py    # 50 tests
make -C tools test -j12                # full HOST tools gate
bash scripts/test-trunk-ci.sh --host-only  # includes test-a2forth.py (A2-2281)
```

A later guest task should implement `NEXT`/`DOCOL`/`DOLIT`/branches and the
core primitives in 6502 assembly, then compare its outputs and stack effects
against `tools/a2forth.py` on the same test programs before any MAME
qualification.

## 5. A2-2281 Proven / Tested / Trusted / Out of Scope

- **Proven (HOST):** deterministic step/depth/data-stack/return-stack/
  output/source bounds fail closed with `ForthLimitError` (exit 1) instead
  of hanging or raising Python `RecursionError`; injected-clock timeout
  test triggers at the configured deadline; `--json` emits stable
  deterministic result objects for success, words mode, Forth/limit errors
  and input errors; `--script` validates core word/script cases, negative
  error cases, fresh-machine isolation per case, deterministic mismatches,
  and rejects malformed/oversized manifests with exit 2; full 50-test unit
  suite and `scripts/test-trunk-ci.sh --host-only` pass; zero guest bytes.
- **Tested (HOST commands):** `python3 -I -B tools/test-a2forth.py`,
  `python3 -I -B -W error::ResourceWarning tools/test-a2forth.py`,
  `make -C tools test -j12`, `bash scripts/test-trunk-ci.sh --host-only`,
  `bash -n scripts/test-trunk-ci.sh`, AST/diff checks.
- **Trusted:** Python stdlib `json`, UTF-8 decoding and `time.monotonic`
  provide serialization/clock semantics; the optional wall-clock guard is
  cooperative (checked on token/instruction ticks) and does not preempt a
  single long primitive, though every primitive is itself bounded by 16-bit
  cells, source bytes, output limits and the 64 KiB memory array. The guest
  memory map/dictionary/VFS sections remain a design contract, not a
  verified guest implementation.
- **Out of Scope:** guest/kernel/SDK/VFS/syscall/ABI/card/firmware/ROM
  changes; MAME/Docker/physical hardware/serial/`/dev/ttyUSB0`; guest
  bytecode/image packager or guest dictionary serialization (deferred to a
  guest port task); Forth filesystem/network I/O or `INCLUDE`; threaded
  concurrency/preemptive interruption of arbitrary host operations;
  replacing the reference interpreter with a 6502 implementation.

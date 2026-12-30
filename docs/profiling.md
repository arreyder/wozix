# Profiling and benchmarks

Emulated-cycle profiling of 65C02 code running on the emulated enhanced IIe,
built entirely on MAME's existing debugger interfaces (no MAME fork).

```
make profile PROG=bench-llvm          # build/prof/bench-llvm/{trace,profile.pb.gz,summary.json,annotated.txt}
make coverage PROG=hello-cc65         # + per-function coverage of the program image
make benchmark                        # asm vs cc65 vs LLVM-MOS -> build/reports/benchmark.{json,md}
make benchmark-check                  # CI gate vs benchmarks/baseline.json + thresholds.json
make profile-diff BASE=a/summary.json NEW=b/summary.json
go tool pprof -http=: build/prof/bench-llvm/profile.pb.gz   # flame graph, call graph, -diff_base
a2prof -trace <trace> -folded folded.txt                    # region:$PC cycles -> scripts/a2zp-advisor.py --profile
```

`PROG` is any non-monitor emulator test case (`a2test profile -only x` lists
them on error). Options: `START=boot|entry|mark|mark:N`,
`STOP=done|end|mark:N`, `MEM=io|zp|all`. MCP: `apple2_profile`,
`apple2_benchmark`, `apple2_profile_diff`.

## 1. Investigation: where the data comes from (P1)

| source | what it gives | verdict |
|---|---|---|
| MAME `trace` debugger command | one line per executed instruction, with MAME's own disassembly; a `{tracelog ...}` action adds any debugger expression | **used**: `totalcycles` before each instruction gives exact per-instruction cycles as MAME executed them (page crossing, taken branches, decimal mode, 65C02 RMW timing, interrupt entry) |
| MAME `wpset` watchpoints | every CPU read/write in a range, with address and data, in program order | **used**: $C000-$C0FF (soft switches, RAMWorks $C073, LC $C08x) to track the memory map; optional zero page / all RAM for access statistics |
| `bpset` with condition + action | start tracing exactly when execution reaches the program entry *and* the program's bytes are in memory | **used** for `START=entry` (the ProDOS loader also runs at $2000) |
| MAME Lua (`manager.machine.debugger`, memory taps) | drives the debugger headless (`-debug -debugger none`); write taps for marks and the mailbox | **used** to start/stop capture; Lua has no per-instruction hook, so it is the controller, not the data path |
| Forking MAME (custom per-instruction hooks) | anything | rejected: the stock interfaces cover the requirements; a fork would have to be rebased on every MAME release |
| rmsk2/6502profiler (Go, MIT, e21e1ed) | logical 6502/65C02 machine: total cycles, per-byte access counts | not integrated: no Apple II hardware, firmware, ProDOS, interrupts, banking, call stacks or pprof. Usable only as an independent cycle oracle for isolated routines |
| sim65 / mos-sim | cycle-exact simulators of the toolchains' own targets | kept as cross-checks (`make test-sim`; `sim65 --trace` for per-instruction comparison, see section 6) |

Measured cost (MAME 0.285 in the container, this host): the cc65 benchmark
(2.5 M cycles traced, 730 k instructions) runs in 15 s and writes a 35 MB
trace; analysis takes under a second. Tracing from boot through a long maux session
would produce gigabytes, so use `START=entry|mark` and `STOP=done|mark:N`.

## 2. Capture (emulator/mame/harness.lua, `A2_PROFILE*`)

`scripts/emu-run.sh` adds `-debug -debugger none` when `A2_PROFILE` is set.
The trace interleaves three kinds of lines:

```
@S lcbank2=1 lcram=0 ramrd=0 ... rwbank=0      soft-switch snapshot at trace start
2084051|BD|42|4|0|1FD|30|206E|1F 2014: lda $206e, x
                     totalcycles|opcode|A|X|Y|SP|P|operand word|word at zp operand  PC: MAME disassembly
@W 2084055 C073 3                              watchpoint: cycle, address, data
   (interrupted at 204B, IRQ 0)                MAME: the previous line was fetched but not executed
```

Start modes:

- `boot`: tracing starts at power on.
- `mark` / `mark:N`: tracing starts on a write of N (default 1) to the
  timing-mark byte ($037C), and a synthetic `@W` logs that write.
- `entry:ADDR:BYTES`: a conditional breakpoint, which logs the entry
  instruction itself. `a2test profile` derives it from the program image.

Stop modes:

- `done`: stops when the mailbox state becomes 2.
- `mark:N`: stops on a write of N to the mark byte.
- `end`: tracing runs until the run ends.

## 3. Analysis (internal/prof, cmd/a2prof)

- **Cycles**: an instruction's cost is the next instruction's `totalcycles`
  minus its own. The last instruction has no successor and is excluded
  (`tail_instruction_excluded`). Interrupt entry (7 cycles) is charged to
  `[irq entry]`, not to the interrupted instruction.
- **Opcode table**: covers all 256 W65C02 opcodes. It supplies instruction
  length, control flow (branch, jump, JSR, RTS, RTI, BRK, STP/WAI) and stack
  effects. Per-opcode count, cycles and min/max cycles come from what
  executed, so self-modifying code is counted by the opcode actually run.
- **Call stacks** follow the hardware stack:
  - JSR pushes a frame (return S = S before the JSR); BRK pushes too.
  - An interrupt marker pushes an interrupt frame, whose handler code is
    classed `irq`. pprof shows it as `... <- [interrupt] <- interrupted code`.
  - A frame closes when S rises to its return S. This handles RTS, RTI, and
    code that drops its return address (PLA PLA) or pops several frames.
  - An RTS/RTI that closes no frame is counted in `stack_jump_returns` (RTS
    dispatch, the IIe ROM's IRQ trampoline). One with no open frame at all
    is counted in `returns_above_window`.
  - Flat (exclusive) cycles go to the leaf. Cumulative (inclusive) cycles go
    to every distinct function on the stack. A call count is incremented
    when a JSR's target executes. The deepest stack below each function's
    return S is reported as `max_stack_bytes`.
- **Memory contexts**: `MemState` replays the watched soft-switch accesses
  (80STORE, RAMRD/RAMWRT, ALTZP, INTCXROM, SLOTC3ROM, PAGE2, HIRES, the
  language card state machine, and RAMWorks `$C073`). Each instruction fetch
  is placed in one of these contexts: `main`, `aux.bNN`, `lc.b1.main`,
  `lc.b2.aux.b03`, `lc.main`, `rom`, `intcx`, `slotN` or `c8.slotN`.
  Locations are (context, address), so the same address in different
  RAMWorks banks or language-card banks is profiled separately. Every bank
  register change is listed in `ramworks_bank_switches`.
- **Classes** (configurable with `a2prof -rules`; checked in order, first
  match wins):
  - `app`: symbolized main RAM, unsymbolized main RAM from $0800 to $BEFF,
    and any aux bank.
  - `kernel`: the ProDOS global page ($BF00-$BFFF) and LC RAM.
  - `firmware`: ROM and internal $Cn ROM.
  - `peripheral`: slot ROMs.
  - `irq`: anything under an interrupt frame.
- **Symbols**:
  - ld65 `--dbgfile` (`.dbg`): `.proc` scopes and C functions get exact
    sizes; other top-level labels are added unsized.
  - ld65 `-Ln` labels: unsized.
  - LLVM-MOS ELF: `STT_FUNC` symbols with sizes, including `__mulhi3` and
    the other libcalls.
  - Firmware names: names MAME prints as the target of a JSR or JMP
    (`F8ROM:COUT`) are learned for that target.
  - Exact overlay labels: `-sym-window ctx=LO-HI=path` loads an ld65 `-Ln`
    file as the authoritative source for `[LO,HI)` -- symbols already loaded
    there are dropped, later loads cannot add symbols inside, and a symbol in
    the range never extends past its end. `-sym-drop ctx=LO-HI` claims a
    range without loading labels. The direct kernel uses this for the
    Language Card page: `copyin.s` + `bulkio.s` are staged at `$E000-$E1FF`
    (A2-1068), while the Merlin32 listing's `$E000+` labels are the
    non-resident `cutseg.s` segment (`_shape` at `$E1B2`), so the canonical
    binds load `build/direct/obj/copyin.lbl` + `bulkio.lbl` as windows and
    drop the stale `$E200+` tail.
  - Anything else is named by context and page, e.g. `lc.main:$E600`.
- **Mark windows**: an odd mark (2k+1) opens window k and the next even mark
  (2k+2) closes it. Each window reports cycles, instructions, hardware stack
  depth below the opening S, interrupts and top functions. A window includes
  its opening mark store and excludes the closing one.
- **Timing audit** (`timing_audit` in summary.json): every executed
  instruction is compared with a W65C02S datasheet model
  (`prof.Expected`). The model covers base cycles, a page crossing on
  indexed reads (checked using the traced operand and zero-page pointer),
  taken branches and branches to another page, decimal ADC/SBC, and the
  65C02's fixed-cost stores, INC/DEC abs,X and 1-cycle reserved NOPs. Each
  disagreement is listed with an example.
- **Coverage**: a linear sweep over each main-context symbol in the image.
  Without a symbol size, the sweep stops at an unconditional terminator that
  no in-function branch jumps past.

Outputs:

- `profile.pb.gz`: pprof. Sample types are cycles (the default) and
  instructions; each sample has a `class` label. The location "file" is the
  memory context and the "line" is the address.
- `summary.json`: the machine-readable report described above.
- `annotated.txt`: per function, hottest first. Each line gives address,
  count, total cycles, average cycles, [min-max] and the disassembly.

### Profiling a maux process (backlog E12)

`make profile PROG=maux-chello` boots the maux SDK image, types
`chello One two`, and starts tracing when CHELLO's first 16 bytes execute
at `$0800`.

**How maux processes are told apart:**

- Each maux process runs in its own RamWorks bank, so its code appears
  as `aux.bNN` (CHELLO ran in bank 4, the idle process in bank 2).
- `by_context` in summary.json totals cycles per context, which under
  maux is accounting per process plus kernel (`main`, `lc.*`).
- Symbols loaded under `aux.b*` apply in whichever bank the process gets.

**How call stacks survive task switches:**

- Each maux process also has its own stack page (ALTZP per bank).
- The profiler keeps one frame list per physical stack page, keyed by
  `main` or `aux.bNN`, so task switches and syscalls don't mix stacks.
- maux's kernel exit flips ALTZP before restoring S with TXS. After a
  page switch, unwinding on the new page is therefore suspended until a
  TXS or a stack operation re-establishes S. Without this, 306 of
  CHELLO's returns lost their frames.
- `stack_page_switches` counts the switches.

**Bank register at an entry start:** `$C073` is write-only. The harness
tracks it with a write tap and mirrors it into the debugger variable
`temp0`, so an entry start's snapshot carries the real bank.

### Dynamic zero-page ranking (`a2prof -folded`)

The folded export turns a MAME trace into the `region:$PC cycles` form the
zero-page advisor consumes, so ZP-promotion candidates can be ranked by the
cycles each referencing PC actually ran:

```sh
scripts/emu-run.sh ... -e A2_PROFILE=build/prof/x/trace -e A2_PROFILE_MEM=io \
                      -e A2_PROFILE_START=mark:1 -e A2_PROFILE_STOP=mark:2
a2prof -trace build/prof/x/trace -sym ... -folded build/prof/x/folded.txt
scripts/a2zp-advisor.py --profile build/prof/x/folded.txt --json
```

- `-folded FILE` (or `-` for stdout) writes one sorted
  `region:$PC cycles` line per profiled PC, byte-deterministic between runs
  (`cmd/a2prof/folded_cli_test.go`). The region is the memory context
  (`main`, `aux.bNN`, `lc.*`, `slotN`), matching `by_context`.
- `a2zp-advisor.py --profile folded.txt` keys cycles by PC and multiplies
  each candidate by the cycles at its referencing instructions, so feed the
  slice whose PC space matches the artifact (a mismatched region label can
  silently attribute cycles to colliding addresses).
- **Keep captures at `A2_PROFILE_MEM=io`.** `zp` adds a watchpoint over the
  whole `$0000-$01FF` and emits one `@W` line per zero-page access; at
  window 2 the trace reached ~2.4 GB with no verdict after 30 minutes.
  `io` (soft switches + the mark byte) plus `-folded` is smaller and
  sufficient for the ranking.

## 4. Benchmarks (`make benchmark`)

`apps/bench` runs each kernel between marks `2k+1` and `2k+2`. One trace
per build (cc65 with ca65 asm kernels, and LLVM-MOS) is split into windows
and joined with the program's own mailbox rows. Each kernel reports:

- cycles (the primary metric)
- net cycles: cycles minus the same build's `null` window
- instructions and cycles per instruction
- hardware stack, from the profiler
- soft stack, from the program's paint
- `fn_bytes`: the kernel function's code size
- `exec_fn_bytes`: the sized code it executed beyond the null kernel. For
  cc65 this is a lower bound, because runtime labels have no sizes.
- correctness: checksum against the host gcc oracle, and the program's own
  fail count

Results are deterministic: repeated runs give identical cycles. The window
cycles equal the mark-timestamp cycles in `bench.md` exactly. The `null`
kernel reads 612 cycles against 616 from the tap timestamps; the difference
is the boundary of the mark store.

**CI**: `benchmarks/thresholds.json` sets these limits:

- `cycles_pct` with a `min_cycles` floor: a cycle regression must exceed both
- `instructions_pct`: 0 means not checked
- `stack_bytes`: allowed hardware stack growth
- `fn_bytes`: allowed kernel size growth

`make benchmark-check` exits 1 on any regression or incorrect kernel; an
injected +1.07% on sieve/asm was caught. Accept intended changes with
`make benchmark-baseline`. `a2prof diff` applies the same idea to any two
profile summaries.

## 5. MCP

- `apple2_profile {program, start?, stop?, mem?, coverage?, top?}` runs the
  capture in its own MAME instance, so it needs no lease. It returns the
  summary trimmed to the top functions and opcodes, plus output paths.
- `apple2_benchmark {check?}` returns the results, and with `check` the
  regression verdict.
- `apple2_profile_diff {base, new}` compares two summaries. Its paths are
  confined to the repository.

Arguments are validated against fixed patterns before being passed to
`make`; this is tested in `internal/mcpserver`.

## 6. Validation

`apps/proftest/cycles.s` routines have analytic W65C02 cycle counts.
`internal/prof/prof_test.go` checks them against a frozen MAME capture
(`internal/prof/testdata/`):

| routine | exercises | expected | MAME / profiler |
|---|---|---:|---:|
| t_loop | taken / not-taken branches | 57 | 57 |
| t_absx | abs,X page cross +1 | 19 | 19 |
| t_rmw | INC abs,X (7); ASL abs,X without / with page cross | 30 | **31** (see below) |
| t_dec | decimal-mode ADC +1 | 17 | 17 |
| t_shift | LSR/ROL/ROR abs,X without page cross | 26 | **29** (see below) |
| t_brx | taken branch crossing a page (+2) | 12 | 12 |
| t_zpy | (zp),Y page cross +1 | 14 | 14 |
| t_outer / t_leaf | exclusive 12 / inclusive 20; leaf 8 | 12/20, 8 | 12/20, 8 |
| t_aux | code run from RAMWorks bank 3 (80STORE+PAGE2) | 8, context `aux.b03` | 8, `aux.b03` |
| t_irq / handler | VIA T1 interrupt: one interrupt, 7-cycle entry, handler 16 classed `irq` | yes | yes |

The interrupt path through the enhanced IIe ROM is modelled correctly:

1. The ROM at $C3FA switches in INTCXROM and saves state.
2. It reaches the user handler through `JMP ($03FE)`.
3. The handler's RTI returns into the ROM.
4. The ROM's `RTS` at $C4C0 jumps to a `STA SETSLOTCXROM; RTI` trampoline
   that it built on the stack at $01F1.
5. That trampoline's RTI returns to the interrupted loop. This is the only
   return that closes the interrupt frame; the other two are the 2 stack
   jumps in the test.

**Found: MAME timing deviation.** MAME 0.285 charges 7 cycles for
`ASL/LSR/ROL/ROR abs,X` ($1E/$5E/$3E/$7E) without a page crossing. All four
were measured (t_rmw, t_shift). The W65C02S datasheet gives 6 (+1 on a
crossing), and sim65's 65C02 core agrees (`OPC_65C02_1E`: `MEM_OP(ABSX)`
then `--Cycles`). MAME therefore over-counts by 1 per non-crossing
shift/rotate abs,X. This is unverified on a real NCR/GTE/Rockwell 65C02
(backlog H4).

**Timing audit across workloads**: the datasheet model and MAME agree on
every executed instruction outside that group. No other difference was
found in about 1.3 M instructions:

| program | instructions checked | instructions not modelled |
|---|---:|---:|
| bench-cc65 | 729,894 | 0 |
| bench-llvm | 243,079 | 0 |
| dhgr | 290,718 | 0 |
| text80 | 35,176 | 0 |
| hello-cc65 / hello-llvm | 1,837 / 2,545 | 0 |
| proftest | 4 differences (the shift group), the rest agree | 0 |

This covers ROM firmware, ProDOS, both compilers' runtimes and the asm
kernels, including page-crossing indexed reads.

**E8 answered: MAME vs simulator benchmark differences.** For sieve/asm,
`sim65 --trace` and the MAME profile were compared instruction by
instruction at the same offsets in the two builds. Every instruction's
timing agrees. The 1037-cycle difference comes entirely from layout:

- The sieve buffer is at $3891 on the Apple and $1848 in sim65, so
  `lda (ptr),Y` crosses a page 290 times against 144.
- The 16-bit end-pointer compare takes its high-byte-equal path 218 times
  against 115.
- A `bra` crosses a page only in the sim65 layout.

Cross-toolchain cycle comparisons are therefore only meaningful at equal
data alignment. Since E10, `bench_src`/`bench_dst` are page-aligned on
every target:

- LLVM-MOS and host gcc use `aligned(256)`.
- cc65 uses `apps/bench/asm/benchbuf.s` with linker configs derived from
  the pinned stock ones with `align = $100` on BSS
  (`build/cfg/*-a256.cfg`).

With the layouts matched, MAME net cycles are 0.02-1.1% below the
simulators for every kernel except str/asm (-2.4% of a 4 k-cycle kernel);
sieve/asm, previously +3%, is now -0.34%. The residual comes from two
sources: MAME's `null` window subtracts more probe floor than the
simulators' `cyc_start`/`cyc_stop` base, and code placement still differs,
which changes branch page crossings.

## 7. Limitations

- **Timing model**: the cycles are MAME's W65C02 timing, not real silicon:
  - Shift/rotate abs,X is over-counted by 1 (section 6); `timing_audit`
    lists every occurrence.
  - The audit does not model BBR/BBS, WAI/STP, or branches with offset 0;
    these are counted as `not_modelled`.
  - Accelerators and the IIe's stretched 65th cycle are not modelled in the
    cycle counts.
  - Converting cycles to time uses the average 1,021,800 Hz.
- **Dummy reads**: MAME performs the CPU's dummy bus reads, so watchpoints
  (and soft switches) see them, as on hardware. Access counts include them.
- **Tail calls** (`JMP func`) and other indirect jumps (`JMP (abs)`,
  `JMP (abs,X)`, RTS dispatch) create no frame:
  - The target's flat time is still attributed by symbol.
  - The stack shows the jumper's caller as the parent.
  - The jump target gets no call count.
- **Stack switching**: switches between stack pages (ALTZP/bank, i.e.
  maux processes) are handled per page. Switching S *within* one page,
  as A2osX tasks or coroutines on a shared page do, still mixes frames:
  a frame is unwound when S rises past its return S.
- **Memory map**:
  - $CFFF is not watched, so the $C800 owner is inferred from the last $Cn
    page executed.
  - The language card write-enable latch is approximated (only writes depend
    on it).
  - The RAMWorks bank (write-only) comes from a write tap tracked since
    boot; for `entry` starts it is passed through debugger variable
    `temp0`.
- **Symbols**:
  - ld65 `-Ln` labels are unsized: a label extends to the next symbol, up to
    4 KiB.
  - cc65 runtime labels are unsized, so cc65 `exec_fn_bytes` is a lower
    bound.
  - Data labels inside code ranges can capture time.
  - Firmware names come only from JSR/JMP targets that MAME names.
- **Coverage**:
  - Data embedded in code is decoded as instructions.
  - Only main-context symbols inside the given image are covered.
- **Memory statistics**: zero-page and RAM access statistics need `MEM=zp`
  or `MEM=all`, which are slower and give larger traces. The default
  watches I/O and the mark byte only. For large windows prefer
  `A2_PROFILE_MEM=io` + `-folded` (section 3): `zp` emits one trace line
  per zero-page access and reached ~2.4 GB at window 2 with no verdict
  after 30 minutes.
- **Annotation**: the annotated disassembly is the first one MAME printed
  for an address, which can be stale for self-modifying code. The opcode
  statistics are exact.
- **Trace size**: about 49 bytes per instruction, so bound captures with
  marks or done/entry.


## Stock NMOS A2TOP

`make a2top-profile` stages the production `$7000` monitor and a short
ROM BASIC CALL fixture on MAME 0.285 `apple2e`. The fixture verifies
CRC-16 and marks checksum, initial paint, steady field updates and
screen restoration separately. Use the pprof, assembly and JSON in
`build/prof/a2top`. These instruction measurements describe the
emulator. The [physical link report](hardware/physical-observability.md)
uses host wire captures and a separate hardware benchmark.

`make a2top-profile-baud` uses the same NMOS MAME fixture with the
optional baud-capable monitor. It measured 7,905 cycles across
22 display fields, with individual slices of 338–392 cycles.
At 19200 8N1 the ideal wire interval is about 532 emulated cycles
per byte. This profiles the renderer and checksum routines as
isolated pieces. The physical soak supplies the UART reliability
evidence. [Profile](../build/prof/a2top-baud/summary.json)

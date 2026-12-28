# tools/ -- lab dev tools

Source-only staging of the live HOST tools used by the Apple II Lab
coordination workflow (A2-1435, staged from
`~/wozix/tools/` at `bb3b5a7d` + local fixes).

These are **HOST** utilities: nothing here is linked into the guest, no
production guest/kernel bytes change, and no tool requires MAME, Docker or
serial hardware to build or self-test.

| Tool | What it is | Invocation |
|---|---|---|
| `a2emu65.c` | Cycle-accurate W65C02 + Enhanced //e Main/Aux RAM + Language Card banks + RamWorks host test runner (vrEmu6502 engine): `--load region:addr:file`, `--pc`, `--irq-at`, `--trace`, `--profile out.json\|out.pb.gz`, `--dump region:addr:len`, optional Mockingboard | `make` then `./a2emu65 --load main:0x4000:prog.bin --pc 0x4000` |
| `a2trace-sym.py` | Trace address annotator: auto-discovers Merlin32 `*_Output.txt`, ca65 `.lbl`, LF/LC page labels, LLVM-MOS `.map` under `--root` and resolves hex addresses or `--file` traces | `python3 a2trace-sym.py --root <worktree> $E154` or `--bin msh --file trace.log` |
| `a2sim65.py` | Fast pure-Python 65C02 micro-simulator for small snippets (MLI skips, multi-byte math, stack-wrap tests) in well under a second | `python3 a2sim65.py --load 0x4000:snippet.bin --pc 0x4000 --dump 0x0300:16` |
| `a2forth.py` | Bounded HOST 16-bit Forth reference interpreter/validator for the planned Apple II indirect-threaded port: core words, colon definitions, stack/arithmetic/control flow, 64 KiB memory model, deterministic step/stack/output/source/timeout limits, `--json`, and `--script` manifest validation | `python3 a2forth.py --json -e ': SQ DUP * ; 9 SQ .'` |
| `a2build-fast.sh` | Parallel warm builder for `apps/maux/*.c` LLVM-MOS targets (builds the shared SDK archive once, then links in parallel; `A2_BUILD_JOBS`/`A2_MAKE_JOBS` capped at nproc-4) | `bash a2build-fast.sh <worktree> [tool ...]` |
| `a2-seed-worktree` | Resolves and runs the repo's `scripts/seed-worktree.sh` for a worktree, falling back to the current checkout or the main lab checkout (`A2_SEED_SCRIPT` override) | `tools/a2-seed-worktree <worktree>` |
| `seed-worktree.sh` | Safe front end over the canonical `scripts/seed-worktree.sh`: seeds a fresh worktree with the standard git-ignored symlinks/copies (`toolchains/.install`, `third_party/src/maux-patched`, `third_party/src/sbase` when present) without clobbering existing files; `--check` is a write-nothing dry run, `--self-test` is the temp-dir test | `bash tools/seed-worktree.sh [--check] [--source DIR] <worktree>` |

## Build and install

Requirements: `cc` (GCC/clang), `zlib` headers, `python3` (3.8+).

```sh
make            # builds ./a2emu65 (deterministic flags, -Wall -Wextra)
make test       # build + run the full HOST self-test
make clean
```

There is no install target: the coordination workflow invokes the tools
from a checkout. To put the binary on `PATH`:

```sh
ln -sf "$PWD/a2emu65" ~/.local/bin/a2emu65
```

`a2trace-sym.py`, `a2sim65.py`, `a2build-fast.sh` and `a2-seed-worktree`
run directly from this directory (shebang + executable bit).

## Deterministic build

`make` compiles with a fixed flag set (no debug info, `-frandom-seed`,
`-ffile-prefix-map=$(CURDIR)=tools`) so two clean builds from different
directories are byte-identical; `make test` asserts this explicitly.
The vendored `vrEmu6502.c` carries the A2-4027 lab patch (deterministic
`calloc` + reset CPU/register state, fixing the `-Wmaybe-uninitialized`
warning on `vr6502->flags`); both objects build under the same
`-Wall -Wextra` flags with zero warnings.

## Self-test

`python3 test-local-tools.py` (also `make test`) runs on the HOST only,
writes exclusively under a fresh temp directory, and checks:

1. `a2emu65` builds twice in fresh temp copies of `tools/` with **zero
   warnings** and **byte-identical** binaries;
2. a deterministic 65C02 smoke program through `a2emu65` exercises the
   register file, main/aux RAM via `$C004`/`$C005`, the Language Card
   bank-1 write-enable via two `$C089` reads, and the exact halt state;
3. the same snippet through `a2sim65.py` agrees on HALT, registers and RAM;
4. `a2trace-sym.py --help` plus symbol annotation on a synthetic LLD `.map`
   and trace fixture (resolved + unknown addresses);
5. `bash -n` on the shell tools, `a2-seed-worktree`'s target/override
   resolution driven against a fake seed script (no real worktree touched),
   and `seed-worktree.sh --self-test` (temp-dir: `--check` writes nothing,
   seeding is idempotent, existing files are kept);
6. `git ls-files tools/` (and untracked-not-ignored candidates) contain no
   compiled binaries, `__pycache__`, `*.pyc`, `*.o` or `*.orig-bak`.

Exit status 0 = all checks PASS.

## a2stack.py — worst-case stack from call-graph info (A2-1884)

Max-cost call path over `-fcallgraph-info=su` `.ci` files; indirect calls
are flagged `UNMODELED` on stderr and add 0 B unless `--attach CALLER=CALLEE`
models the known target. `make test` also runs `test-a2stack.py` (fixture).

- **RP2350 (arm-none-eabi-gcc):** compile with `-fstack-usage
  -fcallgraph-info=su` (the pico CMake target does), then
  `python3 tools/a2stack.py --attach wpu_proto_feed.part.0=bridge_hook
  build/.../pico/CMakeFiles -- main`. `scripts/check-wpu-cross.sh` gates
  `__StackTop-__StackBottom` ≥ worst + `WPU_STACK_MARGIN` (default 1024)
  when `PICO_SDK_PATH` is set, else prints `WPU-ELF-STACK-SKIP`.
- **LLVM-MOS:** clang-based mos does not emit GCC `.ci`; feed it `.ci` from
  a compiler that does, and audit the soft stack and the 256-byte JSR stack
  separately (see the llvm-mos-optimization skill).

## a2forth.py — 16-bit Forth reference (A2-2154, hardened A2-2281)

Pure-host reference interpreter, validator and design oracle for the planned
Apple II / Wozix indirect-threaded Forth guest.  Models 16-bit cells
(wrapping arithmetic, little-endian memory at `DATA_START=0x8000`),
stack/arithmetic/comparison words, `VARIABLE`/`CONSTANT`, colon
definitions, `IF`/`ELSE`/`THEN`, `BEGIN` loops, `DO`/`LOOP` with `I`/`J`/
`LEAVE`, `EXIT`/`RECURSE`, and buffered text output.  A2-2281 hardens it
with fail-closed step/depth/stack/output/source limits, an optional
wall-clock timeout, deterministic `--json` results (success and error
state), and a `--script` JSON validator manifest (`a2forth-script-v1`).
`make -C tools test` and `scripts/test-trunk-ci.sh --host-only` run
`test-a2forth.py` (50 tests).  See `docs/a2forth.md` for the bounded
runner/validator contract and the guest memory map, dictionary layout,
and Wozix VFS I/O hooks.

## Vendored code

* `vendor/vrEmu6502/` -- Troy Schrapel's **vrEmu6502** 6502/65C02 emulator
  core, pinned at `aae98cb14386d832cb7357c99626520b6590bc24`
  (https://github.com/visrealm/vrEmu6502), MIT license (`LICENSE` included).
  Local lab patch A2-4027 (`calloc` + deterministic reset registers/flags)
  is documented in the vendor README and is an upstream candidate.
  Only `src/` is compiled; `test/` keeps upstream's test programs (text
  assembler sources + fixtures) for reference and is not built by the
  Makefile.
* `vendor/cp2/` -- **CiderPress II** by faddenSoft
  (https://github.com/fadden/CiderPress2). The vendor drop was binary-only,
  so only the documentation, the Apache-2.0 license text and the sample rc
  are versioned here; the .NET runtime binaries are intentionally not
  tracked (see `.gitignore`). Docs are CC BY-SA 4.0 per its `README.md`.

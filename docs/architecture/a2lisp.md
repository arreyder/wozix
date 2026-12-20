# a2lisp — minimal Lisp reference for a 64K-class guest (A2-2157)

Status: **HOST reference/design only**. No guest code, syscall, or ABI change.
The executable reference is `tools/a2lisp.py` (unit test oracle
`tools/test-a2lisp.py`, wired into `scripts/test-host-scripts.sh` and the
`scripts/test-trunk-ci.sh --host-only` gate).

## 1. Goal and non-goals

`a2lisp` is a deliberately tiny Lisp toy for the Fun & Demo track: a small
reader/evaluator with 16-bit fixnums, interned symbols, cons cells, lexical
closures and a bounded heap sized for a 64K-class 6502/65C02 guest. It is an
oracle for a future guest implementation, not a full Scheme/Common Lisp.

Supported values and forms:

- **Values:** signed 16-bit fixnums (`-32768..32767`, overflow is an error),
  interned symbols (ASCII case-insensitive, normalized uppercase, <=16
  characters), cons cells, and the constants `NIL` and `T`. Only `NIL` is
  false; `0`, `T` and cons cells are true. There are no strings, vectors,
  floats, characters, records, macros, `set!`, I/O or exceptions.
- **Reader:** whitespace; `;` comments to end of line; integers with optional
  leading `-`; symbols (letters, digits, `_ + - * / < > = ? ! % &`); proper
  lists `(...)`; dotted pairs `(a . b)`; quote shorthand `'x` -> `(quote x)`.
  `()` reads as `NIL`; `'` quotes the next form; `read` accepts one expression
  and rejects trailing input.
- **Special forms:** `quote`, `if` (2 or 3 args, lazy branches), `define`
  (variable or `(define (f args...) body...)` shorthand; binds in the current
  lexical environment; returns the defined symbol), `lambda` (fixed-arity
  closure with body sequence; lexical scope), `let` (parallel bindings
  evaluated in the outer environment, then body sequence; duplicate bindings
  rejected).
- **Primitives:**
  - Arithmetic: `(+ ...)` (0 args -> 0), `(* ...)` (0 args -> 1), `(- x
    [y...])` (unary negation or left fold), `(/ x y ...)` (>=2 args, integer
    division truncating toward zero; divide by zero is an error). Every
    intermediate/final result is range-checked as a 16-bit fixnum.
  - Comparisons: `(= a b)`, `<`, `<=`, `>`, `>=` on two integers -> `T` or
    `NIL` (type/arity errors otherwise).
  - Lists/predicates: `(cons a b)`, `(car c)`/`(cdr c)` (cons required),
    `(list ...)` (proper list, `()` -> `NIL`), `(null? x)`/`(not x)` (`T`
    iff `NIL`), `(eq? a b)` (integers by value, symbols by name, cons and
    closures by identity).
- **Evaluation:** lexical scoping; procedure calls evaluate operator then
  arguments left-to-right; closures capture their defining environment;
  recursion works via top-level `define`; there is no tail-call optimization
  and no garbage collector in the reference. Errors raise `LispError`
  (unbound symbol, bad type/arity, improper list in call position, non-callable
  operator, overflow, div-by-zero, heap/symbol/depth limit).

## 2. 64K-class heap sizing limits

Concrete, enforced limits (also exported as module constants):

| Constant | Value | 64K-class rationale |
|---|---:|---|
| `CELL_BYTES` | 4 | one cons cell = two 16-bit references (`car`, `cdr`) |
| `HEAP_MAX_CELLS` | 8192 | monotonic cons arena; 32 KiB (`HEAP_BYTES`) = half the 64 KiB address map, leaving 32 KiB for code, symbols, stack, and Apple II I/O/softswitches |
| `MAX_SYMBOLS` | 256 | interned symbol table cap (NIL/T, special forms and builtins included) |
| `MAX_SYMBOL_LEN` | 16 | symbol-name byte limit |
| `MAX_EVAL_DEPTH` | 128 | evaluator recursion and reader-nesting cap (guest stack guard) |
| `FIXNUM_MIN/MAX` | -32768/32767 | signed 16-bit two's-complement arithmetic, fail closed on overflow |

The reference counts **every** cons allocation against the heap, including
reader-created list structure and quoted data, so exhaustion is deterministic
and testable; a guest compiler can place quoted constants outside the runtime
arena, but must enforce the same 4-byte cell / 8,192-cell runtime ceiling.
Cons exhaustion (`heap_cells >= heap_max_cells`), the symbol table limit and
the nesting limit all fail closed with `LispError`. `read()` and the read phase
of `run()` are transactional: a reader/validation error restores the heap
counter and symbol table. Bulk `(list ...)` allocation preflights capacity so
it allocates all cells or none, while individual cons allocations check before
incrementing. The reference has no GC; a guest may add mark-sweep over the same
4-byte cell arena later, and the host reference answers whether a program fits
without one. `Interpreter(heap_max_cells=N)` accepts a smaller cap (`1..8192`)
for exhaustion tests; the default is `HEAP_MAX_CELLS`.

## 3. Host reference API and CLI

`tools/a2lisp.py` is stdlib-only Python 3. Public names: `LispError`,
`Symbol`, `Cons`, `Interpreter`, `to_string`, `NIL`, `T`, and the limit
constants above.

- `Interpreter(heap_max_cells=HEAP_MAX_CELLS)` creates a fresh global
  environment and symbol table with builtins installed.
- `read(text)` reads exactly one form (strict trailing-input check, requires a
  `str`); `eval(expr, env=None)` evaluates an already-read value (integer
  arguments must fit the signed 16-bit fixnum range); `run(text)` reads and
  evaluates all top-level forms in order and returns the last result (`NIL` for
  empty input, requires a `str`). Reader errors roll back heap/symbol state.
- `heap_cells`, `heap_max_cells`, `symbol_count` expose allocation state.
- `to_string(value)` is the canonical printer: integers decimal, symbols
  uppercase (`NIL`/`T`), proper lists `(1 2)`, dotted pairs `(1 . 2)`, nested
  lists, quote expanded to `(QUOTE ...)`, closures as `#<lambda>`.

CLI:

```sh
python3 -I -B tools/a2lisp.py '(+ 1 2)'              # prints 3
python3 -I -B tools/a2lisp.py '(define (sq x) (* x x))' '(sq 9)'  # 81
echo "(define x 5) x" | python3 -I -B tools/a2lisp.py
python3 -I -B tools/a2lisp.py --json '(+ 1 2)'       # compact JSON result
```

The CLI joins positional program arguments with spaces (or reads stdin when
none), evaluates all forms and prints the final value with `to_string`.
Reader/eval/limit failures print `a2lisp: <message>` to stderr and exit `2`;
success exits `0`.

`--json` emits one compact, key-sorted JSON object on stdout:
`{"status":"ok","result":"<to_string>","heap_cells":N,
"heap_max_cells":N,"symbol_count":N}`. Runtime/reader/stdin-decode failures
emit `{"error":"..."}` on stderr with empty stdout and exit `2` (argparse CLI
usage errors remain plain text). Input must be a string, oversized integer
tokens are reported as fixnum range errors with a bounded message, and
`eval()` rejects out-of-range Python integers.

## 4. Proven / Tested / Trusted / Out of scope

- **Proven (HOST):** `tools/test-a2lisp.py` exercises reader atoms/quotes/
  dotted pairs/comments/printer, reader/parser errors, non-string input,
  oversized integer tokens, transactional read/run error rollback, fixnum
  range/overflow and `eval()` fixnum validation, arithmetic/comparison/div-
  truncation semantics, cons/list/predicate primitives, atomic `list` heap
  exhaustion, quote/if laziness/define/lambda/let lexical scoping and
  closures, recursive programs, heap/symbol/depth limits, error/arity
  behavior, and CLI expression/stdin/error/`--json` paths.
- **Trusted:** host Python 3 is the reference; no guest interpreter, heap
  data structures, or MAME boot was implemented/run (HOST-only task, 0 boots).
- **Out of scope:** guest C/ASM interpreter or bytecode compiler, Wozix VFS/IO
  bindings, strings/vectors/macros/set!/exceptions/tail-call optimization/GC,
  performance tuning, and card/flashing work.

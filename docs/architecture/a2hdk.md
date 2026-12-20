# a2hdk — HDK device register schema host reference (A2-2173)

Status: **HOST reference/design only**. No guest, kernel, syscall, or ABI
change, no sockets, no hardware. The executable reference is `tools/a2hdk.py`
(validator/emitters, `tools/test-a2hdk.py`, 56 tests) plus
`tools/a2hdk-run.py` (pure-Python register model and conformance-case runner,
`tools/test-a2hdk-runner.py`, 44 tests), with one example description
`tools/a2hdk-example.json`. Both suites run in `scripts/test-trunk-ci.sh
--host-only` and `scripts/test-host-scripts.sh`; all tests are HOST-only.

This is the minimal executable delta of the Wozix Hardware Development Kit
(GitHub issue #11), package **HDK-P1 "Declarative register schema"** and the
"one harmless test-peripheral interface" vertical slice. The planning
roadmap is the parked A2-1264 branch (`d38ece3b` on
`feat/a2-1264-plan11-hdk-doc`); this note does not replace or fork that
plan — it adds the piece the trunk does not have.

## 1. Goal and non-goals

A card developer describes one device once, in JSON, and gets the four
artifacts stage 0-2 of the HDK bring-up path needs, deterministically:

```sh
python3 -I -B tools/a2hdk.py --schema tools/a2hdk-example.json --check
python3 -I -B tools/a2hdk.py --schema tools/a2hdk-example.json --emit c|asm|map|cases
python3 -I -B tools/a2hdk.py --schema tools/a2hdk-example.json --emit-all DIR
python3 -I -B tools/a2hdk.py --json --schema tools/a2hdk-example.json --check
```

- **Goal:** one versioned, validated description is the single source for
  C and ca65/llvm-mos register definitions, a reviewable Markdown register
  map, and a conformance case list with negative controls, so the schema
  and the code cannot drift silently.
- **Non-goals (intentionally):** no HDL/MCU/emulator scaffolding, no
  generated driver skeletons, no runtime register access, no bus probing,
  no sockets, no hardware, no MAME. Behavior is authored separately; this
  tool never performs an MMIO read or write.
- The output is plain text with a fixed byte order (register order, hex
  case, 2-space JSON indent), so diffs are stable and a regeneration check
  is meaningful.

## 2. Schema `a2hdk-device/1`

```json
{
  "schema": "a2hdk-device/1",
  "device": {"name": "sb-test", "title": "HDK scratch/timer test peripheral",
             "evidence": "HOST", "model": "os/maux/a2boot/test/sim.c"},
  "window": {"base": "$C080", "span": 16, "slot": 4},
  "registers": [
    {"name": "ID", "offset": 0, "width": 1, "access": "ro", "reset": "$A5"},
    {"name": "CTRL", "offset": 1, "width": 1, "access": "rw", "reset": 0,
     "fields": [{"name": "ENABLE", "lsb": 0, "width": 1},
                {"name": "MODE", "lsb": 4, "width": 2}]},
    {"name": "STROBE", "offset": 2, "width": 1, "access": "wo",
     "side_effects": {"write": ["start"]}}
  ]
}
```

Integers accept JSON numbers or the lab's conventional strings (`$C080`,
`0xC080`, `C080` interpreted as hex; bare digits as decimal). Malformed
string forms (empty prefixes, signs, underscores, or embedded whitespace)
and JSON booleans are rejected. JSON files with duplicate object keys or
invalid UTF-8 are rejected, and unknown keys are errors at every schema
level (top, device, window, register, field) so typos cannot silently
disable validation. Validation is fail-closed at every level; the first
error is reported as `a2hdk: <context>: <reason>` and exits `2`.

| Level | Rule |
|---|---|
| top | `schema` is exactly `a2hdk-device/1`; only known keys allowed |
| device | `name` is a lowercase slug (`[a-z][a-z0-9-]*`), `title` required, single-line printable and comment-safe (no `*/`); `evidence` is `HOST`/`EMU`/`PHYSICAL`; optional `model` must be a single-line printable string |
| window | `base` inside the `$C000-$CFFF` MMIO page and `base + span <= $D000`; `span` 1..256; `slot` 1..7 when present; only known keys allowed |
| register | `name` is `[A-Z][A-Z0-9_]*` and unique; `offset` in `0..span-1` and `offset + width <= span`; `width` 1 or 2; `access` one of `ro`, `wo`, `rw`, `rw1c`; `reset` fits the width and is required unless `access` is `wo`; no two registers overlap in bytes; `desc` is single-line printable; explicit `null` for `fields`/`side_effects` is rejected; only known keys allowed |
| fields | `lsb`/`width` inside the register, field masks do not overlap, names unique and uppercase; only known keys allowed |
| side effects | keys are `read`/`write`, values are non-empty lists of unique names matching `[A-Za-z][A-Za-z0-9_-]*`; a side-effecting read is annotated, never probed |
| order | registers are normalized to `(offset, name)` order, so input order cannot change any emission |

## 3. Emissions

| Mode | File | Contents |
|---|---|---|
| `--emit c` | `a2hdk-<name>.h` | include guard, window base/span/slot, one `#define` per register (`PREFIX_NAME (PREFIX_WINDOW_BASE + 0xNNu)`), field mask and shift defines, side-effect comments |
| `--emit asm` | `a2hdk-<name>.inc` | ca65/llvm-mos `=` defines with the same addresses and masks |
| `--emit map` | `a2hdk-<name>.md` | Markdown register table: offset, absolute `$C0xx`, name, width, access, reset, side effects, bit fields |
| `--emit cases` | `a2hdk-<name>.cases.json` | `a2hdk-cases/1` document: `read_reset`, `write_readback`, `write_ignored` (ro), `read_undefined` (wo), `field_mask`, and annotated `side_effect` cases, plus `negative_controls` |
| `--emit-all DIR` | all four | writes the canonical file names (creating parents) |

The case list is the HDK-P1 acceptance shape: each readable register gets a
reset read with an exact expected value; each writable register a
round-trip; read-only registers assert writes are ignored; write-only
registers deliberately generate **no** read expectation; fields generate
mask cases for writable registers; and side-effecting accesses appear only
as named, annotated cases. Negative controls flip one field at a time
(`reset_mismatch` uses `reset ^ 1`; `alias_mismatch` moves the address by
one byte) so a model that is wrong by one bit or one byte must fail the
conformance run.

For `rw1c` (write-1-to-clear), emitted cases follow hardware semantics:
field-mask cases run before the clear-all write while reset bits are still
present and expect the already-cleared state (`state & ~field.mask`); the
`write_readback` case then writes the remaining set bits and expects `0`.
Write-only registers with fields use the runner's shadow readback for
`field_mask`; their normal `read_undefined` case still asserts that a
normal read is undefined.

`emit_all()` (and therefore `--emit-all`) is deterministic: two runs into
two directories produce byte-identical files, which is what the tests
assert.

`--json` keeps stdout machine-readable for automation: default/`--check`
prints `{schema,status,device,window,registers}`, `--emit FORMAT` prints
`{schema,status,device,format,filename,content}`, and `--emit-all DIR`
prints `{schema,status,device,directory,files}`. Schema/load/write errors
under `--json` emit `{"error": ...}` on stderr and exit `2` (CLI usage
and argparse errors remain plain text).

## 4. Conformance runner `a2hdk-run.py`

`tools/a2hdk-run.py` executes an `a2hdk-cases/1` document against an
in-memory byte-accurate register model built from the same schema (pure
stdlib; no hardware, sockets, or guest):

```sh
python3 -I -B tools/a2hdk.py --schema tools/a2hdk-example.json --emit cases \
  | python3 -I -B tools/a2hdk-run.py --schema tools/a2hdk-example.json --cases -
python3 -I -B tools/a2hdk-run.py --schema tools/a2hdk-example.json \
  --cases cases.json --json [--mutate reset:REG|offset:REG]
```

- **Model semantics:** one window bytearray per run; little-endian width-2
  registers; `ro` writes ignored; `rw` replaces whole cells; `rw1c` clears
  bits written as 1; `wo` writes go to shadow cells readable only by runner
  checks and normal reads raise `UndefinedRead`; unmapped bytes also raise
  `UndefinedRead`; declared side effects record on every matching read/write
  access, including before a write-only read raises.
- **Execution:** cases run in emitted order against one persistent model
  (reset once), followed by negative controls. `RunReport` records per-case
  `pass`/`fail` detail and per-control `detected`/`undetected`/
  `undetectable`; `undetectable` write-only reset controls do not fail the
  run, every other failure does. Bad schema/cases JSON exits `2`; a non-OK
  report exits `1`.
- **Strict validation (A2-2477):** cases JSON rejects duplicate keys, invalid
  UTF-8, unknown top-level keys, non-object `device`/`window`, empty `cases`,
  malformed integer forms (same parser as the schema; underscores/signs are
  rejected), out-of-range `expect`/`value` (no silent masking), non-string
  register/field names, and mismatched device name/window base/span. `rw1c`
  field-mask expectations must clear their field bits; write-only field-mask
  cases use shadow readback. Malformed negative-control `expect_fail_with`
  yields an `undetected` control instead of a traceback.
- **Wiring/tests:** `tools/test-a2hdk-runner.py` (44 tests) covers model
  access semantics, all case kinds, generated rw1c/wo cases, strict
  validation, negative-control statuses, CLI exit codes 0/1/2, stdin
  pipeline, and deterministic JSON. Both HDK suites are wired into trunk CI
  `--host-only` and `scripts/test-host-scripts.sh`.

## 5. Relationship to existing HDK work (delta analysis, 2026-12-20)

The trunk already carries the adjacent pieces the issue's first action
asked to survey: `docs/architecture/a2hid.md` (CH9329 host reference,
A2-2164), the A2MON/MCP control plane, `a2test`/`harness.lua`, `sim.c`,
ROCK, and the SDK/device-ABI budgets. `git log --all --grep=HDK` finds one
artifact: **`d38ece3b`** ("A2-1264: Wozix HDK roadmap (PLAN-11)") on
`feat/a2-1264-plan11-hdk-doc`, **not merged to main**. At the A2-2173
pickup there was no register-schema tooling in `tools/` or `scripts/`.

So the missing delta added here is narrow: the **executable** half of
HDK-P1 (validate a schema, generate the definitions and the conformance
cases, with negative controls) and its host-scripts wiring. The
conformance runner (`tools/a2hdk-run.py`, A2-2421) and its strict
validation/rw1c/wo hardening (A2-2477) sit on top of this schema without
changing the wire or guest scope. The parked roadmap keeps the product
direction, asset inventory, safety boundaries and queue position; when it
is folded, this tool becomes the first vertical slice it references rather
than a competing document.

## 6. Proven / Tested / Trusted / Out of scope

- **Proven (HOST):** `tools/test-a2hdk.py` — 56 tests: validation of every
  schema level, unknown-key and explicit-null rejection, safe side-effect names,
  integer forms (including malformed strings and boolean rejection), duplicate
  JSON key/UTF-8/bad-path errors, and the `$C000-$CFFF` window arithmetic,
  register/field overlap and bounds, sorted normalization, all four emitters
  and their exact structure, case-list rules per access mode (including
  `rw1c` clear semantics and write-only field-mask emission), negative
  controls, `--emit-all` determinism into two directories, and CLI exit codes
  (`0` ok, `2` error) including `--json` summaries, emissions and errors.
  `tools/test-a2hdk-runner.py` — 44 tests: model access semantics, generated
  rw1c/wo self-consistency, strict cases/control validation, negative-control
  `detected`/`undetected`/`undetectable` statuses, CLI exit codes 0/1/2, stdin
  pipeline, and deterministic JSON.
- **Tested:** both suites run standalone with identical results and are wired
  into `scripts/test-trunk-ci.sh --host-only` and
  `scripts/test-host-scripts.sh`; `git diff --check`, the tmp-guard/hygiene
  scripts, and the host-scripts wiring.
- **Trusted:** the schema is the single source of truth only as far as the
  emitted files are regenerated; the conformance runner proves generator/model
  agreement on the schema contract, not silicon, firmware, or guest
  conformance. No model, firmware, emulator, or hardware was executed. The
  example `sb-test` device is fictional (no card exists).
- **Out of scope:** RTL/MCU/emulator scaffolding, driver skeletons,
  runtime access or probing, C struct bitfield layouts, slot-map conflict
  arbitration, real-card/guest conformance, and any physical qualification.

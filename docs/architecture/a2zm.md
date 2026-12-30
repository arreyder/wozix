# a2zm — minimal Z-machine v3 host reference for a 64K-class guest (A2-2163, A2-2286)

Status: **HOST reference/design only**. No guest code, syscall, ABI, or
canonical-worktree change. The executable reference is `tools/a2zm.py`
(unit test oracle `tools/test-a2zm.py`, wired into
`scripts/test-host-scripts.sh` and the `scripts/test-trunk-ci.sh --host-only`
Zork host gate). Every test story is tiny and synthesized by the test file
itself; no Infocom/Zork or other copyrighted story data is used or required.

## 1. Goal and non-goals

`a2zm` is a deliberately small Version 3 Z-machine interpreter for the Fun &
Demo track. It validates a story image, executes a bounded core instruction
subset, and buffers text output. It is an oracle for a future 65C02 guest
implementation, not a full Infocom-compatible interpreter.

Supported core:

- Version 3 story/header validation and 64 KiB-class dynamic/static/high
  memory model with read-only static/high memory.
- 16-bit stack, local/global variables, routine calls/returns, branches,
  jumps, signed/unsigned arithmetic, bitwise logic.
- Z-text decoding: A0/A1/A2 alphabets, 96-entry abbreviation table, inline
  `print`/`print_ret` strings, `print_addr`, `print_paddr`, `print_char`,
  `print_num`, `print_obj`.
- Version 3 object table: 31 attribute bits/object (0..31), parent/sibling/
  child tree, properties 1..31 (1..8 bytes each), short-name printing.
- Byte/word array access (`loadb`, `loadw`, `storeb`, `storew`).
- `sread` line input with Version 3 dictionary tokenization and parse buffer,
  fed either from an explicit host input sequence or stdin at the CLI.
- Deterministic seedable `random`, `verify`, `restart`, text-only screen ops,
  `quit`.
- Host-backed Version 3 `save`/`restore` (0OP 5/6) snapshots
  (`MemorySaveStore`/`FileSaveStore`, CLI `--save-file`), a strict story
  header/layout validator (`validate_story`, CLI `--validate`), and a
  deterministic headless transcript CLI (`--json`, `--input-file`).

Deliberately out of scope (strict `ZmError`, never a silent success):

- Versions other than 3, stories over 64 KiB, any writes to static/high
  memory, malformed headers/tables/text/objects/properties/dictionaries.
- Standard Infocom binary save files, interactive save prompts/multiple
  slots, and `save`/`restore` without configured host save storage (both
  raise strict `ZmError`); sound, timers, input/output streams,
  status-line rendering, cursor/screen formatting, and all Version 4+
  opcodes/forms (including `call_1s`, `call_vs2`, `erase_window`, ...).
- Z-machine `sread` truncation of overlong input: the strict reference
  rejects a line that exceeds the text-buffer maximum instead of silently
  truncating it. `put_prop` on a property longer than 2 bytes is also a
  strict error; `get_prop` on a longer v3 property returns its leading word
  (use `get_prop_addr`/`get_prop_len` for the full byte string).
- No full-screen status line: `show_status`, `split_window`, and `set_window`
  (0/1 validated) are accepted text-only no-ops.

## 2. 64K-class memory budget

A Version 3 story is byte-addressed with 16-bit direct addresses; packed
addresses multiply by 2 in Version 3, so the original format can theoretically
address 128 KiB. `a2zm` targets a **64K-class** guest and enforces a hard
64 KiB story budget instead:

| Limit | Value | Meaning |
|---|---:|---|
| `MAX_STORY_BYTES` | 65536 | whole story image, even length, >= 64-byte header |
| `HEADER_SIZE` | 64 | Version 3 header |
| `MAX_STACK` | 1024 cells | 16-bit evaluation stack = 2 KiB |
| `MAX_CALL_DEPTH` | 64 | active routines including top-level main (~2 KiB max locals: 15 words/frame) |
| `MAX_TEXT_DEPTH` | 16 | nested abbreviation expansion depth |
| `MAX_TEXT_CHARS` | 65536 | decoded single-string text cap (64 KiB) |
| `MAX_OUTPUT_CHARS` | 65536 | captured host reference output cap (64 KiB) |
| `MAX_STEPS` | 100000 | default deterministic instruction guard (`--max-steps`) |

The host reference stores the story in a Python `bytearray` and keeps a copy
of the initial image for `restart`/`verify`. A future guest can keep the
read-only image in a 64 KiB RAMWorks bank or LC overlay, with a small VM state
(2 KiB stack, <=2 KiB locals, zero page pointers/PC/globals pointer) in main
memory, and stream output/text through the existing Wozix VFS/terminal hooks
instead of buffering 64 KiB. The strict limits above keep the VM state
bounded and make an overrun deterministic rather than corrupting guest RAM.

## 3. Story header and memory model

All header words are big-endian. Fields used by the reference:

| Offset | Field | Validation |
|---:|---|---|
| `0x00` | version | must be `3` |
| `0x04` | base of high memory | `0x40 <= static_base <= high_base <= story_len` |
| `0x06` | initial PC | `high_base <= initial_pc < story_len` |
| `0x08` | dictionary | header and entry area valid; entry area ends exactly at `static_base` |
| `0x0A` | object table | defaults 62 bytes in writable dynamic memory (`+62 <= static_base`) |
| `0x0C` | globals table | 240 words (480 bytes) in writable dynamic memory (`+480 <= static_base`) |
| `0x0E` | base of static memory | end of writable memory; `>= 0x40`, `<= high_base` |
| `0x18` | abbreviations table | `0` allowed, or 192 bytes in bounds |
| `0x1A` | file length | must equal `story_len / 2` in Version 3 2-byte units |
| `0x1C` | checksum | used by `verify` (sum of bytes from `0x40` to end, mod 65536) |
| `0x20/0x21` | screen height/width | not interpreted by the text-only reference |

Memory rules:

- **Dynamic memory** is `[0, static_base)` and is writable (including headers
  and object/globals/dictionary storage when below `static_base`).
- **Static + high memory** is `[static_base, story_len)` and is read-only;
  every write (including `storew`/`storeb`/`put_prop`/attribute/tree writes)
  to an address `>= static_base` raises `ZmError`.
- Every byte/word read or write is bounds-checked against `story_len`.
- Version 3 packed addresses are word addresses: byte address = `value * 2`.
  Routines called with packed address 0 immediately return 0 without pushing
  a frame; other routine addresses must be even, in high memory, and point to
  a valid routine header (`nlocals 0..15`, 2-byte initial locals, then code).
- Routine locals are initialized from the routine header's 2-byte words;
  call arguments then overwrite locals 1..n (extra arguments are ignored,
  missing locals keep header values).
- Local variable 0 is the stack; it is readable via `push`/`pull` only.
  Storing to variable 0 discards the value. Reading variable 0 as an operand
  is a strict error. Variables 1..15 are current-frame locals; 16..255 index
  the 240-word globals table.
- `call` pushes a frame (call depth limit), `ret`/`rtrue`/`rfalse`/
  `ret_popped` and branch offsets 0/1 return and store into the caller's
  store byte. Returning from top-level main ends execution normally.

## 4. Strict errors and CLI exit codes

All validation/runtime failures raise `a2zm.ZmError` with a descriptive
message. Examples: unsupported version/opcode, story > 64 KiB or odd length,
header/layout mismatch, dictionary not ending at static base, write to
read-only memory, stack under/overflow, call depth, invalid object/property,
missing/read-only dictionary/abbreviation table, malformed Z-text or
abbreviation recursion, division by zero, step limit, output/text limits,
invalid input character/EOF/oversized line, and malformed/mismatched save
snapshots.

`tools/a2zm.py` CLI:
```
python3 tools/a2zm.py STORY [--input TEXT | --input-file FILE]
                      [--seed N] [--max-steps N] [--save-file FILE]
                      [--json] [--validate]
```
- `--input TEXT`: newline-separated lines supplied to `sread`;
  `--input-file FILE` reads lines from a UTF-8 file instead. Without either,
  `sread` lazily reads stdin (EOF is a strict `ZmError`).
- `--seed`: deterministic PRNG seed (default `0xA2`). `random n>0` returns a
  value in `1..n`; `random -n` reseeds with `n` and returns 0; `random 0`
  reseeds with the deterministic default seed and returns 0.
- `--max-steps`: positive instruction guard (default `100000`).
- `--save-file FILE`: configure a single-slot `FileSaveStore` for host-backed
  `save`/`restore`; without it those opcodes raise strict `ZmError`.
- `--json`: on success print one deterministic `a2zm-transcript-v1` JSON
  transcript object instead of raw output.
- `--validate`: do not run; validate header/layout and print one deterministic
  `a2zm-story-v1` JSON summary. Structural errors are exit 1; a checksum
  mismatch remains structurally valid and is reported as
  `checksum_valid: false` (the `verify` opcode branches on it at runtime).

Exit codes are fixed:

| Code | Meaning |
|---:|---|
| `0` | normal story end (`quit`, top-level return) or valid `--validate` |
| `1` | `ZmError` runtime/strict/unsupported error or invalid story; stderr |
| `2` | CLI usage error or story/input-file open/read I/O error |

Buffered output (or JSON) is written to stdout only on success (code 0);
stderr always uses `a2zm: ...` on errors.

### Story validator (`a2zm-story-v1`)

`validate_story(story)` runs the same strict header/dictionary checks as
`Interpreter` and returns fixed keys (sorted-key JSON at the CLI): `format`,
`valid`, `version`, `story_bytes`, `file_length_words`, `checksum_stored`,
`checksum_computed`, `checksum_valid`, `high_memory_base`, `initial_pc`,
`dictionary_addr`, `dictionary_separators`, `dictionary_entry_len`,
`dictionary_entries`, `object_table_addr`, `globals_table_addr`,
`static_base`, `abbreviations_addr`, `dynamic_bytes`, `read_only_bytes`.

### Save states and JSON transcripts

A host save snapshot (`snapshot_state()` / `restore_state()`,
`a2zm-save-v1`) is deterministic JSON containing `format`, `version`,
`story_sha256`, `pc`, `halted`, base64 dynamic memory `[0, static_base)`,
`stack`, call `frames` (`locals`, `return_pc`, `result_var`), deterministic
`rng_state`, and `default_seed`. Restore validates every field, the 16-bit
stack/frame/value bounds, call-depth caps and story SHA-256, raising strict
`ZmError` on malformed or cross-story snapshots. Output and input position
stay live across restore; the cumulative instruction counter is not
restored, so restore cannot evade `--max-steps`.

With save storage configured, `save` (0OP 5) applies its success branch
(condition true), then snapshots the resulting state (the saved PC includes
that branch outcome) and increments `saves`. `restore` (0OP 6) loads the
snapshot and resumes at its saved PC (ignoring restore's own branch on
success); if the single slot is missing, it branches on failure (condition
true) and increments `restore_failures`.
Corrupt JSON, I/O errors or invalid/mismatched snapshots are strict `ZmError`;
write failures are strict `ZmError`. `MemorySaveStore` keeps one JSON-cloned
in-memory slot; `FileSaveStore` writes pretty-printed sorted-key JSON
atomically in the destination directory.

The CLI `--json` transcript (`a2zm-transcript-v1`) has fixed keys: `format`,
`status:"ok"`, `story` (the validator summary), `seed`, consumed `input`
lines, `steps`, `pc`, `halted`, `output`, `output_sha256`, `saves`,
`restores`, `restore_failures`. Documents are emitted with sorted keys,
2-space indent and a trailing newline, so identical stories+inputs produce
byte-identical transcripts regardless of whether input came from `--input`,
`--input-file` or stdin.

## 5. Text encoding

Text is a sequence of big-endian 16-bit words, 3 Z-characters per word:
bits 14-10, 9-5, 4-0. The top bit (`0x8000`) of the final word marks the end;
all three z-chars of the final word are processed (padding uses shift code 5).

Alphabets (26 characters, indexed by z-char 6..31):

- A0: `abcdefghijklmnopqrstuvwxyz`
- A1: `ABCDEFGHIJKLMNOPQRSTUVWXYZ`
- A2: `" \n0123456789.,!?_#'\"/\\-:()"`

Decoding: z-char 0 = space; z-chars 1,2,3 start an abbreviation group (next
z-char selects 32 entries; index `(zchar-1)*32 + next`, 0..95, table entry is
a word address multiplied by 2 in Version 3); 4 shifts the next alphabet
character to A1; 5 shifts it to A2; 6..31 prints `alphabet[z-6]` and resets
the shift. Abbreviation recursion is bounded to depth 16; decoded text length
is bounded to 64 KiB per string.

`print` (0OP 2) and `print_ret` (0OP 3) decode inline text immediately after
the opcode byte. `print_ret` also emits newline and returns true (1).
`print_addr` decodes a direct byte address; `print_paddr` decodes a packed
word address (`operand * 2`). `print_char` emits a byte (`13` maps to
newline); `print_num` prints a signed 16-bit decimal number. `encode_ztext`
and `decode_ztext` are exported helpers for host tests/story synthesis;
`encode_ztext` supports ASCII letters, spaces, A2 punctuation/digits and
newlines, with end bit set on the last word.

## 6. Instruction encoding and supported opcodes

Instruction forms:

- **Long form 2OP** (first byte `0 t1 t2 ooooo`, bit7=0): two operands, each
  small constant (type bit 0, one byte) or variable (type bit 1, one byte
  variable number).
- **Short form** (first byte `10 tt oooo`): `tt=00` large constant (2-byte
  operand), `tt=01` small constant (1 byte), `tt=10` variable (1 byte),
  `tt=11` 0OP (no operands, opcode in low 4 bits).
- **Variable form** (first byte `11 f ooooo`, `f=0` 2OP variable, `f=1` VAR):
  one byte of 2-bit operand types, 2 bits per operand, up to 4 operands:
  `00` large constant (2 bytes), `01` small constant (1 byte), `10` variable
  (1 byte variable number), `11` omitted (must be trailing). VAR opcode 0x00
  (`call`) takes routine packed address + up to 3 arguments.
- After operands, a **store byte** follows if the opcode stores a result
  (0 = discard, 1..15 local, 16..255 global). **Branch data** follows after
  the store byte when an opcode branches: first byte bit7 = branch on true,
  bit6 = 1 means a 6-bit unsigned offset (low 6 bits), bit6 = 0 means a
  signed 14-bit offset in bits 5-0 of that byte and the next byte. Branch
  target = address after branch data + offset - 2; offset 0 returns false,
  offset 1 returns true.

Supported Version 3 opcodes:

- **0OP:** `rtrue`(0), `rfalse`(1), `print`(2), `print_ret`(3), `nop`(4),
  `restart`(7), `ret_popped`(8), `pop`(9), `quit`(10), `new_line`(11),
  `show_status`(12, no-op), `verify`(13, branch). `save`(5, branch on
  success) and `restore`(6, branch on failure) require configured host save
  storage; without it they and unknown 0OP are strict errors.
- **1OP:** `jz`(0, branch), `get_sibling`(1, store+branch), `get_child`(2,
  store+branch), `get_parent`(3, store), `get_prop_len`(4, store), `inc`(5),
  `dec`(6), `print_addr`(7), `remove_obj`(9), `print_obj`(10), `ret`(11),
  `jump`(12, signed word offset: target = after-operands + offset - 2),
  `print_paddr`(13), `load`(14, store), `not`(15, store). `call_1s`(8) and
  unknown 1OP are strict errors.
- **2OP (long or variable form):** `je`(1, branch; variable form accepts
  2..4 operands), `jl`(2, signed branch), `jg`(3, signed branch),
  `dec_chk`(4, branch), `inc_chk`(5, branch), `jin`(6, direct parent
  branch), `test`(7, branch if `(a & b) == b`), `or`(8, store), `and`(9,
  store), `test_attr`(10, branch), `set_attr`(11), `clear_attr`(12),
  `store`(13, variable,value), `insert_obj`(14), `loadw`(15, store),
  `loadb`(16, store), `get_prop`(17, store), `get_prop_addr`(18, store),
  `get_next_prop`(19, store), `add`(20), `sub`(21), `mul`(22), `div`(23),
  `mod`(24). 2OP 25+ are v4+ and strict errors.
- **VAR:** `call`(0, store), `storew`(1), `storeb`(2), `put_prop`(3),
  `sread`(4), `print_char`(5), `print_num`(6), `random`(7, store), `push`(8),
  `pull`(9), `split_window`(10, no-op), `set_window`(11, window 0/1, no-op).
  VAR 12+ are v4+ and strict errors.

Arithmetic is 16-bit wrapping for add/sub/mul; `div`/`mod` are signed
(operands and results as signed 16-bit, division truncating toward zero),
with division by zero a strict error. `loadw`/`storew` address `base + 2*index`
with unsigned 16-bit index; `loadb`/`storeb` address `base + index`.

## 7. Version 3 objects and properties

Object table layout at `object_table_addr`:

- 31 default property words (62 bytes), then 9-byte object entries for object
  numbers 1..255 (object 1 at `object_table_addr + 62`).
- Entry bytes: 4 attribute bytes (attribute `n` is bit `7-(n%8)` of byte
  `n//8`, n = 0..31), parent, sibling, child, property-table word address.
- Property table: short-name length byte = number of 2-byte encoded name
  words, that many name bytes, then properties in strictly descending
  property number order; each starts with size byte
  `((len-1) << 5) | propnum` (len 1..8, propnum 1..31), followed by `len`
  data bytes; a zero size byte terminates. Malformed/out-of-bounds/non-
  descending tables raise `ZmError`.
- `get_prop` returns 0 if absent, a byte for len 1, or the leading word for
  len >= 2. `put_prop` writes 1 or 2 bytes and raises for missing or >2-byte
  properties. `get_prop_addr` returns data address (0 if absent);
  `get_prop_len` takes a data address (0 returns 0, otherwise size byte at
  `addr-1`, length `((size_byte >> 5) & 7) + 1`); `get_next_prop(obj, 0)`
  starts at the first property, returns the next lower property or 0.
- `insert_obj` detaches the object and inserts it as first child of the
  destination, rejecting self/cycle insertion; `remove_obj` detaches and
  clears parent/sibling; `jin` tests direct parent equality. `print_obj`
  decodes the object's short name from its property table.

## 8. `sread`, dictionary and parse buffer

Dictionary at `dictionary_addr`: separator-count byte, that many separator
bytes, entry-length byte, then entries to `static_base`. Entry length must be
positive, even, <= 12 bytes; the entry area must divide exactly into
`entry_len` bytes ending at `static_base`. Version 3 convention is 4-byte
entries (6 Z-characters); the reference supports any valid even entry length.
A word is encoded using A0 letters, A2 characters (via shift 5), truncated to
`3 * (entry_len // 2)` z-chars, padded with z-char 5, with the high bit set on
the last word. Lookup is a bounds-checked linear scan (Version 3 dictionaries
are sorted; a future guest can binary search).

`sread text_buf parse_buf` reads one line from the input source, strips
CR/LF, requires printable ASCII (0x20..0x7e), lowercases A-Z, and rejects a
line longer than `text_buf[0]` characters. Byte `text_buf[0]` is the maximum
character count; lowercase characters are stored at `text_buf+1...`, followed
by a zero terminator; the buffer must have room for max+2 bytes.

Tokenization splits on spaces and dictionary separators (a separator is its
own one-character token). `parse_buf[0]` is the maximum number of tokens;
`parse_buf[1]` receives the count (<= max). Entries start at `parse_buf+2`,
4 bytes each: 2-byte dictionary entry address (0 if not found), 1-byte token
length, 1-byte 1-based character position in the text buffer. Extra tokens
beyond the maximum are ignored. All buffer bounds are checked before writes;
writes to static memory raise `ZmError`. Input exhaustion/EOF is a strict
error so tests and scripts fail closed instead of hanging.

## 9. Objects/tree, verify/restart, testing

- `verify` computes `sum(initial_mem[0x40:]) & 0xFFFF` and compares it with
  the header checksum word at `0x1C`, branching on the result.
- `restart` restores the initial story image, clears stack/call frames, and
  resets PC to `initial_pc`; output and deterministic PRNG state are kept.
- `quit` halts with exit code 0; `show_status` and window selectors are
  text-only no-ops.
- `tools/test-a2zm.py` contains 21 pure-host tests with tiny synthesized story
  images (no external/copyrighted files): text alphabets/abbreviations/
  addresses/codecs; arithmetic/logic/stack; calls/locals/je/jump/print_ret;
  all branch ops and object store+branch; ret_popped/call-0/extra args/header
  initial locals; object tree/attributes/properties; arrays/read-only/bounds;
  sread dictionary/tokenization/parse buffer/truncation/errors; random/
  verify/restart/unsupported; header/instruction limits and strict errors;
  CLI exit codes and stdin/`--input`; validator summaries/checksum/rejections;
  in-memory save/restore across frames/locals/stack/memory/RNG/output; restore
  failure branch and missing-store errors; malformed snapshot rejection;
  deterministic `--validate`/`--json`/stdin-vs-input-file transcripts; and CLI
  `--save-file` roundtrip, deterministic file bytes, missing/corrupt/mismatch
  restore failures.

Run:
```
python3 tools/test-a2zm.py
make -C tools test
bash scripts/test-host-scripts.sh
bash scripts/test-trunk-ci.sh --host-only
```

## 10. Proven / Tested / Trusted / Out of Scope

- **Proven:** host reference implements its documented v3 subset with strict
  bounds, read-only static/high enforcement, deterministic tests, and 64 KiB
  story/64K-class guardrails; it adds deterministic story validation, JSON
  transcript output and host-backed save/restore snapshots; no guest bytes are
  changed.
- **Tested:** all 21 synthesized unit tests run twice deterministically and
  are wired into both `test-host-scripts.sh` and `test-trunk-ci.sh
  --host-only`; the host-only trunk gate passes including this suite;
  tmp-guards/diff-check clean.
- **Trusted:** Python 3 host runtime as test oracle and JSON/base64/RNG state
  serialization; synthesized story layout and instruction encodings in the
  tests.
- **Out of Scope:** standard Infocom binary save files, interactive save
  prompts/multiple slots, `save`/`restore` without host storage, other
  unsupported v3 opcodes, screen formatting/status line, sound, v4+ features,
  full Infocom compatibility, copyrighted story data, guest implementation,
  and MAME/emulator runs (no guest code was touched).

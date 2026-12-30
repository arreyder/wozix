# a2sql — minimal flat-file SQL reference for a 64K-class guest (A2-2153; DELETE delta A2-2172; A2-2475 hardening)

Status: **HOST reference/design only**. No guest code, syscall, or ABI change.
The executable reference is `tools/a2sql.py` (unit test oracle
`tools/test-a2sql.py`, wired into `scripts/test-host-scripts.sh`). Trunk
already carried the A2-2153 a2sql flat-file reference/design/tests/wiring;
the A2-2172 delta adds the missing `DELETE` statement.

## 1. Goal and non-goals

`a2sql` is a deliberately tiny SQL toy for the Fun & Demo track: a table is
one flat file with a fixed 128-byte header and fixed-width records, sized so
a single table fits in a 64 KiB file on a 64K-class 6502/65C02 guest with no
heap, no indexes and no SQL framework.

Supported statements (one per `execute` call; optional trailing `;`):

```sql
CREATE TABLE users (id INT, name TEXT(8))
INSERT INTO users VALUES (1, 'Ada')
INSERT INTO users (id, name) VALUES (2, 'Bob')
SELECT * FROM users
SELECT name, id FROM users WHERE id = 1
SELECT id, name FROM users ORDER BY name DESC
DELETE FROM users WHERE id = 1
DELETE FROM users
```

- **Identifiers:** ASCII case-insensitive, normalized to uppercase in files;
  max 8 characters (`A-Z`, `_`, `0-9`; first character letter/`_`). Table
  file is `<TABLE>.a2sql` in the database directory.
- **Types:** `INT` (signed 32-bit, `-2147483648..2147483647`) and `TEXT(n)`
  (`1 <= n <= 32`, printable ASCII `0x20..0x7E`, NUL-padded). No `NULL`,
  floats, blobs, or variable-length fields. Literal types must match the
  column (no coercion).
- **INSERT:** one row; without a column list all columns are required; with
  a column list omitted columns default to `0` (INT) or `""` (TEXT).
- **SELECT:** `*` or a comma-separated column list (duplicates allowed, order
  preserved), optional single `WHERE col = literal`, optional single
  `ORDER BY col [ASC|DESC]`. Equality is typed and exact (TEXT is
  case-sensitive). Ordering is numeric for INT and byte-lexicographic for
  TEXT; ties preserve file order (stable sort). `ORDER BY` may name an
  unprojected column. `WHERE` is applied before ordering.
- **DELETE:** `DELETE FROM table [WHERE col = literal]` removes rows matching
  the optional typed `WHERE` equality (same rules as SELECT; comparison is
  exact and TEXT is case-sensitive). Without `WHERE`, all rows are removed
  and an empty but valid table file (header only, schema preserved) remains.
  Rows keep their original relative order. Unknown table/column or a literal
  type mismatch is a strict error and leaves the file unchanged; no
  `LIMIT`, `ORDER BY`, multiple conditions, or `RETURNING`.
- **Strings:** single-quoted printable ASCII; `''` embeds one apostrophe.
- **Not supported (intentionally):** UPDATE, DROP, joins, AND/OR, `!=`,
  aggregates, aliases, multiple ORDER BY keys, NULL, transactions, indexes,
  comments, multiple statements per call.

## 2. Flat-file format v1 (`A2SQL1`)

All multi-byte integers are little-endian. A file is exactly
`128 + row_count * record_size` bytes and is capped at `65536` bytes.

### Header (128 bytes)

| Offset | Size | Field | Value / rule |
|---:|---:|---|---|
| 0 | 6 | magic | ASCII `A2SQL1` |
| 6 | 1 | version | `1` |
| 7 | 1 | column count | `1..8` |
| 8 | 2 | record size | bytes per record; `4..256`, equals sum of column widths |
| 10 | 2 | row count | `0..65535` (also bounded by 64 KiB file cap) |
| 12 | 2 | header size | `128` |
| 14 | 2 | reserved | must be `0` |
| 16 | 96 | columns | 8 fixed 12-byte descriptors (unused ones all zero) |
| 112 | 16 | padding | must be all zero |

Each 12-byte column descriptor:

| Offset | Size | Field | Value / rule |
|---:|---:|---|---|
| 0 | 8 | name | uppercase ASCII canonical identifier, NUL-padded (`>=1` char) |
| 8 | 1 | type | `0` = `INT`, `1` = `TEXT` |
| 9 | 1 | width | `INT` must be `4`; `TEXT` is `1..32` |
| 10 | 2 | reserved | must be `0` |

### Records

Records start at offset `128`, contiguous, in schema column order:

- **INT:** 4 bytes, signed two's-complement little-endian (`<i`).
- **TEXT(n):** `n` bytes; value occupies bytes `0..len-1` (printable ASCII),
  remaining bytes are `0x00`. Nonzero bytes after the first NUL are invalid.

Example: `ID INT, NAME TEXT(4)` with rows `(1, 'AB')` and `(-2, '')` is 144
bytes: header `128` + two `8`-byte records
(`01000000 41420000`, `feffffff 00000000` in hex).

### Limits sized for a 64K-class guest

- `MAX_FILE_BYTES = 65536`, `HEADER_SIZE = 128`, `MAX_RECORD_BYTES = 256`,
  `MAX_COLUMNS = 8`, `MAX_NAME = 8`, `MAX_TEXT_BYTES = 32`.
- Maximum rows = `min(65535, (65536 - 128) // record_size)`: 16,352 for one
  `INT` column, 2,044 for one `TEXT(32)` column. A full-table insert is
  refused before writing, leaving the file unchanged.
- Reading uses a 128-byte header buffer plus one `record_size`-byte record
  buffer; `WHERE`/projection stream linearly. `ORDER BY` needs guest-side
  staging (the host reference sorts rows in memory; a guest can stage row
  indices/keys in its available RAM or limit sorts). No table exceeds 64 KiB
  on disk, so append is: write the record at `128 + row_count*record_size`,
  update the header's `row_count` u16, and adjust file length.
- The host reference rewrites a table atomically via a same-directory `.tmp`
  + rename; the file layout itself is append-friendly for a guest.
- `DELETE` streams the table linearly and rewrites the surviving rows through
  the same `.tmp` + rename path (at most `MAX_FILE_BYTES`); a guest can
  compact with one `record_size` read buffer and one write buffer via the
  Wozix VFS. There is no DELETE journal/recovery; an interrupted guest
  rewrite needs a caller-side temp/rename protocol or full-table re-encode.

## 3. Host reference API and CLI

`tools/a2sql.py` exports `Column`, `QueryResult`, `SqlError`, `Database`,
`encode_table`, and `decode_table` (strict decoder; rejects bad magic/version,
reserved/non-canonical bytes, schema mismatches, truncation, trailing bytes,
or >64 KiB files). `Database(directory).execute(sql)` runs one statement:
`SELECT` returns a `QueryResult(columns, rows)`, `CREATE TABLE`/`INSERT`/
`DELETE` return `None`; errors raise `SqlError`. `decode_table`/`encode_table` are the
wire oracle for a future guest implementation (tests assert exact header,
descriptor and record bytes).

CLI:

```sh
python3 -I -B tools/a2sql.py -d DIR "SELECT * FROM USERS ORDER BY ID"
echo "INSERT INTO USERS VALUES (3, 'Cy')" | python3 -I -B tools/a2sql.py -d DIR
```

`SELECT` prints a tab-separated header then one row per line; other
statements print nothing. Errors print `a2sql: <message>` to stderr and exit
`2`; success exits `0`.

A2-2475 hardening: SQL whitespace is strictly ASCII (`SP`, `TAB`, CR, LF,
FF, VT); other Unicode/control separators fail closed instead of being
silently accepted, and host table reads are bounded to `MAX_FILE_BYTES + 1`
before strict decode. `tools/test-fun-demo-host-regressions.py` covers these
edges plus CLI JSON errors for invalid UTF-8 stdin and huge numeric
literals; wired into both host gates.

## 4. Proven / Tested / Trusted / Out of scope

- **Proven (HOST):** `tools/test-a2sql.py` covers exact wire layout and
  round-trip, strict decode rejection of header/schema/row corruption,
  encode validation, max record/file/row boundaries, CREATE/INSERT/SELECT
  semantics (defaults, projection, typed WHERE equality, stable ORDER BY,
  parser/type errors), full-table refusal preserving the file, DELETE
  semantics (typed WHERE, full-table empty schema-preserving delete,
  missing table/column/type errors leaving the file unchanged, parser
  rejection of unsupported clauses), and CLI create/insert/select/delete/
  stdin/error behavior.
- **Trusted:** host Python is the reference; no guest C/ASM implementation
  or MAME run was performed (HOST-only task, 0 boots).
- **Out of scope:** guest tool/parser, Wozix VFS filesystem integration,
  UPDATE/JOIN/NULL/indexes, variable-length text, transactions or crash
  recovery, and any card/flashing work.

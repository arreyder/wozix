#!/usr/bin/env python3
"""a2sql -- minimal flat-file SQL reference for a 64K-class guest.

Host reference engine for the design in docs/architecture/a2sql.md.

SQL subset:
    CREATE TABLE name (col INT | col TEXT(n), ...)
    INSERT INTO name [(col, ...)] VALUES (literal, ...)
    SELECT * | col, ... FROM name [WHERE col = literal]
           [ORDER BY col [ASC|DESC]]
    DELETE FROM name [WHERE col = literal]

Each table is one flat file ``<NAME>.a2sql``: a 128-byte little-endian
header (fixed schema, max 8 columns, max 8-char names) followed by
fixed-width records (INT = signed int32 LE; TEXT(n) = n printable-ASCII
bytes, NUL-padded).  A table file is capped at 65536 bytes; records are
capped at 256 bytes.  No NULLs, indexes, joins, or UPDATE.

Run tests:  python3 tools/test-a2sql.py
"""
from __future__ import annotations

import argparse
import json
import os
import re
import struct
import sys
from dataclasses import dataclass
from pathlib import Path

__all__ = [
    "SqlError", "Column", "QueryResult", "Database",
    "encode_table", "decode_table",
    "MAGIC", "VERSION", "HEADER_SIZE", "MAX_COLUMNS", "MAX_NAME",
    "MAX_TEXT_BYTES", "MAX_RECORD_BYTES", "MAX_FILE_BYTES", "INT_SIZE",
    "TYPE_INT", "TYPE_TEXT",
]

MAGIC = b"A2SQL1"
VERSION = 1
HEADER_SIZE = 128
MAX_COLUMNS = 8
MAX_NAME = 8
MAX_TEXT_BYTES = 32
MAX_RECORD_BYTES = 256
MAX_FILE_BYTES = 64 * 1024
INT_SIZE = 4
TYPE_INT = 0
TYPE_TEXT = 1

HEADER = struct.Struct("<6sBBHHHH")   # 16 bytes
COLUMN = struct.Struct("<8sBBH")      # 12 bytes
INT32 = struct.Struct("<i")

_IDENT_RE = re.compile(r"^[A-Z_][A-Z0-9_]*$")
INT_MIN = -(1 << 31)
INT_MAX = (1 << 31) - 1


class SqlError(ValueError):
    """Malformed SQL, invalid schema/value, or corrupt table file."""


@dataclass(frozen=True)
class Column:
    name: str
    kind: str          # "INT" or "TEXT"
    width: int         # bytes in the fixed-width record


@dataclass(frozen=True)
class QueryResult:
    columns: tuple[str, ...]
    rows: list[tuple[int | str, ...]]


def _norm_ident(raw: str) -> str:
    if not isinstance(raw, str) or not raw.isascii():
        raise SqlError(f"invalid identifier {raw!r}")
    name = raw.upper()
    if len(name) > MAX_NAME or not _IDENT_RE.fullmatch(name):
        raise SqlError(
            f"invalid identifier {raw!r} (ASCII letter/_ then <= {MAX_NAME} chars)")
    return name


def _validate_columns(columns) -> list[Column]:
    if not isinstance(columns, (list, tuple)):
        raise SqlError("columns must be a list or tuple")
    if not 1 <= len(columns) <= MAX_COLUMNS:
        raise SqlError(f"table needs 1..{MAX_COLUMNS} columns")
    out: list[Column] = []
    for col in columns:
        if not isinstance(col, Column):
            raise SqlError("column must be a Column instance")
        name = _norm_ident(col.name)
        if not isinstance(col.kind, str):
            raise SqlError(f"column {name}: invalid type")
        kind = col.kind.upper()
        width = col.width
        if isinstance(width, bool) or not isinstance(width, int):
            raise SqlError(f"column {name}: invalid width")
        if kind == "INT":
            if width != INT_SIZE:
                raise SqlError(f"column {name}: INT width must be {INT_SIZE}")
        elif kind == "TEXT":
            if not 1 <= width <= MAX_TEXT_BYTES:
                raise SqlError(
                    f"column {name}: TEXT width must be 1..{MAX_TEXT_BYTES}")
        else:
            raise SqlError(f"column {name}: unsupported type {col.kind!r}")
        out.append(Column(name, kind, width))
    if len({c.name for c in out}) != len(out):
        raise SqlError("duplicate column name")
    if sum(c.width for c in out) > MAX_RECORD_BYTES:
        raise SqlError(f"record exceeds {MAX_RECORD_BYTES} bytes")
    return out


def _check_int(value) -> int:
    if isinstance(value, bool) or not isinstance(value, int):
        raise SqlError(f"expected INT value, got {value!r}")
    if not INT_MIN <= value <= INT_MAX:
        raise SqlError(f"INT value {value} out of range")
    return value


def _encode_text(value, width: int) -> bytes:
    if not isinstance(value, str):
        raise SqlError(f"expected TEXT value, got {value!r}")
    if not value.isascii() or any(not 0x20 <= ord(ch) <= 0x7E for ch in value):
        raise SqlError("TEXT values must be printable ASCII")
    raw = value.encode("ascii")
    if len(raw) > width:
        raise SqlError(f"TEXT value longer than {width} bytes")
    return raw


def _encode_value(col: Column, value) -> bytes:
    if col.kind == "INT":
        return INT32.pack(_check_int(value))
    raw = _encode_text(value, col.width)
    return raw + b"\0" * (col.width - len(raw))


def _decode_value(col: Column, raw: bytes):
    if col.kind == "INT":
        return INT32.unpack(raw)[0]
    nul = raw.find(b"\0")
    body = raw if nul < 0 else raw[:nul]
    if nul >= 0 and any(raw[nul:]):
        raise SqlError(f"column {col.name}: nonzero bytes after TEXT terminator")
    if any(b < 0x20 or b > 0x7E for b in body):
        raise SqlError(f"column {col.name}: non-printable TEXT bytes")
    return body.decode("ascii")


def _max_rows(record_size: int) -> int:
    return min(0xFFFF, (MAX_FILE_BYTES - HEADER_SIZE) // record_size)


def encode_table(columns, rows) -> bytes:
    """Encode a complete table file (header + fixed-width records)."""
    cols = _validate_columns(columns)
    record_size = sum(c.width for c in cols)
    if not 1 <= record_size <= MAX_RECORD_BYTES:
        raise SqlError("invalid record size")
    if isinstance(rows, (str, bytes, bytearray, memoryview)):
        raise SqlError("rows must be an iterable of rows, not a string")
    try:
        row_list = list(rows)
    except TypeError as exc:
        raise SqlError("rows must be an iterable") from exc
    if len(row_list) > _max_rows(record_size):
        raise SqlError(
            f"table exceeds {MAX_FILE_BYTES}-byte file limit")
    records: list[bytes] = []
    for index, row in enumerate(row_list):
        if isinstance(row, (str, bytes, bytearray, memoryview)):
            raise SqlError(f"row {index}: expected a sequence of values, "
                           "not a string")
        try:
            values = tuple(row)
        except TypeError as exc:
            raise SqlError(f"row {index}: expected an iterable") from exc
        if len(values) != len(cols):
            raise SqlError(
                f"row {index}: expected {len(cols)} values, got {len(values)}")
        records.append(b"".join(
            _encode_value(col, value) for col, value in zip(cols, values)))
    header = bytearray(HEADER_SIZE)
    HEADER.pack_into(header, 0, MAGIC, VERSION, len(cols), record_size,
                     len(row_list), HEADER_SIZE, 0)
    for i, col in enumerate(cols):
        name = col.name.encode("ascii")
        name = name + b"\0" * (MAX_NAME - len(name))
        COLUMN.pack_into(header, HEADER.size + i * COLUMN.size, name,
                         TYPE_INT if col.kind == "INT" else TYPE_TEXT,
                         col.width, 0)
    total = HEADER_SIZE + len(records) * record_size
    if total > MAX_FILE_BYTES:
        raise SqlError(f"table exceeds {MAX_FILE_BYTES}-byte file limit")
    return bytes(header) + b"".join(records)


def decode_table(data) -> tuple[list[Column], list[tuple[int | str, ...]]]:
    """Decode and strictly validate a complete table file."""
    if not isinstance(data, (bytes, bytearray, memoryview)):
        raise SqlError("table data must be bytes")
    data = bytes(data)
    if len(data) < HEADER_SIZE:
        raise SqlError("truncated table header")
    if len(data) > MAX_FILE_BYTES:
        raise SqlError(f"table file exceeds {MAX_FILE_BYTES} bytes")
    magic, version, ncols, record_size, nrows, header_size, reserved = \
        HEADER.unpack_from(data, 0)
    if magic != MAGIC:
        raise SqlError("bad table magic")
    if version != VERSION:
        raise SqlError(f"unsupported table version {version}")
    if not 1 <= ncols <= MAX_COLUMNS:
        raise SqlError(f"invalid column count {ncols}")
    if header_size != HEADER_SIZE:
        raise SqlError(f"invalid header size {header_size}")
    if reserved != 0:
        raise SqlError("nonzero header reserved field")
    if not 1 <= record_size <= MAX_RECORD_BYTES:
        raise SqlError(f"invalid record size {record_size}")
    columns: list[Column] = []
    for i in range(ncols):
        off = HEADER.size + i * COLUMN.size
        raw_name, type_id, width, col_reserved = COLUMN.unpack_from(data, off)
        if col_reserved != 0:
            raise SqlError("nonzero column reserved field")
        nul = raw_name.find(b"\0")
        if nul < 0:
            name_bytes = raw_name
        else:
            name_bytes = raw_name[:nul]
            if any(raw_name[nul:]):
                raise SqlError("non-canonical column-name padding")
        try:
            name = name_bytes.decode("ascii")
        except UnicodeDecodeError as exc:
            raise SqlError("non-ASCII column name") from exc
        if name != _norm_ident(name):
            raise SqlError("column name is not canonical uppercase")
        if type_id == TYPE_INT:
            if width != INT_SIZE:
                raise SqlError(f"column {name}: invalid INT width")
            kind = "INT"
        elif type_id == TYPE_TEXT:
            if not 1 <= width <= MAX_TEXT_BYTES:
                raise SqlError(f"column {name}: invalid TEXT width")
            kind = "TEXT"
        else:
            raise SqlError(f"column {name}: invalid type id {type_id}")
        columns.append(Column(name, kind, width))
    if len({c.name for c in columns}) != ncols:
        raise SqlError("duplicate column name")
    for i in range(ncols, MAX_COLUMNS):
        off = HEADER.size + i * COLUMN.size
        if any(data[off:off + COLUMN.size]):
            raise SqlError("nonzero unused column descriptor")
    pad_off = HEADER.size + MAX_COLUMNS * COLUMN.size
    if any(data[pad_off:HEADER_SIZE]):
        raise SqlError("nonzero header padding")
    if record_size != sum(c.width for c in columns):
        raise SqlError("record size does not match schema")
    if len(data) != HEADER_SIZE + nrows * record_size:
        raise SqlError("file size does not match row count")
    rows: list[tuple[int | str, ...]] = []
    for r in range(nrows):
        pos = HEADER_SIZE + r * record_size
        row: list[int | str] = []
        for col in columns:
            row.append(_decode_value(col, data[pos:pos + col.width]))
            pos += col.width
        rows.append(tuple(row))
    return columns, rows


def _tokenize(sql: str) -> list[tuple[str, object, int]]:
    tokens: list[tuple[str, object, int]] = []
    i, n = 0, len(sql)
    while i < n:
        ch = sql[i]
        if ch in " \t\r\n\f\v":
            i += 1
            continue
        if ch in "(),;*=":
            tokens.append(("SYM", ch, i))
            i += 1
            continue
        if ch == "-" or "0" <= ch <= "9":
            j = i
            if ch == "-":
                j += 1
                if j >= n or not "0" <= sql[j] <= "9":
                    raise SqlError(f"unexpected '-' at {i + 1}")
            while j < n and "0" <= sql[j] <= "9":
                j += 1
            try:
                value = int(sql[i:j])
            except ValueError as exc:
                raise SqlError("integer literal out of range") from exc
            tokens.append(("INT", value, i))
            i = j
            continue
        if ch == "'":
            j = i + 1
            chars: list[str] = []
            while True:
                if j >= n:
                    raise SqlError("unterminated string literal")
                c = sql[j]
                if c == "'":
                    if j + 1 < n and sql[j + 1] == "'":
                        chars.append("'")
                        j += 2
                        continue
                    j += 1
                    break
                if not 0x20 <= ord(c) <= 0x7E:
                    raise SqlError("string literal must be printable ASCII")
                chars.append(c)
                j += 1
            tokens.append(("STRING", "".join(chars), i))
            i = j
            continue
        if ("A" <= ch <= "Z") or ("a" <= ch <= "z") or ch == "_":
            j = i + 1
            while j < n and (
                    ("A" <= sql[j] <= "Z") or ("a" <= sql[j] <= "z")
                    or ("0" <= sql[j] <= "9") or sql[j] == "_"):
                j += 1
            tokens.append(("IDENT", sql[i:j].upper(), i))
            i = j
            continue
        raise SqlError(f"unexpected character {ch!r} at {i + 1}")
    return tokens


class _Parser:
    def __init__(self, tokens):
        self.tokens = tokens
        self.pos = 0

    def peek(self):
        return self.tokens[self.pos] if self.pos < len(self.tokens) else None

    def next(self):
        tok = self.peek()
        if tok is None:
            raise SqlError("unexpected end of statement")
        self.pos += 1
        return tok

    def at_kw(self, kw: str) -> bool:
        tok = self.peek()
        return tok is not None and tok[0] == "IDENT" and tok[1] == kw

    def eat_kw(self, kw: str) -> bool:
        if self.at_kw(kw):
            self.pos += 1
            return True
        return False

    def expect_kw(self, kw: str) -> None:
        if not self.eat_kw(kw):
            tok = self.peek()
            got = "end of statement" if tok is None else repr(tok[1])
            raise SqlError(f"expected {kw}, got {got}")

    def eat_sym(self, sym: str) -> bool:
        tok = self.peek()
        if tok is not None and tok[0] == "SYM" and tok[1] == sym:
            self.pos += 1
            return True
        return False

    def expect_sym(self, sym: str) -> None:
        if not self.eat_sym(sym):
            tok = self.peek()
            got = "end of statement" if tok is None else repr(tok[1])
            raise SqlError(f"expected {sym!r}, got {got}")

    def expect_ident(self) -> str:
        tok = self.next()
        if tok[0] != "IDENT":
            raise SqlError(f"expected identifier, got {tok[1]!r}")
        return _norm_ident(tok[1])

    def expect_int(self) -> int:
        tok = self.next()
        if tok[0] != "INT":
            raise SqlError(f"expected integer, got {tok[1]!r}")
        return tok[1]

    def literal(self):
        tok = self.next()
        if tok[0] in ("INT", "STRING"):
            return tok[1]
        raise SqlError(f"expected literal, got {tok[1]!r}")

    def finish(self) -> None:
        self.eat_sym(";")
        tok = self.peek()
        if tok is not None:
            raise SqlError(f"unexpected token {tok[1]!r}")


def _parse_create(p: _Parser):
    p.next()  # CREATE
    p.expect_kw("TABLE")
    table = p.expect_ident()
    p.expect_sym("(")
    columns: list[Column] = []
    while True:
        name = p.expect_ident()
        kind = p.expect_ident()
        if kind == "INT":
            width = INT_SIZE
        elif kind == "TEXT":
            p.expect_sym("(")
            width = p.expect_int()
            p.expect_sym(")")
            if not 1 <= width <= MAX_TEXT_BYTES:
                raise SqlError(f"TEXT width must be 1..{MAX_TEXT_BYTES}")
        else:
            raise SqlError(f"unsupported column type {kind!r}")
        columns.append(Column(name, kind, width))
        if p.eat_sym(","):
            continue
        break
    p.expect_sym(")")
    p.finish()
    return ("create", table, columns)


def _parse_insert(p: _Parser):
    p.next()  # INSERT
    p.expect_kw("INTO")
    table = p.expect_ident()
    col_names = None
    if p.eat_sym("("):
        col_names = []
        while True:
            name = p.expect_ident()
            if name in col_names:
                raise SqlError(f"duplicate INSERT column {name}")
            col_names.append(name)
            if p.eat_sym(","):
                continue
            break
        p.expect_sym(")")
    p.expect_kw("VALUES")
    p.expect_sym("(")
    values = []
    while True:
        values.append(p.literal())
        if p.eat_sym(","):
            continue
        break
    p.expect_sym(")")
    p.finish()
    return ("insert", table, col_names, values)


def _parse_select(p: _Parser):
    p.next()  # SELECT
    projection = None
    if p.eat_sym("*"):
        projection = None
    else:
        projection = []
        while True:
            projection.append(p.expect_ident())
            if p.eat_sym(","):
                continue
            break
    p.expect_kw("FROM")
    table = p.expect_ident()
    where = None
    if p.eat_kw("WHERE"):
        col = p.expect_ident()
        p.expect_sym("=")
        where = (col, p.literal())
    order = None
    if p.eat_kw("ORDER"):
        p.expect_kw("BY")
        col = p.expect_ident()
        direction = "ASC"
        if p.eat_kw("ASC"):
            direction = "ASC"
        elif p.eat_kw("DESC"):
            direction = "DESC"
        order = (col, direction)
    p.finish()
    return ("select", table, projection, where, order)


def _parse_delete(p: _Parser):
    p.next()  # DELETE
    p.expect_kw("FROM")
    table = p.expect_ident()
    where = None
    if p.eat_kw("WHERE"):
        col = p.expect_ident()
        p.expect_sym("=")
        where = (col, p.literal())
    p.finish()
    return ("delete", table, where)


def _parse(sql: str):
    if not isinstance(sql, str):
        raise SqlError("SQL must be a string")
    p = _Parser(_tokenize(sql))
    tok = p.peek()
    if tok is None:
        raise SqlError("empty SQL statement")
    if tok[0] != "IDENT":
        raise SqlError(f"expected statement, got {tok[1]!r}")
    statement = tok[1]
    if statement == "CREATE":
        return _parse_create(p)
    if statement == "INSERT":
        return _parse_insert(p)
    if statement == "SELECT":
        return _parse_select(p)
    if statement == "DELETE":
        return _parse_delete(p)
    raise SqlError(f"unsupported statement {statement!r}")


def _coerce_literal(col: Column, value):
    if col.kind == "INT":
        if isinstance(value, bool) or not isinstance(value, int):
            raise SqlError(f"column {col.name} expects an INT literal")
        return _check_int(value)
    if not isinstance(value, str):
        raise SqlError(f"column {col.name} expects a TEXT literal")
    _encode_text(value, col.width)
    return value


class Database:
    """Directory of ``<TABLE>.a2sql`` flat files."""

    def __init__(self, directory="."):
        if not isinstance(directory, (str, os.PathLike)):
            raise SqlError("database directory must be a path string")
        try:
            self.directory = Path(directory)
        except (TypeError, ValueError) as exc:
            raise SqlError(
                f"invalid database directory {directory!r}") from exc

    def path(self, table: str) -> Path:
        return self.directory / f"{_norm_ident(table)}.a2sql"

    def _write(self, path: Path, data: bytes) -> None:
        tmp = path.with_name(path.name + ".tmp")
        try:
            tmp.write_bytes(data)
            os.replace(tmp, path)
        except OSError as exc:
            try:
                tmp.unlink()
            except OSError:
                pass
            raise SqlError(f"cannot write table {path.name}: {exc}") from exc

    def _read(self, path: Path) -> tuple[list[Column], list[tuple]]:
        if not path.is_file():
            raise SqlError(f"table {path.stem} does not exist")
        try:
            with path.open("rb") as handle:
                data = handle.read(MAX_FILE_BYTES + 1)
        except OSError as exc:
            raise SqlError(f"cannot read table {path.name}: {exc}") from exc
        return decode_table(data)

    def execute(self, sql: str):
        """Execute one SQL statement; SELECT returns QueryResult, else None."""
        if not self.directory.is_dir():
            raise SqlError(f"database directory {self.directory} does not exist")
        parsed = _parse(sql)
        kind = parsed[0]
        if kind == "create":
            _, table, columns = parsed
            columns = _validate_columns(columns)
            path = self.path(table)
            if path.exists():
                raise SqlError(f"table {table} already exists")
            self._write(path, encode_table(columns, []))
            return None
        if kind == "insert":
            _, table, col_names, values = parsed
            path = self.path(table)
            columns, rows = self._read(path)
            index = {c.name: i for i, c in enumerate(columns)}
            if col_names is None:
                if len(values) != len(columns):
                    raise SqlError(
                        f"INSERT expected {len(columns)} values, got {len(values)}")
                row = [_coerce_literal(c, v)
                       for c, v in zip(columns, values)]
            else:
                if len(values) != len(col_names):
                    raise SqlError(
                        f"INSERT expected {len(col_names)} values, got {len(values)}")
                for name in col_names:
                    if name not in index:
                        raise SqlError(f"unknown column {name}")
                row = [0 if c.kind == "INT" else "" for c in columns]
                for name, value in zip(col_names, values):
                    c = columns[index[name]]
                    row[index[name]] = _coerce_literal(c, value)
            rows.append(tuple(row))
            self._write(path, encode_table(columns, rows))
            return None
        if kind == "delete":
            _, table, where = parsed
            path = self.path(table)
            columns, rows = self._read(path)
            if where is not None:
                index = {c.name: i for i, c in enumerate(columns)}
                wcol, wlit = where
                if wcol not in index:
                    raise SqlError(f"unknown column {wcol}")
                wval = _coerce_literal(columns[index[wcol]], wlit)
                rows = [r for r in rows if r[index[wcol]] != wval]
            else:
                rows = []
            self._write(path, encode_table(columns, rows))
            return None
        # select
        _, table, projection, where, order = parsed
        path = self.path(table)
        columns, rows = self._read(path)
        index = {c.name: i for i, c in enumerate(columns)}
        if projection is None:
            selected = list(range(len(columns)))
        else:
            selected = []
            for name in projection:
                if name not in index:
                    raise SqlError(f"unknown column {name}")
                selected.append(index[name])
        if where is not None:
            wcol, wlit = where
            if wcol not in index:
                raise SqlError(f"unknown column {wcol}")
            wval = _coerce_literal(columns[index[wcol]], wlit)
            rows = [r for r in rows if r[index[wcol]] == wval]
        if order is not None:
            ocol, direction = order
            if ocol not in index:
                raise SqlError(f"unknown column {ocol}")
            idx = index[ocol]
            rows = sorted(rows, key=lambda r: r[idx],
                          reverse=(direction == "DESC"))
        out_rows = [tuple(row[i] for i in selected) for row in rows]
        return QueryResult(
            columns=tuple(columns[i].name for i in selected),
            rows=out_rows,
        )


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(
        prog="a2sql.py",
        description="Minimal flat-file SQL reference for a 64K-class guest.")
    parser.add_argument("-d", "--dir", default=".",
                        help="database directory (default: .)")
    parser.add_argument("--json", action="store_true",
                        help="emit machine-readable JSON instead of TSV")
    parser.add_argument("sql", nargs="*",
                        help="one SQL statement (stdin if omitted)")
    args = parser.parse_args(argv)
    try:
        sql = " ".join(args.sql) if args.sql else sys.stdin.read()
        result = Database(args.dir).execute(sql)
    except (SqlError, UnicodeError, OSError) as exc:
        if args.json:
            print(json.dumps({"error": str(exc)}), file=sys.stderr)
        else:
            print(f"a2sql: {exc}", file=sys.stderr)
        return 2
    if args.json:
        if result is not None:
            print(json.dumps({
                "columns": list(result.columns),
                "rows": [list(row) for row in result.rows],
            }))
        else:
            print(json.dumps({"status": "ok"}))
    elif result is not None:
        print("\t".join(result.columns))
        for row in result.rows:
            print("\t".join(str(v) for v in row))
    return 0


if __name__ == "__main__":
    sys.exit(main())

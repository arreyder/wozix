#!/usr/bin/env python3
"""Host unit tests for tools/a2sql.py (A2-2153)."""
from __future__ import annotations

import json
import os
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import a2sql  # noqa: E402

TOOL = os.path.join(os.path.dirname(os.path.abspath(__file__)), "a2sql.py")


class CodecTests(unittest.TestCase):
    def test_exact_wire_format_and_roundtrip(self):
        cols = [a2sql.Column("id", "int", 4),
                a2sql.Column("name", "text", 4)]
        rows = [(1, "AB"), (-2, "")]
        data = a2sql.encode_table(cols, rows)
        self.assertEqual(len(data), a2sql.HEADER_SIZE + 2 * 8)
        self.assertEqual(data[:6], b"A2SQL1")
        self.assertEqual(tuple(data[6:8]), (1, 2))           # version, ncols
        self.assertEqual(struct.unpack_from("<H", data, 8)[0], 8)
        self.assertEqual(struct.unpack_from("<H", data, 10)[0], 2)  # rows
        self.assertEqual(struct.unpack_from("<H", data, 12)[0], 128)
        self.assertEqual(struct.unpack_from("<H", data, 14)[0], 0)
        self.assertEqual(data[16:28], struct.pack("<8sBBH",
                                                  b"ID", 0, 4, 0))
        self.assertEqual(data[28:40], struct.pack("<8sBBH",
                                                   b"NAME", 1, 4, 0))
        self.assertFalse(any(data[112:128]))
        self.assertEqual(struct.unpack_from("<i", data, 128)[0], 1)
        self.assertEqual(data[132:136], b"AB\0\0")
        self.assertEqual(struct.unpack_from("<i", data, 136)[0], -2)
        self.assertEqual(data[140:144], b"\0\0\0\0")
        dcols, drows = a2sql.decode_table(data)
        self.assertEqual(dcols, [a2sql.Column("ID", "INT", 4),
                                 a2sql.Column("NAME", "TEXT", 4)])
        self.assertEqual(drows, rows)
        # Lowercase Column names normalize to canonical uppercase identifiers.
        self.assertEqual(a2sql.decode_table(a2sql.encode_table(
            [a2sql.Column("X", "INT", 4)], [(7,)]))[0][0].name, "X")

    def test_max_record_and_max_file_boundaries(self):
        cols = [a2sql.Column(f"C{i}", "TEXT", 32) for i in range(8)]
        row = tuple("x" * 32 for _ in range(8))
        data = a2sql.encode_table(cols, [row])
        self.assertEqual(len(data), 128 + 256)
        self.assertEqual(a2sql.decode_table(data)[1], [row])
        # Exactly 64 KiB is allowed for a one-column TEXT(32) table.
        one = [a2sql.Column("V", "TEXT", 32)]
        max_rows = (a2sql.MAX_FILE_BYTES - a2sql.HEADER_SIZE) // 32
        self.assertEqual(max_rows, 2044)
        full = a2sql.encode_table(one, [("",)] * max_rows)
        self.assertEqual(len(full), a2sql.MAX_FILE_BYTES)
        self.assertEqual(len(a2sql.decode_table(full)[1]), max_rows)
        with self.assertRaises(a2sql.SqlError):
            a2sql.encode_table(one, [("",)] * (max_rows + 1))
        with self.assertRaises(a2sql.SqlError):
            a2sql.decode_table(full + b"\0")
        # One INT column allows 16352 rows in 64 KiB; one more is refused.
        int_cols = [a2sql.Column("N", "INT", 4)]
        int_max = (a2sql.MAX_FILE_BYTES - 128) // 4
        self.assertEqual(int_max, 16352)
        ints = a2sql.encode_table(int_cols, [(i,) for i in range(int_max)])
        self.assertEqual(len(ints), a2sql.MAX_FILE_BYTES)
        with self.assertRaises(a2sql.SqlError):
            a2sql.encode_table(int_cols, [(i,) for i in range(int_max + 1)])

    def test_encode_validation(self):
        good = [a2sql.Column("ID", "INT", 4)]
        for bad_cols in (
            [], [a2sql.Column(f"C{i}", "INT", 4) for i in range(9)],
            [a2sql.Column("A", "INT", 4), a2sql.Column("A", "INT", 4)],
            [a2sql.Column("A", "INT", 2)],
            [a2sql.Column("A", "TEXT", 0)],
            [a2sql.Column("A", "TEXT", 33)],
            [a2sql.Column("A", "FLOAT", 4)],
            [a2sql.Column("TOOLONGNAME", "INT", 4)],
            [a2sql.Column("BAD-NAME", "INT", 4)],
        ):
            with self.assertRaises(a2sql.SqlError):
                a2sql.encode_table(bad_cols, [])
        with self.assertRaises(a2sql.SqlError):
            a2sql.encode_table(good, [(1, 2)])
        with self.assertRaises(a2sql.SqlError):
            a2sql.encode_table(good, [("not int",)])
        with self.assertRaises(a2sql.SqlError):
            a2sql.encode_table(good, [(True,)])
        for value in (2147483648, -2147483649):
            with self.assertRaises(a2sql.SqlError):
                a2sql.encode_table(good, [(value,)])
        with self.assertRaises(a2sql.SqlError):
            a2sql.encode_table([a2sql.Column("T", "TEXT", 4)], [("abcde",)])
        with self.assertRaises(a2sql.SqlError):
            a2sql.encode_table([a2sql.Column("T", "TEXT", 4)], [("a\nb",)])
        with self.assertRaises(a2sql.SqlError):
            a2sql.encode_table([a2sql.Column("T", "TEXT", 4)], [("é",)])

    def test_decode_rejects_header_schema_and_row_corruption(self):
        base = bytearray(a2sql.encode_table(
            [a2sql.Column("ID", "INT", 4),
             a2sql.Column("NAME", "TEXT", 4)], [(1, "AB")]))

        def bad(mutator):
            data = bytearray(base)
            mutator(data)
            with self.assertRaises(a2sql.SqlError):
                a2sql.decode_table(bytes(data))

        bad(lambda d: d.__setitem__(slice(0, 6), b"BADMAG"))
        bad(lambda d: d.__setitem__(6, 2))                  # version
        bad(lambda d: d.__setitem__(7, 0))                  # ncols
        bad(lambda d: d.__setitem__(7, 9))
        bad(lambda d: d.__setitem__(slice(8, 10), b"\x09\x00"))  # record_size
        bad(lambda d: d.__setitem__(slice(12, 14), b"\x7f\x00"))  # header_size
        bad(lambda d: d.__setitem__(14, 1))                 # header reserved
        bad(lambda d: d.__setitem__(26, 1))                 # col reserved
        bad(lambda d: d.__setitem__(18, 1))                 # padding after NUL
        bad(lambda d: d.__setitem__(16, ord("i")))          # lowercase name
        bad(lambda d: d.__setitem__(24, 2))                 # bad type id
        bad(lambda d: d.__setitem__(25, 2))                 # bad INT width
        bad(lambda d: d.__setitem__(112, 1))                # header pad
        bad(lambda d: d.__setitem__(40, 1))                 # unused descriptor
        bad(lambda d: d.__setitem__(37, 2))                 # record size mismatch
        bad(lambda d: d.__delitem__(slice(len(d) - 1, len(d))))  # truncated
        bad(lambda d: d.extend(b"\0"))                      # extra byte
        bad(lambda d: d.__setitem__(slice(128 + 4, 128 + 8),
                                    b"A\0X\0"))             # non-canonical text
        bad(lambda d: d.__setitem__(slice(128 + 4, 128 + 8),
                                    b"\x1f\0\0\0"))         # non-printable text
        # Duplicate names are rejected after decode.
        dup = bytearray(base)
        dup[28:36] = b"ID\0\0\0\0\0\0"
        with self.assertRaises(a2sql.SqlError):
            a2sql.decode_table(bytes(dup))
        with self.assertRaises(a2sql.SqlError):
            a2sql.decode_table(b"short")
        with self.assertRaises(a2sql.SqlError):
            a2sql.decode_table(b"\0" * (a2sql.MAX_FILE_BYTES + 1))


class EngineTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="a2sql-test-")
        self.addCleanup(self.tmp.cleanup)
        self.db = a2sql.Database(self.tmp.name)

    def select(self, sql):
        result = self.db.execute(sql)
        self.assertIsInstance(result, a2sql.QueryResult)
        return result.columns, result.rows

    def test_create_table_files_and_errors(self):
        self.assertIsNone(self.db.execute(
            "create table users (id int, name text(8));"))
        path = Path(self.tmp.name) / "USERS.a2sql"
        self.assertTrue(path.is_file())
        cols, rows = a2sql.decode_table(path.read_bytes())
        self.assertEqual(cols, [a2sql.Column("ID", "INT", 4),
                                a2sql.Column("NAME", "TEXT", 8)])
        self.assertEqual(rows, [])
        self.assertEqual(self.select("SELECT ID, NAME FROM users"),
                         (("ID", "NAME"), []))
        with self.assertRaises(a2sql.SqlError):
            self.db.execute("CREATE TABLE USERS (ID INT)")
        for sql in (
            "CREATE TABLE T ()",
            "CREATE TABLE T (A INT, A TEXT(2))",
            "CREATE TABLE T (A FLOAT)",
            "CREATE TABLE T (A TEXT)",
            "CREATE TABLE T (A TEXT(0))",
            "CREATE TABLE T (A TEXT(33))",
            "CREATE TABLE T (A INT, B INT, C INT, D INT, E INT, F INT, G INT, H INT, I INT)",
            "CREATE TABLE BAD-NAME (A INT)",
            "CREATE TABLE TOOLONG99 (A INT)",
            "CREATE TABLE T (TOOLONG99 INT)",
            "CREATE TABLE T (A INT) ; SELECT * FROM T",
        ):
            with self.assertRaises(a2sql.SqlError, msg=sql):
                self.db.execute(sql)
        missing = a2sql.Database(os.path.join(self.tmp.name, "missing"))
        with self.assertRaises(a2sql.SqlError):
            missing.execute("CREATE TABLE T (A INT)")

    def test_insert_defaults_projection_and_type_checks(self):
        self.db.execute(
            "CREATE TABLE T (ID INT, NAME TEXT(8), SCORE INT)")
        self.db.execute("INSERT INTO T VALUES (1, 'Ada', 10)")
        self.db.execute("INSERT INTO T VALUES (-2, 'Bob', 20)")
        self.db.execute("INSERT INTO T VALUES (3, 'Ada''s', -5)")
        self.db.execute("INSERT INTO T (ID, SCORE) VALUES (4, 99)")
        self.db.execute("INSERT INTO T (SCORE, ID) VALUES (7, 5)")
        self.assertEqual(self.select("SELECT * FROM T"), (
            ("ID", "NAME", "SCORE"),
            [(1, "Ada", 10), (-2, "Bob", 20), (3, "Ada's", -5),
             (4, "", 99), (5, "", 7)]))
        self.assertEqual(self.select("SELECT SCORE, ID, ID FROM T ORDER BY ID")[1],
                         [(20, -2, -2), (10, 1, 1), (-5, 3, 3),
                          (99, 4, 4), (7, 5, 5)])
        for sql in (
            "INSERT INTO T VALUES (6, 'x')",
            "INSERT INTO T VALUES (2147483648, 'x', 1)",
            "INSERT INTO T VALUES (-2147483649, 'x', 1)",
            "INSERT INTO T VALUES (1, 2, 3)",
            "INSERT INTO T VALUES (1, '123456789', 3)",
            "INSERT INTO T (ID, ID) VALUES (1, 2)",
            "INSERT INTO T (ID, NOPE) VALUES (1, 2)",
            "INSERT INTO T (ID) VALUES (1, 2)",
            "INSERT INTO T (ID) VALUES ('one')",
            "INSERT INTO MISSING VALUES (1)",
        ):
            with self.assertRaises(a2sql.SqlError, msg=sql):
                self.db.execute(sql)

    def test_where_equality_and_ordering(self):
        self.db.execute("CREATE TABLE P (ID INT, NAME TEXT(4))")
        for vals in ((1, "B"), (2, "A"), (3, "C"), (4, "A"), (5, "")):
            self.db.execute(f"INSERT INTO P VALUES ({vals[0]}, '{vals[1]}')")
        self.assertEqual(self.select("SELECT * FROM P WHERE ID = 2"), (
            ("ID", "NAME"), [(2, "A")]))
        self.assertEqual(self.select("SELECT ID FROM P WHERE NAME = 'A'")[1],
                         [(2,), (4,)])
        self.assertEqual(self.select("SELECT ID FROM P WHERE NAME = 'a'")[1], [])
        self.assertEqual(self.select("SELECT ID FROM P WHERE NAME = ''")[1],
                         [(5,)])
        self.assertEqual(self.select("SELECT ID FROM P WHERE ID = -1")[1], [])
        for sql in (
            "SELECT * FROM P WHERE ID = '1'",
            "SELECT * FROM P WHERE NAME = 1",
            "SELECT * FROM P WHERE NOPE = 1",
            "SELECT * FROM P WHERE ID != 1",
            "SELECT * FROM P WHERE ID = 1 AND NAME = 'A'",
            "SELECT * FROM P WHERE",
            "SELECT NOPE FROM P",
            "SELECT * FROM MISSING",
        ):
            with self.assertRaises(a2sql.SqlError, msg=sql):
                self.db.execute(sql)
        self.assertEqual(self.select("SELECT ID FROM P ORDER BY ID")[1],
                         [(1,), (2,), (3,), (4,), (5,)])
        self.assertEqual(self.select(
            "SELECT ID FROM P ORDER BY ID DESC")[1],
            [(5,), (4,), (3,), (2,), (1,)])
        # Text ascending/descending; ties keep insertion order (stable sort).
        self.assertEqual(self.select("SELECT ID, NAME FROM P ORDER BY NAME")[1],
                         [(5, ""), (2, "A"), (4, "A"), (1, "B"), (3, "C")])
        self.assertEqual(self.select(
            "SELECT ID, NAME FROM P ORDER BY NAME DESC")[1],
            [(3, "C"), (1, "B"), (2, "A"), (4, "A"), (5, "")])
        # ORDER BY a column not projected, with WHERE applied first.
        self.assertEqual(self.select(
            "SELECT NAME FROM P WHERE ID = 3")[1], [("C",)])
        for sql in (
            "SELECT * FROM P ORDER BY NOPE",
            "SELECT * FROM P ORDER BY ID SIDEWAYS",
            "SELECT * FROM P ORDER BY ID, NAME",
            "SELECT * FROM P ORDER ID",
        ):
            with self.assertRaises(a2sql.SqlError, msg=sql):
                self.db.execute(sql)

    def test_file_full_insert_preserves_table(self):
        self.db.execute("CREATE TABLE BIG (V TEXT(32))")
        path = self.db.path("BIG")
        max_rows = (a2sql.MAX_FILE_BYTES - a2sql.HEADER_SIZE) // 32
        full = a2sql.encode_table([a2sql.Column("V", "TEXT", 32)],
                                  [("",)] * max_rows)
        path.write_bytes(full)
        before = path.read_bytes()
        with self.assertRaises(a2sql.SqlError):
            self.db.execute("INSERT INTO BIG VALUES ('x')")
        self.assertEqual(path.read_bytes(), before)
        self.assertEqual(len(a2sql.decode_table(path.read_bytes())[1]), max_rows)
        self.assertEqual(list(Path(self.tmp.name).glob("*.tmp")), [])

    def test_delete_where_full_and_errors(self):
        self.db.execute("CREATE TABLE D (ID INT, NAME TEXT(4))")
        for vals in ((1, "A"), (2, "B"), (1, "C"), (3, "")):
            self.db.execute(f"INSERT INTO D VALUES ({vals[0]}, '{vals[1]}')")
        path = self.db.path("D")
        before = path.read_bytes()
        for sql in (
            "DELETE FROM MISSING",
            "DELETE FROM D WHERE NOPE = 1",
            "DELETE FROM D WHERE ID = '1'",
            "DELETE FROM D WHERE NAME = 1",
            "DELETE FROM D WHERE",
            "DELETE D WHERE ID = 1",
            "DELETE FROM D WHERE ID = 1 AND NAME = 'A'",
            "DELETE FROM D ORDER BY ID",
            "DELETE FROM D LIMIT 1",
            "DELETE FROM D; SELECT * FROM D",
        ):
            with self.assertRaises(a2sql.SqlError, msg=sql):
                self.db.execute(sql)
        self.assertEqual(path.read_bytes(), before)
        self.assertIsNone(self.db.execute("DELETE FROM D WHERE ID = 1"))
        self.assertEqual(self.select("SELECT * FROM D"), (
            ("ID", "NAME"), [(2, "B"), (3, "")]))
        # No match deletes nothing; TEXT equality is case-sensitive/empty-aware.
        self.assertIsNone(self.db.execute("DELETE FROM D WHERE ID = 99"))
        self.assertEqual(self.select("SELECT ID FROM D")[1], [(2,), (3,)])
        self.assertIsNone(self.db.execute("DELETE FROM D WHERE NAME = ''"))
        self.assertEqual(self.select("SELECT * FROM D"), (
            ("ID", "NAME"), [(2, "B")]))
        # Full delete leaves a header-only valid table with the schema intact.
        self.assertIsNone(self.db.execute("DELETE FROM D"))
        cols, rows = a2sql.decode_table(path.read_bytes())
        self.assertEqual(cols, [a2sql.Column("ID", "INT", 4),
                                a2sql.Column("NAME", "TEXT", 4)])
        self.assertEqual(rows, [])
        self.assertEqual(len(path.read_bytes()), a2sql.HEADER_SIZE)
        self.assertEqual(self.select("SELECT * FROM D"), (("ID", "NAME"), []))
        # Table remains usable after a full delete.
        self.db.execute("INSERT INTO D VALUES (7, 'Z')")
        self.assertEqual(self.select("SELECT ID, NAME FROM D")[1], [(7, "Z")])
        self.assertEqual(list(Path(self.tmp.name).glob("*.tmp")), [])

    def test_parser_errors_and_string_rules(self):
        self.db.execute("CREATE TABLE T (ID INT, NAME TEXT(8))")
        self.db.execute("INSERT INTO T VALUES (1, 'a  b''c')")
        self.assertEqual(self.select("SELECT NAME FROM T")[1], [("a  b'c",)])
        for sql in (
            "", "   ", "-- no comments",
            "UPDATE T SET ID = 2",
            "DELETE FROM",
            "DROP TABLE T",
            "INSERT INTO T VALUES ('x', 'y')",
            "INSERT INTO T (ID) VALUES (1) trailing",
            "SELECT * FROM T; SELECT * FROM T",
            "SELECT FROM T",
            "SELECT * FROM T WHERE ID = 'unterminated",
            "SELECT * FROM T WHERE NAME = 'é'",
            "SELECT * FROM T @",
        ):
            with self.assertRaises(a2sql.SqlError, msg=sql):
                self.db.execute(sql)


class CliTests(unittest.TestCase):
    def test_cli_create_insert_select_and_error(self):
        with tempfile.TemporaryDirectory(prefix="a2sql-cli-") as tmp:
            def run(*sql, stdin=None):
                return subprocess.run(
                    [sys.executable, "-I", "-B", TOOL, "-d", tmp, *sql],
                    input=stdin, capture_output=True, text=True, timeout=20)
            r = run("CREATE TABLE T (ID INT, NAME TEXT(4))")
            self.assertEqual((r.returncode, r.stdout, r.stderr), (0, "", ""))
            r = run("INSERT", "INTO", "T", "VALUES", "(1, 'Ada')")
            self.assertEqual(r.returncode, 0)
            r = run(stdin="INSERT INTO T VALUES (-2, 'Bo');\n")
            self.assertEqual(r.returncode, 0)
            r = run("SELECT * FROM T ORDER BY ID")
            self.assertEqual(r.returncode, 0)
            self.assertEqual(r.stdout, "ID\tNAME\n-2\tBo\n1\tAda\n")
            r = run("SELECT NAME FROM T WHERE ID = 1")
            self.assertEqual(r.stdout, "NAME\nAda\n")
            r = run("DELETE", "FROM", "T", "WHERE", "ID", "=", "-2")
            self.assertEqual((r.returncode, r.stdout, r.stderr), (0, "", ""))
            r = run("SELECT * FROM T ORDER BY ID")
            self.assertEqual(r.stdout, "ID\tNAME\n1\tAda\n")
            r = run(stdin="DELETE FROM T;\n")
            self.assertEqual((r.returncode, r.stdout, r.stderr), (0, "", ""))
            r = run("SELECT * FROM T")
            self.assertEqual(r.stdout, "ID\tNAME\n")
            r = run("DELETE FROM T WHERE ID = 'x'")
            self.assertEqual(r.returncode, 2)
            self.assertEqual(r.stdout, "")
            self.assertIn("a2sql:", r.stderr)
            r = run("SELECT * FROM NOPE")
            self.assertEqual(r.returncode, 2)
            self.assertEqual(r.stdout, "")
            self.assertIn("a2sql:", r.stderr)

    def test_encode_rejects_string_rows_and_bad_directory(self):
        cols = [a2sql.Column("A", "TEXT", 4), a2sql.Column("B", "TEXT", 4)]
        for rows in ("AB", b"AB", [b"AB"], ["AB"], [bytearray(b"AB")]):
            with self.assertRaises(a2sql.SqlError, msg=repr(rows)):
                a2sql.encode_table(cols, rows)
        for bad_dir in (None, 123, b"/tmp"):
            with self.assertRaises(a2sql.SqlError, msg=repr(bad_dir)):
                a2sql.Database(bad_dir)

    def test_cli_json_output_and_errors(self):
        with tempfile.TemporaryDirectory(prefix="a2sql-json-") as tmp:
            def run(*sql):
                return subprocess.run(
                    [sys.executable, "-I", "-B", TOOL, "--json",
                     "-d", tmp, *sql],
                    capture_output=True, text=True, timeout=20)
            r = run("CREATE TABLE T (ID INT, NAME TEXT(4))")
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(json.loads(r.stdout), {"status": "ok"})
            r = run("INSERT INTO T VALUES (1, 'Ada')")
            self.assertEqual(json.loads(r.stdout), {"status": "ok"})
            r = run("SELECT * FROM T")
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(json.loads(r.stdout), {
                "columns": ["ID", "NAME"], "rows": [[1, "Ada"]]})
            r = run("SELECT * FROM NOPE")
            self.assertEqual(r.returncode, 2)
            self.assertEqual(r.stdout, "")
            self.assertIn("error", json.loads(r.stderr))


if __name__ == "__main__":
    unittest.main(verbosity=2)

#!/usr/bin/env python3
"""Host unit tests for tools/a2lisp.py (A2-2157)."""
from __future__ import annotations

import io
import json
import os
import subprocess
import sys
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import a2lisp  # noqa: E402

TOOL = os.path.join(os.path.dirname(os.path.abspath(__file__)), "a2lisp.py")


class ReaderTests(unittest.TestCase):
    def setUp(self):
        self.interp = a2lisp.Interpreter()

    def test_atoms_quote_dotted_pairs_and_printer(self):
        i = self.interp
        self.assertEqual(i.eval(i.read("42")), 42)
        self.assertEqual(i.eval(i.read("-17")), -17)
        self.assertIs(i.eval(i.read("T")), a2lisp.T)
        self.assertIs(i.eval(i.read("nil")), a2lisp.NIL)
        self.assertIs(i.eval(i.read("()")), a2lisp.NIL)
        sym = i.eval(i.read("'abc"))
        self.assertEqual(sym, i._intern_name("ABC"))
        self.assertEqual(a2lisp.to_string(sym), "ABC")
        self.assertEqual(a2lisp.to_string(i.eval(i.read("'(1 2 (3 . 4))"))),
                         "(1 2 (3 . 4))")
        pair = i.eval(i.read("'(a . b)"))
        self.assertEqual(a2lisp.to_string(pair), "(A . B)")
        self.assertEqual(a2lisp.to_string(i.eval(i.read("'(a . ())"))), "(A)")
        self.assertEqual(i.eval(i.read("'foo")), i.eval(i.read("'FOO")))
        self.assertEqual(i.run("; comment\n(+ 1 2) ; tail\n"), 3)
        self.assertEqual(i.run(""), a2lisp.NIL)
        self.assertEqual(i.eval(i.read("32767")), 32767)
        self.assertEqual(i.eval(i.read("-32768")), -32768)
        for bad in ("32768", "-32769", '"hi"', "@", "A" * 17):
            with self.assertRaises(a2lisp.LispError, msg=bad):
                i.read(bad)

    def test_reader_errors(self):
        for bad in ("", "   ; only a comment", ")", "(", "(1 2", "'", "(')",
                    "(a .)", "(. a)", "(a . b c)", "(a . b))", "(a .b)",
                    "(a . b", "1 2", "\"x\"", "'(1 2))"):
            with self.assertRaises(a2lisp.LispError, msg=bad):
                self.interp.read(bad)

    def test_reader_input_validation_and_huge_integers(self):
        for bad in (None, 123, b"(+ 1 2)", ["(+ 1 2)"]):
            with self.assertRaisesRegex(a2lisp.LispError, "string"):
                self.interp.read(bad)
        with self.assertRaisesRegex(a2lisp.LispError, "fixnum") as caught:
            self.interp.read("9" * 5000)
        self.assertLess(len(str(caught.exception)), 100)
        for bad in ("32768", "-32769", "0" * 5000 + "1"):
            with self.assertRaises(a2lisp.LispError, msg=bad[:20]):
                self.interp.read(bad)

    def test_failed_read_restores_heap_and_symbols(self):
        i = a2lisp.Interpreter(heap_max_cells=8)
        heap_before, syms_before = i.heap_cells, i.symbol_count
        with self.assertRaises(a2lisp.LispError):
            i.read("(a (b) c")
        self.assertEqual((i.heap_cells, i.symbol_count),
                         (heap_before, syms_before))
        with self.assertRaises(a2lisp.LispError):
            i.read("NEWSYMBOL 1")
        self.assertEqual((i.heap_cells, i.symbol_count),
                         (heap_before, syms_before))


class EvalTests(unittest.TestCase):
    def setUp(self):
        self.interp = a2lisp.Interpreter()

    def r(self, src):
        return self.interp.run(src)

    def test_arithmetic_comparisons_and_overflow(self):
        r = self.r
        self.assertEqual(r("(+ 1 2 3)"), 6)
        self.assertEqual(r("(+)"), 0)
        self.assertEqual(r("(*)"), 1)
        self.assertEqual(r("(* 2 3 4)"), 24)
        self.assertEqual(r("(- 10 3 2)"), 5)
        self.assertEqual(r("(- 5)"), -5)
        self.assertEqual(r("(/ 7 2)"), 3)
        self.assertEqual(r("(/ -7 2)"), -3)
        self.assertEqual(r("(/ 7 -2)"), -3)
        self.assertEqual(r("(/ -7 -2)"), 3)
        self.assertEqual(r("(/ 100 5 2)"), 10)
        self.assertIs(r("(= 2 2)"), a2lisp.T)
        self.assertIs(r("(= 2 3)"), a2lisp.NIL)
        self.assertIs(r("(< 1 2)"), a2lisp.T)
        self.assertIs(r("(<= 2 2)"), a2lisp.T)
        self.assertIs(r("(> 3 2)"), a2lisp.T)
        self.assertIs(r("(>= 2 3)"), a2lisp.NIL)
        self.assertEqual(r("(if (= 2 2) 'yes 'no)"), self.interp.run("'yes"))
        for bad in ("(+ 32767 1)", "(- -32768 1)", "(* 200 200)",
                    "(- -32768)", "(/ -32768 -1)", "(/ 1 0)", "(+ 1 'a)",
                    "(/ 5)", "(= 1)", "(< 1 'x)", "(nope 1)"):
            with self.assertRaises(a2lisp.LispError, msg=bad):
                r(bad)

    def test_cons_list_and_predicates(self):
        r = self.r
        self.assertEqual(a2lisp.to_string(r("(cons 1 2)")), "(1 . 2)")
        self.assertEqual(a2lisp.to_string(r("(cons 1 (cons 2 3))")),
                         "(1 2 . 3)")
        self.assertEqual(r("(car (cons 1 2))"), 1)
        self.assertEqual(r("(cdr (cons 1 2))"), 2)
        self.assertEqual(a2lisp.to_string(r("(list 1 2 3)")), "(1 2 3)")
        self.assertIs(r("(list)"), a2lisp.NIL)
        self.assertIs(r("(null? '())"), a2lisp.T)
        self.assertIs(r("(null? 0)"), a2lisp.NIL)
        self.assertIs(r("(not NIL)"), a2lisp.T)
        self.assertIs(r("(not 1)"), a2lisp.NIL)
        self.assertIs(r("(eq? 'a 'A)"), a2lisp.T)
        self.assertIs(r("(eq? 2 2)"), a2lisp.T)
        self.assertIs(r("(eq? '(1) '(1))"), a2lisp.NIL)
        self.assertEqual(r("(define x (list 1))"), self.interp.run("'x"))
        self.assertIs(r("(eq? x x)"), a2lisp.T)
        for bad in ("(car 1)", "(cdr NIL)", "(car NIL)", "(cons 1)",
                    "(list 1 . 2)", "(null?)", "(eq? 1)", "(list 1 2 . 3)"):
            with self.assertRaises(a2lisp.LispError, msg=bad):
                r(bad)

    def test_special_forms_quote_if_define(self):
        r = self.r
        self.assertEqual(a2lisp.to_string(r("(quote (+ 1 2))")), "(+ 1 2)")
        self.assertEqual(a2lisp.to_string(r("'(+ 1 2)")), "(+ 1 2)")
        self.assertEqual(r("(if NIL 1 2)"), 2)
        self.assertEqual(r("(if '() 1 2)"), 2)
        self.assertEqual(r("(if 0 1 2)"), 1)
        self.assertEqual(r("(if T 7 (/ 1 0))"), 7)
        self.assertEqual(r("(if NIL (/ 1 0) 8)"), 8)
        self.assertEqual(r("(if T 7 (no-such-fn))"), 7)
        self.assertIs(r("(if NIL 1)"), a2lisp.NIL)
        self.assertEqual(a2lisp.to_string(r("(define x 41)")), "X")
        self.assertEqual(r("(+ x 1)"), 42)
        self.assertEqual(a2lisp.to_string(r("(define (square n) (* n n))")),
                         "SQUARE")
        self.assertEqual(r("(square 7)"), 49)
        self.assertEqual(r("(define (three) 1 2 3)"), self.interp.run("'three"))
        self.assertEqual(r("(three)"), 3)
        for bad in ("(define)", "(define x)", "(define x 1 2)",
                    "(define 1 2)", "(define NIL 1)", "(define IF 1)",
                    "(define T 1)", "(define (f) )", "(if)", "(if T)",
                    "(if T 1 2 3)", "(quote)", "(quote 1 2)", "NOPE"):
            with self.assertRaises(a2lisp.LispError, msg=bad):
                r(bad)

    def test_lambda_closures_and_let(self):
        r = self.r
        self.assertEqual(r("((lambda (x y) (+ (* x 2) y)) 3 4)"), 10)
        r("(define (adder n) (lambda (x) (+ n x)))")
        self.assertEqual(r("((adder 3) 4)"), 7)
        r("(define add5 (adder 5))")
        self.assertEqual(r("(add5 10)"), 15)
        r("(define x 10)")
        self.assertEqual(r("(let ((x 1)) x)"), 1)
        self.assertEqual(r("x"), 10)
        self.assertEqual(r("((lambda (x) x) 99)"), 99)
        self.assertEqual(r("(let ((x 1)) (let ((x 2) (y x)) (+ x y)))"), 3)
        self.assertEqual(r("(let () 9)"), 9)
        self.assertEqual(r("(let ((x 1)) 2 3)"), 3)
        self.assertEqual(r("(let ((x 1)) (let ((y x)) y))"), 1)
        r("(define (get-x) x)")
        self.assertEqual(r("(let ((x 1)) (get-x))"), 10)
        self.assertEqual(r("(let ((z 3)) z)"), 3)
        with self.assertRaises(a2lisp.LispError):
            r("z")
        for bad in ("((lambda (x) x))", "((lambda (x) x) 1 2)",
                    "(lambda (x x) x)", "(lambda (T) T)", "(lambda (x))",
                    "(lambda x x)", "(let (x) x)", "(let ((x 1 2)) x)",
                    "(let ((x 1)) )", "(let ((1 2)) 1)",
                    "(let ((x 1) (x 2)) x)", "(let ((x 1)))",
                    "(let ((x 1)) (define NIL 2))",
                    "(define (f x x) x)", "(define (f T) T)"):
            with self.assertRaises(a2lisp.LispError, msg=bad):
                r(bad)

    def test_recursive_programs(self):
        r = self.r
        r("(define (fact n) (if (= n 0) 1 (* n (fact (- n 1)))))")
        self.assertEqual(r("(fact 5)"), 120)
        r("(define (len xs) (if (null? xs) 0 (+ 1 (len (cdr xs)))))")
        self.assertEqual(r("(len '(a b c d))"), 4)
        self.assertEqual(r("(len '())"), 0)
        r("(define (rev xs acc) (if (null? xs) acc "
          "(rev (cdr xs) (cons (car xs) acc))))")
        self.assertEqual(a2lisp.to_string(r("(rev '(1 2 3) '())")), "(3 2 1)")
        r("(define (map f xs) (if (null? xs) '() "
          "(cons (f (car xs)) (map f (cdr xs)))))")
        self.assertEqual(
            a2lisp.to_string(r("(map (lambda (x) (* x x)) '(1 2 3))")),
            "(1 4 9)")

    def test_limits_heap_symbols_depth(self):
        self.assertEqual(a2lisp.CELL_BYTES, 4)
        self.assertEqual(a2lisp.HEAP_MAX_CELLS, 8192)
        self.assertEqual(a2lisp.HEAP_BYTES, 32768)
        self.assertEqual(a2lisp.MAX_SYMBOLS, 256)
        self.assertEqual(a2lisp.MAX_SYMBOL_LEN, 16)
        self.assertEqual(a2lisp.MAX_EVAL_DEPTH, 128)
        self.assertEqual((a2lisp.FIXNUM_MIN, a2lisp.FIXNUM_MAX),
                         (-32768, 32767))
        default = a2lisp.Interpreter()
        self.assertEqual(default.heap_max_cells, a2lisp.HEAP_MAX_CELLS)
        self.assertEqual(default.heap_cells, 0)
        for bad in (0, -1, a2lisp.HEAP_MAX_CELLS + 1, True, "8"):
            with self.assertRaises(ValueError, msg=repr(bad)):
                a2lisp.Interpreter(heap_max_cells=bad)
        # Each '(cons 1 2)' read uses 3 AST cells plus 1 result cell.
        low = a2lisp.Interpreter(heap_max_cells=8)
        low.eval(low.read("(cons 1 2)"))
        self.assertEqual(low.heap_cells, 4)
        low.eval(low.read("(cons 3 4)"))
        self.assertEqual(low.heap_cells, 8)
        with self.assertRaises(a2lisp.LispError):
            low.read("(cons 5 6)")
        self.assertEqual(low.heap_cells, 8)
        # Symbol table stops at MAX_SYMBOLS unique names.
        sym_interp = a2lisp.Interpreter()
        with self.assertRaises(a2lisp.LispError):
            for n in range(a2lisp.MAX_SYMBOLS + 20):
                sym_interp.read(f"SYM{n}")
        self.assertEqual(sym_interp.symbol_count, a2lisp.MAX_SYMBOLS)
        # Recursive evaluation and reader nesting are depth-bounded.
        with self.assertRaises(a2lisp.LispError) as cm:
            self.r("(define (loop x) (loop x)) (loop 1)")
        self.assertIn("depth", str(cm.exception))
        with self.assertRaises(a2lisp.LispError):
            self.interp.read("(" * (a2lisp.MAX_EVAL_DEPTH + 2)
                             + ")" * (a2lisp.MAX_EVAL_DEPTH + 2))

    def test_misc_errors_and_arity(self):
        self.interp.run("(define x 1)")
        for bad in ("(set! x 2)", "((lambda (x) x) 1 2)", "(1 2)",
                    "(+ 1 'a)", "(car 1)", "(let ((x 1)) )",
                    "(cons 1 . 2)", "(null? 1 2)", "(not)",
                    "(eq? 1)", "(+ 1 2 . 3)", "(define x 1 2)"):
            with self.assertRaises(a2lisp.LispError, msg=bad):
                self.interp.run(bad)

    def test_failed_run_read_restores_heap_and_symbols(self):
        i = a2lisp.Interpreter(heap_max_cells=8)
        heap_before, syms_before = i.heap_cells, i.symbol_count
        with self.assertRaises(a2lisp.LispError):
            i.run("(a) (b")
        self.assertEqual((i.heap_cells, i.symbol_count),
                         (heap_before, syms_before))
        for bad in (None, 123, b"(+ 1 2)", ["(+ 1 2)"]):
            with self.assertRaisesRegex(a2lisp.LispError, "string"):
                i.run(bad)

    def test_eval_validates_fixnum_values(self):
        i = a2lisp.Interpreter()
        for bad in (32768, -32769, 100000, -100000):
            with self.assertRaisesRegex(a2lisp.LispError, "fixnum"):
                i.eval(bad)
        self.assertEqual(i.eval(32767), 32767)
        self.assertEqual(i.eval(-32768), -32768)
        self.assertEqual(i.eval(0), 0)
        with self.assertRaises(a2lisp.LispError):
            i.eval(True)

    def test_list_heap_exhaustion_is_atomic(self):
        i = a2lisp.Interpreter(heap_max_cells=8)
        expr = i.read("(list 1 2 3)")
        self.assertEqual(i.heap_cells, 4)
        self.assertEqual(a2lisp.to_string(i.eval(expr)), "(1 2 3)")
        self.assertEqual(i.heap_cells, 7)
        with self.assertRaisesRegex(a2lisp.LispError, "heap limit"):
            i.eval(expr)
        self.assertEqual(i.heap_cells, 7)


class CliTests(unittest.TestCase):
    def test_cli_expression_stdin_and_error(self):
        def run(*args, stdin=None):
            return subprocess.run(
                [sys.executable, "-I", "-B", TOOL, *args],
                input=stdin, capture_output=True, text=True, timeout=20)
        r = run("(+ 1 2)")
        self.assertEqual((r.returncode, r.stdout, r.stderr), (0, "3\n", ""))
        r = run(stdin="(define (sq x) (* x x))\n(sq 9)\n")
        self.assertEqual((r.returncode, r.stdout), (0, "81\n"))
        r = run("(define x 5)", "x")
        self.assertEqual((r.returncode, r.stdout), (0, "5\n"))
        r = run("'(1 2)")
        self.assertEqual((r.returncode, r.stdout), (0, "(1 2)\n"))
        for bad in ("(/ 1 0)", "(+ 1 2", "(set! x 1)"):
            r = run(bad)
            self.assertEqual(r.returncode, 2, msg=bad)
            self.assertEqual(r.stdout, "", msg=bad)
            self.assertIn("a2lisp:", r.stderr, msg=bad)

    def test_cli_json_result_and_errors(self):
        def run(*args, stdin=None):
            return subprocess.run(
                [sys.executable, "-I", "-B", TOOL, *args],
                input=stdin, capture_output=True, text=True, timeout=20)
        r = run("--json", "(+ 1 2)")
        self.assertEqual((r.returncode, r.stderr), (0, ""))
        expected = {"status": "ok", "result": "3", "heap_cells": 3,
                    "heap_max_cells": a2lisp.HEAP_MAX_CELLS,
                    "symbol_count": 23}
        self.assertEqual(json.loads(r.stdout), expected)
        self.assertEqual(r.stdout, json.dumps(expected, sort_keys=True,
                                              separators=(",", ":")) + "\n")
        r = run("--json", stdin="'(a b)\n")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(json.loads(r.stdout)["result"], "(A B)")
        r = run("--json", stdin="")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(json.loads(r.stdout)["result"], "NIL")
        r = run("--json", "(/ 1 0)")
        self.assertEqual((r.returncode, r.stdout), (2, ""))
        self.assertEqual(json.loads(r.stderr), {"error": "/: division by zero"})
        r = run("--json", stdin="9" * 5000)
        self.assertEqual((r.returncode, r.stdout), (2, ""))
        self.assertIn("fixnum", json.loads(r.stderr)["error"])

    def test_main_handles_stdin_decode_error(self):
        class BadStdin:
            def read(self):
                raise UnicodeDecodeError("utf-8", b"\xff", 0, 1, "invalid")
        out, err = io.StringIO(), io.StringIO()
        with mock.patch.object(sys, "stdin", BadStdin()), \
                mock.patch.object(sys, "stdout", out), \
                mock.patch.object(sys, "stderr", err):
            rc = a2lisp.main(["--json"])
        self.assertEqual(rc, 2)
        self.assertEqual(out.getvalue(), "")
        self.assertIn("cannot read stdin", json.loads(err.getvalue())["error"])


if __name__ == "__main__":
    unittest.main(verbosity=2)

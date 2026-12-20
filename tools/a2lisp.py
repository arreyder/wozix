#!/usr/bin/env python3
"""a2lisp -- minimal Lisp reference for a 64K-class guest.

Host reference interpreter for the design in docs/architecture/a2lisp.md.

Subset:
    integers (signed 16-bit fixnums), symbols, cons cells, NIL/T
    special forms: quote, if, define, lambda, let
    primitives: + - * / = < <= > >=, cons car cdr list null? not eq?

Heap limits sized for a 64K-class guest:
    cons cell = 4 bytes (two 16-bit references), 8192 cells = 32 KiB,
    symbol table <= 256 symbols (names <= 16 chars), nesting depth <= 128.
No strings, vectors, macros, set!, I/O, or garbage collector in this
reference.  Run tests:  python3 tools/test-a2lisp.py
"""
from __future__ import annotations

import argparse
import json
import re
import sys
from dataclasses import dataclass

__all__ = [
    "LispError", "Symbol", "Cons", "Interpreter", "to_string",
    "NIL", "T", "FIXNUM_MIN", "FIXNUM_MAX", "CELL_BYTES",
    "HEAP_MAX_CELLS", "HEAP_BYTES", "MAX_SYMBOLS", "MAX_SYMBOL_LEN",
    "MAX_EVAL_DEPTH",
]

# 64K-class sizing limits.
CELL_BYTES = 4                    # two 16-bit references per cons cell
HEAP_MAX_CELLS = 8192             # 32 KiB: half of a 64 KiB address map
HEAP_BYTES = CELL_BYTES * HEAP_MAX_CELLS
MAX_SYMBOLS = 256
MAX_SYMBOL_LEN = 16
MAX_EVAL_DEPTH = 128
FIXNUM_MIN = -32768
FIXNUM_MAX = 32767

_INT_TOKEN = re.compile(r"^-?[0-9]+$")
_SYMBOL_CHARS = frozenset(
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789"
    "_+-*/<>=?!%&")
_DELIMS = " \t\r\n();'\""
_SPECIAL_FORMS = frozenset({"QUOTE", "IF", "DEFINE", "LAMBDA", "LET"})


class LispError(ValueError):
    """Reader/evaluation/type/limit error."""


class Symbol:
    __slots__ = ("name",)

    def __init__(self, name: str):
        self.name = name

    def __repr__(self):
        return self.name

    def __eq__(self, other):
        return isinstance(other, Symbol) and self.name == other.name

    def __hash__(self):
        return hash(self.name)


class Cons:
    __slots__ = ("car", "cdr")

    def __init__(self, car, cdr):
        self.car = car
        self.cdr = cdr

    def __repr__(self):
        return to_string(self)


NIL = Symbol("NIL")
T = Symbol("T")


@dataclass(frozen=True)
class _Builtin:
    name: str
    fn: object


@dataclass(frozen=True)
class _Closure:
    params: tuple
    body: tuple
    env: "_Env"


class _Env:
    __slots__ = ("bindings", "parent")

    def __init__(self, parent=None):
        self.bindings = {}
        self.parent = parent

    def lookup(self, sym: Symbol):
        env = self
        while env is not None:
            if sym in env.bindings:
                return env.bindings[sym]
            env = env.parent
        raise LispError(f"unbound symbol {sym.name}")

    def define(self, sym: Symbol, value):
        self.bindings[sym] = value


def _is_int(value) -> bool:
    return isinstance(value, int) and not isinstance(value, bool)


def to_string(value) -> str:
    if value is NIL:
        return "NIL"
    if isinstance(value, Symbol):
        return value.name
    if _is_int(value):
        return str(value)
    if isinstance(value, Cons):
        parts = []
        cur = value
        while isinstance(cur, Cons):
            parts.append(to_string(cur.car))
            cur = cur.cdr
        if cur is NIL:
            return "(" + " ".join(parts) + ")"
        return "(" + " ".join(parts) + " . " + to_string(cur) + ")"
    if isinstance(value, _Closure):
        return "#<lambda>"
    if isinstance(value, _Builtin):
        return f"#<builtin {value.name}>"
    return f"#<{type(value).__name__}>"


class _Reader:
    def __init__(self, interp: "Interpreter", text: str):
        self.interp = interp
        self.text = text
        self.pos = 0
        self.depth = 0

    def _skip(self) -> None:
        n = len(self.text)
        while self.pos < n:
            ch = self.text[self.pos]
            if ch.isspace():
                self.pos += 1
            elif ch == ";":
                while self.pos < n and self.text[self.pos] not in "\r\n":
                    self.pos += 1
            else:
                break

    def _read_expr(self):
        self._skip()
        if self.pos >= len(self.text):
            raise LispError("unexpected end of input")
        if self.depth >= MAX_EVAL_DEPTH:
            raise LispError("reader nesting limit exceeded")
        self.depth += 1
        try:
            ch = self.text[self.pos]
            if ch == "(":
                self.pos += 1
                return self._read_list()
            if ch == ")":
                raise LispError("unexpected ')'")
            if ch == "'":
                self.pos += 1
                quoted = self._read_expr()
                quote = self.interp._intern_name("QUOTE")
                return self.interp._make_cons(
                    quote, self.interp._make_cons(quoted, NIL))
            if ch == '"':
                raise LispError("string literals are not supported")
            return self._read_atom()
        finally:
            self.depth -= 1

    def _read_list(self):
        items = []
        while True:
            self._skip()
            if self.pos >= len(self.text):
                raise LispError("unterminated list")
            ch = self.text[self.pos]
            if ch == ")":
                self.pos += 1
                result = NIL
                for item in reversed(items):
                    result = self.interp._make_cons(item, result)
                return result
            if ch == ".":
                if self.pos + 1 < len(self.text) and \
                        self.text[self.pos + 1] not in _DELIMS:
                    raise LispError("invalid dotted pair")
                if not items:
                    raise LispError("misplaced dot")
                self.pos += 1
                tail = self._read_expr()
                self._skip()
                if self.pos >= len(self.text) or self.text[self.pos] != ")":
                    raise LispError("dotted pair must end the list")
                self.pos += 1
                result = tail
                for item in reversed(items):
                    result = self.interp._make_cons(item, result)
                return result
            items.append(self._read_expr())

    def _read_atom(self):
        start = self.pos
        n = len(self.text)
        while self.pos < n and self.text[self.pos] not in _DELIMS:
            self.pos += 1
        token = self.text[start:self.pos]
        if not token:
            raise LispError("unexpected character")
        if _INT_TOKEN.fullmatch(token):
            try:
                value = int(token)
            except ValueError:
                value = None
            if value is None or not FIXNUM_MIN <= value <= FIXNUM_MAX:
                shown = token if len(token) <= 24 else token[:21] + "..."
                raise LispError(f"integer out of 16-bit fixnum range: {shown}")
            return value
        if len(token) > MAX_SYMBOL_LEN:
            raise LispError(f"symbol too long: {token}")
        if any(ch not in _SYMBOL_CHARS for ch in token):
            raise LispError(f"invalid symbol: {token}")
        return self.interp._intern_name(token.upper())

    def read_all(self):
        forms = []
        while True:
            self._skip()
            if self.pos >= len(self.text):
                return forms
            forms.append(self._read_expr())


class Interpreter:
    """Minimal Lisp interpreter with fixed 64K-class heap/symbol limits."""

    def __init__(self, heap_max_cells: int = HEAP_MAX_CELLS):
        if (isinstance(heap_max_cells, bool)
                or not isinstance(heap_max_cells, int)
                or not 1 <= heap_max_cells <= HEAP_MAX_CELLS):
            raise ValueError(
                f"heap_max_cells must be between 1 and {HEAP_MAX_CELLS}")
        self.heap_max_cells = heap_max_cells
        self.heap_cells = 0
        self.symbols = {"NIL": NIL, "T": T}
        self._global = _Env()
        self._depth = 0
        for name in _SPECIAL_FORMS:
            self._intern_name(name)
        self._install_builtins()

    @property
    def symbol_count(self) -> int:
        return len(self.symbols)

    def _intern_name(self, name: str) -> Symbol:
        if not isinstance(name, str) or not name or len(name) > MAX_SYMBOL_LEN:
            raise LispError(f"invalid symbol name {name!r}")
        sym = self.symbols.get(name)
        if sym is not None:
            return sym
        if len(self.symbols) >= MAX_SYMBOLS:
            raise LispError("symbol table limit exceeded")
        sym = Symbol(name)
        self.symbols[name] = sym
        return sym

    def _make_cons(self, car, cdr) -> Cons:
        if self.heap_cells >= self.heap_max_cells:
            raise LispError("heap limit exceeded")
        self.heap_cells += 1
        return Cons(car, cdr)

    def _install_builtins(self) -> None:
        def add(name, fn):
            self._global.define(self._intern_name(name), _Builtin(name, fn))
        add("+", self._prim_add)
        add("-", self._prim_sub)
        add("*", self._prim_mul)
        add("/", self._prim_div)
        add("=", lambda args: self._cmp(args, "=", lambda a, b: a == b))
        add("<", lambda args: self._cmp(args, "<", lambda a, b: a < b))
        add("<=", lambda args: self._cmp(args, "<=", lambda a, b: a <= b))
        add(">", lambda args: self._cmp(args, ">", lambda a, b: a > b))
        add(">=", lambda args: self._cmp(args, ">=", lambda a, b: a >= b))
        add("CONS", self._prim_cons)
        add("CAR", self._prim_car)
        add("CDR", self._prim_cdr)
        add("LIST", self._prim_list)
        add("NULL?", self._prim_null)
        add("NOT", self._prim_null)
        add("EQ?", self._prim_eq)

    @staticmethod
    def _require_source(text, where: str) -> str:
        if not isinstance(text, str):
            raise LispError(f"{where}: input must be a string")
        return text

    def read(self, text: str):
        self._require_source(text, "read")
        heap_before = self.heap_cells
        symbols_before = dict(self.symbols)
        try:
            reader = _Reader(self, text)
            expr = reader._read_expr()
            reader._skip()
            if reader.pos < len(text):
                raise LispError("trailing input after expression")
            return expr
        except LispError:
            self.heap_cells = heap_before
            self.symbols = symbols_before
            raise

    def eval(self, expr, env=None):
        return self._eval(expr, self._global if env is None else env)

    def run(self, text: str):
        self._require_source(text, "run")
        heap_before = self.heap_cells
        symbols_before = dict(self.symbols)
        try:
            forms = _Reader(self, text).read_all()
        except LispError:
            self.heap_cells = heap_before
            self.symbols = symbols_before
            raise
        result = NIL
        for form in forms:
            result = self._eval(form, self._global)
        return result

    # --- evaluation ---------------------------------------------------------
    def _list_items(self, value, where: str) -> list:
        out = []
        cur = value
        while isinstance(cur, Cons):
            out.append(cur.car)
            cur = cur.cdr
        if cur is not NIL:
            raise LispError(f"{where}: proper list required")
        return out

    def _check_bindable(self, sym, where: str) -> Symbol:
        if not isinstance(sym, Symbol):
            raise LispError(f"{where}: symbol required")
        if sym in (NIL, T) or sym.name in _SPECIAL_FORMS:
            raise LispError(f"{where}: cannot bind reserved symbol {sym.name}")
        return sym

    def _eval(self, expr, env: _Env):
        if self._depth >= MAX_EVAL_DEPTH:
            raise LispError("evaluation depth limit exceeded")
        self._depth += 1
        try:
            if _is_int(expr):
                return self._check_fixnum(expr, "eval")
            if isinstance(expr, Symbol):
                if expr is NIL or expr is T:
                    return expr
                return env.lookup(expr)
            if not isinstance(expr, Cons):
                raise LispError(f"cannot evaluate {to_string(expr)}")
            items = self._list_items(expr, "call")
            if not items:
                return NIL
            head = items[0]
            if isinstance(head, Symbol):
                name = head.name
                if name == "QUOTE":
                    if len(items) != 2:
                        raise LispError("QUOTE expects 1 argument")
                    return items[1]
                if name == "IF":
                    if len(items) not in (3, 4):
                        raise LispError("IF expects 2 or 3 arguments")
                    test = self._eval(items[1], env)
                    if test is not NIL:
                        return self._eval(items[2], env)
                    return self._eval(items[3], env) if len(items) == 4 else NIL
                if name == "DEFINE":
                    return self._eval_define(items, env)
                if name == "LAMBDA":
                    return self._make_lambda(items, env)
                if name == "LET":
                    return self._eval_let(items, env)
            fn = self._eval(head, env)
            args = [self._eval(arg, env) for arg in items[1:]]
            return self._apply(fn, args)
        finally:
            self._depth -= 1

    def _eval_define(self, items, env: _Env):
        if len(items) < 3:
            raise LispError("DEFINE expects a name and value/body")
        target = items[1]
        if isinstance(target, Symbol):
            if len(items) != 3:
                raise LispError("DEFINE variable expects one value")
            name = self._check_bindable(target, "DEFINE")
            env.define(name, self._eval(items[2], env))
            return name
        if isinstance(target, Cons):
            header = self._list_items(target, "DEFINE function")
            if not header:
                raise LispError("DEFINE function needs a name")
            name = self._check_bindable(header[0], "DEFINE")
            params = self._parse_params(header[1:], "DEFINE")
            body = tuple(items[2:])
            if not body:
                raise LispError("DEFINE function needs a body")
            env.define(name, _Closure(params, body, env))
            return name
        raise LispError("DEFINE expects a symbol or function header")

    def _parse_params(self, raw_params, where: str) -> tuple:
        params = []
        seen = set()
        for sym in raw_params:
            self._check_bindable(sym, where)
            if sym in seen:
                raise LispError(f"{where}: duplicate parameter {sym.name}")
            seen.add(sym)
            params.append(sym)
        return tuple(params)

    def _make_lambda(self, items, env: _Env) -> _Closure:
        if len(items) < 3:
            raise LispError("LAMBDA expects parameters and a body")
        raw_params = self._list_items(items[1], "LAMBDA parameters")
        params = self._parse_params(raw_params, "LAMBDA")
        return _Closure(params, tuple(items[2:]), env)

    def _eval_let(self, items, env: _Env):
        if len(items) < 3:
            raise LispError("LET expects bindings and a body")
        raw_bindings = self._list_items(items[1], "LET bindings")
        bindings = []
        seen = set()
        for raw in raw_bindings:
            pair = self._list_items(raw, "LET binding")
            if len(pair) != 2:
                raise LispError("LET binding must be (name expr)")
            sym = self._check_bindable(pair[0], "LET")
            if sym in seen:
                raise LispError(f"LET: duplicate binding {sym.name}")
            seen.add(sym)
            bindings.append((sym, self._eval(pair[1], env)))
        local = _Env(env)
        for sym, value in bindings:
            local.define(sym, value)
        return self._eval_body(items[2:], local)

    def _eval_body(self, forms, env: _Env):
        result = NIL
        for form in forms:
            result = self._eval(form, env)
        return result

    def _apply(self, fn, args):
        if isinstance(fn, _Builtin):
            return fn.fn(args)
        if isinstance(fn, _Closure):
            if len(args) != len(fn.params):
                raise LispError(
                    f"arity mismatch: expected {len(fn.params)}, got {len(args)}")
            local = _Env(fn.env)
            for sym, value in zip(fn.params, args):
                local.define(sym, value)
            return self._eval_body(fn.body, local)
        raise LispError(f"not callable: {to_string(fn)}")

    # --- primitives ---------------------------------------------------------
    def _expect_int(self, value, where: str) -> int:
        if not _is_int(value):
            raise LispError(f"{where}: expected integer, got {to_string(value)}")
        return value

    def _check_fixnum(self, value: int, where: str) -> int:
        if not FIXNUM_MIN <= value <= FIXNUM_MAX:
            raise LispError(f"{where}: fixnum overflow ({value})")
        return value

    def _prim_add(self, args):
        total = 0
        for arg in args:
            total = self._check_fixnum(
                total + self._expect_int(arg, "+"), "+")
        return total

    def _prim_sub(self, args):
        if not args:
            raise LispError("- expects at least 1 argument")
        result = self._expect_int(args[0], "-")
        if len(args) == 1:
            return self._check_fixnum(-result, "-")
        for arg in args[1:]:
            result = self._check_fixnum(
                result - self._expect_int(arg, "-"), "-")
        return result

    def _prim_mul(self, args):
        total = 1
        for arg in args:
            total = self._check_fixnum(
                total * self._expect_int(arg, "*"), "*")
        return total

    def _prim_div(self, args):
        if len(args) < 2:
            raise LispError("/ expects at least 2 arguments")
        result = self._expect_int(args[0], "/")
        for arg in args[1:]:
            divisor = self._expect_int(arg, "/")
            if divisor == 0:
                raise LispError("/: division by zero")
            quotient = abs(result) // abs(divisor)
            if (result < 0) != (divisor < 0):
                quotient = -quotient
            result = self._check_fixnum(quotient, "/")
        return result

    def _cmp(self, args, name, op):
        if len(args) != 2:
            raise LispError(f"{name} expects 2 arguments")
        a = self._expect_int(args[0], name)
        b = self._expect_int(args[1], name)
        return T if op(a, b) else NIL

    def _prim_cons(self, args):
        if len(args) != 2:
            raise LispError("CONS expects 2 arguments")
        return self._make_cons(args[0], args[1])

    def _prim_car(self, args):
        if len(args) != 1:
            raise LispError("CAR expects 1 argument")
        if not isinstance(args[0], Cons):
            raise LispError("CAR expects a cons cell")
        return args[0].car

    def _prim_cdr(self, args):
        if len(args) != 1:
            raise LispError("CDR expects 1 argument")
        if not isinstance(args[0], Cons):
            raise LispError("CDR expects a cons cell")
        return args[0].cdr

    def _prim_list(self, args):
        if self.heap_cells + len(args) > self.heap_max_cells:
            raise LispError("heap limit exceeded")
        result = NIL
        for arg in reversed(args):
            result = self._make_cons(arg, result)
        return result

    def _prim_null(self, args):
        if len(args) != 1:
            raise LispError("NULL? expects 1 argument")
        return T if args[0] is NIL else NIL

    def _prim_eq(self, args):
        if len(args) != 2:
            raise LispError("EQ? expects 2 arguments")
        a, b = args
        if isinstance(a, Symbol) and isinstance(b, Symbol):
            same = a.name == b.name
        elif _is_int(a) and _is_int(b):
            same = a == b
        else:
            same = a is b
        return T if same else NIL


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(
        prog="a2lisp.py",
        description="Minimal Lisp reference for a 64K-class guest.")
    parser.add_argument("--json", action="store_true",
                        help="emit machine-readable JSON result/error")
    parser.add_argument("program", nargs="*",
                        help="Lisp forms to evaluate (stdin if omitted)")
    args = parser.parse_args(argv)

    def fail(message):
        if args.json:
            print(json.dumps({"error": message}, sort_keys=True,
                             separators=(",", ":")), file=sys.stderr)
        else:
            print(f"a2lisp: {message}", file=sys.stderr)
        return 2

    interp = Interpreter()
    try:
        if args.program:
            text = " ".join(args.program)
        else:
            try:
                text = sys.stdin.read()
            except (OSError, UnicodeError) as exc:
                return fail(f"cannot read stdin: {exc}")
        try:
            text.encode("utf-8")
        except UnicodeEncodeError as exc:
            return fail(f"input is not valid UTF-8: {exc}")
        result = interp.run(text)
    except LispError as exc:
        return fail(str(exc))
    if args.json:
        print(json.dumps({
            "status": "ok",
            "result": to_string(result),
            "heap_cells": interp.heap_cells,
            "heap_max_cells": interp.heap_max_cells,
            "symbol_count": interp.symbol_count,
        }, sort_keys=True, separators=(",", ":")))
    else:
        print(to_string(result))
    return 0


if __name__ == "__main__":
    sys.exit(main())

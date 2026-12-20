#!/usr/bin/env python3
"""a2forth -- small HOST-side bounded 16-bit Forth reference interpreter (A2-2154/A2-2281).

This is a deterministic reference model for the Forth dialect planned for
the Apple II / Wozix guest (see docs/a2forth.md).  It is HOST-only: no
guest bytes, no emulator, no serial or network I/O.

Model:
  * Cells are 16-bit unsigned bit patterns on the stack and in memory;
    arithmetic wraps modulo 65536, signed operations use two's complement.
  * Booleans are TRUE = 0xFFFF (-1) and FALSE = 0.  Numbers are parsed in
    the current BASE (DECIMAL by default; HEX sets 16), and $FF / 0xFF /
    %1010 prefixes are accepted regardless of BASE.
  * Memory is a 64 KiB byte-addressed array with little-endian 16-bit cells.
    The reference data space starts at DATA_START (0x8000).
  * Colon definitions compile to a small threaded instruction list.  Control
    flow words are immediate (compile-only where noted): IF/ELSE/THEN,
    BEGIN/UNTIL/AGAIN/WHILE/REPEAT, DO/LOOP (I, J, LEAVE), EXIT and RECURSE.
  * DO takes ( limit start -- ) so `10 0 DO I . LOOP` prints 0..9.
  * Division truncates the quotient toward zero; MOD has the dividend's sign.
  * Memory cells are stored little-endian; words are case-insensitive.
  * Bounded execution (A2-2281): step, call-depth, data-stack, return-stack,
    output, source-size and optional wall-clock timeout limits fail closed
    with ForthLimitError instead of hanging or exhausting memory.
  * `--json` emits deterministic a2forth-result-v1 objects (including error
    state); `--script FILE` runs a bounded a2forth-script-v1 validator
    manifest of independent cases and emits a2forth-script-result-v1.

Usage:
    python3 tools/a2forth.py -e ': SQUARE DUP * ; 9 SQUARE .'
    python3 tools/a2forth.py program.fs
    python3 tools/a2forth.py --json -e '1 2 + .'
    python3 tools/a2forth.py --script tests.fs.json [--json]
    python3 tools/a2forth.py --words

Exit status: 0 ok, 1 Forth error/limit or validator failure, 2 usage/file/input error.
"""
import argparse
import json
import math
import sys
import time
from dataclasses import dataclass
from pathlib import Path

CELL_MASK = 0xFFFF
TRUE = 0xFFFF
FALSE = 0
DATA_START = 0x8000
MEM_SIZE = 0x10000
DIGITS = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ"

DEFAULT_MAX_STEPS = 1_000_000
DEFAULT_MAX_DEPTH = 128
DEFAULT_MAX_STACK = 256
DEFAULT_MAX_RSTACK = 128
DEFAULT_MAX_OUTPUT = 65536
DEFAULT_MAX_SOURCE_BYTES = 65536
MAX_DEPTH_CEILING = 200
MAX_STEPS_CEILING = 10_000_000
MAX_STACK_CEILING = 65535
MAX_OUTPUT_CEILING = 1_048_576
MAX_SOURCE_BYTES_CEILING = 1_048_576
MAX_SCRIPT_CASES = 256
MAX_SCRIPT_BYTES = 1_048_576
SCRIPT_SCHEMA = "a2forth-script-v1"
RESULT_SCHEMA = "a2forth-result-v1"
SCRIPT_RESULT_SCHEMA = "a2forth-script-result-v1"


class ForthError(Exception):
    """Forth source/runtime error (undefined word, stack underflow, ...)."""


class ForthLimitError(ForthError):
    """Deterministic execution bound or optional wall-clock timeout exceeded."""


class InputError(ValueError):
    """CLI source/input/script validation error (exit 2)."""


def u16(value):
    return value & CELL_MASK


def s16(value):
    value &= CELL_MASK
    return value - 0x10000 if value & 0x8000 else value


def _trunc_divmod(a, b):
    """Signed 16-bit-friendly division truncating quotient toward zero."""
    if b == 0:
        raise ForthError("division by zero")
    q = abs(a) // abs(b)
    if (a < 0) != (b < 0):
        q = -q
    r = a - q * b
    return r, q


class Scanner:
    """Whitespace tokenizer with Forth comments, .\" strings and CHAR words."""

    def __init__(self, text):
        self.text = text
        self.i = 0
        self.n = len(text)

    def _skip(self):
        while self.i < self.n:
            c = self.text[self.i]
            if c.isspace():
                self.i += 1
                continue
            if c == "\\":
                nl = self.text.find("\n", self.i)
                self.i = self.n if nl < 0 else nl + 1
                continue
            if c == "(":
                close = self.text.find(")", self.i + 1)
                if close < 0:
                    raise ForthError("unterminated ( comment")
                self.i = close + 1
                continue
            break

    def next_token(self):
        self._skip()
        if self.i >= self.n:
            return None
        start = self.i
        while self.i < self.n and not self.text[self.i].isspace():
            self.i += 1
        return self.text[start:self.i]

    def read_string(self):
        """Read the text after .\" up to the next quote (one separator skipped)."""
        if self.i < self.n and self.text[self.i].isspace():
            self.i += 1
        end = self.text.find('"', self.i)
        if end < 0:
            raise ForthError('unterminated ." string')
        text = self.text[self.i:end]
        self.i = end + 1
        return text


@dataclass
class Word:
    name: str
    kind: str                  # primitive | colon | constant | variable
    fn: object = None          # callable(machine, scanner) for primitives
    body: object = None        # list of threaded instructions for colon words
    value: int = 0             # cell value for constants / address for variables
    immediate: bool = False


class ForthMachine:
    def __init__(self, max_steps=DEFAULT_MAX_STEPS,
                 max_depth=DEFAULT_MAX_DEPTH,
                 max_stack=DEFAULT_MAX_STACK,
                 max_rstack=DEFAULT_MAX_RSTACK,
                 max_output=DEFAULT_MAX_OUTPUT,
                 timeout=None, clock=None):
        for name, value, ceiling in (
                ("max_steps", max_steps, MAX_STEPS_CEILING),
                ("max_depth", max_depth, MAX_DEPTH_CEILING),
                ("max_stack", max_stack, MAX_STACK_CEILING),
                ("max_rstack", max_rstack, MAX_STACK_CEILING),
                ("max_output", max_output, MAX_OUTPUT_CEILING)):
            if (isinstance(value, bool) or not isinstance(value, int) or
                    not 1 <= value <= ceiling):
                raise ValueError("%s must be an integer in 1..%d" %
                                 (name, ceiling))
        if timeout is not None:
            if (isinstance(timeout, bool) or
                    not isinstance(timeout, (int, float)) or
                    not math.isfinite(timeout) or timeout <= 0):
                raise ValueError("timeout must be a positive finite number")
            timeout = float(timeout)
        if clock is not None and not callable(clock):
            raise ValueError("clock must be callable")
        self.max_steps = max_steps
        self.steps = 0
        self.max_depth = max_depth
        self.call_depth = 0
        self.max_stack = max_stack
        self.max_rstack = max_rstack
        self.max_output = max_output
        self._output_len = 0
        self.timeout = timeout
        self._clock = time.monotonic if clock is None else clock
        self._deadline = None
        self.mem = bytearray(MEM_SIZE)
        self.here = DATA_START
        self.stack = []
        self.rstack = []
        self.loops = []             # list of [limit, index]
        self.words = {}             # upper-case name -> Word
        self.latest = None
        self._output = []
        self.base = 10
        self.compiling = False
        self.current_name = None
        self.current_body = []
        self.control = []
        self._prior_latest = None
        self._install_core()

    # ---- public helpers -------------------------------------------------
    @property
    def output_text(self):
        return "".join(self._output)

    def clear_output(self):
        self._output.clear()
        self._output_len = 0

    def _check_output_room(self, count):
        if self._output_len + count > self.max_output:
            raise ForthLimitError(
                "output limit exceeded (max_output=%d)" % self.max_output)

    def write(self, text):
        self._check_output_room(len(text))
        self._output.append(text)
        self._output_len += len(text)

    def push(self, value):
        if len(self.stack) >= self.max_stack:
            raise ForthLimitError(
                "data stack overflow (max_stack=%d)" % self.max_stack)
        self.stack.append(u16(value))

    def _check_return_capacity(self):
        if len(self.rstack) + len(self.loops) >= self.max_rstack:
            raise ForthLimitError(
                "return stack overflow (max_rstack=%d)" % self.max_rstack)

    def _start_timeout(self):
        if self.timeout is not None and self._deadline is None:
            self._deadline = self._clock() + self.timeout

    def _tick(self):
        if self._deadline is not None and self._clock() > self._deadline:
            raise ForthLimitError(
                "timeout exceeded (timeout=%gs)" % self.timeout)
        if self.steps >= self.max_steps:
            raise ForthLimitError(
                "step limit exceeded (max_steps=%d)" % self.max_steps)
        self.steps += 1

    def pop(self):
        if not self.stack:
            raise ForthError("stack underflow")
        return self.stack.pop()

    def peek(self, offset=0):
        if len(self.stack) <= offset:
            raise ForthError("stack underflow")
        return self.stack[-1 - offset]

    def pop2(self):
        b = self.pop()
        a = self.pop()
        return a, b

    def read_cell(self, addr):
        if not 0 <= addr <= MEM_SIZE - 2:
            raise ForthError("address out of range for cell: %#06x" % u16(addr))
        return self.mem[addr] | (self.mem[addr + 1] << 8)

    def write_cell(self, addr, value):
        if not 0 <= addr <= MEM_SIZE - 2:
            raise ForthError("address out of range for cell: %#06x" % u16(addr))
        self.mem[addr] = value & 0xFF
        self.mem[addr + 1] = (value >> 8) & 0xFF

    def _check_mem(self, addr, size):
        if addr < 0 or addr + size > MEM_SIZE:
            raise ForthError("memory out of range: %#06x+%d" % (u16(addr), size))

    def _format_magnitude(self, value, base):
        if value == 0:
            return "0"
        out = []
        while value:
            out.append(DIGITS[value % base])
            value //= base
        return "".join(reversed(out))

    def format_number(self, value, signed=True):
        if self.base < 2 or self.base > 36:
            raise ForthError("unsupported BASE %d" % self.base)
        if signed:
            sv = s16(value)
            if sv < 0:
                return "-" + self._format_magnitude(-sv, self.base)
            return self._format_magnitude(sv, self.base)
        return self._format_magnitude(value & CELL_MASK, self.base)

    # ---- dictionary / compilation --------------------------------------
    def _define(self, name, kind, fn=None, body=None, value=0, immediate=False):
        word = Word(name=name, kind=kind, fn=fn, body=body, value=u16(value),
                    immediate=immediate)
        self.words[name.upper()] = word
        self.latest = word
        return word

    def _parse_number(self, token):
        if not token:
            return None
        original = token
        sign = 1
        if token[0] in "+-":
            if token[0] == "-":
                sign = -1
            token = token[1:]
        if not token:
            return None
        num_base = self.base
        if token.lower().startswith("0x"):
            num_base, token = 16, token[2:]
        elif token.startswith("$"):
            num_base, token = 16, token[1:]
        elif token.startswith("%"):
            num_base, token = 2, token[1:]
        if not token:
            return None
        upper = token.upper()
        valid_digits = DIGITS[:num_base]
        if any(ch not in valid_digits for ch in upper):
            return None
        limit = 32768 if sign < 0 else 65535
        value = 0
        for ch in upper:
            value = value * num_base + DIGITS.index(ch)
            if value > limit:
                shown = original if len(original) <= 32 else original[:29] + "..."
                raise ForthError("number out of 16-bit range: %s" % shown)
        value *= sign
        return u16(value)

    def _abort_compile(self):
        self.compiling = False
        self.current_name = None
        self.current_body = []
        self.control = []

    def run(self, source):
        """Evaluate a complete source string (definitions must be closed)."""
        self._start_timeout()
        scanner = Scanner(source)
        try:
            while True:
                token = scanner.next_token()
                if token is None:
                    break
                self._eval_token(token, scanner)
            if self.compiling:
                raise ForthError("unterminated definition: %s" % self.current_name)
        except ForthError:
            if self.compiling:
                self._abort_compile()
            raise
        return self

    def _eval_token(self, token, scanner):
        self._tick()
        upper = token.upper()
        word = self.words.get(upper)
        if self.compiling:
            if word is not None:
                if word.immediate:
                    self._execute_word(word, scanner)
                else:
                    self.current_body.append(("call", word))
                return
            number = self._parse_number(token)
            if number is not None:
                self.current_body.append(("lit", number))
                return
            raise ForthError("undefined word while compiling: %s" % token)
        if word is not None:
            self._execute_word(word, scanner)
            return
        number = self._parse_number(token)
        if number is not None:
            self.push(number)
            return
        raise ForthError("undefined word: %s" % token)

    def _execute_word(self, word, scanner=None):
        if word.kind == "primitive":
            word.fn(self, scanner)
        elif word.kind == "constant":
            self.push(word.value)
        elif word.kind == "variable":
            self.push(word.value)
        elif word.kind == "colon":
            self._run_colon(word)
        else:
            raise ForthError("bad word kind: %s" % word.kind)

    def _run_colon(self, word):
        if self.call_depth >= self.max_depth:
            raise ForthLimitError(
                "call depth limit exceeded (max_depth=%d)" % self.max_depth)
        self.call_depth += 1
        body = word.body
        ip = 0
        base_loop_depth = len(self.loops)
        try:
            while ip < len(body):
                self._tick()
                ins = body[ip]
                op = ins[0]
                if op == "call":
                    self._execute_word(ins[1])
                    ip += 1
                elif op == "lit":
                    self.push(ins[1])
                    ip += 1
                elif op == "print":
                    self.write(ins[1])
                    ip += 1
                elif op == "branch":
                    ip = ins[1]
                elif op == "0branch":
                    flag = self.pop()
                    ip = ins[1] if flag == 0 else ip + 1
                elif op == "do":
                    start = self.pop()
                    limit = self.pop()
                    self._check_return_capacity()
                    self.loops.append([limit, start])
                    ip += 1
                elif op == "loop":
                    frame = self.loops[-1]
                    frame[1] = u16(frame[1] + 1)
                    if frame[1] == frame[0]:
                        self.loops.pop()
                        ip += 1
                    else:
                        ip = ins[1]
                elif op == "leave":
                    if not self.loops:
                        raise ForthError("LEAVE: no active loop")
                    self.loops.pop()
                    ip = ins[1]
                elif op == "recurse":
                    self._run_colon(word)
                    ip += 1
                elif op == "exit":
                    break
                else:
                    raise ForthError("bad instruction: %r" % (ins,))
        finally:
            # EXIT (or an error) unwinds only loops started in this call.
            self.call_depth -= 1
            del self.loops[base_loop_depth:]

    # ---- core primitives -------------------------------------------------
    def _install_core(self):
        def prim(name, fn, immediate=False):
            return self._define(name, "primitive", fn=fn, immediate=immediate)

        prim("DUP", w_dup)
        prim("DROP", w_drop)
        prim("SWAP", w_swap)
        prim("OVER", w_over)
        prim("ROT", w_rot)
        prim("-ROT", w_nrot)
        prim("NIP", w_nip)
        prim("TUCK", w_tuck)
        prim("?DUP", w_qdup)
        prim("DEPTH", w_depth)
        prim("PICK", w_pick)
        prim("ROLL", w_roll)
        prim("2DUP", w_2dup)
        prim("2DROP", w_2drop)
        prim("2SWAP", w_2swap)

        prim("+", w_add)
        prim("-", w_sub)
        prim("*", w_mul)
        prim("/", w_div)
        prim("/MOD", w_divmod)
        prim("MOD", w_mod)
        prim("*/", w_star_slash)
        prim("*/MOD", w_star_slash_mod)
        prim("NEGATE", w_negate)
        prim("ABS", w_abs)
        prim("1+", w_1plus)
        prim("1-", w_1minus)
        prim("2+", w_2plus)
        prim("2-", w_2minus)
        prim("2*", w_2star)
        prim("2/", w_2slash)
        prim("MIN", w_min)
        prim("MAX", w_max)
        prim("AND", w_and)
        prim("OR", w_or)
        prim("XOR", w_xor)
        prim("INVERT", w_invert)
        prim("LSHIFT", w_lshift)
        prim("RSHIFT", w_rshift)

        prim("=", w_eq)
        prim("<>", w_ne)
        prim("<", w_lt)
        prim(">", w_gt)
        prim("<=", w_le)
        prim(">=", w_ge)
        prim("0=", w_zero_eq)
        prim("0<>", w_zero_ne)
        prim("0<", w_zero_lt)
        prim("0>", w_zero_gt)
        prim("U<", w_ult)
        prim("U>", w_ugt)

        prim(">R", w_to_r)
        prim("R>", w_r_from)
        prim("R@", w_r_fetch)

        prim("@", w_fetch)
        prim("!", w_store)
        prim("+!", w_plus_store)
        prim("C@", w_cfetch)
        prim("C!", w_cstore)
        prim("HERE", w_here)
        prim("ALLOT", w_allot)
        prim(",", w_comma)
        prim("C,", w_ccomma)
        prim("CELLS", w_cells)
        prim("CHARS", w_chars)
        prim("ALIGN", w_align)
        prim("VARIABLE", w_variable, immediate=True)
        prim("CONSTANT", w_constant, immediate=True)

        prim("EMIT", w_emit)
        prim("TYPE", w_type)
        prim("CR", w_cr)
        prim("SPACE", w_space)
        prim("SPACES", w_spaces)
        prim(".", w_dot)
        prim("U.", w_udot)
        prim("DECIMAL", w_decimal)
        prim("HEX", w_hex)
        prim("WORDS", w_words)
        prim('."', w_quote_dot, immediate=True)
        prim("CHAR", w_char, immediate=True)

        prim(":", w_colon, immediate=True)
        prim(";", w_semicolon, immediate=True)
        prim("IMMEDIATE", w_immediate, immediate=True)
        prim("IF", w_if, immediate=True)
        prim("ELSE", w_else, immediate=True)
        prim("THEN", w_then, immediate=True)
        prim("BEGIN", w_begin, immediate=True)
        prim("UNTIL", w_until, immediate=True)
        prim("AGAIN", w_again, immediate=True)
        prim("WHILE", w_while, immediate=True)
        prim("REPEAT", w_repeat, immediate=True)
        prim("DO", w_do, immediate=True)
        prim("LOOP", w_loop, immediate=True)
        prim("LEAVE", w_leave, immediate=True)
        prim("EXIT", w_exit, immediate=True)
        prim("RECURSE", w_recurse, immediate=True)
        prim("I", w_i)
        prim("J", w_j)

        self._define("TRUE", "constant", value=TRUE)
        self._define("FALSE", "constant", value=FALSE)
        self._define("BL", "constant", value=32)
        self._define("CELL", "constant", value=2)


# ---- stack primitives ----------------------------------------------------
def w_dup(m, _):
    m.push(m.peek(0))


def w_drop(m, _):
    m.pop()


def w_swap(m, _):
    a, b = m.pop2()
    m.push(b)
    m.push(a)


def w_over(m, _):
    a, b = m.pop2()
    m.push(a)
    m.push(b)
    m.push(a)


def w_rot(m, _):
    c = m.pop()
    b = m.pop()
    a = m.pop()
    m.push(b)
    m.push(c)
    m.push(a)


def w_nrot(m, _):
    c = m.pop()
    b = m.pop()
    a = m.pop()
    m.push(c)
    m.push(a)
    m.push(b)


def w_nip(m, _):
    a, b = m.pop2()
    m.push(b)


def w_tuck(m, _):
    a, b = m.pop2()
    m.push(b)
    m.push(a)
    m.push(b)


def w_qdup(m, _):
    a = m.pop()
    m.push(a)
    if a != 0:
        m.push(a)


def w_depth(m, _):
    m.push(len(m.stack))


def w_pick(m, _):
    u = m.pop()
    m.push(m.peek(u))


def w_roll(m, _):
    u = m.pop()
    if u >= len(m.stack):
        raise ForthError("ROLL: stack underflow")
    if u == 0:
        return
    value = m.stack.pop(-1 - u)
    m.push(value)


def w_2dup(m, _):
    if len(m.stack) < 2:
        raise ForthError("stack underflow")
    a, b = m.peek(1), m.peek(0)
    m.push(a)
    m.push(b)


def w_2drop(m, _):
    m.pop()
    m.pop()


def w_2swap(m, _):
    d = m.pop()
    c = m.pop()
    b = m.pop()
    a = m.pop()
    m.push(c)
    m.push(d)
    m.push(a)
    m.push(b)


# ---- arithmetic / logic --------------------------------------------------
def w_add(m, _):
    a, b = m.pop2()
    m.push(a + b)


def w_sub(m, _):
    a, b = m.pop2()
    m.push(a - b)


def w_mul(m, _):
    a, b = m.pop2()
    m.push(a * b)


def w_divmod(m, _):
    a, b = m.pop2()
    r, q = _trunc_divmod(s16(a), s16(b))
    m.push(r)
    m.push(q)


def w_div(m, _):
    a, b = m.pop2()
    _, q = _trunc_divmod(s16(a), s16(b))
    m.push(q)


def w_mod(m, _):
    a, b = m.pop2()
    r, _ = _trunc_divmod(s16(a), s16(b))
    m.push(r)


def w_star_slash(m, _):
    c = m.pop()
    b = m.pop()
    a = m.pop()
    _, q = _trunc_divmod(s16(a) * s16(b), s16(c))
    m.push(q)


def w_star_slash_mod(m, _):
    c = m.pop()
    b = m.pop()
    a = m.pop()
    r, q = _trunc_divmod(s16(a) * s16(b), s16(c))
    m.push(r)
    m.push(q)


def w_negate(m, _):
    m.push(-m.pop())


def w_abs(m, _):
    m.push(abs(s16(m.pop())))


def w_1plus(m, _):
    m.push(m.pop() + 1)


def w_1minus(m, _):
    m.push(m.pop() - 1)


def w_2plus(m, _):
    m.push(m.pop() + 2)


def w_2minus(m, _):
    m.push(m.pop() - 2)


def w_2star(m, _):
    m.push(m.pop() << 1)


def w_2slash(m, _):
    m.push(s16(m.pop()) >> 1)


def w_min(m, _):
    a, b = m.pop2()
    m.push(a if s16(a) <= s16(b) else b)


def w_max(m, _):
    a, b = m.pop2()
    m.push(a if s16(a) >= s16(b) else b)


def w_and(m, _):
    a, b = m.pop2()
    m.push(a & b)


def w_or(m, _):
    a, b = m.pop2()
    m.push(a | b)


def w_xor(m, _):
    a, b = m.pop2()
    m.push(a ^ b)


def w_invert(m, _):
    m.push(~m.pop())


def w_lshift(m, _):
    u = m.pop()
    x = m.pop()
    m.push(0 if u >= 16 else ((x & CELL_MASK) << u))


def w_rshift(m, _):
    u = m.pop()
    x = m.pop()
    m.push(0 if u >= 16 else ((x & CELL_MASK) >> u))


def w_eq(m, _):
    a, b = m.pop2()
    m.push(TRUE if a == b else FALSE)


def w_ne(m, _):
    a, b = m.pop2()
    m.push(TRUE if a != b else FALSE)


def w_lt(m, _):
    a, b = m.pop2()
    m.push(TRUE if s16(a) < s16(b) else FALSE)


def w_gt(m, _):
    a, b = m.pop2()
    m.push(TRUE if s16(a) > s16(b) else FALSE)


def w_le(m, _):
    a, b = m.pop2()
    m.push(TRUE if s16(a) <= s16(b) else FALSE)


def w_ge(m, _):
    a, b = m.pop2()
    m.push(TRUE if s16(a) >= s16(b) else FALSE)


def w_zero_eq(m, _):
    a = m.pop()
    m.push(TRUE if a == 0 else FALSE)


def w_zero_ne(m, _):
    a = m.pop()
    m.push(TRUE if a != 0 else FALSE)


def w_zero_lt(m, _):
    a = m.pop()
    m.push(TRUE if s16(a) < 0 else FALSE)


def w_zero_gt(m, _):
    a = m.pop()
    m.push(TRUE if s16(a) > 0 else FALSE)


def w_ult(m, _):
    a, b = m.pop2()
    m.push(TRUE if a < b else FALSE)


def w_ugt(m, _):
    a, b = m.pop2()
    m.push(TRUE if a > b else FALSE)


def w_to_r(m, _):
    value = m.pop()
    m._check_return_capacity()
    m.rstack.append(value)


def w_r_from(m, _):
    if not m.rstack:
        raise ForthError("return stack underflow")
    m.push(m.rstack.pop())


def w_r_fetch(m, _):
    if not m.rstack:
        raise ForthError("return stack underflow")
    m.push(m.rstack[-1])


# ---- memory --------------------------------------------------------------
def w_fetch(m, _):
    m.push(m.read_cell(m.pop()))


def w_store(m, _):
    addr = m.pop()
    value = m.pop()
    m.write_cell(addr, value)


def w_plus_store(m, _):
    addr = m.pop()
    value = m.pop()
    m.write_cell(addr, m.read_cell(addr) + value)


def w_cfetch(m, _):
    addr = m.pop()
    m._check_mem(addr, 1)
    m.push(m.mem[addr])


def w_cstore(m, _):
    addr = m.pop()
    value = m.pop()
    m._check_mem(addr, 1)
    m.mem[addr] = value & 0xFF


def w_here(m, _):
    m.push(m.here)


def w_allot(m, _):
    new_here = m.here + s16(m.pop())
    if not 0 <= new_here <= CELL_MASK:
        raise ForthError("ALLOT out of range")
    m.here = new_here


def w_comma(m, _):
    value = m.pop()
    if m.here + 2 > CELL_MASK:
        raise ForthError("dictionary out of range")
    m.write_cell(m.here, value)
    m.here += 2


def w_ccomma(m, _):
    value = m.pop()
    if m.here >= CELL_MASK:
        raise ForthError("dictionary out of range")
    m.mem[m.here] = value & 0xFF
    m.here += 1


def w_cells(m, _):
    m.push(m.pop() * 2)


def w_chars(m, _):
    m.push(m.pop())


def w_align(m, _):
    if m.here & 1:
        if m.here >= CELL_MASK:
            raise ForthError("dictionary out of range")
        m.here += 1


def w_variable(m, scanner):
    if m.compiling:
        raise ForthError("VARIABLE: not allowed while compiling")
    name = scanner.next_token() if scanner else None
    if not name:
        raise ForthError("VARIABLE: missing name")
    if m.here + 2 > CELL_MASK:
        raise ForthError("dictionary out of range")
    m.write_cell(m.here, 0)
    addr = m.here
    m.here += 2
    m._define(name, "variable", value=addr)


def w_constant(m, scanner):
    if m.compiling:
        raise ForthError("CONSTANT: not allowed while compiling")
    name = scanner.next_token() if scanner else None
    if not name:
        raise ForthError("CONSTANT: missing name")
    value = m.pop()
    m._define(name, "constant", value=value)


# ---- output / base -------------------------------------------------------
def w_emit(m, _):
    m.write(chr(m.pop() & 0xFF))


def w_type(m, _):
    length = m.pop()
    addr = m.pop()
    m._check_mem(addr, length)
    data = bytes(m.mem[addr:addr + length])
    m.write(data.decode("latin-1"))


def w_cr(m, _):
    m.write("\n")


def w_space(m, _):
    m.write(" ")


def w_spaces(m, _):
    count = m.pop()
    m._check_output_room(count)
    m.write(" " * count)


def w_dot(m, _):
    m.write(m.format_number(m.pop(), signed=True) + " ")


def w_udot(m, _):
    m.write(m.format_number(m.pop(), signed=False) + " ")


def w_decimal(m, _):
    m.base = 10


def w_hex(m, _):
    m.base = 16


def w_words(m, _):
    m.write(" ".join(sorted(w.name for w in m.words.values())) + "\n")


def w_quote_dot(m, scanner):
    if scanner is None:
        raise ForthError('.\": missing input scanner')
    text = scanner.read_string()
    if m.compiling:
        m.current_body.append(("print", text))
    else:
        m.write(text)


def w_char(m, scanner):
    token = scanner.next_token() if scanner else None
    if not token:
        raise ForthError("CHAR: missing character")
    value = ord(token[0]) & 0xFF
    if m.compiling:
        m.current_body.append(("lit", value))
    else:
        m.push(value)


# ---- defining / control flow --------------------------------------------
def w_colon(m, scanner):
    if m.compiling:
        raise ForthError("nested : definition")
    name = scanner.next_token() if scanner else None
    if not name:
        raise ForthError(": missing name")
    if m._parse_number(name) is not None:
        raise ForthError(": invalid word name: %s" % name)
    m.compiling = True
    m.current_name = name
    m.current_body = []
    m.control = []
    m._prior_latest = m.latest


def w_semicolon(m, scanner):
    if not m.compiling:
        raise ForthError("; outside definition")
    if m.control:
        raise ForthError("; unmatched control structure")
    name = m.current_name
    body = m.current_body
    word = m._define(name, "colon", body=body)
    m.latest = word
    m.compiling = False
    m.current_name = None
    m.current_body = []
    m.control = []
    m._prior_latest = None


def w_immediate(m, scanner):
    if m.compiling:
        raise ForthError("IMMEDIATE: not while compiling")
    if m.latest is None:
        raise ForthError("IMMEDIATE: no previous word")
    m.latest.immediate = True


def _need_compile(m, name):
    if not m.compiling:
        raise ForthError("%s: compile-only" % name)


def w_if(m, scanner):
    _need_compile(m, "IF")
    m.current_body.append(("0branch", None))
    m.control.append({"kind": "if", "index": len(m.current_body) - 1,
                      "else": None})


def w_else(m, scanner):
    _need_compile(m, "ELSE")
    if not m.control or m.control[-1]["kind"] != "if" or \
            m.control[-1]["else"] is not None:
        raise ForthError("ELSE without IF")
    frame = m.control[-1]
    m.current_body.append(("branch", None))
    else_idx = len(m.current_body) - 1
    m.current_body[frame["index"]] = ("0branch", else_idx + 1)
    frame["else"] = else_idx


def w_then(m, scanner):
    _need_compile(m, "THEN")
    if not m.control or m.control[-1]["kind"] != "if":
        raise ForthError("THEN without IF")
    frame = m.control.pop()
    if frame["else"] is None:
        m.current_body[frame["index"]] = ("0branch", len(m.current_body))
    else:
        m.current_body[frame["else"]] = ("branch", len(m.current_body))


def w_begin(m, scanner):
    _need_compile(m, "BEGIN")
    m.control.append({"kind": "begin", "target": len(m.current_body),
                      "while": None})


def w_until(m, scanner):
    _need_compile(m, "UNTIL")
    if not m.control or m.control[-1]["kind"] != "begin" or \
            m.control[-1]["while"] is not None:
        raise ForthError("UNTIL without BEGIN")
    frame = m.control.pop()
    m.current_body.append(("0branch", frame["target"]))


def w_again(m, scanner):
    _need_compile(m, "AGAIN")
    if not m.control or m.control[-1]["kind"] != "begin" or \
            m.control[-1]["while"] is not None:
        raise ForthError("AGAIN without BEGIN")
    frame = m.control.pop()
    m.current_body.append(("branch", frame["target"]))


def w_while(m, scanner):
    _need_compile(m, "WHILE")
    if not m.control or m.control[-1]["kind"] != "begin":
        raise ForthError("WHILE without BEGIN")
    if m.control[-1]["while"] is not None:
        raise ForthError("multiple WHILE is not supported")
    m.current_body.append(("0branch", None))
    m.control[-1]["while"] = len(m.current_body) - 1


def w_repeat(m, scanner):
    _need_compile(m, "REPEAT")
    if not m.control or m.control[-1]["kind"] != "begin" or \
            m.control[-1]["while"] is None:
        raise ForthError("REPEAT without BEGIN/WHILE")
    frame = m.control.pop()
    m.current_body.append(("branch", frame["target"]))
    m.current_body[frame["while"]] = ("0branch", len(m.current_body))


def w_do(m, scanner):
    _need_compile(m, "DO")
    body_start = len(m.current_body) + 1
    m.control.append({"kind": "do", "target": body_start,
                      "leaves": []})
    m.current_body.append(("do",))


def w_loop(m, scanner):
    _need_compile(m, "LOOP")
    if not m.control or m.control[-1]["kind"] != "do":
        raise ForthError("LOOP without DO")
    frame = m.control.pop()
    m.current_body.append(("loop", frame["target"]))
    exit_ip = len(m.current_body)
    for idx in frame["leaves"]:
        m.current_body[idx] = ("leave", exit_ip)


def w_leave(m, scanner):
    _need_compile(m, "LEAVE")
    for frame in reversed(m.control):
        if frame["kind"] == "do":
            m.current_body.append(("leave", None))
            frame["leaves"].append(len(m.current_body) - 1)
            return
    raise ForthError("LEAVE without DO")


def w_exit(m, scanner):
    _need_compile(m, "EXIT")
    m.current_body.append(("exit",))


def w_recurse(m, scanner):
    _need_compile(m, "RECURSE")
    m.current_body.append(("recurse",))


def w_i(m, _):
    if not m.loops:
        raise ForthError("I: no active loop")
    m.push(m.loops[-1][1])


def w_j(m, _):
    if len(m.loops) < 2:
        raise ForthError("J: no outer loop")
    m.push(m.loops[-2][1])


# ---- CLI support ---------------------------------------------------------
def _int_type(name, lo, hi):
    def parse(text):
        try:
            value = int(text, 10)
        except (TypeError, ValueError) as exc:
            raise argparse.ArgumentTypeError(
                "%s: expected integer" % name) from exc
        if not lo <= value <= hi:
            raise argparse.ArgumentTypeError(
                "%s: expected %d..%d" % (name, lo, hi))
        return value
    return parse


def _arg_timeout(text):
    try:
        value = float(text)
    except (TypeError, ValueError) as exc:
        raise argparse.ArgumentTypeError(
            "--timeout: expected seconds") from exc
    if not math.isfinite(value) or not (0.001 <= value <= 300.0):
        raise argparse.ArgumentTypeError(
            "--timeout: expected 0.001..300 seconds")
    return value


def _utf8_bytes(text, what):
    try:
        return text.encode("utf-8")
    except UnicodeEncodeError as exc:
        raise InputError("%s is not valid UTF-8: %s" % (what, exc)) from exc


def _read_text_file(path, max_bytes, what, limit_name):
    try:
        with Path(path).open("rb") as fh:
            data = fh.read(max_bytes + 1)
    except OSError as exc:
        raise InputError("%s: %s" % (what, exc)) from exc
    if len(data) > max_bytes:
        raise InputError("%s exceeds %s %d bytes" %
                         (what, limit_name, max_bytes))
    try:
        return data.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise InputError("%s is not valid UTF-8: %s" % (what, exc)) from exc


def _read_stdin_bounded(max_bytes):
    raw_stream = getattr(sys.stdin, "buffer", None)
    if raw_stream is not None:
        data = raw_stream.read(max_bytes + 1)
        if len(data) > max_bytes:
            raise InputError(
                "standard input exceeds --max-source-bytes %d bytes" %
                max_bytes)
        try:
            return data.decode("utf-8")
        except UnicodeDecodeError as exc:
            raise InputError(
                "standard input is not valid UTF-8: %s" % exc) from exc
    text = sys.stdin.read(max_bytes + 1)
    if len(_utf8_bytes(text, "standard input")) > max_bytes:
        raise InputError(
            "standard input exceeds --max-source-bytes %d bytes" % max_bytes)
    return text


def _make_machine(args):
    return ForthMachine(
        max_steps=args.max_steps, max_depth=args.max_depth,
        max_stack=args.max_stack, max_rstack=args.max_rstack,
        max_output=args.max_output, timeout=args.timeout)


def _result_payload(mode, machine, status="ok", exit_code=0,
                    error=None, error_kind=None):
    return {
        "schema": RESULT_SCHEMA,
        "status": status,
        "exit_code": exit_code,
        "mode": mode,
        "error": error,
        "error_kind": error_kind,
        "output": machine.output_text,
        "stack": list(machine.stack),
        "base": machine.base,
        "here": machine.here,
        "steps": machine.steps,
        "dictionary": sorted(w.name for w in machine.words.values()),
    }


def _print_json(payload):
    print(json.dumps(payload, sort_keys=True, separators=(",", ":")))


def _is_int(value):
    return isinstance(value, int) and not isinstance(value, bool)


def _load_script(path, max_source_bytes):
    text = _read_text_file(path, MAX_SCRIPT_BYTES,
                           "script %s" % path, "script size limit")
    try:
        doc = json.loads(text)
    except json.JSONDecodeError as exc:
        raise InputError("script %s: invalid JSON: %s" % (path, exc)) from exc
    if not isinstance(doc, dict):
        raise InputError("script %s: top level must be an object" % path)
    extra = set(doc) - {"schema", "cases"}
    if extra:
        raise InputError("script %s: unknown key(s): %s" %
                         (path, ", ".join(sorted(extra))))
    if doc.get("schema") != SCRIPT_SCHEMA:
        raise InputError("script %s: schema must be %r" %
                         (path, SCRIPT_SCHEMA))
    cases = doc.get("cases")
    if not isinstance(cases, list) or not cases:
        raise InputError("script %s: cases must be a non-empty list" % path)
    if len(cases) > MAX_SCRIPT_CASES:
        raise InputError("script %s: too many cases (%d > %d)" %
                         (path, len(cases), MAX_SCRIPT_CASES))
    normalized = []
    seen = set()
    allowed_expect = {"output", "stack", "base", "here",
                      "error", "error_contains"}
    for idx, case in enumerate(cases, 1):
        where = "script %s case %d" % (path, idx)
        if not isinstance(case, dict):
            raise InputError("%s must be an object" % where)
        extra = set(case) - {"name", "source", "expect"}
        if extra:
            raise InputError("%s: unknown key(s): %s" %
                             (where, ", ".join(sorted(extra))))
        name = case.get("name")
        if (not isinstance(name, str) or not 1 <= len(name) <= 128 or
                any(ord(ch) < 32 for ch in name)):
            raise InputError(
                "%s: name must be a 1..128 char printable string" % where)
        if name in seen:
            raise InputError("%s: duplicate case name %r" % (where, name))
        seen.add(name)
        source = case.get("source")
        if not isinstance(source, str):
            raise InputError("%s (%s): source must be a string" %
                             (where, name))
        if len(_utf8_bytes(source, "%s (%s): source" % (where, name))) > \
                max_source_bytes:
            raise InputError(
                "%s (%s): source exceeds --max-source-bytes %d bytes" %
                (where, name, max_source_bytes))
        expect = case.get("expect", {})
        if not isinstance(expect, dict):
            raise InputError("%s (%s): expect must be an object" %
                             (where, name))
        extra = set(expect) - allowed_expect
        if extra:
            raise InputError("%s (%s): unknown expectation key(s): %s" %
                             (where, name, ", ".join(sorted(extra))))
        normalized_expect = {}
        if "error" in expect and "error_contains" in expect:
            raise InputError(
                "%s (%s): use error or error_contains, not both" %
                (where, name))
        if "error" in expect or "error_contains" in expect:
            for key in ("output", "stack", "base", "here"):
                if key in expect:
                    raise InputError(
                        "%s (%s): error expectation cannot combine with %s" %
                        (where, name, key))
            for key in ("error", "error_contains"):
                if key in expect:
                    value = expect[key]
                    if not isinstance(value, str) or not value:
                        raise InputError(
                            "%s (%s): %s must be a non-empty string" %
                            (where, name, key))
                    normalized_expect[key] = value
        if "output" in expect:
            if not isinstance(expect["output"], str):
                raise InputError(
                    "%s (%s): output must be a string" % (where, name))
            normalized_expect["output"] = expect["output"]
        if "stack" in expect:
            stack = expect["stack"]
            if (not isinstance(stack, list) or
                    any(not _is_int(v) or not 0 <= v <= 65535
                        for v in stack)):
                raise InputError(
                    "%s (%s): stack must be a list of 0..65535 integers" %
                    (where, name))
            normalized_expect["stack"] = list(stack)
        if "base" in expect:
            if not _is_int(expect["base"]) or not 2 <= expect["base"] <= 36:
                raise InputError(
                    "%s (%s): base must be an integer 2..36" %
                    (where, name))
            normalized_expect["base"] = expect["base"]
        if "here" in expect:
            if not _is_int(expect["here"]) or not 0 <= expect["here"] <= 65535:
                raise InputError(
                    "%s (%s): here must be an integer 0..65535" %
                    (where, name))
            normalized_expect["here"] = expect["here"]
        normalized.append({"name": name, "source": source,
                           "expect": normalized_expect})
    return normalized


def _check_expectations(expect, machine, err, err_kind):
    mismatches = []
    if "error" in expect or "error_contains" in expect:
        if err is None:
            if "error" in expect:
                mismatches.append("expected error %r but got success" %
                                  expect["error"])
            else:
                mismatches.append(
                    "expected error containing %r but got success" %
                    expect["error_contains"])
        elif "error" in expect and err != expect["error"]:
            mismatches.append("error: expected %r got %r" %
                              (expect["error"], err))
        elif "error_contains" in expect and \
                expect["error_contains"] not in err:
            mismatches.append("error: expected substring %r in %r" %
                              (expect["error_contains"], err))
        return mismatches
    if err is not None:
        mismatches.append("unexpected %s error: %s" %
                          (err_kind or "forth", err))
        return mismatches
    if "output" in expect and machine.output_text != expect["output"]:
        mismatches.append("output: expected %r got %r" %
                          (expect["output"], machine.output_text))
    if "stack" in expect and list(machine.stack) != expect["stack"]:
        mismatches.append("stack: expected %r got %r" %
                          (expect["stack"], list(machine.stack)))
    if "base" in expect and machine.base != expect["base"]:
        mismatches.append("base: expected %d got %d" %
                          (expect["base"], machine.base))
    if "here" in expect and machine.here != expect["here"]:
        mismatches.append("here: expected %d got %d" %
                          (expect["here"], machine.here))
    return mismatches


def _run_script(cases, args):
    results = []
    passed = 0
    failed = 0
    for case in cases:
        machine = _make_machine(args)
        err = None
        err_kind = None
        try:
            machine.run(case["source"])
        except ForthError as exc:
            err = str(exc)
            err_kind = "limit" if isinstance(exc, ForthLimitError) else "forth"
        mismatches = _check_expectations(
            case["expect"], machine, err, err_kind)
        ok = not mismatches
        if ok:
            passed += 1
        else:
            failed += 1
        results.append({
            "name": case["name"],
            "status": "pass" if ok else "fail",
            "ok": ok,
            "error": err,
            "error_kind": err_kind,
            "output": machine.output_text,
            "stack": list(machine.stack),
            "base": machine.base,
            "here": machine.here,
            "steps": machine.steps,
            "mismatches": mismatches,
        })
    return {
        "schema": SCRIPT_RESULT_SCHEMA,
        "status": "ok" if failed == 0 else "failed",
        "exit_code": 0 if failed == 0 else 1,
        "total": len(cases),
        "passed": passed,
        "failed": failed,
        "error": None,
        "error_kind": None,
        "cases": results,
    }


def _print_script_plain(result):
    for case in result["cases"]:
        if case["ok"]:
            print("PASS %s" % case["name"])
        else:
            print("FAIL %s: %s" %
                  (case["name"], "; ".join(case["mismatches"])))
    print("%d passed, %d failed" % (result["passed"], result["failed"]))


def _script_error_payload(error):
    return {
        "schema": SCRIPT_RESULT_SCHEMA,
        "status": "error",
        "exit_code": 2,
        "total": 0,
        "passed": 0,
        "failed": 0,
        "error": error,
        "error_kind": "input",
        "cases": [],
    }


# ---- CLI -----------------------------------------------------------------
def main(argv=None):
    parser = argparse.ArgumentParser(
        description="HOST-side bounded 16-bit Forth reference interpreter "
                    "(A2-2154/A2-2281)")
    parser.add_argument("source", nargs="?",
                        help="Forth source file (default: stdin; - for stdin)")
    parser.add_argument("-e", "--eval", action="append", default=[],
                        metavar="CODE", help="evaluate source string (repeatable)")
    parser.add_argument("--words", action="store_true",
                        help="list dictionary words and exit")
    parser.add_argument("--script", metavar="FILE",
                        help="run JSON validator manifest (schema %s)" %
                        SCRIPT_SCHEMA)
    parser.add_argument("--json", action="store_true",
                        help="emit deterministic JSON result instead of raw output")
    parser.add_argument("--max-steps",
                        type=_int_type("--max-steps", 1, MAX_STEPS_CEILING),
                        default=DEFAULT_MAX_STEPS, metavar="N",
                        help="instruction/token step limit (default %d)" %
                        DEFAULT_MAX_STEPS)
    parser.add_argument("--max-depth",
                        type=_int_type("--max-depth", 1, MAX_DEPTH_CEILING),
                        default=DEFAULT_MAX_DEPTH, metavar="N",
                        help="colon/recursion call depth limit 1..%d "
                        "(default %d)" % (MAX_DEPTH_CEILING, DEFAULT_MAX_DEPTH))
    parser.add_argument("--max-stack",
                        type=_int_type("--max-stack", 1, MAX_STACK_CEILING),
                        default=DEFAULT_MAX_STACK, metavar="N",
                        help="data stack cell limit (default %d)" %
                        DEFAULT_MAX_STACK)
    parser.add_argument("--max-rstack",
                        type=_int_type("--max-rstack", 1, MAX_STACK_CEILING),
                        default=DEFAULT_MAX_RSTACK, metavar="N",
                        help="return+loop stack cell limit (default %d)" %
                        DEFAULT_MAX_RSTACK)
    parser.add_argument("--max-output",
                        type=_int_type("--max-output", 1, MAX_OUTPUT_CEILING),
                        default=DEFAULT_MAX_OUTPUT, metavar="N",
                        help="output character limit (default %d)" %
                        DEFAULT_MAX_OUTPUT)
    parser.add_argument("--max-source-bytes",
                        type=_int_type("--max-source-bytes", 1,
                                       MAX_SOURCE_BYTES_CEILING),
                        default=DEFAULT_MAX_SOURCE_BYTES, metavar="N",
                        help="per-source UTF-8 byte limit (default %d)" %
                        DEFAULT_MAX_SOURCE_BYTES)
    parser.add_argument("--timeout", type=_arg_timeout, default=None,
                        metavar="SECONDS",
                        help="optional wall-clock limit per invocation or "
                             "validator case (0.001..300)")
    args = parser.parse_args(argv)

    if args.script:
        if args.source or args.eval or args.words:
            parser.error("--script cannot be combined with source, --eval or --words")
        try:
            cases = _load_script(args.script, args.max_source_bytes)
        except InputError as exc:
            if args.json:
                _print_json(_script_error_payload(str(exc)))
            else:
                print("a2forth: %s" % exc, file=sys.stderr)
            return 2
        result = _run_script(cases, args)
        if args.json:
            _print_json(result)
        else:
            _print_script_plain(result)
        return result["exit_code"]

    machine = _make_machine(args)
    if args.words:
        dictionary = sorted(w.name for w in machine.words.values())
        if args.json:
            payload = _result_payload("words", machine)
            payload["output"] = " ".join(dictionary) + "\n"
            _print_json(payload)
        else:
            print(" ".join(dictionary))
        return 0
    if args.eval and args.source:
        parser.error("use either --eval or a source file, not both")
    try:
        if args.eval:
            sources = []
            for idx, source in enumerate(args.eval, 1):
                size = len(_utf8_bytes(source, "--eval #%d" % idx))
                if size > args.max_source_bytes:
                    raise InputError(
                        "--eval #%d exceeds --max-source-bytes %d bytes" %
                        (idx, args.max_source_bytes))
                sources.append(source)
        elif args.source and args.source != "-":
            sources = [_read_text_file(args.source, args.max_source_bytes,
                                       "source %s" % args.source,
                                       "--max-source-bytes")]
        else:
            sources = [_read_stdin_bounded(args.max_source_bytes)]
        for source in sources:
            machine.run(source)
    except InputError as exc:
        if args.json:
            _print_json(_result_payload(
                "run", machine, status="error", exit_code=2,
                error=str(exc), error_kind="input"))
        else:
            print("a2forth: %s" % exc, file=sys.stderr)
        return 2
    except ForthError as exc:
        kind = "limit" if isinstance(exc, ForthLimitError) else "forth"
        if args.json:
            _print_json(_result_payload(
                "run", machine, status="error", exit_code=1,
                error=str(exc), error_kind=kind))
        else:
            print("a2forth: %s" % exc, file=sys.stderr)
        return 1
    if args.json:
        _print_json(_result_payload("run", machine))
    elif machine.output_text:
        sys.stdout.write(machine.output_text)
    return 0


if __name__ == "__main__":
    sys.exit(main())

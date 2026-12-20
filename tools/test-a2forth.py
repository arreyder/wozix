#!/usr/bin/env python3
"""Pure-host tests for tools/a2forth.py (A2-2154, hardened A2-2281).

Covers 16-bit cells, stack/arithmetic words, memory/variables/constants,
colon definitions, control flow, loops, output/base handling, errors and the
CLI.  No guest code, emulator, serial port or network is involved.
"""
import ast
import importlib.util
import json
import os
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("a2forth", os.path.join(HERE, "a2forth.py"))
m = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = m
spec.loader.exec_module(m)
ForthMachine = m.ForthMachine
ForthError = m.ForthError
ForthLimitError = m.ForthLimitError
TRUE = m.TRUE
FALSE = m.FALSE


def run(source):
    machine = ForthMachine()
    machine.run(source)
    return machine


class StackTests(unittest.TestCase):
    def test_basic_stack_words(self):
        self.assertEqual(run("1 2 DUP").stack, [1, 2, 2])
        self.assertEqual(run("1 2 DROP").stack, [1])
        self.assertEqual(run("1 2 SWAP").stack, [2, 1])
        self.assertEqual(run("1 2 OVER").stack, [1, 2, 1])
        self.assertEqual(run("1 2 3 ROT").stack, [2, 3, 1])
        self.assertEqual(run("1 2 3 -ROT").stack, [3, 1, 2])

    def test_nip_tuck_qdup_depth(self):
        self.assertEqual(run("1 2 NIP").stack, [2])
        self.assertEqual(run("1 2 TUCK").stack, [2, 1, 2])
        self.assertEqual(run("0 ?DUP").stack, [0])
        self.assertEqual(run("5 ?DUP").stack, [5, 5])
        self.assertEqual(run("1 2 3 DEPTH").stack, [1, 2, 3, 3])

    def test_pick_roll_and_double_words(self):
        self.assertEqual(run("10 20 30 2 PICK").stack, [10, 20, 30, 10])
        self.assertEqual(run("10 20 30 0 PICK").stack, [10, 20, 30, 30])
        self.assertEqual(run("10 20 30 2 ROLL").stack, [20, 30, 10])
        self.assertEqual(run("1 2 1 ROLL").stack, [2, 1])
        self.assertEqual(run("7 8 2DUP").stack, [7, 8, 7, 8])
        self.assertEqual(run("1 2 3 4 2DROP").stack, [1, 2])
        self.assertEqual(run("1 2 3 4 2SWAP").stack, [3, 4, 1, 2])

    def test_return_stack_words(self):
        self.assertEqual(run("42 >R R@ R>").stack, [42, 42])
        with self.assertRaises(ForthError):
            run("R>")


class ArithmeticTests(unittest.TestCase):
    def test_16bit_wrapping(self):
        self.assertEqual(run("65535 1 +").stack, [0])
        self.assertEqual(run("0 1 -").stack, [65535])
        self.assertEqual(run("-1 1 +").stack, [0])
        self.assertEqual(run("32767 1+").stack, [32768])
        self.assertEqual(run("65535 1+").stack, [0])
        self.assertEqual(run("1 NEGATE").stack, [65535])
        self.assertEqual(run("65535 NEGATE").stack, [1])
        self.assertEqual(run("-5 ABS").stack, [5])
        self.assertEqual(run("-32768 ABS").stack, [0x8000])
        self.assertEqual(run("32768 2*").stack, [0])
        self.assertEqual(run("7 2*").stack, [14])
        self.assertEqual(run("3 2/").stack, [1])
        self.assertEqual(run("-3 2/").stack, [65534])  # arithmetic floor

    def test_division_and_star_slash(self):
        self.assertEqual(run("7 3 /MOD").stack, [1, 2])
        self.assertEqual(run("-7 3 /MOD").stack, [65535, 65534])
        self.assertEqual(run("7 -3 /MOD").stack, [1, 65534])
        self.assertEqual(run("-7 -3 /MOD").stack, [65535, 2])
        self.assertEqual(run("10 3 / 10 3 MOD").stack, [3, 1])
        self.assertEqual(run("6 7 2 */").stack, [21])
        self.assertEqual(run("7 3 2 */").stack, [10])
        self.assertEqual(run("-7 3 2 */").stack, [65526])
        self.assertEqual(run("7 3 2 */MOD").stack, [1, 10])
        with self.assertRaises(ForthError):
            run("1 0 /")
        with self.assertRaises(ForthError):
            run("1 0 MOD")

    def test_min_max_and_logic(self):
        self.assertEqual(run("1 2 MIN 1 2 MAX").stack, [1, 2])
        self.assertEqual(run("-5 3 MIN -5 3 MAX").stack, [65531, 3])
        self.assertEqual(run("$F0F0 $0FF0 AND").stack, [0x00F0])
        self.assertEqual(run("$F0F0 $0FF0 OR").stack, [0xFFF0])
        self.assertEqual(run("$F0F0 $0FF0 XOR").stack, [0xFF00])
        self.assertEqual(run("0 INVERT $FFFF INVERT").stack, [0xFFFF, 0])
        self.assertEqual(run("1 4 LSHIFT $8000 15 RSHIFT").stack, [16, 1])
        self.assertEqual(run("1 16 LSHIFT -1 1 RSHIFT").stack, [0, 0x7FFF])

    def test_comparisons(self):
        self.assertEqual(run("2 2 = 2 3 =").stack, [TRUE, FALSE])
        self.assertEqual(run("2 3 <> 2 2 <>").stack, [TRUE, FALSE])
        self.assertEqual(run("-1 0 < 0 -1 <").stack, [TRUE, FALSE])
        self.assertEqual(run("1 0 > 0 1 >").stack, [TRUE, FALSE])
        self.assertEqual(run("2 2 <= 2 3 <= 3 2 <=").stack, [TRUE, TRUE, FALSE])
        self.assertEqual(run("2 2 >= 2 3 >= 3 2 >=").stack, [TRUE, FALSE, TRUE])
        self.assertEqual(run("0 0= 1 0= 0 0<> 1 0<>").stack,
                         [TRUE, FALSE, FALSE, TRUE])
        self.assertEqual(run("-1 0< 0 0< 1 0> -1 0>").stack,
                         [TRUE, FALSE, TRUE, FALSE])
        self.assertEqual(run("0 1 U< -1 1 U< -1 1 U>").stack,
                         [TRUE, FALSE, TRUE])


class MemoryTests(unittest.TestCase):
    def test_variable_and_constant(self):
        machine = run("VARIABLE X 42 X ! X @ 100 CONSTANT HUNDRED HUNDRED")
        self.assertEqual(machine.stack, [42, 100])
        self.assertGreaterEqual(machine.here, m.DATA_START + 2)

    def test_variable_default_plus_store_and_little_endian(self):
        machine = run("VARIABLE X X @ VARIABLE A 100 A ! 23 A +! A @")
        self.assertEqual(machine.stack, [0, 123])
        endian = run("VARIABLE X $1234 X ! X C@ X 1+ C@ X @")
        addr = endian.words["X"].value
        self.assertEqual(endian.stack, [0x34, 0x12, 0x1234])
        self.assertEqual(endian.mem[addr], 0x34)
        self.assertEqual(endian.mem[addr + 1], 0x12)

    def test_here_allot_comma_crompt(self):
        self.assertEqual(run("HERE 4 ALLOT HERE SWAP -").stack, [4])
        self.assertEqual(run("HERE 1234 , DROP HERE 2 - @").stack, [1234])
        self.assertEqual(run("HERE 255 C, DROP HERE 1 - C@").stack, [255])
        self.assertEqual(run("HERE 1 C, ALIGN HERE SWAP -").stack, [2])
        self.assertEqual(run("5 CELLS 7 CHARS").stack, [10, 7])

    def test_memory_bounds(self):
        with self.assertRaises(ForthError):
            run("65535 @")
        with self.assertRaises(ForthError):
            run("1 65535 !")
        with self.assertRaises(ForthError):
            run("VARIABLE")
        self.assertEqual(run("0 C@").stack, [0])


class ControlFlowTests(unittest.TestCase):
    def test_colon_definition_and_redefinition(self):
        self.assertEqual(run(": SQUARE DUP * ; 7 SQUARE").stack, [49])
        self.assertEqual(run(": X 1 ; : X 2 ; X").stack, [2])

    def test_if_else_then(self):
        machine = run(
            ": SIGN DUP 0< IF DROP -1 ELSE 0> IF 1 ELSE 0 THEN THEN ; "
            "-5 SIGN 0 SIGN 5 SIGN")
        self.assertEqual(machine.stack, [65535, 0, 1])
        self.assertEqual(run(": ABS2 DUP 0< IF NEGATE THEN ; -12 ABS2").stack, [12])

    def test_begin_until_and_while_repeat(self):
        machine = run(": DOWN BEGIN DUP . 1- DUP 0= UNTIL DROP ; 3 DOWN")
        self.assertEqual(machine.output_text, "3 2 1 ")
        self.assertEqual(machine.stack, [])
        machine = run(
            ": CNT 5 BEGIN DUP 0> WHILE DUP . 1- REPEAT DROP ; CNT")
        self.assertEqual(machine.output_text, "5 4 3 2 1 ")
        self.assertEqual(machine.stack, [])

    def test_begin_again_and_exit(self):
        machine = run(
            ": GO BEGIN DUP 0= IF DROP EXIT THEN DUP . 1- AGAIN ; 2 GO")
        self.assertEqual(machine.output_text, "2 1 ")
        self.assertEqual(machine.stack, [])

    def test_do_loop_and_leave(self):
        machine = run(": TEN 10 0 DO I . LOOP ; TEN")
        self.assertEqual(machine.output_text, "0 1 2 3 4 5 6 7 8 9 ")
        self.assertEqual(run(": SUM 0 10 0 DO I + LOOP ; SUM").stack, [45])
        machine = run(
            ": HALF 10 0 DO I DUP 4 = IF DROP LEAVE THEN . LOOP ; HALF")
        self.assertEqual(machine.output_text, "0 1 2 3 ")
        self.assertEqual(machine.stack, [])

    def test_nested_loops_i_j(self):
        machine = run(
            ": PAIRS 3 0 DO 2 0 DO J 10 * I + LOOP LOOP ; PAIRS")
        self.assertEqual(machine.stack, [0, 1, 10, 11, 20, 21])

    def test_recurse_and_exit(self):
        self.assertEqual(run(
            ": FACT DUP 2 < IF DROP 1 ELSE DUP 1- RECURSE * THEN ; 6 FACT"
        ).stack, [720])
        machine = run(
            ": COUNTDOWN DUP 0= IF DROP EXIT THEN DUP . 1- RECURSE ; 3 COUNTDOWN")
        self.assertEqual(machine.output_text, "3 2 1 ")
        self.assertEqual(machine.stack, [])

    def test_immediate_marking(self):
        machine = run(": TWO 2 ; IMMEDIATE : USE-TWO TWO ; USE-TWO")
        self.assertEqual(machine.stack, [2])


class OutputAndBaseTests(unittest.TestCase):
    def test_emit_type_cr_space(self):
        self.assertEqual(run("65 EMIT 66 EMIT CR SPACE 67 EMIT").output_text,
                         "AB\n C")
        self.assertEqual(run("3 SPACES 65 EMIT").output_text, "   A")
        machine = run("VARIABLE P HERE P ! 65 C, 66 C, 67 C, P @ 3 TYPE")
        self.assertEqual(machine.output_text, "ABC")
        self.assertEqual(machine.stack, [])

    def test_numbers_and_bases(self):
        self.assertEqual(run("42 . -1 U.").output_text, "42 65535 ")
        self.assertEqual(run("HEX FF . 10 . DECIMAL 255 .").output_text,
                         "FF 10 255 ")
        self.assertEqual(run("$10 . %1010 . 0x10 . DECIMAL").output_text,
                         "16 10 16 ")
        self.assertEqual(run("HEX FF U. DECIMAL").output_text, "FF ")
        self.assertEqual(run("$FFFF 1+").stack, [0])

    def test_quote_dot_strings_and_comments(self):
        self.assertEqual(run(': GREET ." hello, world" CR ; GREET').output_text,
                         "hello, world\n")
        self.assertEqual(run('." direct"').output_text, "direct")
        self.assertEqual(run("1 2 ( drop ) +").stack, [3])
        self.assertEqual(run("1 2 \\ comment ignored\n +").stack, [3])
        self.assertEqual(run('." a  b"').output_text, "a  b")
        self.assertEqual(run('CHAR A CHAR z').stack, [65, 122])
        self.assertEqual(run(": C* CHAR Q ; C*").stack, [81])

    def test_words_lists_dictionary(self):
        out = run(": FOO 1 ; WORDS").output_text
        self.assertIn("DUP", out.split())
        self.assertIn("FOO", out.split())
        self.assertIn(":", out.split())


class ErrorTests(unittest.TestCase):
    def test_undefined_and_compile_rollback(self):
        with self.assertRaises(ForthError) as ctx:
            run("NOPE")
        self.assertIn("undefined", str(ctx.exception))
        machine = run(": X 1 ;")
        with self.assertRaises(ForthError):
            machine.run(": X BOGUS ;")
        self.assertFalse(machine.compiling)
        machine.run("X")
        self.assertEqual(machine.stack, [1])

    def test_stack_and_div_errors(self):
        for source in ("DROP", "1 0 /", "1 0 MOD", "1 2 3 4 ROLL"):
            with self.assertRaises(ForthError):
                run(source)
        with self.assertRaises(ForthError):
            run("DUP")

    def test_control_structure_errors(self):
        for source in ("IF", "ELSE", "THEN", "UNTIL", "AGAIN", "WHILE",
                       "REPEAT", "LOOP", "LEAVE", "EXIT", "RECURSE"):
            with self.assertRaises(ForthError):
                run(source)
        for source in (": BAD 1 IF ;", ": BAD THEN ;", ": BAD ELSE 1 ;",
                       ": BAD BEGIN 1 ;", ": BAD DO 1 ;", ": BAD 1 LOOP ;",
                       ": BAD 1 LEAVE ;"):
            with self.assertRaises(ForthError):
                run(source)
        with self.assertRaises(ForthError):
            run(": OPEN 1")
        self.assertEqual(run("1 2 +").stack, [3])

    def test_number_and_string_errors(self):
        with self.assertRaises(ForthError):
            run("$10000")
        with self.assertRaises(ForthError):
            run('." no closing quote')
        with self.assertRaises(ForthError):
            run("( unterminated comment")
        with self.assertRaises(ForthError):
            run("1.5")


class CliTests(unittest.TestCase):
    def _cli(self, args, stdin=None):
        return subprocess.run(
            [sys.executable, "-I", "-B", os.path.join(HERE, "a2forth.py")] + args,
            input=stdin, text=True, capture_output=True)

    def test_eval_and_exit_codes(self):
        r = self._cli(["-e", ": SQ DUP * ; 9 SQ ."])
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stdout, "81 ")
        r = self._cli(["-e", "NOPE"])
        self.assertEqual(r.returncode, 1)
        self.assertIn("a2forth:", r.stderr)
        self.assertIn("undefined", r.stderr)
        r = self._cli(["--help"])
        self.assertEqual(r.returncode, 0)
        r = self._cli(["--words"])
        self.assertEqual(r.returncode, 0)
        self.assertIn("DUP", r.stdout.split())

    def test_file_stdin_and_missing_file(self):
        with tempfile.TemporaryDirectory() as td:
            path = os.path.join(td, "prog.fs")
            with open(path, "w", encoding="utf-8") as fh:
                fh.write('." from-file" CR')
            r = self._cli([path])
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(r.stdout, "from-file\n")
        r = self._cli([], stdin="3 4 + .\n")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stdout, "7 ")
        r = self._cli(["/no/such/a2forth-program.fs"])
        self.assertEqual(r.returncode, 2)


class BoundsTests(unittest.TestCase):
    def test_step_limit_stops_infinite_loop(self):
        machine = ForthMachine(max_steps=100)
        with self.assertRaises(ForthLimitError) as ctx:
            machine.run(": SPIN BEGIN AGAIN ; SPIN")
        self.assertIn("step limit exceeded", str(ctx.exception))
        self.assertIn("max_steps=100", str(ctx.exception))
        self.assertEqual(machine.steps, 100)
        self.assertEqual(machine.call_depth, 0)

    def test_default_bounds_and_normal_loop(self):
        machine = run(": SUM 0 100 0 DO I + LOOP ; SUM")
        self.assertEqual(machine.stack, [4950])
        self.assertGreater(machine.steps, 0)
        self.assertLessEqual(machine.steps, m.DEFAULT_MAX_STEPS)
        self.assertLessEqual(len(machine.stack), m.DEFAULT_MAX_STACK)
        self.assertLessEqual(len(machine.loops), m.DEFAULT_MAX_RSTACK)

    def test_recursion_depth_limit(self):
        machine = ForthMachine(max_depth=8)
        with self.assertRaises(ForthLimitError) as ctx:
            machine.run(": R RECURSE ; R")
        self.assertIn("call depth limit exceeded", str(ctx.exception))
        self.assertIn("max_depth=8", str(ctx.exception))
        self.assertEqual(machine.call_depth, 0)
        self.assertEqual(machine.loops, [])
        # Normal recursion below the limit still works.
        self.assertEqual(run(
            ": FACT DUP 2 < IF DROP 1 ELSE DUP 1- RECURSE * THEN ; 6 FACT"
        ).stack, [720])
        recursion = ForthMachine(max_depth=16)
        recursion.run(
            ": FACT DUP 2 < IF DROP 1 ELSE DUP 1- RECURSE * THEN ; 6 FACT")
        self.assertEqual(recursion.stack, [720])

    def test_data_and_return_stack_limits(self):
        data = ForthMachine(max_stack=3)
        data.run("1 2 3")
        self.assertEqual(data.stack, [1, 2, 3])
        with self.assertRaises(ForthLimitError) as ctx:
            data.run("4")
        self.assertIn("data stack overflow", str(ctx.exception))
        self.assertIn("max_stack=3", str(ctx.exception))
        self.assertEqual(data.stack, [1, 2, 3])

        rstack = ForthMachine(max_rstack=2)
        rstack.run("1 >R 2 >R")
        with self.assertRaises(ForthLimitError) as ctx:
            rstack.run("3 >R")
        self.assertIn("return stack overflow", str(ctx.exception))
        self.assertIn("max_rstack=2", str(ctx.exception))

        loops = ForthMachine(max_rstack=1)
        with self.assertRaises(ForthLimitError) as ctx:
            loops.run(": NEST 2 0 DO 3 0 DO I J + LOOP LOOP ; NEST")
        self.assertIn("return stack overflow", str(ctx.exception))
        self.assertEqual(loops.loops, [])
        self.assertEqual(loops.call_depth, 0)

    def test_output_limit_and_spaces(self):
        machine = ForthMachine(max_output=5)
        machine.run(': P ." ab" ;')
        with self.assertRaises(ForthLimitError) as ctx:
            machine.run(": P2 10 0 DO P LOOP ; P2")
        self.assertIn("output limit exceeded", str(ctx.exception))
        self.assertIn("max_output=5", str(ctx.exception))
        self.assertEqual(machine.output_text, "abab")
        machine.clear_output()
        machine.write("12345")
        with self.assertRaises(ForthLimitError):
            machine.write("6")

        spaces = ForthMachine(max_output=8)
        with self.assertRaises(ForthLimitError) as ctx:
            spaces.run("65535 SPACES")
        self.assertIn("output limit exceeded", str(ctx.exception))
        self.assertEqual(spaces.output_text, "")

    def test_timeout_injected_clock(self):
        class Clock:
            def __init__(self, values):
                self.values = list(values)
                self.index = 0

            def __call__(self):
                value = self.values[min(self.index, len(self.values) - 1)]
                self.index += 1
                return value

        timed_out = ForthMachine(timeout=1.0,
                                 clock=Clock([0.0, 0.5, 2.0]))
        with self.assertRaises(ForthLimitError) as ctx:
            timed_out.run("1 2 +")
        self.assertIn("timeout exceeded", str(ctx.exception))
        self.assertIn("timeout=1s", str(ctx.exception))
        self.assertEqual(timed_out.steps, 1)
        self.assertEqual(timed_out.stack, [1])

        ok = ForthMachine(timeout=1.0, clock=Clock([0.0, 0.1, 0.2, 0.3]))
        ok.run("1 2 +")
        self.assertEqual(ok.stack, [3])

    def test_number_range_and_constructor_validation(self):
        self.assertEqual(run("-32768 32767 65535").stack,
                         [32768, 32767, 65535])
        for source in ("-32769", "65536", "9" * 200):
            with self.assertRaises(ForthError) as ctx:
                run(source)
            text = str(ctx.exception)
            self.assertIn("number out of 16-bit range", text)
            self.assertLess(len(text), 160)
        for kwargs in ({"max_steps": 0}, {"max_steps": 10000001},
                       {"max_depth": 0}, {"max_depth": 201},
                       {"max_stack": 0}, {"max_stack": True},
                       {"max_rstack": 0}, {"max_output": 0},
                       {"timeout": 0}, {"timeout": -1},
                       {"timeout": float("nan")}):
            with self.assertRaises(ValueError):
                ForthMachine(**kwargs)


class JsonCliTests(unittest.TestCase):
    def _cli(self, args, stdin=None):
        return subprocess.run(
            [sys.executable, "-I", "-B", os.path.join(HERE, "a2forth.py")]
            + args, input=stdin, text=True, capture_output=True)

    def test_json_success_run(self):
        r = self._cli(["--json", "-e", ": SQ DUP * ; 9 SQ ."])
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stderr, "")
        data = json.loads(r.stdout)
        self.assertEqual(data["schema"], "a2forth-result-v1")
        self.assertEqual((data["status"], data["exit_code"], data["mode"]),
                         ("ok", 0, "run"))
        self.assertIsNone(data["error"])
        self.assertIsNone(data["error_kind"])
        self.assertEqual(data["output"], "81 ")
        self.assertEqual(data["stack"], [])
        self.assertEqual((data["base"], data["here"]),
                         (10, m.DATA_START))
        self.assertGreater(data["steps"], 0)
        self.assertEqual(data["dictionary"], sorted(data["dictionary"]))
        self.assertIn("SQ", data["dictionary"])
        self.assertIn("DUP", data["dictionary"])

    def test_json_stack_base_and_repeatable_eval(self):
        r = self._cli(["--json", "-e", "HEX 10 20 +",
                       "-e", "VARIABLE X 7 X ! X @"])
        self.assertEqual(r.returncode, 0, r.stderr)
        data = json.loads(r.stdout)
        self.assertEqual(data["stack"], [48, 7])
        self.assertEqual(data["output"], "")
        self.assertEqual(data["base"], 16)
        self.assertEqual(data["here"], m.DATA_START + 2)
        self.assertIn("X", data["dictionary"])

    def test_json_words_mode(self):
        r = self._cli(["--json", "--words"])
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stderr, "")
        data = json.loads(r.stdout)
        self.assertEqual(data["schema"], "a2forth-result-v1")
        self.assertEqual((data["status"], data["exit_code"], data["mode"]),
                         ("ok", 0, "words"))
        self.assertEqual(data["stack"], [])
        self.assertEqual(data["steps"], 0)
        self.assertIn("DUP", data["dictionary"])
        self.assertEqual(data["output"],
                         " ".join(data["dictionary"]) + "\n")
        plain = self._cli(["--words"])
        self.assertEqual(plain.returncode, 0)
        self.assertEqual(plain.stdout, data["output"])

    def test_json_forth_and_limit_errors(self):
        r = self._cli(["--json", "-e", "NOPE"])
        self.assertEqual(r.returncode, 1)
        self.assertEqual(r.stderr, "")
        data = json.loads(r.stdout)
        self.assertEqual(data["schema"], "a2forth-result-v1")
        self.assertEqual((data["status"], data["exit_code"]),
                         ("error", 1))
        self.assertEqual(data["error_kind"], "forth")
        self.assertIn("undefined word: NOPE", data["error"])
        self.assertEqual(data["output"], "")
        self.assertEqual(data["stack"], [])

        r = self._cli(["--json", "--max-steps", "20", "-e",
                       ": S BEGIN AGAIN ; S"])
        self.assertEqual(r.returncode, 1)
        self.assertEqual(r.stderr, "")
        data = json.loads(r.stdout)
        self.assertEqual((data["status"], data["exit_code"],
                          data["error_kind"]), ("error", 1, "limit"))
        self.assertIn("step limit exceeded (max_steps=20)", data["error"])
        self.assertEqual(data["steps"], 20)

        r = self._cli(["--json", "--max-output", "3", "-e", '." abcd"'])
        self.assertEqual(r.returncode, 1)
        self.assertEqual(r.stderr, "")
        data = json.loads(r.stdout)
        self.assertEqual(data["error_kind"], "limit")
        self.assertIn("output limit exceeded", data["error"])
        self.assertEqual(data["output"], "")

    def test_json_input_errors(self):
        r = self._cli(["--json", "/no/such/a2forth-missing.fs"])
        self.assertEqual(r.returncode, 2)
        self.assertEqual(r.stderr, "")
        data = json.loads(r.stdout)
        self.assertEqual(data["schema"], "a2forth-result-v1")
        self.assertEqual((data["status"], data["exit_code"],
                          data["error_kind"]), ("error", 2, "input"))
        self.assertIn("No such file", data["error"])
        self.assertEqual(data["output"], "")
        self.assertEqual(data["stack"], [])
        self.assertIn("DUP", data["dictionary"])

        r = self._cli(["--json", "--max-source-bytes", "3",
                       "-e", "1 2 +"])
        self.assertEqual(r.returncode, 2)
        self.assertEqual(r.stderr, "")
        data = json.loads(r.stdout)
        self.assertEqual((data["status"], data["exit_code"],
                          data["error_kind"]), ("error", 2, "input"))
        self.assertIn("--max-source-bytes", data["error"])
        self.assertEqual(data["steps"], 0)

        with tempfile.TemporaryDirectory() as td:
            bad = os.path.join(td, "bad.fs")
            with open(bad, "wb") as fh:
                fh.write(b"\xff\xfe")
            r = self._cli(["--json", bad])
        self.assertEqual(r.returncode, 2)
        self.assertEqual(r.stderr, "")
        data = json.loads(r.stdout)
        self.assertEqual(data["error_kind"], "input")
        self.assertIn("not valid UTF-8", data["error"])

    def test_cli_bound_flags_and_errors(self):
        r = self._cli(["--max-steps", "100", "--max-depth", "10",
                       "--max-stack", "16", "--max-rstack", "8",
                       "--max-output", "32", "--max-source-bytes", "64",
                       "--timeout", "1", "-e", "1 2 + ."])
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stdout, "3 ")
        for flags in (("--max-steps", "0"), ("--max-steps", "10000001"),
                      ("--max-depth", "0"), ("--max-depth", "201"),
                      ("--max-stack", "0"), ("--max-rstack", "0"),
                      ("--max-output", "0"),
                      ("--max-output", "1048577"),
                      ("--max-source-bytes", "0"),
                      ("--timeout", "0"), ("--timeout", "-1"),
                      ("--timeout", "301"), ("--timeout", "inf"),
                      ("--timeout", "nan")):
            r = self._cli(list(flags) + ["-e", "1"])
            self.assertEqual(r.returncode, 2, (flags, r.stderr))
            self.assertEqual(r.stdout, "")
            self.assertIn(flags[0], r.stderr)
        for argv, needle in (
            (("--max-stack", "1", "-e", "1 2"), "data stack overflow"),
            (("--max-rstack", "1", "-e", "1 >R 2 >R"),
             "return stack overflow"),
            (("--max-output", "1", "-e", '." ab"'),
             "output limit exceeded"),
            (("--max-depth", "2", "-e", ": R RECURSE ; R"),
             "call depth limit exceeded"),
            (("--max-steps", "25", "-e", ": S BEGIN AGAIN ; S"),
             "step limit exceeded (max_steps=25)"),
        ):
            r = self._cli(list(argv))
            self.assertEqual(r.returncode, 1, (argv, r.stderr))
            self.assertEqual(r.stdout, "")
            self.assertTrue(r.stderr.startswith("a2forth:"))
            self.assertIn(needle, r.stderr)

    def test_source_file_stdin_limits(self):
        with tempfile.TemporaryDirectory() as td:
            path = os.path.join(td, "prog.fs")
            with open(path, "w", encoding="utf-8") as fh:
                fh.write("1 2 + .\n")
            r = self._cli(["--max-source-bytes", "8", path])
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(r.stdout, "3 ")
            r = self._cli(["--max-source-bytes", "7", path])
            self.assertEqual(r.returncode, 2)
            self.assertEqual(r.stdout, "")
            self.assertIn("exceeds --max-source-bytes 7 bytes", r.stderr)
            r = self._cli(["--json", "--max-source-bytes", "7", path])
            self.assertEqual(r.returncode, 2)
            self.assertEqual(r.stderr, "")
            data = json.loads(r.stdout)
            self.assertEqual((data["status"], data["exit_code"],
                              data["error_kind"]), ("error", 2, "input"))
            self.assertIn("--max-source-bytes", data["error"])
            bad = os.path.join(td, "bad.fs")
            with open(bad, "wb") as fh:
                fh.write(b"\xff\xfe")
            r = self._cli([bad])
            self.assertEqual(r.returncode, 2)
            self.assertEqual(r.stdout, "")
            self.assertIn("not valid UTF-8", r.stderr)
        r = self._cli(["--max-source-bytes", "4"], stdin="1 2 +\n")
        self.assertEqual(r.returncode, 2)
        self.assertEqual(r.stdout, "")
        self.assertIn("standard input exceeds --max-source-bytes 4 bytes",
                      r.stderr)
        r = self._cli(["--json", "--max-source-bytes", "4"],
                      stdin="1 2 +\n")
        self.assertEqual(r.returncode, 2)
        self.assertEqual(r.stderr, "")
        data = json.loads(r.stdout)
        self.assertEqual(data["error_kind"], "input")
        self.assertIn("standard input exceeds", data["error"])
        r = self._cli([], stdin="1 2 + .\n")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stdout, "3 ")


class ValidatorTests(unittest.TestCase):
    def _cli(self, args, stdin=None):
        return subprocess.run(
            [sys.executable, "-I", "-B", os.path.join(HERE, "a2forth.py")]
            + args, input=stdin, text=True, capture_output=True)

    def _write_manifest(self, doc):
        td = tempfile.TemporaryDirectory(prefix="a2forth-validator-")
        self.addCleanup(td.cleanup)
        path = os.path.join(td.name, "manifest.json")
        with open(path, "w", encoding="utf-8") as fh:
            json.dump(doc, fh)
        return path

    def _manifest(self, cases):
        return self._write_manifest({"schema": m.SCRIPT_SCHEMA,
                                     "cases": cases})

    def test_validator_success_json_and_plain(self):
        cases = [
            {"name": "square", "source": ": SQ DUP * ; 9 SQ .",
             "expect": {"output": "81 ", "stack": [], "base": 10,
                        "here": m.DATA_START}},
            {"name": "sum", "source": ": SUM 0 10 0 DO I + LOOP ; SUM",
             "expect": {"stack": [45], "output": ""}},
            {"name": "hello", "source": '." hello" CR',
             "expect": {"output": "hello\n"}},
            {"name": "underflow", "source": "DROP",
             "expect": {"error": "stack underflow"}},
            {"name": "contains", "source": "NOPE",
             "expect": {"error_contains": "undefined word: NOPE"}},
            {"name": "bounded", "source": ": S BEGIN AGAIN ; S",
             "expect": {"error_contains": "step limit"}},
        ]
        path = self._manifest(cases)
        args = ["--json", "--max-steps", "200", "--timeout", "5",
                "--script", path]
        r = self._cli(args)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stderr, "")
        data = json.loads(r.stdout)
        self.assertEqual(data["schema"], "a2forth-script-result-v1")
        self.assertEqual((data["status"], data["exit_code"]),
                         ("ok", 0))
        self.assertEqual((data["total"], data["passed"], data["failed"]),
                         (6, 6, 0))
        self.assertIsNone(data["error"])
        self.assertIsNone(data["error_kind"])
        by_name = {case["name"]: case for case in data["cases"]}
        self.assertEqual(list(by_name),
                         ["square", "sum", "hello", "underflow",
                          "contains", "bounded"])
        for case in data["cases"]:
            self.assertTrue(case["ok"], case)
            self.assertEqual(case["status"], "pass")
            self.assertEqual(case["mismatches"], [])
        self.assertEqual(by_name["square"]["output"], "81 ")
        self.assertEqual(by_name["square"]["base"], 10)
        self.assertEqual(by_name["square"]["here"], m.DATA_START)
        self.assertGreater(by_name["square"]["steps"], 0)
        self.assertIsNone(by_name["square"]["error"])
        self.assertEqual(by_name["underflow"]["error"], "stack underflow")
        self.assertEqual(by_name["underflow"]["error_kind"], "forth")
        self.assertEqual(by_name["bounded"]["error_kind"], "limit")
        self.assertLessEqual(by_name["bounded"]["steps"], 200)

        r = self._cli(["--max-steps", "200", "--script", path])
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stderr, "")
        lines = r.stdout.splitlines()
        self.assertEqual(lines, ["PASS %s" % c["name"] for c in cases]
                         + ["6 passed, 0 failed"])

    def test_validator_failures_exit_one(self):
        cases = [
            {"name": "wrong_output", "source": "1 .",
             "expect": {"output": "2 ", "stack": [1]}},
            {"name": "wrong_stack", "source": "1 2 +",
             "expect": {"stack": [4]}},
            {"name": "unexpected_error", "source": "DROP",
             "expect": {"output": ""}},
            {"name": "missing_error", "source": "1",
             "expect": {"error": "boom"}},
            {"name": "wrong_error_text", "source": "DROP",
             "expect": {"error_contains": "NOPE"}},
            {"name": "wrong_base", "source": "HEX",
             "expect": {"base": 10}},
            {"name": "wrong_here", "source": "VARIABLE X",
             "expect": {"here": m.DATA_START}},
        ]
        path = self._manifest(cases)
        r = self._cli(["--json", "--script", path])
        self.assertEqual(r.returncode, 1)
        self.assertEqual(r.stderr, "")
        data = json.loads(r.stdout)
        self.assertEqual((data["status"], data["exit_code"]),
                         ("failed", 1))
        self.assertEqual((data["total"], data["passed"], data["failed"]),
                         (7, 0, 7))
        self.assertIsNone(data["error"])
        self.assertIsNone(data["error_kind"])
        by_name = {case["name"]: case for case in data["cases"]}
        for case in data["cases"]:
            self.assertFalse(case["ok"])
            self.assertEqual(case["status"], "fail")
            self.assertTrue(case["mismatches"])
        self.assertIn("output: expected '2 ' got '1 '",
                      by_name["wrong_output"]["mismatches"][0])
        self.assertIn("stack: expected [4] got [3]",
                      by_name["wrong_stack"]["mismatches"][0])
        self.assertIn("unexpected forth error: stack underflow",
                      by_name["unexpected_error"]["mismatches"][0])
        self.assertIn("expected error 'boom' but got success",
                      by_name["missing_error"]["mismatches"][0])
        self.assertIn("expected substring 'NOPE'",
                      by_name["wrong_error_text"]["mismatches"][0])
        self.assertIn("base: expected 10 got 16",
                      by_name["wrong_base"]["mismatches"][0])
        self.assertIn("here: expected 32768 got 32770",
                      by_name["wrong_here"]["mismatches"][0])
        self.assertEqual(by_name["wrong_stack"]["stack"], [3])

        r = self._cli(["--script", path])
        self.assertEqual(r.returncode, 1)
        self.assertEqual(r.stderr, "")
        self.assertIn("FAIL wrong_output:", r.stdout)
        self.assertIn("0 passed, 7 failed", r.stdout)

    def test_validator_manifest_errors(self):
        good_case = {"name": "ok", "source": "1 2 + .",
                     "expect": {"output": "3 "}}
        cases = [
            ("raw-bad-json", "{", "invalid JSON"),
            ("top-list", [], "top level must be an object"),
            ("missing-schema", {"cases": [good_case]}, "schema must be"),
            ("wrong-schema", {"schema": "nope", "cases": [good_case]},
             "schema must be"),
            ("unknown-top", {"schema": m.SCRIPT_SCHEMA, "cases": [good_case],
                             "extra": 1}, "unknown key"),
            ("empty-cases", {"schema": m.SCRIPT_SCHEMA, "cases": []},
             "non-empty list"),
            ("too-many", {"schema": m.SCRIPT_SCHEMA, "cases": [{}] * 257},
             "too many cases"),
            ("case-not-object", {"schema": m.SCRIPT_SCHEMA,
                                  "cases": ["x"]}, "must be an object"),
            ("case-extra", {"schema": m.SCRIPT_SCHEMA,
                             "cases": [dict(good_case, extra=1)]},
             "unknown key"),
            ("bad-name", {"schema": m.SCRIPT_SCHEMA, "cases": [
                {"name": "", "source": "1"}]}, "name must be"),
            ("name-control", {"schema": m.SCRIPT_SCHEMA, "cases": [
                {"name": "a\nb", "source": "1"}]}, "name must be"),
            ("dup-name", {"schema": m.SCRIPT_SCHEMA, "cases": [
                good_case, good_case]}, "duplicate case name"),
            ("bad-source", {"schema": m.SCRIPT_SCHEMA, "cases": [
                {"name": "x", "source": 1}]}, "source must be a string"),
            ("source-too-long", {"schema": m.SCRIPT_SCHEMA, "cases": [
                {"name": "x", "source": "1 " * 50}]},
             "source exceeds --max-source-bytes 64"),
            ("expect-not-object", {"schema": m.SCRIPT_SCHEMA, "cases": [
                {"name": "x", "source": "1", "expect": []}]},
             "expect must be an object"),
            ("expect-extra", {"schema": m.SCRIPT_SCHEMA, "cases": [
                {"name": "x", "source": "1",
                 "expect": {"nope": 1}}]}, "unknown expectation key"),
            ("error-conflict", {"schema": m.SCRIPT_SCHEMA, "cases": [
                {"name": "x", "source": "1",
                 "expect": {"error": "a", "error_contains": "b"}}]},
             "use error or error_contains"),
            ("error-with-state", {"schema": m.SCRIPT_SCHEMA, "cases": [
                {"name": "x", "source": "1",
                 "expect": {"error": "a", "output": ""}}]},
             "cannot combine"),
            ("empty-error", {"schema": m.SCRIPT_SCHEMA, "cases": [
                {"name": "x", "source": "1",
                 "expect": {"error": ""}}]}, "non-empty string"),
            ("bad-output", {"schema": m.SCRIPT_SCHEMA, "cases": [
                {"name": "x", "source": "1",
                 "expect": {"output": 1}}]}, "output must be a string"),
            ("bad-stack", {"schema": m.SCRIPT_SCHEMA, "cases": [
                {"name": "x", "source": "1",
                 "expect": {"stack": [True]}}]}, "stack must be"),
            ("bad-base", {"schema": m.SCRIPT_SCHEMA, "cases": [
                {"name": "x", "source": "1",
                 "expect": {"base": 37}}]}, "base must be"),
            ("bad-here", {"schema": m.SCRIPT_SCHEMA, "cases": [
                {"name": "x", "source": "1",
                 "expect": {"here": -1}}]}, "here must be"),
        ]
        td = tempfile.TemporaryDirectory(prefix="a2forth-badscript-")
        self.addCleanup(td.cleanup)
        path = os.path.join(td.name, "bad.json")
        for label, doc, needle in cases:
            with open(path, "w", encoding="utf-8") as fh:
                if isinstance(doc, str):
                    fh.write(doc)
                else:
                    json.dump(doc, fh)
            r = self._cli(["--json", "--max-source-bytes", "64",
                           "--script", path])
            self.assertEqual(r.returncode, 2, (label, r.stderr))
            self.assertEqual(r.stderr, "", label)
            data = json.loads(r.stdout)
            self.assertEqual(data["schema"], "a2forth-script-result-v1")
            self.assertEqual((data["status"], data["exit_code"],
                              data["error_kind"]), ("error", 2, "input"))
            self.assertEqual(data["cases"], [])
            self.assertIn(needle, data["error"], label)

        r = self._cli(["--json", "--script", "/no/such/manifest.json"])
        self.assertEqual(r.returncode, 2)
        self.assertEqual(r.stderr, "")
        data = json.loads(r.stdout)
        self.assertEqual(data["status"], "error")
        self.assertIn("No such file", data["error"])
        r = self._cli(["--script", path, "--eval", "1"])
        self.assertEqual(r.returncode, 2)
        self.assertIn("cannot be combined", r.stderr)

    def test_validator_fresh_machine_and_bounds(self):
        cases = [
            {"name": "define", "source": ": X 7 ;", "expect": {}},
            {"name": "fresh-dict", "source": "X",
             "expect": {"error_contains": "undefined word: X"}},
            {"name": "push", "source": "1 2 +", "expect": {"stack": [3]}},
            {"name": "fresh-stack", "source": "DEPTH",
             "expect": {"stack": [0]}},
            {"name": "bounded", "source": ": S BEGIN AGAIN ; S",
             "expect": {"error_contains": "step limit exceeded "
                                         "(max_steps=30)"}},
        ]
        path = self._manifest(cases)
        r = self._cli(["--json", "--max-steps", "30", "--script", path])
        self.assertEqual(r.returncode, 0, r.stderr)
        data = json.loads(r.stdout)
        self.assertEqual(data["status"], "ok")
        by_name = {case["name"]: case for case in data["cases"]}
        self.assertEqual(by_name["bounded"]["steps"], 30)
        self.assertEqual(by_name["bounded"]["error_kind"], "limit")
        self.assertLessEqual(by_name["fresh-stack"]["steps"], 30)

        # A bounded failure without an error expectation is reported as a
        # case mismatch, not an uncaught exception or hang.
        fail_cases = [{"name": "too-long", "source": ": S BEGIN AGAIN ; S",
                       "expect": {"output": ""}}]
        fail_path = self._manifest(fail_cases)
        r = self._cli(["--json", "--max-steps", "25", "--script",
                       fail_path])
        self.assertEqual(r.returncode, 1)
        self.assertEqual(r.stderr, "")
        data = json.loads(r.stdout)
        case = data["cases"][0]
        self.assertEqual((data["status"], data["exit_code"]),
                         ("failed", 1))
        self.assertFalse(case["ok"])
        self.assertEqual(case["error_kind"], "limit")
        self.assertEqual(case["steps"], 25)
        self.assertIn("unexpected limit error: step limit exceeded",
                      case["mismatches"][0])


class HygieneTests(unittest.TestCase):
    def test_a2forth_hygiene_and_docs(self):
        with open(os.path.join(HERE, "a2forth.py"), encoding="utf-8") as fh:
            src = fh.read()
        tree = ast.parse(src)
        imports = set()
        for node in ast.walk(tree):
            if isinstance(node, ast.Import):
                imports.update(alias.name.split(".")[0]
                               for alias in node.names)
            elif isinstance(node, ast.ImportFrom) and node.module:
                imports.add(node.module.split(".")[0])
        self.assertEqual(imports, {
            "argparse", "json", "math", "sys", "time", "dataclasses",
            "pathlib",
        })
        for forbidden in ("socket", "subprocess", "ctypes", "os"):
            self.assertNotIn(forbidden, imports)
        for needle in ("/dev/tty", "eval(", "exec(", "os.system"):
            self.assertNotIn(needle, src)
        with open(os.path.join(HERE, "..", "docs", "a2forth.md"),
                  encoding="utf-8") as fh:
            doc = fh.read()
        for needle in ("A2-2154", "A2-2281", "--json", "--max-steps",
                       "--max-depth", "--timeout", "a2forth-script-v1",
                       "a2forth-result-v1", "50 tests", "Proven", "Tested",
                       "Trusted", "Out of Scope"):
            self.assertIn(needle, doc)

    def test_a2forth_wiring(self):
        trunk_path = os.path.join(HERE, "..", "scripts", "test-trunk-ci.sh")
        if os.path.isfile(trunk_path):
            with open(trunk_path, encoding="utf-8") as fh:
                trunk = fh.read()
            self.assertIn("python3 -I -B tools/test-a2forth.py", trunk)
        with open(os.path.join(HERE, "Makefile"),
                  encoding="utf-8") as fh:
            makefile = fh.read()
        self.assertIn("test-a2forth.py", makefile)
        with open(os.path.join(HERE, "README.md"),
                  encoding="utf-8") as fh:
            readme = fh.read()
        self.assertIn("a2forth.py", readme)
        self.assertIn("--json", readme)


if __name__ == "__main__":
    unittest.main()

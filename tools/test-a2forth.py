#!/usr/bin/env python3
"""Pure-host tests for tools/a2forth.py (A2-2154).

Covers 16-bit cells, stack/arithmetic words, memory/variables/constants,
colon definitions, control flow, loops, output/base handling, errors and the
CLI.  No guest code, emulator, serial port or network is involved.
"""
import importlib.util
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


if __name__ == "__main__":
    unittest.main()

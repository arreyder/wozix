#!/usr/bin/env python3
"""A2-1000: msh scripting & exit-code regression matrix (HOST only).

Builds the real apps/maux/msh.c with -DMSH_HOST under ASan/UBSan and
runs admin-shaped scripts through `msh -c` and script files: variables
and $?, if/then/else/fi and elif, for, while/until, && and ||,
pipelines, >/>>/< redirection, $(...) command substitution and
arithmetic, case, functions, and exit codes.

Intentional subset limits (verified current behaviour, documented
here so admin scripts avoid them):
  - No backtick command substitution: `echo x` prints literally.
    Use $(...) instead.
  - No `local` builtin: `local y=2` reports "not found".
  - Pipeline exit status is the LAST stage's status (POSIX-like);
    there is no pipefail option.
"""
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def main():
    fails = []
    total = 0

    def check(name, script, want_out, want_rc=0, mode="-c"):
        nonlocal total
        total += 1
        args = [msh, mode, script] if mode == "-c" else [msh, script]
        r = subprocess.run(args, capture_output=True, text=True, timeout=60,
                           cwd=workdir, env=env)
        got = (r.returncode, r.stdout)
        want = (want_rc, want_out)
        if got != want:
            fails.append((name, script, want, got, r.stderr[:300]))
        else:
            print("ok %s" % name)

    with tempfile.TemporaryDirectory() as workdir:
        msh = os.path.join(workdir, "msh-host")
        subprocess.run(["gcc", "-std=gnu99", "-O1", "-g", "-w",
                        "-fsanitize=address,undefined", "-DMSH_HOST",
                        "-I", os.path.join(ROOT, "apps/maux"),
                        "-o", msh, os.path.join(ROOT, "apps/maux/msh.c")],
                       check=True)
        env = {"PATH": "/usr/bin:/bin", "ASAN_OPTIONS": "detect_leaks=0"}

        # variables and $?
        check("var", "x=hello; echo $x", "hello\n")
        check("var-brace", "x=hi; echo ${x}!", "hi!\n")
        check("status-false", "false; echo $?", "1\n")
        check("status-true", "true; echo $?", "0\n")
        check("status-echo", "echo x; echo $?", "x\n0\n")
        check("arith", "echo $((2+3*4)) $((10%3))", "14 1\n")
        check("export", "export FOO=bar; echo $FOO", "bar\n")

        # conditionals
        check("if-true", "if true; then echo yes; else echo no; fi", "yes\n")
        check("if-false", "if false; then echo yes; else echo no; fi", "no\n")
        check("elif", "if false; then echo a; elif true; then echo b; else echo c; fi", "b\n")
        check("if-nested", "if true; then if false; then echo a; else echo b; fi; fi", "b\n")
        check("if-test", "if test 3 -gt 2; then echo gt; fi", "gt\n")

        # loops
        check("for", "for i in a b c; do echo $i; done", "a\nb\nc\n")
        check("while", "i=0; while test $i -lt 3; do echo $i; i=$((i+1)); done",
              "0\n1\n2\n")
        check("until", "i=0; until test $i -ge 2; do echo u$i; i=$((i+1)); done",
              "u0\nu1\n")

        # && / || short-circuit and status propagation
        check("and", "true && echo AND", "AND\n")
        check("and-fail", "false && echo AND; echo done$?", "done1\n")
        check("or", "false || echo OR", "OR\n")
        check("or-skip", "true || echo OR; echo end", "end\n")
        check("mixed", "false && echo no || echo yes", "yes\n")

        # pipelines (status = last stage)
        check("pipe", "echo hello | tr a-z A-Z", "HELLO\n")
        check("pipe-rc-last-0", "false | true; echo $?", "0\n")
        check("pipe-rc-last-1", "true | false; echo $?", "1\n")
        check("pipe-3", "seq 1 3 | tr 1 a | tr 2 b | tr 3 c", "a\nb\nc\n")

        # command substitution
        check("cmdsub", "echo $(echo inner)", "inner\n")
        check("cmdsub-dquote", 'echo "$(echo q)"', "q\n")
        check("cmdsub-nested", "echo $(echo $(echo deep))", "deep\n")
        check("cmdsub-var", "x=$(printf abc); echo $x", "abc\n")

        # case and functions
        check("case", "x=b; case $x in a) echo A;; b) echo B;; esac", "B\n")
        check("func", "f() { echo fn; }; f", "fn\n")

        # redirection: >, >>, <
        check("redir-write-append-read",
              "echo one > o.txt; echo two >> o.txt; cat o.txt", "one\ntwo\n")
        with open(os.path.join(workdir, "o.txt")) as fh:
            content = fh.read()
        total += 1
        if content == "one\ntwo\n":
            print("ok redir-file-content")
        else:
            fails.append(("redir-file-content", "", "one\\ntwo\\n", content, ""))
        check("redir-stdin", "echo data > i.txt; cat < i.txt", "data\n")
        check("redir-truncate", "echo a > t.txt; echo b > t.txt; cat t.txt", "b\n")

        # exit codes
        check("exit-3", "echo hi; exit 3", "hi\n", want_rc=3)
        check("last-false", "echo hi; false", "hi\n", want_rc=1)
        check("last-true", "false; true", "", want_rc=0)

        # documented subset limits
        check("limit-backtick-literal", "echo `echo bt`", "`echo bt`\n")
        total += 1
        r = subprocess.run([msh, "-c", "f() { local y=2; echo $y; }; f"],
                           capture_output=True, text=True, timeout=60,
                           cwd=workdir, env=env)
        if "not found" in r.stderr:
            print("ok limit-no-local")
        else:
            fails.append(("limit-no-local", "local ...", "not found in stderr",
                          (r.returncode, r.stdout, r.stderr[:200]), ""))

        # A2-1078: PATH lookup cache must invalidate on PATH change/unset.
        for d, tag in (("d1", "one"), ("d2", "two")):
            os.mkdir(os.path.join(workdir, d))
            probe = os.path.join(workdir, d, "probe")
            with open(probe, "w") as fh:
                fh.write("#!/bin/sh\necho from-%s\n" % tag)
            os.chmod(probe, 0o755)
        # A2-1698: RELATIVE PATH entries (msh runs with cwd=workdir).  msh
        # caps a PATH element at 48 bytes (the guest's 64-byte path buffer);
        # an absolute workdir under a long $TMPDIR overflowed that and every
        # probe was "not found" -- the cache logic under test is unchanged.
        check("path-cache-first",
              "PATH=d1:/usr/bin:/bin; probe; probe",
              "from-one\nfrom-one\n")
        check("path-cache-invalidate",
              "PATH=d1:/usr/bin:/bin; probe; "
              "PATH=d2:/usr/bin:/bin; probe",
              "from-one\nfrom-two\n")
        check("path-cache-unset",
              "PATH=d1:/usr/bin:/bin; probe; unset PATH; "
              "probe; echo rc=$?",
              "from-one\nrc=127\n")

        # whole script file, run as `msh script.sh`
        spath = os.path.join(workdir, "admin.sh")
        with open(spath, "w") as fh:
            fh.write("#!/bin/msh\nname=world\n"
                     "if test -f seeded.txt; then echo stale; else echo fresh $name; fi\n"
                     "for n in 1 2; do echo item$n >> out.lst; done\n"
                     "cat out.lst\nexit 7\n")
        check("script-file", spath, "fresh world\nitem1\nitem2\n", want_rc=7,
              mode="file")

    for name, script, want, got, err in fails:
        print("FAIL %s\n  script=%r\n  want=%r\n  got=%r\n  stderr=%r"
              % (name, script, want, got, err))
    print("msh-scripts: %d/%d passed" % (total - len(fails), total))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())

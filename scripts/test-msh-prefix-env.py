#!/usr/bin/env python3
"""A2-1848: msh POSIX `VAR=val cmd` prefix assignments (HOST only).

A2-1832 found that msh's exec_simple applied prefix assignments only to an
assignment-only statement and dropped them for an external command, so
`WOZIX_NO_OFFLOAD=1 time sha256sum big` never disabled offload. This builds
the real apps/maux/msh.c with -DMSH_HOST, plain and under ASan+UBSan, and
checks through `msh -c`:

  single and multiple prefixes reach the child; a prefix overrides an
  exported value for that child only; nothing leaks into the parent shell
  (unset stays unset, an existing shell or exported value is restored);
  the value is expanded ($x, $(...)); pipeline stages; nested
  children inherit it; assignment-only statements and `export` still work;
  builtins and functions are not routed through env (`IFS=: read` runs the
  builtin; as before A2-1848 a builtin or `exec` ignores its prefixes).
  Limit: the values are expanded like arguments, so quote one that holds
  IFS characters (A="$x" cmd).

    python3 -I -B scripts/test-msh-prefix-env.py
"""
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ENV = "/usr/bin/env"

CASES = [
    ("single", "A=1 %s | grep '^A='" % ENV, "A=1\n"),
    ("multiple", "A=1 B=two %s | grep -E '^(A|B)=' | sort" % ENV, "A=1\nB=two\n"),
    ("no-leak-unset", "A=1 %s >/dev/null; echo \"[$A]\"" % ENV, "[]\n"),
    ("no-leak-child", "A=1 %s >/dev/null; %s | grep -c '^A=' || true" % (ENV, ENV), "0\n"),
    ("no-leak-shellvar", "A=old; A=new %s | grep '^A='; echo $A" % ENV, "A=new\nold\n"),
    ("override-export", "export A=exp; A=pre %s | grep '^A='; %s | grep '^A='" % (ENV, ENV),
     "A=pre\nA=exp\n"),
    ("expand-var", "x=val; A=$x %s | grep '^A='" % ENV, "A=val\n"),
    ("expand-cmdsub", "A=$(echo sub) %s | grep '^A='" % ENV, "A=sub\n"),
    ("quoted-space", "A=\"a b\" %s | grep '^A='" % ENV, "A=a b\n"),
    ("quoted-var-space", "x='p q'; A=\"$x\" %s | grep '^A='" % ENV, "A=p q\n"),
    # Builtins keep their pre-A2-1848 behaviour: the prefix is not applied
    # (documented limit; the builtin still runs and is not routed to env).
    ("builtin-read-ifs", "echo 'a:b' | { IFS=: read x y; echo $x-$y; }", "a:b-\n"),
    ("function-prefix", "f() { echo fn; }; A=1 f", "fn\n"),
    ("not-found", "A=1 nosuchcmd_a21848; echo $?", "127\n"),
    ("empty-value", "A= %s | grep -c '^A=$'" % ENV, "1\n"),
    ("pipeline-first", "A=1 %s | grep '^A='" % ENV, "A=1\n"),
    ("pipeline-middle", "echo x | A=mid %s | grep '^A='" % ENV, "A=mid\n"),
    ("pipeline-no-leak", "echo x | A=mid %s >/dev/null; echo \"[$A]\"" % ENV, "[]\n"),
    ("nested-child", "A=deep sh -c 'echo $A'", "deep\n"),
    ("exec-builtin-unchanged", "A=ex exec sh -c 'echo [$A]'", "[]\n"),
    ("assign-only", "A=only; echo $A", "only\n"),
    ("assign-only-not-exported", "A=only; %s | grep -c '^A=' || true" % ENV, "0\n"),
    ("export", "export A=e; sh -c 'echo $A'", "e\n"),
    ("offload-vars", "WOZIX_NO_OFFLOAD=1 WOZIX_OFFLOAD_TRACE=1 %s | grep '^WOZIX_' | sort" % ENV,
     "WOZIX_NO_OFFLOAD=1\nWOZIX_OFFLOAD_TRACE=1\n"),
    ("status", "A=1 false; echo $?", "1\n"),
]


def main():
    total = fails = 0
    with tempfile.TemporaryDirectory() as tmp:
        for flavor, flags in (("plain", ["-O1"]),
                              ("asan-ubsan", ["-O1", "-g", "-fsanitize=address,undefined",
                                              "-fno-sanitize-recover=all"])):
            msh = os.path.join(tmp, "msh-" + flavor)
            subprocess.run(["gcc", "-std=gnu99", "-w", "-DMSH_HOST"] + flags +
                           ["-I", os.path.join(ROOT, "apps/maux"), "-o", msh,
                            os.path.join(ROOT, "apps/maux/msh.c")], check=True)
            env = {"PATH": "/usr/bin:/bin", "ASAN_OPTIONS": "detect_leaks=0"}
            for name, script, want in CASES:
                total += 1
                r = subprocess.run([msh, "-c", script], capture_output=True, text=True,
                                   timeout=60, cwd=tmp, env=env)
                ok = r.stdout == want and "runtime error" not in r.stderr and \
                    "AddressSanitizer" not in r.stderr
                print("%s %s/%s" % ("ok" if ok else "FAIL", flavor, name))
                if not ok:
                    fails += 1
                    print("   want %r got %r rc %d err %r" % (want, r.stdout, r.returncode,
                                                             r.stderr[:300]))
    print("test-msh-prefix-env: %d checks, %d failed" % (total, fails))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())

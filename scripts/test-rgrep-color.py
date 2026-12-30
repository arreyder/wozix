#!/usr/bin/env python3
"""test-rgrep-color.py -- HOST contract tests for rgrep --color (A2-1470).

Builds apps/maux/rgrep.c with the host compiler and drives the real
binary: --color=always/never, --color=auto piped (clean), auto on a
pty with TERM=xterm (colored) vs no TERM (clean, the local console),
NO_COLOR with auto, and a bogus value (exit 2).
usage: python3 scripts/test-rgrep-color.py   (exit 0 = PASS)
"""
import os
import pty
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ESC = b"\x1b[01;31m"
RESET = b"\x1b[0m"
fails = []


def check(name, ok, detail=b""):
    print(("  ok   " if ok else "  FAIL ") + name + ("" if ok else " %r" % detail))
    if not ok:
        fails.append(name)


def run(binpath, args, env=None, inp=None):
    e = dict(os.environ)
    e.pop("TERM", None)
    e.pop("NO_COLOR", None)
    if env:
        e.update(env)
    p = subprocess.run([binpath] + args, input=inp, capture_output=True, env=e)
    return p.returncode, p.stdout


def run_pty(binpath, args, env):
    """Run with stdout on a pty slave so isatty(1) is true."""
    master, slave = pty.openpty()
    e = dict(os.environ)
    e.pop("TERM", None)
    e.pop("NO_COLOR", None)
    e.update(env)
    p = subprocess.Popen([binpath] + args, stdout=slave, stderr=slave,
                         stdin=subprocess.DEVNULL, env=e, close_fds=True)
    os.close(slave)
    out = b""
    try:
        while True:
            try:
                chunk = os.read(master, 4096)
            except OSError:
                break
            if not chunk:
                break
            out += chunk
    finally:
        p.wait()
        os.close(master)
    return p.returncode, out


def main():
    with tempfile.TemporaryDirectory() as td:
        binpath = os.path.join(td, "rgrep")
        subprocess.run(["gcc", "-std=gnu99", "-Wall", "-Wextra", "-Werror",
                        "-o", binpath, os.path.join(ROOT, "apps/maux/rgrep.c")],
                       check=True)
        src = os.path.join(td, "in.txt")
        with open(src, "wb") as f:
            f.write(b"alpha beta alpha\ngamma\n")
        plain = b"alpha beta alpha\n"

        rc, out = run(binpath, ["--color=always", "alpha", src])
        check("always: matches wrapped in bold red",
              rc == 0 and out == b"" + ESC + b"alpha" + RESET + b" beta " +
              ESC + b"alpha" + RESET + b"\n", out)
        rc, out = run(binpath, ["--color=never", "alpha", src])
        check("never: plain line", rc == 0 and out == plain, out)
        rc, out = run(binpath, ["alpha", src])
        check("auto piped: plain line", rc == 0 and out == plain, out)
        rc, out = run(binpath, ["--color=always", "-F", "beta", src])
        check("always -F: fixed-string match wrapped",
              rc == 0 and out == b"alpha " + ESC + b"beta" + RESET + b" alpha\n", out)
        rc, out = run(binpath, ["--color=bogus", "alpha", src])
        check("bogus value: exit 2", rc == 2, (rc, out))
        rc, out = run_pty(binpath, ["alpha", src], {"TERM": "xterm-256color"})
        check("auto on pty TERM=xterm: colored", rc == 0 and ESC in out, out)
        rc, out = run_pty(binpath, ["alpha", src], {"TERM": "vt100"})
        check("auto on pty TERM=vt100: colored", rc == 0 and ESC in out, out)
        rc, out = run_pty(binpath, ["alpha", src], {})
        check("auto on pty without TERM (local console): clean",
              rc == 0 and ESC not in out and b"alpha beta alpha" in out, out)
        rc, out = run_pty(binpath, ["alpha", src],
                          {"TERM": "xterm", "NO_COLOR": "1"})
        check("auto on pty with NO_COLOR: clean", rc == 0 and ESC not in out, out)
        rc, out = run(binpath, ["--color", "--color=always", "alpha", src])
        check("last --color wins (always)", rc == 0 and ESC in out, out)

    print("rgrep --color: %s" % ("FAIL" if fails else "PASS"))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
"""A2-1156 HOST test: nfscp against a loopback NFSv2 mock under ASan/UBSan.

Builds apps/maux/nfscp.c for the host (-DNFSCP_HOST, the same core the 65C02
build links, minus the chip transport), starts tests/nfscp/mock_nfs.py on
ephemeral 127.0.0.1 ports and drives the real CLI through:

  ls /, ls /sub, cat, get, put (round trip), -p port override, -a AUTH_UNIX

and the negative controls:

  a missing name, a directory read, a truncated XDR reply, no reply at all
  (timeout, not a hang), pseudo-random garbage, a stale xid (skipped, then
  success) and a bounded fuzz soak.  Every run is checked for sanitizer
  reports; the suite fails on any crash, hang or unexpected exit code.

A2-1182 adds the RFC 1094 READDIR pagination coverage: a 25-entry
/many directory read three entries per reply (eof=0 pages, then eof=1),
a non-advancing cookie and a reply missing the trailing eof word (both
fail closed), and an unbounded one-entry-per-reply stream that the
client's page guard must stop.
"""
import json
import os
import signal
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CC = os.environ.get("CC", "cc")
BIN = os.path.join(ROOT, "build", "nfscp_host")
MOCK = os.path.join(ROOT, "tests", "nfscp", "mock_nfs.py")

fails = []


def check(ok, what, detail=""):
    print("  %s %s%s" % ("ok " if ok else "BAD", what, "" if ok else " " + str(detail)))
    if not ok:
        fails.append(what)


def build():
    san = ["-std=gnu99", "-g", "-O1", "-Wall", "-Wextra", "-Werror",
           "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
           "-DNFSCP_HOST", "-I", os.path.join(ROOT, "apps", "maux")]
    os.makedirs(os.path.join(ROOT, "build"), exist_ok=True)
    r = subprocess.run([CC] + san + ["-o", BIN, os.path.join(ROOT, "apps", "maux", "nfscp.c")],
                       capture_output=True, text=True)
    if r.returncode != 0:
        print(r.stdout + r.stderr)
    return r.returncode == 0


class Mock:
    def __init__(self, mode="normal", seed=1, fuzz=50, stale=1, page=0, many=0):
        self.proc = subprocess.Popen(
            [sys.executable, "-I", "-B", MOCK, "--mode", mode, "--seed", str(seed),
             "--fuzz", str(fuzz), "--stale", str(stale),
             "--page", str(page), "--many", str(many)],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        line = self.proc.stdout.readline()
        if not line:
            raise RuntimeError("mock did not start: " + self.proc.stderr.read())
        self.ports = json.loads(line)

    def stop(self):
        if self.proc.poll() is None:
            self.proc.send_signal(signal.SIGTERM)
            try:
                self.proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.proc.kill()


def run(ports, args, pmap=True, env_extra=None, timeout=30, use_args=None):
    env = os.environ.copy()
    env["ASAN_OPTIONS"] = "detect_leaks=1:abort_on_error=1"
    env["UBSAN_OPTIONS"] = "halt_on_error=1:print_stacktrace=1"
    env["NFSCP_PMAP_PORT"] = str(ports["pmap"]) if pmap else "1"
    if env_extra:
        env.update(env_extra)
    t0 = time.monotonic()
    r = subprocess.run([BIN] + args, capture_output=True, env=env, timeout=timeout)
    r.seconds = time.monotonic() - t0
    return r


def clean(r):
    return (b"AddressSanitizer" not in r.stderr and b"runtime error" not in r.stderr
            and b"LeakSanitizer" not in r.stderr)


def main():
    print("== nfscp: host build (ASan/UBSan) ==")
    check(build(), "host build compiles clean (-Wall -Wextra -Werror)")
    if fails:
        return 1

    print("== nfscp: ls / cat / get / put ==")
    mock = Mock()
    ports = mock.ports
    try:
        r = run(ports, ["127.0.0.1:/", "ls", "/"])
        names = r.stdout.decode().split()
        check(r.returncode == 0 and names == ["empty.txt", "hello.txt", "sub"],
              "ls / lists the tree in order", (r.returncode, r.stdout, r.stderr))

        r = run(ports, ["127.0.0.1:/", "ls", "/sub"])
        check(r.returncode == 0 and r.stdout.decode().split() == ["nested.txt"],
              "ls /sub lists one directory", (r.returncode, r.stdout))

        r = run(ports, ["127.0.0.1:/", "cat", "/hello.txt"])
        check(r.returncode == 0 and r.stdout == b"hello world\n",
              "cat reads the file", (r.returncode, r.stdout, r.stderr))

        with tempfile.TemporaryDirectory() as td:
            local = os.path.join(td, "hello.out")
            r = run(ports, ["127.0.0.1:/", "get", "/hello.txt", local])
            got = open(local, "rb").read() if os.path.exists(local) else b""
            check(r.returncode == 0 and got == b"hello world\n",
                  "get writes the local file", (r.returncode, got, r.stderr))

            src = os.path.join(td, "up.bin")
            open(src, "wb").write(b"uploaded bytes\n")
            r = run(ports, ["127.0.0.1:/", "put", src, "/up.bin"])
            check(r.returncode == 0 and r.stderr == b"", "put creates the file",
                  (r.returncode, r.stderr))
            r = run(ports, ["127.0.0.1:/", "cat", "/up.bin"])
            check(r.returncode == 0 and r.stdout == b"uploaded bytes\n",
                  "put round-trips through the server", (r.returncode, r.stdout))

            r = run(ports, ["127.0.0.1:/", "put", src, "/sub/deep.bin"])
            check(r.returncode == 0, "put creates in a subdirectory", r.stderr)
            r = run(ports, ["127.0.0.1:/", "cat", "/sub/deep.bin"])
            check(r.returncode == 0 and r.stdout == b"uploaded bytes\n",
                  "subdirectory upload reads back", (r.returncode, r.stdout, r.stderr))
    finally:
        mock.stop()

    print("== nfscp: READDIR pagination (RFC 1094 eof word) ==")
    mock = Mock(page=3, many=25)
    try:
        r = run(mock.ports, ["127.0.0.1:/", "ls", "/many"])
        names = r.stdout.decode().split()
        want = ["f%02d.txt" % i for i in range(25)]
        check(r.returncode == 0 and names == want,
              "ls /many reads 25 entries over 9 replies (eof=0 pages)",
              (r.returncode, len(names), names[:3], r.stderr))

        r = run(mock.ports, ["127.0.0.1:/", "ls", "/"])
        check(r.returncode == 0 and r.stdout.decode().split() ==
              ["empty.txt", "hello.txt", "many", "sub"],
              "a root listing larger than one page still completes",
              (r.returncode, r.stdout, r.stderr))
    finally:
        mock.stop()

    mock = Mock(mode="readdir-noadvance")
    try:
        r = run(mock.ports, ["-t", "1", "127.0.0.1:/", "ls", "/"])
        check(r.returncode == 1 and b"no progress" in r.stderr and clean(r)
              and r.seconds < 8,
              "a non-advancing READDIR cookie fails closed",
              (r.returncode, r.seconds, r.stderr))
    finally:
        mock.stop()

    mock = Mock(mode="readdir-noeof")
    try:
        r = run(mock.ports, ["-t", "1", "127.0.0.1:/", "ls", "/"])
        check(r.returncode == 1 and clean(r) and r.seconds < 8,
              "a READDIR reply missing the eof word fails closed",
              (r.returncode, r.seconds, r.stderr))
    finally:
        mock.stop()

    mock = Mock(mode="readdir-cap")
    try:
        r = run(mock.ports, ["-t", "1", "127.0.0.1:/", "ls", "/"], timeout=180)
        check(r.returncode == 1 and b"directory too large" in r.stderr and clean(r),
              "the page guard stops an unbounded READDIR stream",
              (r.returncode, round(r.seconds, 1), r.stderr[:120]))
    finally:
        mock.stop()

    print("== nfscp: -p override and AUTH_UNIX ==")
    mock = Mock()
    try:
        r = run(mock.ports, ["-p", "%d:%d" % (mock.ports["mount"], mock.ports["nfs"]),
                             "127.0.0.1:/", "cat", "/hello.txt"], pmap=False)
        check(r.returncode == 0 and r.stdout == b"hello world\n",
              "-p mnt:nfs skips the portmapper", (r.returncode, r.stderr))
        r = run(mock.ports, ["-a", "127.0.0.1:/", "ls", "/"])
        check(r.returncode == 0 and b"hello.txt" in r.stdout,
              "-a AUTH_UNIX still lists", (r.returncode, r.stderr))
    finally:
        mock.stop()

    print("== nfscp: negative controls ==")
    mock = Mock()
    try:
        r = run(mock.ports, ["127.0.0.1:/", "cat", "/missing.txt"])
        check(r.returncode == 1 and b"no such file" in r.stderr,
              "a missing name is a clean error", (r.returncode, r.stderr))
        r = run(mock.ports, ["127.0.0.1:/", "cat", "/"])
        check(r.returncode == 1 and b"is a directory" in r.stderr,
              "reading a directory is refused", (r.returncode, r.stderr))
        with tempfile.TemporaryDirectory() as td:
            r = run(mock.ports, ["127.0.0.1:/", "put", os.path.join(td, "none"), "/x"])
            check(r.returncode == 1, "put of a missing local file fails", r.stderr)
    finally:
        mock.stop()

    print("== nfscp: malformed replies and timeouts ==")
    mock = Mock(mode="truncate")
    try:
        r = run(mock.ports, ["127.0.0.1:/", "cat", "/hello.txt"])
        check(r.returncode == 1 and clean(r),
              "a truncated XDR reply fails closed", (r.returncode, r.stderr))
    finally:
        mock.stop()

    mock = Mock(mode="drop")
    try:
        r = run(mock.ports, ["-t", "1", "127.0.0.1:/", "cat", "/hello.txt"])
        check(r.returncode == 1 and b"timed out" in r.stderr and r.seconds < 8,
              "silence times out (no hang)", (r.returncode, r.seconds, r.stderr))
    finally:
        mock.stop()

    mock = Mock(mode="garbage", seed=3)
    try:
        r = run(mock.ports, ["-t", "1", "127.0.0.1:/", "cat", "/hello.txt"])
        check(r.returncode == 1 and clean(r) and r.seconds < 8,
              "garbage replies cannot crash or hang", (r.returncode, r.seconds, r.stderr))
    finally:
        mock.stop()

    mock = Mock(mode="stale", stale=1)
    try:
        r = run(mock.ports, ["-t", "1", "127.0.0.1:/", "cat", "/hello.txt"])
        check(r.returncode == 0 and r.stdout == b"hello world\n",
              "a stale xid is skipped, then the call succeeds", (r.returncode, r.stderr))
    finally:
        mock.stop()

    mock = Mock(mode="fuzz", seed=7, fuzz=60)
    try:
        crashed = False
        for _ in range(4):
            r = run(mock.ports, ["-t", "1", "127.0.0.1:/", "ls", "/"])
            if not clean(r) or r.returncode not in (1,):
                crashed = True
                break
        check(not crashed, "fuzz soak: no crash, no sanitizer report", r.stderr)
    finally:
        mock.stop()

    print("test-nfscp: %s" % ("PASS" if not fails else "FAIL: " + ", ".join(fails)))
    return 0 if not fails else 1


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
"""Host test for scripts/check-a2937-captures.py (A2-937).

Builds a completely synthetic run directory that satisfies every check, runs
the checker over it, then mutates the evidence one way at a time and requires
the checker to fail.  Catches checker bugs at 0 MAME boots, so a check fix
never costs a card boot.

usage: test_check_a2937_captures.py
"""
import importlib.util
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
CHECKER = os.path.join(HERE, "check-a2937-captures.py")
MOCK = os.path.join(HERE, "a2937-mock-http.py")


def load_mock():
    spec = importlib.util.spec_from_file_location("a2937_mock", MOCK)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def cksum_ref(data):
    """The reference cksum: /usr/bin/cksum (the guest's cksum is the same)."""
    with tempfile.NamedTemporaryFile(delete=False) as f:
        f.write(data)
        tmp = f.name
    try:
        out = subprocess.run(["cksum", tmp], capture_output=True, text=True, check=True)
        return out.stdout.split()[0]
    finally:
        os.unlink(tmp)


def build(dirname):
    mock = load_mock()
    os.makedirs(dirname, exist_ok=True)
    payload = mock.payload()
    with open(os.path.join(dirname, "payload.bin"), "wb") as f:
        f.write(payload)
    for n in (1, 2):
        with open(os.path.join(dirname, "dl%d.bin" % n), "wb") as f:
            f.write(payload)

    base = 1797104000.0
    tr = []
    tr.append("Apple //e maux 2.1\n")
    tr.append("[ OK ] Mounted / (minix v2, read-write)\n")
    tr.append("[ OK ] Console: 80 columns\n")
    tr.append("[ OK ] Slots: 2:serial 7:smartport\n")
    tr.append("[ OK ] Starting /bin/msh\n")
    tr.append("[ OK ] Cleared /tmp and /var/run\n")
    tr.append("[ OK ] Services (/etc/rc.conf)\n")
    tr.append("Wozix on Minix v2, booted directly: no ProDOS.\n")
    tr.append("msh$ \n")
    tr.append("msh /root/a2937-1.msh\n")
    tr.append("A2937-BOOT-OK\n")
    for i in range(1, 13):
        tr.append("S%02d\n" % i)
    tr.append("Wozix apple2e 1.0 1.0 65c02\n")
    tr.append("CPU      65C02 (required by this Wozix build)\n")
    tr.append("ROM      IIe enhanced ($FBB3=06 $FBC0=E0)\n")
    tr.append("banks    64 total, 57 free, 3 lazy (SYS_KSTAT)\n")
    tr.append("slot 1   none\n")
    tr.append("slot 2   Super Serial Card\n")
    tr.append("slot 3   internal 80-column ROM (not scanned)\n")
    tr.append("slot 4   none\n")
    tr.append("slot 5   none\n")
    tr.append("slot 6   none\n")
    tr.append("slot 7   SmartPort\n")
    tr.append("/dev/s7d1 Minix v2  (no label)  16 MiB  32768 blocks (512 B)\n")
    tr.append("ProcBanks: 262144 16384 229376 16384 245760  (4/48 banks)\n")
    tr.append("Kernel:   OFT 3/16 open, Pipes 1/8 active\n")
    tr.append("/ 16384 2878 13506 17% /\n")
    tr.append("/ 1024 379 645 37%\n")
    tr.append("procs -----------memory(KiB)---------- ------io------ ----system---- ----cpu----\n")
    tr.append(" r  b   free  cache   pool   used    rd   wr  prd  pwr   in    cs    sy us sy id\n")
    tr.append(" 1  0 229376  16384 262144  16384     4    2    0    0   16   110     2  4  0 96\n")
    tr.append("Wozix 65C02  (ProDOS block devices: /dev/s7d1)\n")
    tr.append("avg-cpu(meas):  %user   2   %sys   4   %idle  94  (10442 ticks)\n")
    tr.append(" up 00:01:36,  5 procs (3 runnable),  timer: mb-via,  cpu(meas): 61% us, 0% sy,\n")
    tr.append("BIN=184\n")
    tr.append("[ OK ] Driver nsc: no clock found\n")
    tr.append("PIPE=3\n")
    tr.append("ARITH=42\n")
    tr.append("S13\n")
    tr.append("date: no valid clock reading\n")
    tr.append("S14\n")
    tr.append("2026-12-12 20:00\n")
    tr.append("S15\n")
    tr.append("-rw-r--r-- 1 root root 11 2026-12-12 20:00 /root/a2937-clock\n")
    tr.append("S16\n")
    tr.append("TMPLEFT=0\n")
    tr.append("A2937-PART1-DONE\n")
    tr.append("msh /root/a2937-2.msh\n")
    tr.append("N01\n")
    tr.append("sscstat slot 2 base $C0A8\n")
    tr.append("  serial  irqs=0 overruns=0 drops=0\n")
    tr.append("PING-RC=0\n")
    tr.append("N02\n")
    tr.append("HTTP1-RC=0\n")
    tr.append("%s 960 /root/a2937-dl1.bin\n" % cksum_ref(payload))
    tr.append("N03\n")
    tr.append("HTTP2-RC=0\n")
    tr.append("%s 960 /root/a2937-dl2.bin\n" % cksum_ref(payload))
    tr.append("N04\n")
    tr.append("sscstat slot 2 base $C0A8\n")
    tr.append("  serial  irqs=2093 overruns=0 drops=0\n")
    tr.append("A2937-NET-DONE\n")
    tr.append("msh /root/a2937-3.msh\n")
    tr.append("X01\n")
    tr.append("XSYSMON connecting 127.0.0.1:61...\n")
    tr.append("XSYSMON mapped win=00400001\n")
    tr.append("XSYSMON OK 2 frames\n")
    tr.append("XSYSMON-RC=0\n")
    tr.append("X02\n")
    tr.append("A2937-X11-DONE\n")
    tr.append("sync\n")
    tr.append("shutdown\n")
    tr.append("System halted -- it is safe to reset.\n")
    with open(os.path.join(dirname, "transcript.txt"), "w") as f:
        f.write("".join(tr))

    dmesg = ("maux direct boot: kernel from a2boot, no ProDOS\n"
             "[ OK ] Mounted / (minix v2, read-write)\n"
             "[ OK ] Driver nsc: no clock found\n"
             "[ OK ] Cleared /tmp and /var/run\n")
    with open(os.path.join(dirname, "guest-dmesg.txt"), "wb") as f:
        # the guest's log is maux text: LF -> CR, bit 7 on every byte
        f.write(bytes((0x0D if b == 0x0A else b) | 0x80 for b in dmesg.encode()))

    with open(os.path.join(dirname, "netgw.log"), "w") as f:
        f.write("2026/12/12 20:00:00 a2netgw listening on 127.0.0.1:28123\n")
        seq = 1
        for n in (1, 2):
            f.write("2026/12/12 20:00:0%d serve req: pid 3 seq %d cmd O conn %d reply_len 21 status 1\n"
                    % (n, seq, n)); seq += 1
            for i in range(3):
                f.write("2026/12/12 20:00:0%d serve req: pid 3 seq %d cmd R conn %d reply_len 144 status 1\n"
                        % (n, seq, n)); seq += 1
            f.write("2026/12/12 20:00:0%d serve req: pid 3 seq %d cmd R conn %d reply_len 16 status 136\n"
                    % (n, seq, n)); seq += 1

    with open(os.path.join(dirname, "mock.log"), "w") as f:
        for n in (1, 2):
            f.write("GET /a2937.bin 200 960\n")

    with open(os.path.join(dirname, "a2937.relay.log"), "w") as f:
        t = int((base + 1) * 1e9)
        for i in range(2 * 960):
            f.write("%d b2c 1\n" % t)
            f.write("%d c2b 1\n" % (t + 100_000))
            t += 800_000

    rows = ["syscalls 0/s   switches 0/s", "disk r/w 0/0   pipe r/w 0/0",
            "syscalls 320/s   switches 40/s", "disk r/w 4/2   pipe r/w 0/0"]
    with open(os.path.join(dirname, "fixtures.log"), "w") as f:
        f.write("1797104000.000 x11 listening 127.0.0.1:6061\n")
        for r in rows:
            f.write("1797104000.500 x11 ImageText8 %r\n" % (r.ljust(48).encode()))
    with open(os.path.join(dirname, "x11.json"), "w") as f:
        json.dump({"create_window": [0x400001], "map_window": [0x400001],
                   "create_gc": [0x400002], "image_text8": 10, "expose_sent": 1,
                   "bad_ids": 0, "errors": 0, "bad_length": 0, "connections": 1}, f)

    with open(os.path.join(dirname, "summary.txt"), "w") as f:
        f.write("frames=3242 markers=26 why=all markers seen\n")
    with open(os.path.join(dirname, "postrun.txt"), "w") as f:
        f.write("fsck.minix rc 0\n")
        f.write("a2minix fsck rc 0\n")
        f.write("block0 identical\n")
    return dirname


def run_checker(dirname):
    out = subprocess.run([sys.executable, CHECKER, dirname],
                         capture_output=True, text=True)
    return out.returncode, out.stdout + out.stderr


def expect_fail(name, mutate, want):
    tmp = tempfile.mkdtemp(prefix="a2937-bad-")
    try:
        build(tmp)
        mutate(tmp)
        rc, text = run_checker(tmp)
        fails = [l for l in text.splitlines() if l.startswith("FAIL")]
        if rc == 0 or not fails:
            print("FAIL %s: the checker still passed: %s" % (name, text.strip().splitlines()[-3:]))
            return False
        if want not in "\n".join(fails):
            print("FAIL %s: failed, but not on the intended check: %s" % (name, fails[:3]))
            return False
        print("ok   %s: %s" % (name, fails[0]))
        return True
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def main():
    ok = True
    good = tempfile.mkdtemp(prefix="a2937-good-")
    try:
        build(good)
        rc, text = run_checker(good)
        if rc != 0:
            print("FAIL the synthetic clean run did not pass:")
            print(text)
            ok = False
        else:
            print("ok   the synthetic clean run passes (%d checks, 0 failed)"
                  % int(re.search(r"(\d+) checks", text).group(1)))
    finally:
        shutil.rmtree(good, ignore_errors=True)

    def mutate_text(rel, old, new):
        def m(d):
            p = os.path.join(d, rel)
            s = open(p).read()
            assert old in s, "mutation target missing in %s: %r" % (rel, old)
            open(p, "w").write(s.replace(old, new, 1))
        return m

    ok &= expect_fail("a missing S07 marker", mutate_text("transcript.txt", "S07\n", ""),
                      "markers")
    ok &= expect_fail("HTTP1-RC=1", mutate_text("transcript.txt", "HTTP1-RC=0", "HTTP1-RC=1"),
                      "both httpget downloads exited 0")
    ok &= expect_fail("a [FAIL] line",
                      mutate_text("transcript.txt", "TMPLEFT=0\n", "TMPLEFT=0\n[FAIL] Services\n"),
                      "nothing printed [FAIL]")
    ok &= expect_fail("a false-positive Uthernet",
                      mutate_text("transcript.txt", "slot 4   none\n", "slot 4   Uthernet II (W5100)\n"),
                      "W5100 probe found no Uthernet")
    ok &= expect_fail("a wrong tool count", mutate_text("transcript.txt", "BIN=184", "BIN=183"),
                      "lsx -l /bin")
    ok &= expect_fail("a refused clock after settime",
                      mutate_text("transcript.txt", "2026-12-12 20:00\n", "date: no valid clock reading\n"),
                      "clock: refused unset, then set")

    def corrupt_dl2(d):
        p = os.path.join(d, "dl2.bin")
        b = bytearray(open(p, "rb").read())
        b[500] ^= 0xFF
        open(p, "wb").write(b)
    ok &= expect_fail("a corrupted download", corrupt_dl2,
                      "download 2 (shell redirect) is the mock payload in neither form")
    ok &= expect_fail("a wrong guest cksum",
                      mutate_text("transcript.txt", " 960 /root/a2937-dl1.bin",
                                  " 961 /root/a2937-dl1.bin"),
                      "guest cksum of download 1")
    ok &= expect_fail("an overrun after the traffic",
                      mutate_text("transcript.txt", "  serial  irqs=2093 overruns=0 drops=0",
                                  "  serial  irqs=2093 overruns=1 drops=0"),
                      "overruns=0 drops=0")
    ok &= expect_fail("a missing gateway status",
                      mutate_text("netgw.log", "status 136", "status 200"),
                      "every gateway request ended 1 or 136")
    ok &= expect_fail("a mock that served a third GET",
                      mutate_text("mock.log", "GET /a2937.bin 200 960\nGET /a2937.bin 200 960",
                                  "GET /a2937.bin 200 960\nGET /a2937.bin 200 960\nGET /a2937.bin 200 960"),
                      "mock served exactly two")

    def bad_pacing(d):
        p = os.path.join(d, "a2937.relay.log")
        out = []
        for i, line in enumerate(open(p)):
            out.append(line.strip())
            if i == 20:
                out.append("%d b2c 1" % (int(line.split()[0]) + 90_000))
        open(p, "w").write("\n".join(out) + "\n")
    ok &= expect_fail("a contiguous reply pair", bad_pacing,
                      "no two reply bytes were contiguous")

    ok &= expect_fail("a 47-cell rate row",
                      mutate_text("fixtures.log", repr(("syscalls 0/s   switches 0/s".ljust(48)).encode()),
                                  repr(("syscalls 0/s   switches 0/s".ljust(47)).encode())),
                      "exactly 48 cells")
    ok &= expect_fail("an X11 error", mutate_text("x11.json", '"errors": 0', '"errors": 1'),
                      "X11 mock recorded")
    ok &= expect_fail("fsck not clean", mutate_text("postrun.txt", "fsck.minix rc 0", "fsck.minix rc 1"),
                      "fsck.minix -f after the run")
    def reject_driver(d):
        p = os.path.join(d, "guest-dmesg.txt")
        b = open(p, "rb").read()
        old = bytes((0x0D if c == 0x0A else c) | 0x80 for c in b"[ OK ] Driver nsc: no clock found")
        new = bytes((0x0D if c == 0x0A else c) | 0x80 for c in b"[FAIL] Driver nsc: rejected, code 2")
        assert old in b, "driver line not found in the maux-text dmesg"
        open(p, "wb").write(b.replace(old, new, 1))
    ok &= expect_fail("a rejected driver", reject_driver,
                      "nsc.drv loaded by __init")

    print("test_check_a2937_captures: %s" % ("PASS" if ok else "FAIL"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())

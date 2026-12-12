#!/usr/bin/env python3
"""Host test for scripts/check-a2925-captures.py (A2-925).

Builds a synthetic run directory in the shape a real soak run leaves behind
(transcript + extracted guest log + stack dump + peer logs) and asserts the
checker passes it; then mutates one value and asserts the checker fails it.
This is the "fix checks at 0 MAME boots" rule made executable: the synthetic
transcript carries the exact strings the guest prints.

usage: python3 scripts/test_check_a2925_captures.py
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CHECKER = os.path.join(ROOT, "scripts/check-a2925-captures.py")


def host_cksum(data):
    r = subprocess.run(["/usr/bin/cksum"], input=data, capture_output=True)
    crc, size = r.stdout.split()[:2]
    return int(crc), int(size)


def write(rd, name, data):
    mode = "wb" if isinstance(data, bytes) else "w"
    with open(os.path.join(rd, name), mode) as f:
        f.write(data)


def synthetic(rd, irqs=1234, overruns=0, drops=0, used=576):
    payload = b"".join(b"A2-925-SOAK-%04d\n" % i for i in range(64))
    msh = b"#!/x\n" + bytes(range(256)) * 181        # 46,337 B stand-in
    write(rd, "a2925-payload.bin", payload)
    write(rd, "msh.bin", msh)

    lines = []
    for i in range(1, 50):
        crc, size = host_cksum(b"v%d\n" % i)
        lines.append("%d %d /tmp/soak/sub/f%d" % (crc, size, i))
    crc, size = host_cksum(b"v0\n")
    lines.append("%d %d /tmp/soak/sub/renamed0" % (crc, size))
    write(rd, "guest.log",
          "== baseline free/ps\nProcBanks:      3072        320       2368        384"
          "       2752  (5/48 banks)\n"
          " PID S BANK PPID COMMAND\n   1 S   01    0 [init]\n   2 R   02    0 [idle]\n"
          "   3 S   03    1 msh\n"
          "== churn cksums (50 files + the rename, host-verified)\n"
          + "\n".join(lines) + "\n"
          "== telemetry after the soak\n"
          "procs -----------memory(KiB)---------- ------io------ ----system---- ----cpu----\n"
          " r  b   free  cache   pool   used    rd   wr  prd  pwr   in    cs    sy us sy id\n"
          " 1  0   8192      0   3072   5056     0    0    0    0    0     0     0  0  0  0\n"
          "maux 65C02  (ProDOS block devices: /dev/s2d1)\n"
          "ProcBanks:      3072        320       2368        384       2752  (5/48 banks)\n")

    # mem -b 59 BC00 400: only the top `used` bytes are nonzero
    out = []
    for row in range(64):
        base = 0xBC00 + row * 16
        bs = []
        for i in range(16):
            addr = base + i
            v = 0xAA if (1024 - used) <= (addr - 0xBC00) < 1024 else 0
            bs.append(v)
        text = "".join(chr(b) if 32 <= (b & 0x7F) < 127 else "." for b in bs)
        out.append("%04X: %s %s" % (base, " ".join("%02X" % b for b in bs), text))
    write(rd, "stack59.txt", "\n".join(out) + "\n")

    dl = host_cksum(payload)
    ms = host_cksum(msh)
    tr = [
        "               Apple //e", "",
        "maux direct boot: kernel from a2boot, no ProDOS",
        "[ OK ] CPU 65C02, Apple //e enhanced",
        "[ OK ] Mounted / (minix v2, read-write)",
        "[ OK ] Starting /bin/msh",
        "msh$ msh /root/soak-a2925.msh",
        "SOAK-BEGIN",
        "BASE-PB=ProcBanks:      3072        320       2368        384       2752  (5/48 banks)",
        "BASE-PS=2",
        "BASE-DFB=/ 16384 2864 13520 18% /",
        "BASE-DFI=/ 1024 367 657 36%",
        "BASE-SSC=  serial  irqs=0 overruns=0 drops=0",
        "NEST-BEGIN",
        "NEST-LEVEL-1", "NEST-LEVEL-2", "NEST-LEVEL-3",
        "N3-C7-RC=7", "NEST-LEVEL-3-DONE", "N3-RC=0", "NEST-LEVEL-2-DONE",
        "N2-RC=0", "NEST-LEVEL-1-DONE", "N1-RC=0", "C3-RC=3", "CMD-RC=0",
        "NEST-VAR=soakenv", "OUTER-ENVC=12", "NEST-ENVC=12",
        "OUTER-PATH=/bin", "NEST-PATH=/bin", "OUTER-HOME=/root", "NEST-HOME=/root",
        "NEST-AFTER-PB=ProcBanks:      3072        320       2368        384       2752  (5/48 banks)",
        "NEST-AFTER-PS=2", "NEST-DONE",
        "CHURN-BEGIN", "CHURN-CREATED=50", "CHURN-RENAMED=50", "CHURN-COPIED=50",
        "CHURN-LEFT=2", "CHURN-DONE",
        "CHURN-AFTER-DFB=/ 16384 2864 13520 18% /",
        "CHURN-AFTER-DFI=/ 1024 367 657 36%",
        "P2-RC=0",
        "NET-BEGIN",
        "PING 127.0.0.1", "64 bytes: seq=1 time=1 ms", "64 bytes: seq=2 time=1 ms",
        "PING-RC=0", "HTTP1-RC=0",
        "DL1-CK=%d %d /tmp/dl1" % dl,
        "MSH-CK=%d %d /bin/msh" % ms,
        "COPY-CK=%d %d /tmp/msh.copy" % ms,
        "COPY-OK", "HTTP2-RC=0", "DL2-CK=%d %d /tmp/dl2" % dl,
        "LSX-COUNT=182", "NET-DONE",
        "P3-RC=0",
        "SSCSTAT slot 2 base $C0A8",
        "  control $1E: 19200 baud, 8 data bits, 1 stop bit, internal clock",
        "  command $09: DTR on, RxIRQ on, TxIRQ off, echo off, parity disabled",
        "  raw     cmd $09 ctrl $1E (status not read: --raw-status)",
        "  serial  irqs=%d overruns=%d drops=%d" % (irqs, overruns, drops),
        "SSC-DONE",
        "STACK-BEGIN", "STACK-RC=0", "STACK-DONE",
        "TELEM-BEGIN", "TELEM-DONE", "P4-RC=0", "SOAK-END",
        "System halted -- it is safe to reset.",
    ]
    write(rd, "transcript.txt", "\n".join(tr) + "\n")
    write(rd, "netgw.log",
          "".join("2026/12/12 00:00:0%d serve req: pid 3 seq %d cmd O conn 1 reply_len 5 status 1\n"
                  % (i, i) for i in range(6)))
    write(rd, "mock.log", "GET /a2925.bin 200 %d\n" % len(payload) +
          "GET /a2925.bin 200 %d\n" % len(payload))
    write(rd, "summary.txt", "frames=2000 markers=14 why=all markers seen\n")


def run_checker(rd):
    r = subprocess.run([sys.executable, CHECKER, rd], capture_output=True, text=True)
    return r.returncode, r.stdout + r.stderr


def main():
    bad = 0
    rd = tempfile.mkdtemp(prefix="a2925-check-")
    try:
        synthetic(rd)
        rc, out = run_checker(rd)
        if rc == 0 and "0 failed" in out:
            print("ok   the synthetic soak run passes (%d checks)"
                  % int(re.search(r"(\d+) checks", out).group(1)))
        else:
            bad += 1
            print("FAIL synthetic run rejected rc=%d\n%s" % (rc, out))
        # the stack math: 576 used -> 448 free
        if "touched 576 of 1024" in out and "448 bytes free" in out:
            print("ok   the bank-59 stack math (576 used, 448 free)")
        else:
            bad += 1
            print("FAIL stack math missing from the scorecard")

        for name, kwargs, want in (
            ("serial drops", dict(drops=3), "zero serial drops"),
            ("soft stack too deep", dict(used=900), "limit 800"),
        ):
            shutil.rmtree(rd); os.makedirs(rd)
            synthetic(rd, **kwargs)
            rc, out = run_checker(rd)
            if rc == 1 and want in out:
                print("ok   %s is caught" % name)
            else:
                bad += 1
                print("FAIL %s not caught rc=%d" % (name, rc))
    finally:
        shutil.rmtree(rd, ignore_errors=True)
    print("test_check_a2925_captures: " + ("PASS" if not bad else "FAIL"))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())

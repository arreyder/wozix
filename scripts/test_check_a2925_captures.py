#!/usr/bin/env python3
"""Host test for scripts/check-a2925-captures.py (A2-926).

Builds a synthetic run directory in the shape a real soak run leaves behind
(transcript with the prompt-level windows, extracted guest log, stack dump,
download copies, peer logs) and asserts the checker passes it; then mutates
values and asserts the checker fails them.  This is the "fix checks at 0 MAME
boots" rule made executable: the churn oracle uses the same bit-7/CR console
encoding the card was observed to write, and the df settlement is exercised
with an in-script delta that the prompt-level sync+df clears.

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


def enc(data):
    return bytes((0x0D if b == 0x0A else b) | 0x80 for b in data)


def write(rd, name, data):
    mode = "wb" if isinstance(data, bytes) else "w"
    with open(os.path.join(rd, name), mode) as f:
        f.write(data)


def synthetic(rd, irqs=1234, overruns=0, drops=0, extra_msh=False, corrupt=False,
              used=576, prompt_df_bad=False, df_delta_big=False,
              mbox_nonzero=False, guard_dirty=False, old_dump=False):
    payload = b"".join(b"A2-925-SOAK-%04d\n" % i for i in range(64))
    write(rd, "a2925-payload.bin", payload)
    write(rd, "dl1.bin", payload)                        # cp-copied, raw
    write(rd, "dl2.bin", enc(payload))                   # and the encoded variant

    lines = []
    for i in range(1, 50):
        data = enc(b"v%d\n" % i)
        if corrupt and i == 7:
            data += b"x"
        crc, size = host_cksum(data)
        lines.append("%d %d /tmp/soak/sub/f%d" % (crc, size, i))
    crc, size = host_cksum(enc(b"v0\n"))
    lines.append("%d %d /tmp/soak/sub/renamed0" % (crc, size))
    write(rd, "guest.log",
          "== baseline free/ps\n"
          "                   total       used       free     cached  available\n"
          "ProcBanks:      3072        384       1984        704       2688  (6/48 banks)\n"
          "DataPool:       5056          0       5056          0       5056  (0/79 banks)\n"
          "MainRAM:  64 KiB fixed (kernel flat + ProDOS MLI + video/io)\n"
          "Kernel:   OFT 1/16 open, Pipes 0/8 active\n"
          " PID S BANK PPID COMMAND\n   1 S   01    0 [init]\n   2 R   02    0 [idle]\n"
          "   3 S   03    1 msh\n   9 R   09    3 msh /root/soak-a2925.msh\n"
          "  13 R   0D    9 ps\n"
          "== after the nested mshes\n"
          "ProcBanks:      3072        320       2368        384       2752  (5/48 banks)\n"
          "== churn cksums (50 files + the rename, host-verified)\n"
          + "\n".join(lines) + "\n"
          "== telemetry after the soak\n"
          "procs -----------memory(KiB)---------- ------io------ ----system---- ----cpu----\n"
          " r  b   free  cache   pool   used    rd   wr  prd  pwr   in    cs    sy us sy id\n"
          " 1  0   8192      0   3072   5056     0    0    0    0    0     0     0  0  0  0\n"
          "Wozix 65C02  (ProDOS block devices: /dev/s2d1)\n"
          "ProcBanks:      3072        448       1920        704       2624  (7/48 banks)\n")

    out = []
    if mbox_nonzero:
        # A2-3676/A2-3700: the live ABI mailbox at $BCD0-$BCDF may be nonzero;
        # the checker must ignore the fixed page below the $BCE0 stack floor.
        bs = [0xAA] * 16
        out.append("BCD0: %s A2-3700-MBOX" % " ".join("%02X" % b for b in bs))
    start = 0xBCD0 if old_dump else 0xBCE0
    span = 304 if old_dump else 800
    for row in range(span // 16):
        base = start + row * 16
        bs = [0xAA if (0xC000 - used) <= addr < 0xC000 else 0
              for addr in range(base, base + 16)]
        if guard_dirty and base == 0xBCF0:
            bs[15] = 0xAA                         # $BCFF in the guard band
        text = "".join(chr(b) if 32 <= (b & 0x7F) < 127 else "." for b in bs)
        out.append("%04X: %s %s" % (base, " ".join("%02X" % b for b in bs), text))
    write(rd, "stack59.txt", "\n".join(out) + "\n")

    dl = host_cksum(payload)
    dfb0, dfi0 = "/ 16384 2864 13520 18% /", "/ 1024 367 657 36%"
    # the churn end carries the guest log's own growth (+3 blocks, +1 inode);
    # the prompt-level sync+df must reproduce exactly that, and a mutation can
    # leave it unsettled or make the delta exceed the log's growth
    dfb1 = "/ 16384 2885 13502 18% /" if df_delta_big else "/ 16384 2867 13517 18% /"
    dfi1 = "/ 1024 385 644 38%" if df_delta_big else "/ 1024 368 656 36%"
    prompt_dfb = "/ 16384 2882 13502 18% /" if prompt_df_bad else dfb1
    prompt_dfi = "/ 1024 380 644 38%" if prompt_df_bad else dfi1
    tr = [
        "               Apple //e", "",
        "Wozix 1.0 (maux 65C02)",
        "[ OK ] CPU 65C02",
        "[ OK ] Mounted / (minix v2, read-write)",
        "[ OK ] Starting /bin/msh",
        "msh$ msh /root/soak-a2925.msh",
        "SOAK-BEGIN",
        "BASE-PB=ProcBanks:      3072        384       1984        704       2688  (6/48 banks)",
        "BASE-PS=2",
        "BASE-DFB=" + dfb0,
        "BASE-DFI=" + dfi0,
        "BASE-SSC=  serial  irqs=0 overruns=0 drops=0",
        "NEST-BEGIN",
        "NEST-LEVEL-1", "NEST-LEVEL-2", "NEST-LEVEL-3",
        "N3-C7-RC=7", "NEST-LEVEL-3-DONE", "N3-RC=0", "NEST-LEVEL-2-DONE",
        "N2-RC=0", "NEST-LEVEL-1-DONE", "N1-RC=0", "C3-RC=3", "CMD-RC=0",
        "NEST-VAR=soakenv", "OUTER-ENVC=12", "NEST-ENVC=12",
        "OUTER-PATH=/bin", "NEST-PATH=/bin", "OUTER-HOME=/root", "NEST-HOME=/root",
        "NEST-DONE",
        # prompt-level window after the nested phase
        "msh$ free",
        "                   total       used       free     cached  available",
        "ProcBanks:      3072        320       2368        384       2752  (5/48 banks)",
        "DataPool:       5056          0       5056          0       5056  (0/79 banks)",
        "msh$ ps",
        " PID S BANK PPID COMMAND",
        "   1 S   01    0 [init]",
        "   2 R   02    0 [idle]",
        "   3 S   03    1 msh",
    ] + (["   4 Z   04    3 msh"] if extra_msh else []) + [
        "  13 R   0D    9 ps",
        "msh$ msh /root/soak-a2925-p2.msh",
        "CHURN-BEGIN", "CHUNK-0=10", "CHUNK-1=10", "CHUNK-2=10", "CHUNK-3=10",
        "CHUNK-4=10", "P20-RC=0", "P21-RC=0", "P22-RC=0", "P23-RC=0", "P24-RC=0",
        "CHURN-CREATED=50", "CHURN-RENAMED=50", "CHURN-COPIED=50",
        "CHURN-LEFT=2", "CHURN-DONE",
        "CHURN-AFTER-DFB=" + dfb1,                    # in-script: log growth
        "CHURN-AFTER-DFI=" + dfi1,
        # prompt-level window after the churn (no P2-RC: the harness invokes p2)
        "msh$ sync", "msh$ df /",
        "Filesystem 1K-blocks Used Available Use% Mounted-on",
        prompt_dfb,
        "MINIX2-inodes Inodes IUsed IFree IUse%",
        prompt_dfi,
        "msh$ msh /root/soak-a2925-p3.msh",
        "PING 127.0.0.1", "64 bytes: seq=1 time=1 ms", "64 bytes: seq=2 time=1 ms",
        "PING-RC=0", "HTTP1-RC=0",
        "DL1-CK=%d %d /tmp/dl1" % dl,
        "HTTP2-RC=0", "DL2-CK=%d %d /tmp/dl2" % dl,
        "NET-DONE",
        "SSCSTAT slot 2 base $C0A8",
        "  control $1E: 9600 baud, 8 data bits, 1 stop bit, internal clock",
        "  command $09: DTR asserted, RxIRQ off, TxIRQ off, echo on, parity disabled",
        "  raw     cmd $09 ctrl $1E (status not read: --raw-status)",
        "  serial  irqs=%d overruns=%d drops=%d" % (irqs, overruns, drops),
        "SSC-DONE",
        "msh$ msh /root/soak-a2925-p4.msh",
        "STACK-RC=0", "STACK-DONE",
        "TELEM-BEGIN",
        "                   total       used       free     cached  available",
        "ProcBanks:      3072        448       1920        704       2624  (7/48 banks)",
        "TELEM-DONE", "SOAK-END",
        "msh$ sync", "msh$ shutdown",
        "System halted -- it is safe to reset.",
    ]
    write(rd, "transcript.txt", "\n".join(tr) + "\n")
    write(rd, "netgw.log",
          "".join("2026/12/12 00:00:0%d serve req: pid 3 seq %d cmd O conn 1 reply_len 5 status 1\n"
                  % (i, i) for i in range(5)) +
          "2026/12/12 00:00:06 serve req: pid 3 seq 6 cmd R conn 1 reply_len 16 status 136\n")
    write(rd, "mock.log", "GET /a2925.bin 200 %d\n" % len(payload) * 2)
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
        if "touched 576 of 800 gated bytes" in out and "448 bytes free" in out:
            print("ok   the bank-59 stack math (576 used of 800, 448 B top-KiB free)")
        else:
            bad += 1
            print("FAIL stack math missing from the scorecard")
        shutil.rmtree(rd); os.makedirs(rd)
        synthetic(rd, mbox_nonzero=True)
        rc, out = run_checker(rd)
        if rc == 0 and "0 failed" in out:
            print("ok   a nonzero live ABI mailbox at $BCD0 is ignored")
        else:
            bad += 1
            print("FAIL nonzero $BCD0 mailbox was scored as stack rc=%d\n%s" % (rc, out))
        if "note df accounting" in out and "equals the churn's end state" in out:
            print("ok   the df accounting is reported and the prompt-level df settles it")
        else:
            bad += 1
            print("FAIL the df settlement note is missing")
        if "note download 1 arrived exact" in out and "note download 2 arrived console-encoded" in out:
            print("ok   both download byte forms are recognised and reported")
        else:
            bad += 1
            print("FAIL download form notes missing")

        for name, kwargs, want in (
            ("serial drops", dict(drops=3), "zero serial drops"),
            ("zero serial irqs", dict(irqs=0), "irqs > 0"),
            ("a leaked msh process", dict(extra_msh=True), "no leaked/zombie processes"),
            ("a corrupted churn file", dict(corrupt=True), "matches the host oracle"),
            ("a prompt-level df that never settled", dict(prompt_df_bad=True),
             "equals the churn's end state"),
            ("a churn df delta beyond the log's growth", dict(df_delta_big=True),
             "within the guest log's growth"),
            ("a stack spill at the $BCE0 floor", dict(used=800),
             "soft stack touched"),
            ("a dirty $BCE0-$BCFF guard band", dict(guard_dirty=True),
             "soft stack touched"),
            ("an old-format dump starting at $BCD0", dict(old_dump=True),
             "dumped completely"),
        ):
            shutil.rmtree(rd); os.makedirs(rd)
            synthetic(rd, **kwargs)
            rc, out = run_checker(rd)
            if rc == 1 and want in out:
                print("ok   %s is caught" % name)
            else:
                bad += 1
                print("FAIL %s not caught rc=%d\n%s" % (name, rc, out))
    finally:
        shutil.rmtree(rd, ignore_errors=True)
    print("test_check_a2925_captures: " + ("PASS" if not bad else "FAIL"))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())

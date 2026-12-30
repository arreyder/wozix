#!/usr/bin/env python3
"""A2-3479: shipped /bin/netstat W5100 indirect-register page regression.

Runs the actual 65C02 /bin/netstat binary extracted from the workstation
card under the cmdsim_a2_3188 harness (vrEmu6502), whose W5100 model now
serves the indirect bus faithfully: IDM_AR0/IDM_AR1 writes set a real
register pointer into pages $0000-$07FF and IDM_DR reads auto-increment.

Coverage (the physical-a2e0 bug: netstat read socket pages $0000-$0300
instead of $0400-$0700 and printed every socket "closed"):
  * positive: socket 0 = TCP ESTABLISHED port 23 peer 10.42.0.1:54321 and
    socket 1 = TCP LISTEN port 80 staged at pages $0400/$0500 (common
    registers $0000-$0011 hold 10.42.0.1 with GAR[2]==0, reserved pages
    $0100-$03FF are zero) -> exact established/listen output lines, and
    the harness final-state log proves MR/IDM_AR0/IDM_AR1 were restored
    to their saved values (zero) after the snapshot.
  * negative mutation: the same fake established state staged at page
    $0000 with page $0400 zeroed -> netstat must report all four sockets
    closed, proving $0000 is never mistaken for socket 0.

A missing card/a2minix/harness source is a setup failure (exit 2), never
a skip: run after the workstation card is built (test-host-scripts.sh
jobs build it first).
"""
import hashlib
import os
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
HARNESS_REL = Path("os/maux/direct/test/cmdsim_a2_3188.c")
CARD_CANDIDATES = [
    ROOT / "build" / "disks" / "maux-direct-workstation.hdv",
    ROOT / "build" / "workstation-test" / "ws.hdv",
]

passed = failed = 0


class SetupError(Exception):
    pass


def check(cond, name, detail=""):
    global passed, failed
    if cond:
        passed += 1
        print("ok   %s" % name)
    else:
        failed += 1
        print("FAIL %s%s" % (name, (": " + detail) if detail else ""))


def run_cmd(cmd, **kw):
    return subprocess.run(cmd, capture_output=True, timeout=kw.get("timeout", 300),
                          env=kw.get("env"))


def hb(data: bytes) -> bytes:
    """maux text encoding: bit 7 set, LF -> $8D."""
    return bytes(0x8D if b == 0x0A else (b | 0x80) for b in data)


def ensure_a2minix() -> Path:
    a2m = ROOT / "build" / "tools" / "a2minix"
    if a2m.is_file() and os.access(str(a2m), os.X_OK):
        return a2m
    go = shutil.which("go")
    if not go:
        raise SetupError("go toolchain not found on PATH")
    a2m.parent.mkdir(parents=True, exist_ok=True)
    env = os.environ.copy()
    env["GOCACHE"] = str(ROOT / "build" / "gocache")
    env["GOPATH"] = str(ROOT / "build" / "gopath")
    env["GOFLAGS"] = "-buildvcs=false"
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    p = run_cmd(["go", "build", "-o", str(a2m), "./cmd/a2minix"], env=env, timeout=300)
    if p.returncode != 0:
        raise SetupError("a2minix build failed:\n%s" % p.stderr.decode("utf-8", "replace")[-2000:])
    return a2m


def find_card() -> Path:
    envp = os.environ.get("A2_3479_HDV") or os.environ.get("A2_3188_HDV")
    if envp:
        p = Path(envp)
        if p.is_file() and p.stat().st_size > 0:
            return p
        raise SetupError("card env missing/empty: %s" % p)
    for p in CARD_CANDIDATES:
        if p.is_file() and p.stat().st_size > 0:
            return p
    raise SetupError("workstation card not found (looked in %s); build it first"
                     % ", ".join(str(c) for c in CARD_CANDIDATES))


def compile_harness(work: Path) -> Path:
    gcc = shutil.which("gcc")
    if not gcc:
        raise SetupError("gcc not found on PATH")
    src = ROOT / HARNESS_REL
    vr = ROOT / "tools" / "vendor" / "vrEmu6502" / "src" / "vrEmu6502.c"
    if not src.is_file():
        raise SetupError("harness source missing: %s" % src)
    if not vr.is_file():
        raise SetupError("vrEmu6502 source missing: %s" % vr)
    sim = work / "cmdsim"
    p = run_cmd([gcc, "-std=gnu99", "-O2", "-Wall", "-Wextra", "-Werror",
                 "-Wno-error=maybe-uninitialized", "-DVR_EMU_6502_STATIC",
                 "-I", str(vr.parent), "-o", str(sim), str(src), str(vr)])
    if p.returncode != 0:
        raise SetupError("cmdsim compile failed:\n%s" % p.stderr.decode("utf-8", "replace")[-3000:])
    return sim


def snap_sock(mr=0, sr=0, port=0, peer=None, peer_port=0) -> bytes:
    s = bytearray(18)
    s[0] = mr
    s[3] = sr
    s[4] = (port >> 8) & 0xFF
    s[5] = port & 0xFF
    if peer is not None:
        s[12:16] = peer
        s[16] = (peer_port >> 8) & 0xFF
        s[17] = peer_port & 0xFF
    return bytes(s)


def hw_record(caps=0x10, slots=None) -> bytes:
    b = bytearray(16)
    b[0] = 1
    b[1] = caps
    b[3] = 16
    b[4] = 2
    b[5] = 1
    for slot, cls in (slots or {}).items():
        b[8 + slot] = cls
    return bytes(b)


def run_netstat(sim: Path, netstat_bin: Path, work: Path, tag: str, w5100_opts):
    rd = work / tag
    rd.mkdir(parents=True, exist_ok=True)
    outp, errp, logp = rd / "out.bin", rd / "err.bin", rd / "log.txt"
    cmd = [str(sim), str(netstat_bin), "-", str(outp), str(errp), "120000000",
           "--arg", "netstat", "--arg", "-s",
           "--net-error", "5:225",
           "--kstat-hw", hw_record(caps=0x10, slots={3: 2}).hex(),
           "--log", str(logp)] + w5100_opts
    p = subprocess.run(cmd, capture_output=True, timeout=180)
    out = outp.read_bytes() if outp.is_file() else b""
    log = logp.read_text(errors="replace") if logp.is_file() else ""
    return p.returncode, out, log, p.stderr


def main() -> int:
    work = ROOT / "build" / "a2-3479-test"
    work.mkdir(parents=True, exist_ok=True)
    try:
        card = find_card()
        a2m = ensure_a2minix()
        sim = compile_harness(work)
        p = run_cmd([str(a2m), "cat", str(card), "/bin/netstat"])
        if p.returncode != 0 or not p.stdout:
            raise SetupError("cannot extract /bin/netstat from %s (rc=%d)" % (card, p.returncode))
        netstat_bin = work / "netstat.bin"
        netstat_bin.write_bytes(p.stdout)
    except SetupError as e:
        print("FAIL setup: %s" % e)
        return 2

    print("netstat: %d B sha256=%s (card %s)" % (
        len(p.stdout), hashlib.sha256(p.stdout).hexdigest(), card))

    est = snap_sock(1, 0x17, 23, bytes([10, 42, 0, 1]), 54321)
    lst = snap_sock(1, 0x14, 80)
    fake72 = est + lst + bytes(36)
    
    # Positive: real socket state lives at pages $0400/$0500.
    rc, out, log, serr = run_netstat(
        sim, netstat_bin, work, "positive",
        ["--w5100", "3:" + fake72.hex()])
    check(rc == 0, "positive: guest exit 0", "rc=%d stderr=%s" % (rc, serr[:200]))
    check(hb(b"\nW5100 chip sockets (slot 3):\n") in out,
          "positive: chip header for slot 3", repr(out[:200]))
    check(hb(b"  sock0: tcp established port 23 <- 10.42.0.1:54321\n") in out,
          "positive: sock0 established from $0400", repr(out[:300]))
    check(hb(b"  sock1: tcp listen port 80\n") in out,
          "positive: sock1 listen from $0500", repr(out[:300]))
    check(hb(b"  sock2: closed\n") in out and hb(b"  sock3: closed\n") in out,
          "positive: sock2/sock3 closed", repr(out[:300]))
    check("w5100_final mr=00 ar0=00 ar1=00 ptr=0000" in log,
          "positive: MR/IDM_AR0/IDM_AR1 restored after snapshot",
          log[-300:])

    # Negative mutation: the same fake state staged only at page $0000
    # (page $0400 stays zero in the freshly reset model).
    rc, out, log, serr = run_netstat(
        sim, netstat_bin, work, "negative0",
        ["--w5100page", "3:0:" + fake72.hex()])
    check(rc == 0, "negative: guest exit 0", "rc=%d stderr=%s" % (rc, serr[:200]))
    check(hb(b"  sock0: closed\n") in out,
          "negative: $0000 fake state not mistaken for sock0", repr(out[:300]))
    check(hb(b"established") not in out and hb(b"listen") not in out,
          "negative: no established/listen from page $0000", repr(out[:300]))

    print("SUMMARY: %d passed, %d failed" % (passed, failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())

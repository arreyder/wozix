#!/usr/bin/env python3
"""A2-3587: deterministic W5100 httpget --direct large-download regression.

Runs the shipped 65C02 /bin/httpget (and the rest of the direct-workstation
card) under vrEmu6502 (os/maux/a2boot/test/sim.c, --w5100 slot 3) against
files served over the simulated W5100 ring/peer model.

Root cause pinned here: the physical a2e0 16-32 KiB "httpget: transport
error" was not a W5100/TCP failure.  /tmp is the Bank-58 tmpfs with a
33,280-byte page pool (130 pages from __file_pages $3A00 to $BC00); the
physical script kept blob-4k.bin and blob-16k.bin in /tmp while downloading
the next file through a same-directory temp file.  write() returned ENOSPC
(errno 28) partway through the body, httpget swallowed that local write
failure, kept draining the socket, and finally printed "transport error".

Coverage (all deterministic, 0 MAME boots):
  * 4 KiB and first 16 KiB files fit in /tmp and transfer byte-exact;
  * a second 16 KiB overwrite with 4K+16K already in /tmp fails rc=1 with
    "cannot write ... (errno 28)", never "transport error"; the old file
    stays byte-exact and no temp file remains;
  * 32 KiB to /tmp with 4K+16K present fails the same way (rc=1, errno 28,
    not a transport error), while 32 KiB to Minix /root succeeds byte-exact
    through the W5100 ring wrap;
  * 64 KiB to Minix /root succeeds byte-exact across four 2 KiB rx rings and
    the 16-bit pointer wrap;
  * after removing the /tmp blobs, a fresh 16 KiB /tmp download succeeds
    again and matches the Minix reference byte-exact;
  * W5100 socket reclamation: all 9 connections complete/close, every peer
    sees its close, final W5100 model state has sr=00/left=0 on all four
    sockets, and the driver issued the expected DISCON/FIN teardowns on both
    success and mid-stream write-error aborts.

Missing card/a2minix/gcc/LLVM-MOS/sim sources are setup failures (rc 2).
Without a staged card, run-host-dropins.sh defers this drop-in to --full.
"""
from __future__ import annotations

import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CARD_CANDIDATES = [
    ROOT / "build" / "disks" / "maux-direct-workstation.hdv",
    ROOT / "build" / "workstation-test" / "ws.hdv",
]
SIM_SRC = ROOT / "os" / "maux" / "a2boot" / "test" / "sim.c"
SP_SRC = ROOT / "os" / "maux" / "direct" / "test" / "sp.S"
SP_LD = ROOT / "os" / "maux" / "direct" / "test" / "sp.ld"
VR = ROOT / "tools" / "vendor" / "vrEmu6502" / "src"
LLVM = ROOT / "toolchains" / ".install" / "llvm-mos-repaired" / "bin"

PAYLOAD_SIZES = (4096, 16384, 32768, 65536)
PORTS = {4096: 40104, 16384: 40116, 32768: 40132, 65536: 40164}

# Every W5100 connection in the guest script: the 4/16/32/64 KiB reference and
# /tmp transfers, the two /tmp overwrite/full failures, and the fresh 16 KiB
# retry after removing the old /tmp blobs -- nine total.
CONNECTIONS = [
    (4096, "ref4k"),
    (4096, "tmp4k"),
    (16384, "ref16k"),
    (16384, "tmp16a"),
    (16384, "tmp16b_fail"),
    (32768, "tmp32busy_fail"),
    (32768, "root32"),
    (65536, "root64"),
    (16384, "tmp16fresh"),
]
PEER_USES = {4096: 2, 16384: 4, 32768: 2, 65536: 1}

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
    return subprocess.run([str(x) for x in cmd], capture_output=True,
                          timeout=kw.get("timeout", 600), env=kw.get("env"))


def ensure_a2minix() -> Path:
    a2m = ROOT / "build" / "tools" / "a2minix"
    if a2m.is_file() and os.access(str(a2m), os.X_OK):
        return a2m
    go = shutil.which("go")
    if not go:
        raise SetupError("go not found on PATH (need build/tools/a2minix)")
    a2m.parent.mkdir(parents=True, exist_ok=True)
    env = os.environ.copy()
    env["GOCACHE"] = str(ROOT / "build" / "gocache")
    env["GOPATH"] = str(ROOT / "build" / "gopath")
    env["GOFLAGS"] = "-buildvcs=false"
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    p = run_cmd(["go", "build", "-o", str(a2m), "./cmd/a2minix"], env=env, timeout=300)
    if p.returncode != 0:
        raise SetupError("a2minix build failed:\n%s" %
                         p.stderr.decode("utf-8", "replace")[-2000:])
    return a2m


def find_card() -> Path:
    envp = (os.environ.get("A2_3587_HDV") or
            os.environ.get("A2_WORKSTATION_HDV"))
    if envp:
        p = Path(envp)
        if p.is_file() and p.stat().st_size > 0:
            return p
        raise SetupError("card env missing/empty: %s" % p)
    for p in CARD_CANDIDATES:
        if p.is_file() and p.stat().st_size > 0:
            return p
    raise SetupError("workstation card not found (looked in %s); build it first" %
                     ", ".join(str(c) for c in CARD_CANDIDATES))


def compile_sim(work: Path) -> Path:
    gcc = shutil.which("gcc")
    if not gcc:
        raise SetupError("gcc not found on PATH")
    for p in (SIM_SRC, VR / "vrEmu6502.c", VR / "vrEmu6502.h"):
        if not p.is_file():
            raise SetupError("sim source missing: %s" % p)
    sim = work / "sim"
    p = run_cmd([gcc, "-std=gnu99", "-O2", "-DVR_EMU_6502_STATIC",
                 "-I", str(VR), "-o", str(sim), str(SIM_SRC), str(VR / "vrEmu6502.c")],
                timeout=180)
    if p.returncode != 0:
        raise SetupError("sim compile failed:\n%s" %
                         p.stderr.decode("utf-8", "replace")[-3000:])
    return sim


def compile_sp(work: Path) -> Path:
    compiler = LLVM / "mos-common-clang"
    if not compiler.is_file():
        raise SetupError("LLVM-MOS compiler missing: %s" % compiler)
    for p in (SP_SRC, SP_LD):
        if not p.is_file():
            raise SetupError("sp source missing: %s" % p)
    sp = work / "sp.bin"
    p = run_cmd([str(compiler), "-mcpu=mos65c02", "-nostdlib", "-T", str(SP_LD),
                 "-o", str(sp), str(SP_SRC)], timeout=120)
    if p.returncode != 0:
        raise SetupError("sp compile failed:\n%s" %
                         p.stderr.decode("utf-8", "replace")[-3000:])
    return sp


def payload(n: int) -> bytes:
    return bytes((i * 37 + (i >> 8) * 11 + 13) & 0xFF for i in range(n))


def http_response(body: bytes) -> bytes:
    return (b"HTTP/1.0 200 OK\r\nContent-Type: application/octet-stream\r\n"
            b"Content-Length: " + str(len(body)).encode() + b"\r\n\r\n" + body)


def screen_text(out: str) -> str:
    return "\n".join(m[1].rstrip() for m in re.finditer(r"(?m)^SCREEN +\d+\|(.*)$", out))


def plain(data: bytes) -> bytes:
    return bytes(b & 0x7F for b in data).replace(b"\r", b"\n")


def main() -> int:
    try:
        card = find_card()
        a2m = ensure_a2minix()
        if not os.access(str(a2m), os.X_OK):
            raise SetupError("a2minix not executable: %s" % a2m)
        work = Path(tempfile.mkdtemp(prefix="a2-3587-", dir=str(ROOT / "build")))
    except SetupError as e:
        print("FAIL setup: %s" % e)
        return 2

    try:
        sim = compile_sim(work)
        sp = compile_sp(work)
        bodies = {n: payload(n) for n in PAYLOAD_SIZES}
        peer_args = []
        for n in PAYLOAD_SIZES:
            resp = work / ("resp-%d" % n)
            resp.write_bytes(http_response(bodies[n]))
            peer_args += ["--w5100-serve", str(PORTS[n]), str(resp),
                          str(work / ("req-%d" % n))]

        # Guest sequence. Writes result/status/stderr files to Minix /root,
        # which a2minix can read back from the saved card after the run.
        lines = [
            "httpget --direct -o /root/ref4k.bin http://203.0.113.1:%d/blob-4k.bin" % PORTS[4096],
            "echo R_REF4=$? >/root/r",
            "httpget --direct -o /tmp/blob-4k.bin http://203.0.113.1:%d/blob-4k.bin" % PORTS[4096],
            "echo R_TMP4=$? >>/root/r",
            "httpget --direct -o /root/ref16k.bin http://203.0.113.1:%d/blob-16k.bin" % PORTS[16384],
            "echo R_REF16=$? >>/root/r",
            "httpget --direct -o /tmp/blob-16k.bin http://203.0.113.1:%d/blob-16k.bin" % PORTS[16384],
            "echo R_TMP16A=$? >>/root/r",
            "httpget --direct -o /tmp/blob-16k.bin http://203.0.113.1:%d/blob-16k.bin 2>/root/e16" % PORTS[16384],
            "echo R_TMP16B=$? >>/root/r",
            "cmp /tmp/blob-16k.bin /root/ref16k.bin",
            "echo C_TMP16=$? >>/root/r",
            "ls /tmp >/root/ls_tmp1",
            "httpget --direct -o /tmp/blob-32k.bin http://203.0.113.1:%d/blob-32k.bin 2>/root/e32" % PORTS[32768],
            "echo R_TMP32BUSY=$? >>/root/r",
            "httpget --direct -o /root/blob-32k.bin http://203.0.113.1:%d/blob-32k.bin 2>/root/er32" % PORTS[32768],
            "echo R_ROOT32=$? >>/root/r",
            "httpget --direct -o /root/blob-64k.bin http://203.0.113.1:%d/blob-64k.bin 2>/root/er64" % PORTS[65536],
            "echo R_ROOT64=$? >>/root/r",
            "rm /tmp/blob-4k.bin /tmp/blob-16k.bin",
            "httpget --direct -o /tmp/blob-16k.bin http://203.0.113.1:%d/blob-16k.bin 2>/root/e16fresh" % PORTS[16384],
            "echo R_TMP16FRESH=$? >>/root/r",
            "cmp /tmp/blob-16k.bin /root/ref16k.bin",
            "echo C_TMP16FRESH=$? >>/root/r",
            "ls /tmp >/root/ls_tmp2",
            "echo CLI\"\"DONE",
        ]
        (work / "c.msh").write_text("\n".join(lines) + "\n")
        disk = work / "run.hdv"
        shutil.copyfile(card, disk)
        p = run_cmd([a2m, "put", str(disk), str(work / "c.msh"), "/etc/c.msh"], timeout=120)
        if p.returncode != 0:
            raise SetupError("a2minix put c.msh failed: %s" %
                             p.stderr.decode("utf-8", "replace")[-1000:])
        # Keep boot-time inetd off the W5100: every socket open here is ours.
        (work / "cmdline").write_text("noinetd\n")
        p = run_cmd([a2m, "put", str(disk), str(work / "cmdline"), "/boot/cmdline",
                     "--mode", "644"], timeout=120)
        if p.returncode != 0:
            raise SetupError("a2minix put cmdline failed: %s" %
                             p.stderr.decode("utf-8", "replace")[-1000:])
        boot = work / "boot"
        boot.write_bytes(card.read_bytes()[:512])
        saved = work / "after.hdv"
        t0 = time.time()
        p = run_cmd([sim, boot, sp, disk, "--mockingboard", "--max", "900000000",
                     "--on", "a2e0$", r"msh /etc/c.msh\r", "--until", "CLIDONE",
                     "--save", saved, "--w5100", "3", "--w5100-net", *peer_args],
                    timeout=600)
        dt = time.time() - t0
        out = p.stdout.decode("latin1")
        err = p.stderr.decode("latin1")
        if p.returncode != 0:
            print("sim rc=%d stderr:\n%s" % (p.returncode, err[-2000:]))
            print(screen_text(out))
            return 2

        def a2cat(path: str):
            r = run_cmd([a2m, "cat", str(saved), path], timeout=120)
            return r.stdout if r.returncode == 0 else None

        st = plain(a2cat("/root/r") or b"").decode("latin1")
        vals = dict(re.findall(r"([A-Z0-9_]+)=(\d+)", st))
        check(bool(vals), "guest result file captured", repr(st))
        want = {
            "R_REF4": "0", "R_TMP4": "0", "R_REF16": "0", "R_TMP16A": "0",
            "R_TMP16B": "1", "C_TMP16": "0", "R_TMP32BUSY": "1",
            "R_ROOT32": "0", "R_ROOT64": "0", "R_TMP16FRESH": "0",
            "C_TMP16FRESH": "0",
        }
        for k, v in want.items():
            check(vals.get(k) == v, "%s=%s" % (k, v), "got %r" % vals.get(k))

        e16 = plain(a2cat("/root/e16") or b"")
        e32 = plain(a2cat("/root/e32") or b"")
        e16f = plain(a2cat("/root/e16fresh") or b"")
        er32 = plain(a2cat("/root/er32") or b"")
        er64 = plain(a2cat("/root/er64") or b"")
        check(b"transport error" not in e16 and
              b"cannot write /tmp/blob-16k.bin (errno 28)" in e16,
              "16 KiB overwrite reports /tmp ENOSPC, not transport error",
              repr(e16))
        check(b"transport error" not in e32 and
              b"cannot write /tmp/blob-32k.bin (errno 28)" in e32,
              "32 KiB busy /tmp reports ENOSPC, not transport error",
              repr(e32))
        check(e16f == b"" and er32 == b"" and er64 == b"",
              "successful 16/32/64 KiB transfers are silent",
              repr((e16f, er32, er64)))

        r4 = a2cat("/root/ref4k.bin")
        r16 = a2cat("/root/ref16k.bin")
        r32 = a2cat("/root/blob-32k.bin")
        r64 = a2cat("/root/blob-64k.bin")
        for n, got in ((4096, r4), (16384, r16), (32768, r32), (65536, r64)):
            check(got == bodies[n], "%d B Minix output byte-exact" % n,
                  "len=%s" % (len(got) if got is not None else None))

        ls1 = plain(a2cat("/root/ls_tmp1") or b"").decode("latin1")
        ls2 = plain(a2cat("/root/ls_tmp2") or b"").decode("latin1")
        check("blob-4k.bin" in ls1 and "blob-16k.bin" in ls1 and
              "blob-32k.bin" not in ls1 and "httpget.tmp" not in ls1,
              "failed /tmp writes leave old blobs and no temp file", repr(ls1))
        check("blob-16k.bin" in ls2 and "blob-4k.bin" not in ls2 and
              "httpget.tmp" not in ls2,
              "fresh /tmp 16 KiB success leaves final file and no temp", repr(ls2))

        peers = {}
        for m in re.finditer(r"(?m)^W5PEER port=(\d+) uses=(\d+) connect=(\d+) "
                             r"close=(\d+) received=(\d+)$", out):
            peers[int(m.group(1))] = tuple(int(m.group(i)) for i in range(2, 6))
        check(set(peers) == set(PORTS.values()),
              "all four W5100 peers exercised", repr(sorted(peers)))
        for n in PAYLOAD_SIZES:
            got = peers.get(PORTS[n])
            check(got is not None and got[0] == PEER_USES[n] and
                  got[2] > got[1] > 0,
                  "%d B peer uses=%d and close>connect" % (n, PEER_USES[n]),
                  repr(got))

        nconn = sum(v[0] for v in peers.values() if v)
        check(nconn == len(CONNECTIONS), "all %d connections completed" % len(CONNECTIONS),
              "got %d" % nconn)

        net = {}
        for m in re.finditer(r"(?m)^W5NET (\d+) opens=(\d+) sr=([0-9a-fA-F]+) "
                             r"sends=(\d+) recvs=(\d+) fins=(\d+) sunk=(\d+) "
                             r"sum=(\d+) left=(\d+)$", out):
            net[int(m.group(1))] = {
                "opens": int(m.group(2)), "sr": int(m.group(3), 16),
                "sends": int(m.group(4)), "recvs": int(m.group(5)),
                "fins": int(m.group(6)), "left": int(m.group(9)),
            }
        check(set(net) == {0, 1, 2, 3}, "sim W5100 final socket snapshot present",
              repr(net))
        check(sum(v["opens"] for v in net.values()) == len(CONNECTIONS),
              "all %d W5100 opens accounted" % len(CONNECTIONS),
              repr({k: v["opens"] for k, v in net.items()}))
        check(all(v["sr"] == 0 for v in net.values()) and
              all(v["left"] == 0 for v in net.values()),
              "all four W5100 sockets closed (sr=0) with no unread data",
              repr(net))
        check(sum(v["fins"] for v in net.values()) == len(CONNECTIONS),
              "every connection (success + write-error abort) sent DISCON/FIN",
              repr({k: v["fins"] for k, v in net.items()}))

        print("a2-3587 sim run: %.2fs, payload sha256 32K=%s 64K=%s" %
              (dt, hashlib.sha256(bodies[32768]).hexdigest()[:16],
               hashlib.sha256(bodies[65536]).hexdigest()[:16]))
        print("A2-3587 large-download regression: %d passed, %d failed" %
              (passed, failed))
        return 0 if failed == 0 else 1
    except SetupError as e:
        print("FAIL setup: %s" % e)
        return 2
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())

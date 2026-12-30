#!/usr/bin/env python3
"""A2PXE MAME 0.285 Slot-2 SSC regression smoke (HOST + EMU).

Self-contained live smoke for apps/a2pxe/a2pxe_rom.bin in the
apple2-lab:dev image (MAME 0.285), running a stock unenhanced NMOS apple2e
with the SSC in slot 2 and its RS-232 on a null modem whose bitbanger is a
TCP socket the host serves. Three core cases:

  1. happy-path  : the real scripts/a2pxe-serve.py delivers a framed image
                   -> A2PXE1\\r\\nOK\\r\\n, responder exit 0, byte-exact
                   guest RAM readback at the load address ($4000).
  2/3. silent    : no responder / corrupt CRC -> A2PXE1\\r\\n[ERR\\r\\n] with
                   $03F2/$03F3/$03F4 == 03 e0 45 and a clean Applesoft ]
                   prompt (no Monitor *).

The canonical ROM set is mounted read-only (A2LAB_ROMS, else repo-relative
roms/mame, else the sibling wozix checkout); only an a2ssc.zip
overlay carrying a2pxe_rom.bin as 341-0065-a is staged, in a TemporaryDirectory
that is removed automatically. a2pxe_rom.s / a2pxe_rom.bin are never modified.

Usage: python3 -W error -B scripts/test-a2pxe-mame.py [--payload FILE]
       [--load-addr 0x4000] [--entry-addr 0x4000] [--frames N] [--keep]
"""
import argparse
import hashlib
import importlib.util
import os
import pty
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import zipfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ROM = os.path.join(REPO, "apps", "a2pxe", "a2pxe_rom.bin")
SERVE = os.path.join(REPO, "scripts", "a2pxe-serve.py")
HARNESS = "emulator/mame/harness.lua"
MAME_IMAGE = os.environ.get("MAME_IMAGE", "apple2-lab:dev")
DRIVER = "apple2e"  # stock unenhanced NMOS IIe

PING = b"A2PXE1\r\n"
OK = b"OK\r\n"
ERR = b"ERR\r\n"
SOFTEV = bytes([0x03, 0xE0, 0x45])  # $03F2/$03F3/$03F4 (PWREDUP = $E0 ^ $A5)


def load_serve():
    spec = importlib.util.spec_from_file_location("a2pxe_serve", SERVE)
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    spec.loader.exec_module(mod)
    return mod


def base_roms():
    cands = [
        os.environ.get("A2LAB_ROMS"),
        os.path.join(REPO, "roms", "mame"),
        os.path.join(os.path.dirname(REPO), "wozix", "roms", "mame"),
    ]
    for c in cands:
        if c and os.path.isdir(os.path.join(c, "apple2e")):
            return c
    raise SystemExit("a2pxe-mame: no apple2e romset found; set A2LAB_ROMS")


def stage_overlay(tmp, base):
    """a2ssc.zip carrying a2pxe_rom.bin as 341-0065-a (the only SSC rom).

    The stock NMOS apple2e character ROM (342-0133-a.chr) is a dump-sourced
    ROM that is not always installed; when the base romset lacks it, stage the
    available placeholder alongside the overlay so MAME boots (it warns about
    the checksum rather than aborting)."""
    roms = os.path.join(tmp, "roms")
    os.makedirs(roms, exist_ok=True)
    with open(ROM, "rb") as f:
        data = f.read()
    if len(data) != 2048:
        raise SystemExit("a2pxe-mame: a2pxe_rom.bin is not 2048 bytes")
    with zipfile.ZipFile(os.path.join(roms, "a2ssc.zip"), "w", zipfile.ZIP_STORED) as z:
        z.writestr("341-0065-a.bin", data)
    chr_rom = os.environ.get("A2LAB_CHR_ROM")
    if chr_rom and not os.path.isfile(chr_rom):
        # An explicitly-set override that is missing is almost always a typo;
        # warn on stderr and keep going (never fail).
        print(f"a2pxe-mame: A2LAB_CHR_ROM={chr_rom!r} is not a file; "
              "falling back to repo-relative character-ROM candidates",
              file=sys.stderr)
    if chr_rom and os.path.isfile(chr_rom):
        # Explicit override wins: a detached /tmp worktree cannot see a
        # sibling apple2-lab/build, so A2LAB_CHR_ROM names the placeholder
        # directly.
        d = os.path.join(roms, "apple2e")
        os.makedirs(d, exist_ok=True)
        shutil.copy(chr_rom, os.path.join(d, "342-0133-a.chr"))
    elif not os.path.isfile(os.path.join(base, "apple2e", "342-0133-a.chr")):
        for cand in [os.path.join(REPO, "build", "romtest-stock", "apple2e",
                                  "342-0133-a.chr"),
                     os.path.join(os.path.dirname(REPO), "apple2-lab", "build",
                                  "romtest-stock", "apple2e", "342-0133-a.chr"),
                     os.path.join(os.path.dirname(REPO), "wozix", "build",
                                  "romtest-stock", "apple2e", "342-0133-a.chr")]:
            if os.path.isfile(cand):
                d = os.path.join(roms, "apple2e")
                os.makedirs(d, exist_ok=True)
                shutil.copy(cand, os.path.join(d, "342-0133-a.chr"))
                break
    return roms


def make_payload(args):
    if args.payload:
        with open(args.payload, "rb") as f:
            return f.read()
    # Deterministic 1714-byte payload whose first three bytes are a 6502
    # self-loop (JMP $4000) so the guest's entry execution does not disturb
    # the staged image during the byte-exact RAM readback.
    pat = bytes((i * 37 + 11) & 0xFF for i in range(1714))
    return b"\x4c\x00\x40" + pat[3:]


def listener():
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(("127.0.0.1", 0))
    s.listen(1)
    return s, s.getsockname()[1]


def mame_cmd(out, port, roms, base, frames):
    return [
        "docker", "run", "--rm", "--network", "host",
        "-u", f"{os.getuid()}:{os.getgid()}",
        "-e", "HOME=/tmp",
        "-e", "A2_OUT=/out",
        "-e", f"A2_FRAMES={frames}",
        "-e", "A2_MEMDUMPS=03f2:3,0012:6,4000:800",
        "-e", "A2_CAPS=off",
        "-v", f"{REPO}:/work:ro",
        "-v", f"{roms}:/overlay:ro",
        "-v", f"{base}:/baseroms:ro",
        "-v", f"{out}:/out",
        "-w", "/work",
        MAME_IMAGE,
        "mame", DRIVER,
        "-rompath", "/overlay;/baseroms",
        "-sl2", "ssc", "-sl2:ssc:rs232", "null_modem",
        "-bitb", f"socket.127.0.0.1:{port}",
        # No disks in the A2PXE serial-boot smoke: drop the built-in Disk II
        # so MAME does not require the a2diskiing/d2fdc device ROMs.
        "-sl6", "", "-sl7", "",
        "-video", "none", "-sound", "none",
        "-throttle", "-speed", "1", "-skip_gameinfo", "-nomouse",
        "-cfg_directory", "/tmp/cfg",
        "-autoboot_script", HARNESS,
    ]


class Wire:
    """Records every byte the guest transmitted, for later matching."""

    def __init__(self):
        self.rx = bytearray()
        self.lock = threading.Lock()

    def add(self, b):
        with self.lock:
            self.rx += b

    def has(self, needle):
        with self.lock:
            return bytes(needle) in bytes(self.rx)


def serve_cli(conn, wire, payload_file, load, entry):
    """Bridge the MAME socket to a real a2pxe-serve.py over a PTY."""
    master, slave = pty.openpty()
    sname = os.ttyname(slave)
    proc = subprocess.Popen(
        [sys.executable, "-B", SERVE, "--port", sname, "--file", payload_file,
         "--load-addr", hex(load), "--entry-addr", hex(entry), "--no-lock"],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    # Keep the slave fd open: closing it before the child opens the pts makes
    # master writes fail with EIO and truncates the ROM's transmit at one byte.
    stop = threading.Event()
    seen = threading.Event()

    def c2p():
        try:
            while not stop.is_set():
                d = conn.recv(4096)
                if not d:
                    break
                wire.add(d)
                seen.set()
                os.write(master, d)
        except OSError:
            pass
        finally:
            stop.set()

    def p2c():
        try:
            while not stop.is_set():
                d = os.read(master, 4096)
                if not d:
                    break
                conn.sendall(d)
        except OSError:
            pass
        finally:
            stop.set()

    t1 = threading.Thread(target=c2p, daemon=True)
    t2 = threading.Thread(target=p2c, daemon=True)
    t1.start()
    t2.start()
    try:
        rc = proc.wait(timeout=40)
    except subprocess.TimeoutExpired:
        proc.kill()
        rc = proc.wait()
    stop.set()
    try:
        conn.shutdown(socket.SHUT_RDWR)
    except OSError:
        pass
    os.close(master)
    os.close(slave)
    err = proc.stderr.read().decode("utf-8", "replace") if proc.stderr else ""
    # Close the child's pipe readers explicitly: otherwise GC emits
    # ResourceWarning: unclosed file <_io.BufferedReader> under python3 -W error
    # (the same class of leak A2-461 reported from conn.makefile).
    for pipe in (proc.stdout, proc.stderr):
        if pipe is not None:
            pipe.close()
    return rc, err


def serve_silent(conn, wire, seconds=8.0):
    """Read (and discard) the ping, never answer: the ROM must time out."""
    end = time.time() + seconds
    conn.settimeout(1.0)
    while time.time() < end:
        try:
            d = conn.recv(4096)
        except socket.timeout:
            continue
        if not d:
            break
        wire.add(d)


def serve_badcrc(conn, wire, serve, payload, load, entry, seconds=8.0):
    """Wait for the ping, then answer with a frame whose CRC-16 is flipped."""
    conn.settimeout(1.0)
    buf = bytearray()
    end = time.time() + seconds
    pinged = False
    while time.time() < end:
        try:
            d = conn.recv(4096)
        except socket.timeout:
            continue  # keep waiting for ERR across the ~1.8 s frame transfer
        if not d:
            break
        wire.add(d)
        buf += d
        if PING in buf and not pinged:
            pinged = True
            time.sleep(0.01)  # 10 ms settle, as the real responder
            fr = bytearray(serve.frame(payload, load, entry))
            fr[-1] ^= 0x01  # 1-bit flipped CRC-16
            conn.sendall(bytes(fr))
        if pinged and bytes(buf).endswith(ERR):
            break
        if bytes(buf).endswith(OK):
            break


def read_result(out, addr, length):
    p = os.path.join(out, f"mem_{addr:04x}.bin")
    if not os.path.isfile(p):
        return None
    with open(p, "rb") as f:
        return f.read()[:length]


def screen_text(out):
    p = os.path.join(out, "screen.txt")
    if not os.path.isfile(p):
        return ""
    with open(p, encoding="utf-8", errors="replace") as f:
        return f.read()


def run_case(name, serve, payload, args, base, tmp, roms, kind):
    out = os.path.join(tmp, "out_" + name)
    os.makedirs(out, exist_ok=True)
    srv, port = listener()
    wire = Wire()
    payload_file = os.path.join(tmp, "payload.bin")
    with open(payload_file, "wb") as f:
        f.write(payload)

    rc_holder = {}

    def accept():
        srv.settimeout(40)
        try:
            conn, _ = srv.accept()
        except socket.timeout:
            rc_holder["accept"] = "timeout"
            return
        with conn:
            if kind == "happy":
                rc_holder["cli"], rc_holder["cli_err"] = serve_cli(
                    conn, wire, payload_file, args.load_addr, args.entry_addr)
            elif kind == "silent":
                serve_silent(conn, wire)
            elif kind == "badcrc":
                serve_badcrc(conn, wire, serve, payload, args.load_addr, args.entry_addr)

    th = threading.Thread(target=accept, daemon=True)
    th.start()

    cmd = mame_cmd(out, port, roms, base, args.frames)
    proc = subprocess.run(cmd, capture_output=True, text=True, timeout=180)
    th.join(45)
    srv.close()

    return {
        "name": name, "out": out, "wire": bytes(wire.rx),
        "mame_rc": proc.returncode, "cli_rc": rc_holder.get("cli"),
        "accept": rc_holder.get("accept"),
        "mame_log": (proc.stdout or "") + (proc.stderr or ""),
        "zp03f2": read_result(out, 0x03F2, 3),
        "zp0012": read_result(out, 0x0012, 6),
        "ram4000": read_result(out, 0x4000, len(payload)),
        "screen": screen_text(out),
    }


def check(r, payload):
    """Return (ok, [reasons])."""
    bad = []
    w = r["wire"]
    sc = r["screen"]
    zp = r["zp03f2"]
    lines = [ln.rstrip() for ln in sc.splitlines()]
    applesoft = any(ln.startswith("]") for ln in lines)
    monitor = any(ln.startswith("*") for ln in lines)

    if r["mame_rc"] != 0:
        bad.append(f"mame rc {r['mame_rc']}")
    if PING not in w:
        bad.append("no A2PXE1 ping on the wire")
    if not sc:
        bad.append("no screen.txt captured")

    if r["name"] == "happy":
        if OK not in w:
            bad.append("no OK on the wire")
        if r["cli_rc"] != 0:
            bad.append(f"responder exit {r['cli_rc']}")
        if r["ram4000"] != payload:
            got = hashlib.sha256(r["ram4000"] or b"").hexdigest()[:12]
            want = hashlib.sha256(payload).hexdigest()[:12]
            bad.append(f"$4000 readback {got} != {want}")
    elif r["name"] == "silent":
        if ERR in w:
            bad.append("unexpected ERR on a silent line")
        if zp != SOFTEV:
            bad.append(f"$03F2..$03F4 {zp.hex() if zp else None} != 03e045")
        if not applesoft:
            bad.append("no Applesoft ] prompt")
        if monitor:
            bad.append("Monitor * prompt present")
    elif r["name"] == "badcrc":
        if ERR not in w:
            bad.append("no ERR for the corrupt CRC")
        if zp != SOFTEV:
            bad.append(f"$03F2..$03F4 {zp.hex() if zp else None} != 03e045")
        if not applesoft:
            bad.append("no Applesoft ] prompt")
        if monitor:
            bad.append("Monitor * prompt present")
    return (not bad), bad


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--payload", help="raw .bin to deliver (default: deterministic 1714 B)")
    ap.add_argument("--load-addr", type=lambda s: int(s, 0), default=0x4000)
    ap.add_argument("--entry-addr", type=lambda s: int(s, 0), default=0x4000)
    ap.add_argument("--frames", type=int, default=420, help="MAME frames before capture")
    ap.add_argument("--keep", action="store_true", help="keep the temp overlay/outputs")
    args = ap.parse_args(argv)

    serve = load_serve()
    payload = make_payload(args)
    base = base_roms()
    with open(ROM, "rb") as f:
        rom_sha = hashlib.sha256(f.read()).hexdigest()
    print(f"a2pxe-mame: rom {ROM} sha256={rom_sha}")
    print(f"a2pxe-mame: base roms {base}; payload {len(payload)} B "
          f"@ ${args.load_addr:04X} entry ${args.entry_addr:04X}")

    tmp = tempfile.mkdtemp(prefix="a2pxe-mame-")
    if not args.keep:
        import atexit
        atexit.register(shutil.rmtree, tmp, True)
    roms = stage_overlay(tmp, base)

    cases = [("happy", serve, "happy"), ("silent", serve, "silent"),
             ("badcrc", serve, "badcrc")]
    results = []
    ok_all = True
    for name, sv, kind in cases:
        r = run_case(name, sv, payload, args, base, tmp, roms, kind)
        ok, bad = check(r, payload)
        ok_all = ok_all and ok
        results.append((r, ok, bad))
        wire_preview = r["wire"][:64]
        print(f"[{'PASS' if ok else 'FAIL'}] {name}: wire={wire_preview!r} "
              f"$03F2={r['zp03f2'].hex() if r['zp03f2'] else None} "
              f"cli_rc={r['cli_rc']}")
        for b in bad:
            print(f"        - {b}")
        if bad and r.get("mame_log"):
            tail = "\n".join(r["mame_log"].splitlines()[-12:])
            print("        mame log tail:\n" + "\n".join("          " + x for x in tail.splitlines()))

    # ROM invariance: this suite must never mutate the assembled artifact.
    with open(ROM, "rb") as f:
        rom_now = hashlib.sha256(f.read()).hexdigest()
    if rom_now != rom_sha:
        print("FAIL: a2pxe_rom.bin changed during the run")
        ok_all = False

    print(f"a2pxe-mame: {sum(1 for _, o, _ in results if o)}/{len(results)} PASS")
    return 0 if ok_all else 1


if __name__ == "__main__":
    sys.exit(main())

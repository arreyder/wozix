#!/usr/bin/env python3
"""A2-2010 + A2-4135/A2-4144: crtblank/mshwrap guest gates.

Two layers, both HOST-only (0 boots, 0 containers):

1. Compiled-shipped-binary behavior (A2-4135/A2-4144): builds
   build/bin/maux-llvm/{crtblank.bin,mshwrap.bin} with the pinned
   LLVM-MOS toolchain and runs the real 65C02 binaries on the vrEmu6502
   cmdsim_a2_4144 $FF00 shim (os/maux/direct/test/cmdsim_a2_4144.c).
   Covers: crtblank --inhibit/--allow/--status (manual, live PID, high-bit
   Apple II text such as $B4 $B2 $8D, CR/LF, stale/ERR_SRCH, ERR_INVAL,
   ERR_PERM, unexpected error, malformed, >32-byte oversize, read error);
   mshwrap $C01A RDTEXT graphics deferral vs text, the inhibit file
   (manual/live/stale/malformed/oversize/error), and SIGUSR1 resetting the
   idle clock so a blank is deferred by ~60 ticks.

2. Legacy a2emu65 modifier-wake core check (A2-2010): compiles the exact
   shipped core (apps/maux/crtblank_core.h) for 65C02 with cc65, runs it
   in a2emu65, and asserts the result bytes at $0200:
     [0]=decode(rest)=0  [1]=decode(all pressed)=7  [2]=resting wake=0
     [3..5]=Shift/Open/Closed press wakes on the 2nd (debounced) poll
     [6]=held-at-entry baseline wake=0  [7]=release wake=0
     [8]=re-press 1st poll=0  [9]=re-press 2nd poll=1  [10]=0xA5 sentinel
   (If cc65/a2emu65 are unavailable this legacy sub-check reports it and
   only the compiled-shipped-binary layer's PASS is claimed.)

Usage: scripts/check-crtblank-modemu.py
"""
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CL65 = os.path.join(ROOT, "toolchains/.install/cc65/bin/cl65")
EMU = os.environ.get('A2EMU65', '~/wozix/tools/a2emu65')
if not os.path.exists(EMU):
    EMU = shutil.which("a2emu65") or EMU

CRT_BIN = os.path.join(ROOT, "build/bin/maux-llvm/crtblank.bin")
MSH_BIN = os.path.join(ROOT, "build/bin/maux-llvm/mshwrap.bin")
SIM_C = os.path.join(ROOT, "os/maux/direct/test/cmdsim_a2_4144.c")
VREMU_C = os.path.join(ROOT, "tools/vendor/vrEmu6502/src/vrEmu6502.c")

EXPECTED = [0x00, 0x07, 0x00, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x01, 0xA5]

GUEST_C = r"""
#include "crtblank_core.h"
static volatile unsigned char *RES = (volatile unsigned char *)0x0200;
int main(void)
{
    struct cb_modwatch w;
    int i, k, woke, a, b, c;
    unsigned char idx;
    static const unsigned char mods[3] = { CB_MOD_SHIFT, CB_MOD_OPEN, CB_MOD_CLOSED };
    idx = 0;
    RES[idx++] = cb_mod_pressed(0, 0, 0x80);
    RES[idx++] = cb_mod_pressed(0x80, 0x80, 0x00);
    w.seeded = 0; w.armed = 0; w.cand = 0; w.count = 0;
    woke = 0;
    for (i = 0; i < 20; ++i)
        woke |= cb_modwatch_update(&w, 0);
    RES[idx++] = (unsigned char)woke;
    for (k = 0; k < 3; ++k) {
        w.seeded = 0;
        a = cb_modwatch_update(&w, 0);
        b = cb_modwatch_update(&w, mods[k]);
        c = cb_modwatch_update(&w, mods[k]);
        RES[idx++] = (a == 0 && b == 0 && c == 1) ? 1 : 0;
    }
    w.seeded = 0;
    woke = 0;
    for (i = 0; i < 5; ++i)
        woke |= cb_modwatch_update(&w, CB_MOD_ALL);
    RES[idx++] = (unsigned char)woke;
    RES[idx++] = cb_modwatch_update(&w, 0);
    a = cb_modwatch_update(&w, CB_MOD_OPEN);
    b = cb_modwatch_update(&w, CB_MOD_OPEN);
    RES[idx++] = (unsigned char)a;
    RES[idx++] = (unsigned char)b;
    RES[idx++] = 0xA5;
    return 0;
}
"""


class TestFail(Exception):
    pass


class GuestResult:
    def __init__(self, rc, out, err, log, stderr, hosts):
        self.rc = rc
        self.out = out
        self.err = err
        self.log = log
        self.stderr = stderr
        self.hosts = hosts


def guest_text(data):
    return bytes(0x0A if (b & 0x7F) == 0x0D else (b & 0x7F)
                 for b in data).decode("latin-1")


def check(cond, msg):
    if not cond:
        raise TestFail(msg)


def ensure_bins():
    r = subprocess.run(
        ["make", "-j", os.environ.get("A2_MAKE_JOBS", "6"), CRT_BIN, MSH_BIN],
        cwd=ROOT, capture_output=True, text=True, timeout=900)
    if r.returncode or not (os.path.exists(CRT_BIN) and os.path.exists(MSH_BIN)):
        raise TestFail("make crtblank/mshwrap failed:\n" +
                       (r.stdout + r.stderr)[-3000:])


def build_sim(tmp):
    """Build cmdsim_a2_4144 plus A2-4188 mid-run probe actions.

    The checked-in fixture (os/maux/, 0 kernel bytes) stays untouched; the
    temp copy adds --poll-poke N:ADDR:VALUE and --poll-file N:NAME:PATH so
    the guest's $C01A and /tmp/crtblank.inhibit can change while crtblank
    is already inside its bounce loop, and logs guest writes to
    $0400-$07FF / $C051.
    """
    src = open(SIM_C, encoding="utf-8").read()
    patches = [
        ("static Child children[MAXCHILD];\n",
         "static Child children[MAXCHILD];\n"
         "typedef struct { int poll; uint16_t addr; uint8_t val; } PollPoke;\n"
         "typedef struct { int poll; char name[64]; char path[512]; } PollFile;\n"
         "static PollPoke poll_pokes[16];\n"
         "static int npoll_pokes;\n"
         "static PollFile poll_files[16];\n"
         "static int npoll_files;\n"
         "static unsigned long screen_writes, c051_writes;\n"),
        ("        if (!strcmp(a, \"--log-io\")) {\n",
         "        if (!strcmp(a, \"--poll-poke\") && v) {\n"
         "            unsigned long p, ad, vl;\n"
         "            if (sscanf(v, \"%lu:%lu:%lu\", &p, &ad, &vl) != 3 ||\n"
         "                p < 1 || p > POLL_MAX_N || ad > 0xFFFF || vl > 0xFF ||\n"
         "                npoll_pokes >= 16) {\n"
         "                fprintf(stderr, \"cmdsim_a2_4144: bad --poll-poke %s\\n\", v);\n"
         "                return 125;\n"
         "            }\n"
         "            poll_pokes[npoll_pokes].poll = (int)p;\n"
         "            poll_pokes[npoll_pokes].addr = (uint16_t)ad;\n"
         "            poll_pokes[npoll_pokes].val = (uint8_t)vl;\n"
         "            npoll_pokes++;\n"
         "            ++i;\n"
         "        } else if (!strcmp(a, \"--poll-file\") && v) {\n"
         "            const char *c1 = strchr(v, ':');\n"
         "            const char *c2 = c1 ? strchr(c1 + 1, ':') : NULL;\n"
         "            char *endp;\n"
         "            unsigned long p;\n"
         "            size_t nl;\n"
         "            char nb[64];\n"
         "            if (!c1 || !c2 || c1 == v || c2 == c1 + 1 || !c2[1] ||\n"
         "                npoll_files >= 16 ||\n"
         "                strlen(c2 + 1) >= sizeof poll_files[0].path) {\n"
         "                fprintf(stderr, \"cmdsim_a2_4144: bad --poll-file %s\\n\", v);\n"
         "                return 125;\n"
         "            }\n"
         "            errno = 0;\n"
         "            p = strtoul(v, &endp, 10);\n"
         "            nl = (size_t)(c2 - (c1 + 1));\n"
         "            if (errno || endp != c1 || p < 1 || p > POLL_MAX_N ||\n"
         "                nl >= sizeof nb) {\n"
         "                fprintf(stderr, \"cmdsim_a2_4144: bad --poll-file %s\\n\", v);\n"
         "                return 125;\n"
         "            }\n"
         "            memcpy(nb, c1 + 1, nl);\n"
         "            nb[nl] = 0;\n"
         "            upper_name(nb);\n"
         "            poll_files[npoll_files].poll = (int)p;\n"
         "            snprintf(poll_files[npoll_files].name,\n"
         "                     sizeof poll_files[0].name, \"%s\", nb);\n"
         "            snprintf(poll_files[npoll_files].path,\n"
         "                     sizeof poll_files[0].path, \"%s\", c2 + 1);\n"
         "            npoll_files++;\n"
         "            ++i;\n"
         "        } else if (!strcmp(a, \"--log-io\")) {\n"),
        ("        poll_count++;\n"
         "        for (i = 0; i < npoll_ev; ++i)\n",
         "        poll_count++;\n"
         "        for (i = 0; i < npoll_pokes; ++i)\n"
         "            if (poll_pokes[i].poll == poll_count) {\n"
         "                ram[poll_pokes[i].addr] = poll_pokes[i].val;\n"
         "                logline(\"poll-poke n=%d addr=0x%04X value=0x%02X\",\n"
         "                        poll_count, poll_pokes[i].addr,\n"
         "                        poll_pokes[i].val);\n"
         "            }\n"
         "        for (i = 0; i < npoll_files; ++i)\n"
         "            if (poll_files[i].poll == poll_count) {\n"
         "                int fi = find_any_file(poll_files[i].name);\n"
         "                if (fi < 0) {\n"
         "                    if (nfiles >= MAXFILES) {\n"
         "                        sys_err(ERR_NOMEM);\n"
         "                        return;\n"
         "                    }\n"
         "                    fi = nfiles++;\n"
         "                    memset(&files[fi], 0, sizeof files[fi]);\n"
         "                    snprintf(files[fi].name,\n"
         "                             sizeof files[fi].name, \"%s\",\n"
         "                             poll_files[i].name);\n"
         "                }\n"
         "                if (files[fi].data)\n"
         "                    free(files[fi].data);\n"
         "                files[fi].data =\n"
         "                    readfile(poll_files[i].path, &files[fi].len);\n"
         "                files[fi].cap = files[fi].len;\n"
         "                files[fi].present = 1;\n"
         "                files[fi].is_dir = 0;\n"
         "                files[fi].writable = 1;\n"
         "                files[fi].have_host = 0;\n"
         "                logline(\"poll-file n=%d name=%s len=%zu present=1\",\n"
         "                        poll_count, files[fi].name, files[fi].len);\n"
         "            }\n"
         "        for (i = 0; i < npoll_ev; ++i)\n"),
        ("static void shim_write(uint16_t a, uint8_t v)\n"
         "{\n"
         "    ram[a] = v;\n"
         "}\n",
         "static void shim_write(uint16_t a, uint8_t v)\n"
         "{\n"
         "    if (a >= 0x0400u && a <= 0x07FFu)\n"
         "        screen_writes++;\n"
         "    if (a == 0xC051u) {\n"
         "        c051_writes++;\n"
         "        logline(\"write C051 value=0x%02X\", v);\n"
         "    }\n"
         "    ram[a] = v;\n"
         "}\n"),
        ("    logline(\"exit status=%d cycles=%ld syscalls=%ld tick=%u\",\n"
         "            guest_status, cycles, syscall_count, tick_value);\n",
         "    logline(\"exit status=%d cycles=%ld syscalls=%ld tick=%u \"\n"
         "            \"screen_writes=%lu c051_writes=%lu\",\n"
         "            guest_status, cycles, syscall_count, tick_value,\n"
         "            screen_writes, c051_writes);\n"),
    ]
    for old, new in patches:
        if src.count(old) != 1:
            raise TestFail("cmdsim_a2_4144 patch anchor count %d: %r" %
                           (src.count(old), old[:60]))
        src = src.replace(old, new, 1)
    dyn_c = os.path.join(tmp, "cmdsim_a2_4188_dyn.c")
    with open(dyn_c, "w", encoding="utf-8") as f:
        f.write(src)
    sim = os.path.join(tmp, "cmdsim_a2_4144")
    r = subprocess.run(
        [os.environ.get("CC", "cc"), "-std=gnu99", "-O2", "-Wall", "-Wextra",
         "-Werror", "-I", os.path.join(ROOT, "tools/vendor/vrEmu6502/src"),
         dyn_c, VREMU_C, "-o", sim],
        capture_output=True, text=True, timeout=120)
    if r.returncode:
        raise TestFail("cmdsim_a2_4144 build failed:\n" + r.stderr[-3000:])
    return sim


def run_guest(tmp, sim, tag, binpath, args, rf=None, wf=None, wnew=None,
              env=None, extra=None, max_cycles=40000000):
    d = os.path.join(tmp, tag)
    os.makedirs(d, exist_ok=True)
    out = os.path.join(d, "out")
    err = os.path.join(d, "err")
    log = os.path.join(d, "log")
    cmd = [sim, binpath, out, err, str(max_cycles), "--log", log]
    for a in args:
        cmd += ["--arg", a]
    for name, data in (rf or {}).items():
        p = os.path.join(d, "rf_" + name.replace(".", "_"))
        open(p, "wb").write(data)
        cmd += ["--rfile", "%s=%s" % (name, p)]
    for name, data in (wf or {}).items():
        p = os.path.join(d, "wf_" + name.replace(".", "_"))
        open(p, "wb").write(data)
        cmd += ["--wfile", "%s=%s" % (name, p)]
    hosts = {}
    for name in (wnew or []):
        p = os.path.join(d, "wnew_" + name.replace(".", "_"))
        if os.path.exists(p):
            os.unlink(p)
        hosts[name] = p
        cmd += ["--wnew", "%s=%s" % (name, p)]
    for e in (env or []):
        cmd += ["--env", e]
    cmd += list(extra or [])
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
    if not os.path.exists(log):
        raise TestFail("%s: harness produced no log (rc=%d): %s" %
                       (tag, r.returncode, r.stderr[-1000:]))
    lg = open(log, encoding="utf-8", errors="replace").read()
    check("unimplemented syscall" not in r.stderr,
          "%s: unimplemented syscall:\n%s" % (tag, r.stderr))
    check("unhandled blocking poll" not in r.stderr,
          "%s: unhandled blocking poll:\n%s" % (tag, r.stderr))
    outb = open(out, "rb").read() if os.path.exists(out) else b""
    errb = open(err, "rb").read() if os.path.exists(err) else b""
    return GuestResult(r.returncode, guest_text(outb), guest_text(errb),
                       lg, r.stderr, hosts)


def run_crtblank(tmp, sim, tag, flags, files=None, kill_rules=(),
                 extra=(), wnew=None):
    ex = list(extra)
    for kr in kill_rules:
        ex += ["--kill-rule", kr]
    if wnew is None:
        wnew = ["CRTBLANK.INHIBIT"] if "--inhibit" in flags else []
    return run_guest(tmp, sim, tag, CRT_BIN, ["crtblank"] + list(flags),
                     rf=files, wnew=wnew, extra=ex, max_cycles=5000000)


def run_msh(tmp, sim, tag, inh=None, rdtext=0x80, poll_at=None,
            kill_rules=(), timeout=1, inh_error=None, extra=()):
    rf = {}
    if inh is not None:
        rf["CRTBLANK.INHIBIT"] = inh
    wf = {"PTYM0": b"msh$ ", "PTY0": b""}
    env = ["CRTBLANK_TIMEOUT=%d" % timeout]
    ex = ["--fdstat", "3:0x86", "--fdstat", "4:0x8A",
          "--eagain-fd", "3", "--ttygeo", "0:80x24",
          "--poke", "0xC01A:0x%02X" % rdtext]
    for kr in kill_rules:
        ex += ["--kill-rule", kr]
    for p in (poll_at or ["1:ready:0x08", "3:eof:0x01"]):
        ex += ["--poll-at", p]
    if inh_error is not None:
        ex += ["--read-error", "CRTBLANK.INHIBIT:0x%02X" % inh_error]
    ex += list(extra)
    return run_guest(tmp, sim, tag, MSH_BIN, ["msh"], rf=rf, wf=wf, env=env,
                     extra=ex, max_cycles=40000000)


def spawns(res):
    return [l for l in res.log.splitlines()
            if l.startswith("spawn pid=") and "path=/bin/crtblank" in l]


def log_has(res, needle):
    return needle in res.log


def log_index(res, needle):
    for i, l in enumerate(res.log.splitlines()):
        if needle in l:
            return i
    return -1


def spawn_tick(res):
    sp = spawns(res)
    check(len(sp) == 1, "expected one crtblank spawn, got %r" % (sp,))
    m = re.search(r" tick=(\d+) ", sp[0])
    check(m is not None, "spawn line lacks tick: %r" % (sp[0],))
    return int(m.group(1))


def poll_deadline(res, n):
    m = re.search(r"(?m)^poll n=%d .* deadline=(\d+) " % n, res.log)
    check(m is not None, "missing poll n=%d in log:\n%s" % (n, res.log))
    return int(m.group(1))


def expect_blank(res, tag, allow_unlink=False):
    check(res.rc == 0, "%s: rc=%d stderr=%r" % (tag, res.rc, res.stderr))
    check(len(spawns(res)) == 1,
          "%s: expected crtblank blank spawn:\n%s" % (tag, res.log))
    check(res.out.count("msh$ ") == 2,
          "%s: expected prompt + redraw, out=%r" % (tag, res.out))
    check(log_has(res, "waitjob pid=3 kind=0 code=0"),
          "%s: blanker reap missing:\n%s" % (tag, res.log))
    if not allow_unlink:
        check(not log_has(res, "unlink name=CRTBLANK.INHIBIT result=ok"),
              "%s: unexpected inhibit unlink:\n%s" % (tag, res.log))


def expect_no_blank(res, tag):
    check(res.rc == 0, "%s: rc=%d stderr=%r" % (tag, res.rc, res.stderr))
    check(len(spawns(res)) == 0,
          "%s: blank must be deferred:\n%s" % (tag, res.log))
    check(res.out.count("msh$ ") == 1,
          "%s: expected single prompt, out=%r" % (tag, res.out))
    check(log_has(res, "poll n=2 mask=0x09"),
          "%s: timeout poll not reached:\n%s" % (tag, res.log))


def run_compiled_guest_tests(tmp):
    ensure_bins()
    sim = build_sim(tmp)
    checks = 0

    def ck(cond, msg):
        nonlocal checks
        checks += 1
        check(cond, msg)

    # --- crtblank --inhibit / --allow -------------------------------------
    r = run_crtblank(tmp, sim, "crt_inhibit", ["--inhibit"])
    ck(r.rc == 0 and r.out == "crtblank: inhibited\n",
       "crtblank --inhibit rc/out: %r %r" % (r.rc, r.out))
    p = r.hosts["CRTBLANK.INHIBIT"]
    ck(os.path.exists(p) and os.path.getsize(p) == 0,
       "crtblank --inhibit did not create empty inhibit file")
    ck(log_has(r, "creat name=CRTBLANK.INHIBIT result=ok") and
       log_has(r, "open name=CRTBLANK.INHIBIT fd=3 access=0x03 result=ok"),
       "crtblank --inhibit MLI flow:\n" + r.log)
    ck("ERROR" not in r.stderr and r.err == "", "crtblank --inhibit stderr")

    r = run_crtblank(tmp, sim, "crt_allow_exist", ["--allow"],
                     files={"CRTBLANK.INHIBIT": b"42\n"})
    ck(r.rc == 0 and r.out == "crtblank: allowed\n",
       "crtblank --allow existing rc/out")
    ck(log_has(r, "unlink name=CRTBLANK.INHIBIT result=ok"),
       "crtblank --allow existing unlink:\n" + r.log)

    r = run_crtblank(tmp, sim, "crt_allow_missing", ["--allow"])
    ck(r.rc == 0 and r.out == "crtblank: allowed\n",
       "crtblank --allow missing rc/out")
    ck(not log_has(r, "unlink name=CRTBLANK.INHIBIT result=ok"),
       "crtblank --allow missing must not unlink:\n" + r.log)

    # --- crtblank --status table ------------------------------------------
    # (tag, content, kill_rules, expected output, expected kill line or None)
    status_cases = [
        ("status_nofile", None, (), "crtblank: active\n", None),
        ("status_manual_empty", b"", (), "crtblank: inhibited\n", None),
        ("status_manual_ws", b" \t\r\n", (), "crtblank: inhibited\n", None),
        ("status_hb_cr_only", b"\x8d", (), "crtblank: inhibited\n", None),
        ("status_hb_blank_cr", b"\xa0\x8d", (), "crtblank: inhibited\n", None),
        ("status_hb_space_pid", b" \xb4\xb2\x8d ", ("42:0",),
         "crtblank: inhibited\n", "kill pid=42 signo=0 result=ok"),
        ("status_pid_lf", b"42\n", ("42:0",),
         "crtblank: inhibited\n", "kill pid=42 signo=0 result=ok"),
        ("status_pid_cr", b"42\r", ("42:0",),
         "crtblank: inhibited\n", "kill pid=42 signo=0 result=ok"),
        ("status_pid_8d", b"42\x8d", ("42:0",),
         "crtblank: inhibited\n", "kill pid=42 signo=0 result=ok"),
        ("status_hb_lf", b"\xb4\xb2\x8a", ("42:0",),
         "crtblank: inhibited\n", "kill pid=42 signo=0 result=ok"),
        ("status_hb_cr", b"\xb4\xb2\x8d", ("42:0",),
         "crtblank: inhibited\n", "kill pid=42 signo=0 result=ok"),
        ("status_pid_eperm", b"42\n", ("42:0xF1",),
         "crtblank: inhibited\n", "kill pid=42 signo=0 result=err=0xF1"),
        ("status_pid_inval", b"42\n", ("42:0xE1",),
         "crtblank: inhibited\n", "kill pid=42 signo=0 result=err=0xE1"),
        ("status_pid_other", b"42\n", ("42:0x45",),
         "crtblank: inhibited\n", "kill pid=42 signo=0 result=err=0x45"),
        ("status_stale_lf", b"42\n", (),
         "crtblank: active\n", "kill pid=42 signo=0 result=err=0xE7"),
        ("status_stale_cr", b"42\r", (),
         "crtblank: active\n", "kill pid=42 signo=0 result=err=0xE7"),
        ("status_stale_8d", b"42\x8d", (),
         "crtblank: active\n", "kill pid=42 signo=0 result=err=0xE7"),
        ("status_stale_hb_cr", b"\xb4\xb2\x8d", (),
         "crtblank: active\n", "kill pid=42 signo=0 result=err=0xE7"),
        ("status_malformed", b"abc", (), "crtblank: active\n", None),
        ("status_zero", b"0\n", (), "crtblank: active\n", None),
        ("status_overlong_prefix", b" " * 31 + b"42\n", (),
         "crtblank: active\n", None),
        ("status_overlong_33", b" " * 33, (),
         "crtblank: active\n", None),
        ("status_pid_32767", b"32767\n", (), "crtblank: active\n", None),
        ("status_pid_256", b"256\n", (), "crtblank: active\n", None),
    ]
    for tag, content, krules, want_out, want_kill in status_cases:
        files = None if content is None else {"CRTBLANK.INHIBIT": content}
        r = run_crtblank(tmp, sim, tag, ["--status"], files=files,
                         kill_rules=krules)
        ck(r.rc == 0 and r.out == want_out,
           "%s: rc=%d out=%r want=%r log=%r" %
           (tag, r.rc, r.out, want_out, r.log))
        kill_lines = [l for l in r.log.splitlines() if l.startswith("kill ")]
        if want_kill is None:
            ck(not kill_lines, "%s: unexpected kill %r" % (tag, kill_lines))
        else:
            ck(kill_lines == [want_kill],
               "%s: kill lines %r want %r" % (tag, kill_lines, want_kill))
    r = run_crtblank(tmp, sim, "status_read_error", ["--status"],
                     files={"CRTBLANK.INHIBIT": b"42\n"},
                     kill_rules=("42:0",),
                     extra=["--read-error", "CRTBLANK.INHIBIT:0x45"])
    ck(r.rc == 0 and r.out == "crtblank: active\n",
       "status_read_error out=%r log=%r" % (r.out, r.log))
    ck(not any(l.startswith("kill ") for l in r.log.splitlines()),
       "status_read_error must not probe kill:\n" + r.log)
    ck(log_has(r, "read fd=3 name=CRTBLANK.INHIBIT req=33 result=err=0x45"),
       "status_read_error read log:\n" + r.log)

    # --- crtblank A2-4188: self-yield inside the bounce loop ----------------
    # A frame is clear (ESC[2J ESC[H) + move + glyph $40 $41 + move + HH:MM.
    frame_clear = "\x1b[2J\x1b[H"
    def one_frame(text):
        return (text.count(frame_clear) == 1 and
                text.count("\x1b[1;1H") == 1 and
                text.count("\x1b[1;4H") == 1 and
                "@A" in text and re.search(r"\d\d:\d\d", text) is not None and
                "crtblank: awake" not in text)

    # 1. Already bouncing in text mode; $C01A becomes graphics (0x00) on
    #    poll #2.  Must exit 0 with exactly the first frame (no restore
    #    clear / awake text / second frame), no screen RAM or $C051 write.
    r = run_crtblank(tmp, sim, "crt_yield_graphics", ["-n", "-m", "-c"],
                     extra=["--poke", "0xC01A:0x80",
                            "--poll-poke", "2:%d:0" % 0xC01A])
    ck(r.rc == 0, "crtblank graphics yield rc=%d stderr=%r" %
       (r.rc, r.stderr))
    ck(one_frame(r.out), "crtblank graphics yield output=%r" % r.out)
    ck(log_has(r, "poll-poke n=2 addr=0xC01A value=0x00"),
       "graphics transition not injected:\n" + r.log)
    ck(log_has(r, "screen_writes=0 c051_writes=0"),
       "graphics yield touched screen/C051:\n" + r.log)
    ck(not any("signo=0" in l for l in r.log.splitlines()),
       "graphics yield probed inhibit:\n" + r.log)
    m = re.search(r"exit status=0 .* tick=(\d+)", r.log)
    ck(m is not None, "graphics yield exit tick missing:\n" + r.log)
    if m:
        pt = re.search(r"poll-poke n=2 .*", r.log)
        pm = re.search(r"poll n=2 .* tick=(\d+) ", r.log)
        ck(pm is not None, "graphics yield poll tick missing:\n" + r.log)
        if pm:
            # Transition occurs at poll #2; it must exit at that same
            # check, not one 120-tick frame later (<0.5 s = 30 ticks).
            ck(int(m.group(1)) - int(pm.group(1)) < 30,
               "graphics yield delayed: exit=%s poll=%s" %
               (m.group(1), pm.group(1)))

    # 2. Already bouncing in text mode; /tmp/crtblank.inhibit appears with a
    #    live PID (42) on poll #2.  Must exit 0 cleanly with no extra frame.
    inh_host = os.path.join(tmp, "crt_yield_inhibit_live")
    os.makedirs(inh_host, exist_ok=True)
    inh_file = os.path.join(inh_host, "inhibit.txt")
    open(inh_file, "wb").write(b"42\n")
    r = run_crtblank(tmp, sim, "crt_yield_inhibit", ["-n", "-m", "-c"],
                     kill_rules=("42:0",), wnew=["CRTBLANK.INHIBIT"],
                     extra=["--poke", "0xC01A:0x80",
                            "--poll-file",
                            "2:CRTBLANK.INHIBIT:%s" % inh_file])
    ck(r.rc == 0, "crtblank inhibit yield rc=%d stderr=%r" %
       (r.rc, r.stderr))
    ck(one_frame(r.out), "crtblank inhibit yield output=%r" % r.out)
    ck(log_has(r, "poll-file n=2 name=CRTBLANK.INHIBIT len=3 present=1"),
       "inhibit creation not injected:\n" + r.log)
    ck(log_has(r, "kill pid=42 signo=0 result=ok"),
       "live inhibit PID probe missing:\n" + r.log)
    ck(log_has(r, "screen_writes=0 c051_writes=0"),
       "inhibit yield touched screen/C051:\n" + r.log)

    # 3. Graphics or inhibit already active at entry: no draw at all.
    r = run_crtblank(tmp, sim, "crt_entry_graphics", ["-n", "-m", "-c"],
                     extra=["--poke", "0xC01A:0x00"])
    ck(r.rc == 0 and r.out == "",
       "entry graphics must exit 0 with empty stdout: rc=%d out=%r" %
       (r.rc, r.out))
    ck(log_has(r, "screen_writes=0 c051_writes=0"),
       "entry graphics touched screen/C051:\n" + r.log)

    # 4. Normal text-mode saver still draws and keyboard-wakes with text
    #    restore (second clear + awake marker).
    r = run_crtblank(tmp, sim, "crt_text_key_wake", ["-n", "-m", "-c"],
                     extra=["--poke", "0xC01A:0x80",
                            "--poll-at", "2:ready:0x01"])
    ck(r.rc == 0, "crtblank text key wake rc=%d stderr=%r" %
       (r.rc, r.stderr))
    ck(r.out.count(frame_clear) == 2 and "@A" in r.out and
       "crtblank: awake" in r.out,
       "text key wake output=%r" % r.out)
    ck(log_has(r, "poll n=2 mask=0x01") and
       log_has(r, "result=ready:0x01"),
       "text key wake poll missing:\n" + r.log)
    ck(log_has(r, "screen_writes=0 c051_writes=0"),
       "text key wake touched screen/C051:\n" + r.log)

    # 5. Default blank mode (no glyph/clock) still blanks and wakes in text.
    r = run_crtblank(tmp, sim, "crt_blank_key_wake", ["-n"],
                     extra=["--poke", "0xC01A:0x80",
                            "--poll-at", "2:ready:0x01"])
    ck(r.rc == 0 and r.out.count(frame_clear) == 2 and
       "crtblank: awake" in r.out,
       "default blank key wake rc/out=%d %r" % (r.rc, r.out))
    ck(log_has(r, "screen_writes=0 c051_writes=0"),
       "default blank wake touched screen/C051:\n" + r.log)

    # --- mshwrap: $C01A graphics guard vs text ----------------------------
    for tag, rd in [("msh_text_80", 0x80), ("msh_text_a0", 0xA0)]:
        r = run_msh(tmp, sim, tag, rdtext=rd)
        expect_blank(r, tag)
        ck(log_has(r, "poll n=2 mask=0x09"),
           "%s: timeout poll missing" % tag)
        checks += 1
    for tag, rd in [("msh_gfx_00", 0x00), ("msh_gfx_7f", 0x7F)]:
        r = run_msh(tmp, sim, tag, rdtext=rd)
        expect_no_blank(r, tag)
        ck(log_has(r, "poll n=3 mask=0x09 deadline=") and
           log_has(r, "result=eof:0x01"),
           "%s: expected deferred timeout then EOF:\n%s" % (tag, r.log))
        checks += 1

    # --- mshwrap: inhibit manual / live / stale / malformed ---------------
    for tag, inh in [("msh_manual_empty", b""),
                     ("msh_manual_ws", b" \t\r\n"),
                     ("msh_manual_hb_cr", b"\x8d"),
                     ("msh_manual_hb_blank_cr", b"\xa0\x8d")]:
        r = run_msh(tmp, sim, tag, inh=inh)
        expect_no_blank(r, tag)
        ck(not log_has(r, "unlink name=CRTBLANK.INHIBIT result=ok") and
           not any("signo=0" in l for l in r.log.splitlines()),
           "%s: manual inhibit must not unlink/probe:\n%s" % (tag, r.log))
        ck(log_has(r, "open name=CRTBLANK.INHIBIT fd=4 access=0x83 result=ok"),
           "%s: inhibit file not opened:\n%s" % (tag, r.log))
        checks += 1

    live_cases = [
        ("msh_live_lf", b"42\n", "42:0", "result=ok"),
        ("msh_live_cr", b"42\r", "42:0", "result=ok"),
        ("msh_live_8d", b"42\x8d", "42:0", "result=ok"),
        ("msh_live_hb_cr", b"\xb4\xb2\x8d", "42:0", "result=ok"),
        ("msh_live_hb_lf", b"\xb4\xb2\x8a", "42:0", "result=ok"),
        ("msh_live_eperm", b"42\n", "42:0xF1", "result=err=0xF1"),
        ("msh_live_inval", b"42\n", "42:0xE1", "result=err=0xE1"),
        ("msh_live_other", b"42\n", "42:0x45", "result=err=0x45"),
    ]
    for tag, inh, rule, want in live_cases:
        r = run_msh(tmp, sim, tag, inh=inh, kill_rules=(rule,))
        expect_no_blank(r, tag)
        ck(not log_has(r, "unlink name=CRTBLANK.INHIBIT result=ok"),
           "%s: live inhibit file must survive:\n%s" % (tag, r.log))
        ck(log_has(r, "kill pid=42 signo=0 " + want),
           "%s: kill probe missing (%s):\n%s" % (tag, want, r.log))
        checks += 1

    stale_cases = [
        ("msh_stale_lf", b"42\n"),
        ("msh_stale_cr", b"42\r"),
        ("msh_stale_8d", b"42\x8d"),
        ("msh_stale_hb_cr", b"\xb4\xb2\x8d"),
    ]
    for tag, inh in stale_cases:
        r = run_msh(tmp, sim, tag, inh=inh)
        expect_blank(r, tag, allow_unlink=True)
        ck(log_has(r, "kill pid=42 signo=0 result=err=0xE7"),
           "%s: stale kill err missing:\n%s" % (tag, r.log))
        ck(log_has(r, "unlink name=CRTBLANK.INHIBIT result=ok"),
           "%s: stale unlink missing:\n%s" % (tag, r.log))
        ik = log_index(r, "kill pid=42 signo=0 result=err=0xE7")
        iu = log_index(r, "unlink name=CRTBLANK.INHIBIT result=ok")
        isp = log_index(r, "spawn pid=3 path=/bin/crtblank")
        ck(0 <= ik < iu < isp,
           "%s: expected kill < unlink < spawn, got %d %d %d" %
           (tag, ik, iu, isp))
        checks += 1

    bad_cases = [
        ("msh_malformed", b"abc", None),
        ("msh_overlong", b" " * 31 + b"42\n", None),
        ("msh_overlong_33", b" " * 33, None),
        ("msh_read_error", b"42\n", 0x45),
    ]
    for tag, inh, err in bad_cases:
        r = run_msh(tmp, sim, tag, inh=inh, inh_error=err)
        expect_blank(r, tag, allow_unlink=True)
        ck(not any("signo=0" in l for l in r.log.splitlines()),
           "%s: malformed/oversize must not probe kill:\n%s" % (tag, r.log))
        ck(log_has(r, "unlink name=CRTBLANK.INHIBIT result=ok"),
           "%s: malformed/oversize unlink missing:\n%s" % (tag, r.log))
        iu = log_index(r, "unlink name=CRTBLANK.INHIBIT result=ok")
        isp = log_index(r, "spawn pid=3 path=/bin/crtblank")
        ck(0 <= iu < isp, "%s: expected unlink < spawn" % tag)
        if err is not None:
            ck(log_has(r, "read fd=4 name=CRTBLANK.INHIBIT req=33 result=err=0x45"),
               "%s: read error log missing:\n%s" % (tag, r.log))
        checks += 1

    # --- mshwrap: SIGUSR1 keepalive resets the idle clock -----------------
    ctl = run_msh(tmp, sim, "msh_keepalive_ctl")
    expect_blank(ctl, "msh_keepalive_ctl")
    ctl_tick = spawn_tick(ctl)
    ctl_deadline = poll_deadline(ctl, 2)
    ck(ctl_tick < 100 and ctl_deadline < 100,
       "control blank not due at first expiry: tick=%d deadline=%d" %
       (ctl_tick, ctl_deadline))
    checks += 1

    ka = run_msh(tmp, sim, "msh_keepalive_usr1",
                 poll_at=["1:ready:0x08", "2:usr1:59", "4:eof:0x01"])
    expect_blank(ka, "msh_keepalive_usr1")
    ck(log_has(ka, "signal signo=10 action=2 old=0 result=ok"),
       "SIGUSR1 handler registration missing:\n" + ka.log)
    ck(log_has(ka, "poll n=2 mask=0x09 deadline=62 tick=59 result=intr:sig=10"),
       "SIGUSR1 interrupt poll missing:\n" + ka.log)
    ck(log_has(ka, "sigpend signo=10 result=ok"),
       "SIGUSR1 dispatch/sigpend missing:\n" + ka.log)
    ka_tick = spawn_tick(ka)
    ka_deadline = poll_deadline(ka, 3)
    ck(ka_deadline > ctl_deadline + 40,
       "SIGUSR1 did not extend deadline: ctl=%d ka=%d" %
       (ctl_deadline, ka_deadline))
    ck(ka_tick >= ctl_tick + 50 and ka_tick > 100,
       "SIGUSR1 did not defer blank ~60 ticks: ctl=%d ka=%d" %
       (ctl_tick, ka_tick))
    ip = log_index(ka, "poll n=2 mask=0x09")
    isig = log_index(ka, "sigpend signo=10 result=ok")
    ito = log_index(ka, "poll n=3 mask=0x09")
    isp = log_index(ka, "spawn pid=3 path=/bin/crtblank")
    ie = log_index(ka, "poll n=4 mask=0x09")
    ck(0 <= ip < isig < ito < isp < ie,
       "SIGUSR1 order wrong: %d %d %d %d %d" % (ip, isig, ito, isp, ie))
    ck(log_has(ka, "poll n=4 mask=0x09") and
       log_has(ka, "result=eof:0x01"),
       "keepalive EOF poll missing:\n" + ka.log)
    ck(ka.out.count("msh$ ") == 2, "keepalive prompt redraw missing")
    checks += 5

    for path in (CRT_BIN, MSH_BIN):
        data = open(path, "rb").read()
        print("check-crtblank-modemu: %s size=%d sha256=%s" %
              (os.path.basename(path), len(data),
               hashlib.sha256(data).hexdigest()))
    print("check-crtblank-modemu: compiled-guest PASS (%d checks)" % checks)
    return checks


def run_legacy_modemu():
    if not (os.path.exists(CL65) and os.path.exists(EMU)):
        print("check-crtblank-modemu: legacy modifier check unavailable "
              "(cc65/a2emu65 not found)")
        return 0
    with tempfile.TemporaryDirectory() as tmp:
        src = os.path.join(tmp, "guest.c")
        binf = os.path.join(tmp, "guest.bin")
        open(src, "w").write(GUEST_C)
        r = subprocess.run(
            [CL65, "-t", "none", "--cpu", "65C02", "-Oirs",
             "-I", os.path.join(ROOT, "apps/maux"),
             "--start-addr", "0x0800", "-o", binf, src],
            capture_output=True, text=True, timeout=120)
        if r.returncode or not os.path.exists(binf):
            print("check-crtblank-modemu: FAIL cc65 build\n" + r.stderr[-2000:])
            return 1
        r = subprocess.run(
            [EMU, "--load", f"main:0x0800:{binf}", "--pc", "0x0800",
             "--max-cycles", "2000000", "--dump", "main:0x0200:16"],
            capture_output=True, text=True, timeout=60)
        m = re.search(r"(?m)^main:\$0200:((?: [0-9A-F]{2})+)", r.stdout)
        if not m:
            print("check-crtblank-modemu: FAIL no dump\n" +
                  (r.stdout + r.stderr)[-2000:])
            return 1
        got = [int(x, 16) for x in m.group(1).split()]
        print(f"check-crtblank-modemu: result bytes {got}")
        if got[:len(EXPECTED)] != EXPECTED:
            print(f"check-crtblank-modemu: FAIL expected {EXPECTED}")
            return 1
    print("check-crtblank-modemu: legacy modifier PASS")
    return 0


def main():
    with tempfile.TemporaryDirectory() as tmp:
        try:
            run_compiled_guest_tests(tmp)
        except TestFail as e:
            print("check-crtblank-modemu: FAIL " + str(e))
            return 1
        except subprocess.TimeoutExpired as e:
            print("check-crtblank-modemu: FAIL timeout: %s" % e)
            return 1
    return run_legacy_modemu()


if __name__ == "__main__":
    sys.exit(main())

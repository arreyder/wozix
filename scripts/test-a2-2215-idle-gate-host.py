#!/usr/bin/env python3
"""A2-2370/A2-2969: pure-HOST regression for the A2-2215 idle gate.

The idle gate must derive IDLE_PROC bounds, POLL_SYSCALL and TIMER_ISR_MB
from the direct-kernel Merlin listing.  A2-2218's +5-byte MAIN_IRQ_SHIM
fix shifted IDLE_PROC $A2AE->$A2B3 and POLL_SYSCALL $407E->$4083; stale
hard-coded addresses silently counted zero polls and under-reported idle
occupancy (63.9% instead of 85.3% on current main).

A2-2969 extends the HOST ratchet to the session acceptance floor: >=85%
idle and 0 spinning daemons for 0-user, serial and active-telnet sessions,
with lower-idle/spinning-daemon negative controls and static checks that the
gate, direct-workstation wiring and inetd backoff retain the floor.

Runs with `python3 -I -B`; missing/ambiguous symbols fail closed (exit 2
in the gate), never PASS or SKIP.  0 MAME boots, 0 guest bytes.
"""
import ast
import importlib.util
import os
import re
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GATE = os.path.join(ROOT, "scripts", "check-a2-2215-idle-sim.py")
MODNAME = "check_a2_2215_idle_sim"

spec = importlib.util.spec_from_file_location(MODNAME, GATE)
if spec is None or spec.loader is None:
    sys.exit("test-a2-2215-idle-gate-host: cannot load gate")
gate = importlib.util.module_from_spec(spec)
sys.modules[MODNAME] = gate
spec.loader.exec_module(gate)

checks = 0
failed = []


def ck(ok, what, detail=""):
    global checks
    checks += 1
    print("  %s %s%s" % ("ok  " if ok else "FAIL", what,
                         "" if not detail else ": " + str(detail)))
    if not ok:
        failed.append(what)


def listing_text(idle_lo, idle_hi, poll, mb):
    return "\n".join([
        "   IDLE_PROC_LEN = ozunid_962-IDLE_PROC",
        "   IDLE_PROC =   $%04X" % idle_lo,
        "   ozunid_962 =   $%04X" % idle_hi,
        "   POLL_SYSCALL =   $%04X" % poll,
        "   TIMER_ISR_MB =   $%04X" % mb,
    ]) + "\n"


with tempfile.TemporaryDirectory(prefix="a2-2370-idle-gate-") as td:
    old = os.path.join(td, "old.lst")
    with open(old, "w") as f:
        f.write(listing_text(0xA2AE, 0xA2CE, 0x407E, 0x2C03))
    sym = gate.parse_idle_symbols(old)
    ck((sym["IDLE_PROC"], sym["IDLE_PROC_END"], sym["POLL_SYSCALL"],
        sym["poll_addr"], sym["mb_addr"]) ==
       (0xA2AE, 0xA2CE, 0x407E, "407E", "2C06"),
       "old layout resolves IDLE_PROC $A2AE-$A2CE / POLL $407E / MB 2C06", sym)

    new = os.path.join(td, "new.lst")
    with open(new, "w") as f:
        f.write(listing_text(0xA2B3, 0xA2D3, 0x4083, 0x2C03))
    sym = gate.parse_idle_symbols(new)
    ck((sym["IDLE_PROC"], sym["IDLE_PROC_END"], sym["POLL_SYSCALL"],
        sym["poll_addr"], sym["mb_addr"]) ==
       (0xA2B3, 0xA2D3, 0x4083, "4083", "2C06"),
       "A2-2218 +5 layout resolves shifted IDLE_PROC/POLL", sym)

    prof = os.path.join(td, "idle.prof")
    with open(prof, "w") as f:
        f.write("u A2B3 90\nu A2D3 10\nk 2C03 10\n")
    occ = gate.occupancy(prof, sym["IDLE_PROC"], sym["IDLE_PROC_END"])
    ck(occ == {"total": 110, "idle": 90,
               "by_context": {"u": 100, "k": 10}},
       "occupancy counts shifted IDLE_PROC and excludes IDLE_PROC_END", occ)

    runlog = os.path.join(td, "idle.run")
    with open(runlog, "w") as f:
        f.write("COUNT poll 12\nCOUNT mb 60\n")
    ck(gate.read_counts(runlog) == {"poll": 12, "mb": 60},
       "count parser reads poll/mb")

    def expect_value_error(text, label):
        path = os.path.join(td, label + ".lst")
        with open(path, "w") as f:
            f.write(text)
        try:
            gate.parse_idle_symbols(path)
        except ValueError:
            return True
        return False

    base = listing_text(0xA2B3, 0xA2D3, 0x4083, 0x2C03)
    ck(expect_value_error(base.replace("IDLE_PROC =", "NOT_IDLE ="),
                          "missing_idle"),
       "missing IDLE_PROC fails closed")
    ck(expect_value_error(base.replace("POLL_SYSCALL =", "NOT_POLL ="),
                          "missing_poll"),
       "missing POLL_SYSCALL fails closed")
    ck(expect_value_error(base.replace("IDLE_PROC_LEN", "IDLE_LEN"),
                          "missing_bounds"),
       "missing IDLE_PROC_LEN fails closed")
    ck(expect_value_error(listing_text(0xA2B3, 0xA2F4, 0x4083, 0x2C03),
                          "bad_range"),
       "oversized/wrapped IDLE_PROC range fails closed")

    missing_json = os.path.join(td, "missing.json")
    cp = subprocess.run(
        [sys.executable, "-I", "-B", GATE,
         "--sim", sys.executable, "--sp", new, "--image", new,
         "--listing", os.path.join(td, "nope.lst"), "--out", td,
         "--json", missing_json],
        capture_output=True, timeout=30)
    ck(cp.returncode == 2 and not os.path.exists(missing_json),
       "CLI missing listing exits 2 and writes no PASS JSON", cp.returncode)

# --- A2-2969: session idle/spinning-daemon ratchets -------------------------
# Pure-HOST ratchet for the permanent acceptance floor: >=85% idle cycles and
# zero spinning daemons at a settled prompt for 0-user, serial-SSC and
# active-telnet sessions.  The profiles and guest ps snapshots are fixtures;
# the gate's own occupancy/count parsers compute the verdict, and static
# checks pin the real gate default, direct-workstation wiring and inetd
# backoff constants so a weakened threshold or polling loop fails here.
IDLE_FLOOR_MIN = 0.85
POLL_MAX_CEIL = 20.0
DAEMON_NAMES = frozenset({
    "init", "[init]", "msh", "mshwrap", "getty", "inetd", "netd",
    "pppnetd", "httpd", "gopherd", "telnetd", "login",
})
IDLE_COMMANDS = frozenset({"[idle]", "idle"})


def gate_arg_defaults(path):
    """Extract add_argument defaults from the gate source."""
    with open(path, encoding="utf-8") as f:
        tree = ast.parse(f.read(), filename=path)
    defaults = {}
    for node in ast.walk(tree):
        if not (isinstance(node, ast.Call)
                and isinstance(node.func, ast.Attribute)
                and node.func.attr == "add_argument"):
            continue
        opts = [a.value for a in node.args
                if isinstance(a, ast.Constant) and isinstance(a.value, str)]
        for kw in node.keywords:
            if kw.arg == "default" and isinstance(kw.value, ast.Constant):
                for opt in opts:
                    defaults[opt] = kw.value.value
    return defaults


def parse_ps(text):
    """Parse guest `ps` snapshots (PID S BANK PPID [NI] COMMAND)."""
    rows = []
    ni = 0
    for line in text.splitlines():
        fields = line.split()
        if not fields:
            continue
        if fields[:1] == ["PID"]:
            ni = 1 if "NI" in fields else 0
            continue
        if not fields[0].isdigit() or len(fields[1]) != 1:
            continue
        cmd_at = 4 + ni
        if len(fields) <= cmd_at:
            continue
        rows.append({
            "pid": int(fields[0]),
            "state": fields[1].upper(),
            "bank": fields[2],
            "ppid": int(fields[3]),
            "command": " ".join(fields[cmd_at:]),
        })
    return rows


def cmd_base(command):
    first = command.split()[0] if command.split() else ""
    return first.rsplit("/", 1)[-1]


def spinning_daemons(rows):
    """Daemon rows in guest state R (runnable/spinning at an idle prompt)."""
    return [r for r in rows
            if r["state"] == "R" and cmd_base(r["command"]) in DAEMON_NAMES]


def runnable_non_idle(rows):
    return [r for r in rows
            if r["state"] == "R"
            and cmd_base(r["command"]) not in IDLE_COMMANDS]


def session_verdict(rows, occ, counts, idle_floor, poll_max):
    total = occ["total"] if occ else 0
    idle_frac = occ["idle"] / float(total) if total else 0.0
    window_s = counts.get("mb", 0) / float(gate.BOOT_TICKS)
    poll_rate = counts.get("poll", 0) / window_s if window_s else 0.0
    spin = spinning_daemons(rows)
    runnable = runnable_non_idle(rows)
    return {
        "idle_fraction": idle_frac,
        "spinning_daemons": len(spin),
        "runnable_non_idle": len(runnable),
        "poll_per_s": poll_rate,
        "pass": (idle_frac >= idle_floor
                 and poll_rate <= poll_max
                 and not spin and not runnable),
    }


def run_session_fixture(td, name, idle, kernel, active, poll, ps_text,
                        idle_floor, poll_max):
    prof = os.path.join(td, "session-%s.prof" % name)
    with open(prof, "w") as f:
        f.write("u %04X %d\nk %s %d\nu 4000 %d\n"
                % (sym["IDLE_PROC"], idle, sym["mb_addr"], kernel, active))
    runlog = os.path.join(td, "session-%s.run" % name)
    with open(runlog, "w") as f:
        f.write("COUNT poll %d\nCOUNT mb 600\n" % poll)
    occ = gate.occupancy(prof, sym["IDLE_PROC"], sym["IDLE_PROC_END"])
    counts = gate.read_counts(runlog)
    rows = parse_ps(ps_text)
    return rows, occ, counts, session_verdict(
        rows, occ, counts, idle_floor, poll_max)


defaults = gate_arg_defaults(GATE)
idle_floor = defaults.get("--idle-floor")
poll_max = defaults.get("--poll-max")
ck(isinstance(idle_floor, (int, float)) and idle_floor >= IDLE_FLOOR_MIN,
   "gate --idle-floor default >= 85%", idle_floor)
ck(isinstance(poll_max, (int, float)) and poll_max <= POLL_MAX_CEIL,
   "gate --poll-max default <= 20/s", poll_max)
with open(GATE, encoding="utf-8") as f:
    gate_src = f.read()
ck(bool(re.search(r"ok_idle\s*=\s*idle_frac\s*>=\s*args\.idle_floor",
                  gate_src))
   and bool(re.search(r"ok_poll\s*=\s*poll_rate\s*<=\s*args\.poll_max",
                      gate_src)),
   "gate verdict uses idle_floor and poll_max thresholds")

with open(os.path.join(ROOT, "scripts", "test-direct-workstation.sh"),
          encoding="utf-8") as f:
    dw_src = f.read()
ck("check-a2-2215-idle-sim.py" in dw_src
   and '--out "$W/idle-a2-2215"' in dw_src,
   "direct stage_ksock wires 0-user idle gate")
ck(all(f"--users {u}" in dw_src
       and f'--out "$W/idle-a2-2430-u{u}"' in dw_src for u in (1, 2, 4))
   and "--w5100-type" in gate_src and "a2_typist" in gate_src,
   "direct stage_ksock wires active-telnet idle sessions 1/2/4")
with open(os.path.join(ROOT, "scripts", "check-direct-workstation.py"),
          encoding="utf-8") as f:
    cw_src = f.read()
ck("getty -1 -h &" in cw_src and "--ssc-in" in cw_src
   and "the serial session" in cw_src,
   "serial SSC getty session harness exercised in direct workstation")
with open(os.path.join(ROOT, "apps", "maux", "inetd.c"),
          encoding="utf-8") as f:
    inetd_src = f.read()

def inetd_const(name):
    m = re.search(r"#define\s+%s\s+(\d+)" % name, inetd_src)
    return int(m.group(1)) if m else None

# A2-2965: the in-session cadence has three stages keyed on the last traffic:
# FAST for a bounded window, then MID, then IDLE.  A settled session must reach
# the MID/IDLE floors, so FAST may not be permanent and no stage may be 0.
# A2-4052/A2-4115: the settled quiet tier is 15 ticks (250 ms worst
# first-keystroke wait) to keep interactive telnet echo responsive within the
# A2-2430 idle/poll floor; keep IDLE strictly above MID and at least 15 ticks
# so the active-telnet daemon still cannot spin.
listen_t = inetd_const("INETD_LISTEN_POLL_TICKS")
fast_t = inetd_const("INETD_SESSION_FAST_TICKS")
fast_span = inetd_const("INETD_SESSION_ACTIVE_TICKS")
mid_t = inetd_const("INETD_SESSION_MID_TICKS")
mid_span = inetd_const("INETD_SESSION_MID_SPAN_TICKS")
idle_t = inetd_const("INETD_SESSION_IDLE_TICKS")
ck((None not in (listen_t, fast_t, fast_span, mid_t, mid_span, idle_t)
    and listen_t >= 12 and fast_t >= 2 and fast_span <= 120
    and mid_t >= 6 and fast_span < mid_span <= 600
    and idle_t >= 15 and idle_t > mid_t),
   "inetd backoff constants keep active-telnet daemon from spinning",
   "listen=%s fast=%s/%s mid=%s/%s idle=%s"
   % (listen_t, fast_t, fast_span, mid_t, mid_span, idle_t))
ck(re.search(r"since\s*<\s*INETD_SESSION_ACTIVE_TICKS\s*\?\s*INETD_SESSION_FAST_TICKS"
             r"\s*:\s*since\s*<\s*INETD_SESSION_MID_SPAN_TICKS\s*"
             r"\?\s*INETD_SESSION_MID_TICKS\s*:\s*INETD_SESSION_IDLE_TICKS",
             inetd_src) is not None,
   "inetd session wait selects the stage by time since traffic")

PS_0_USER = """ PID S BANK PPID  NI COMMAND
   1 S   01    0   0 [init]
   2 R   02    0   0 [idle]
   3 S   03    1   0 /bin/msh
   4 S   04    1   0 /bin/msh.real
   5 S   05    1   0 /bin/getty -s 2 9600 8n1
   6 S   06    1   0 /bin/inetd
"""
PS_SERIAL = """ PID S BANK PPID COMMAND
   1 S   01    0 [init]
   2 R   02    0 [idle]
   3 S   03    1 /bin/msh
   4 S   04    1 /bin/msh.real
   5 S   05    1 /bin/getty -1 -h
   6 S   06    1 /bin/msh.real
   7 S   07    1 /bin/inetd
"""
PS_TELNET = """ PID S BANK PPID  NI COMMAND
   1 S   01    0   0 [init]
   2 R   02    0   0 [idle]
   3 S   03    1   0 /bin/msh
   4 S   04    1   0 /bin/msh.real
   5 S   05    1   0 /bin/getty -s 2 9600 8n1
   6 S   06    1   0 /bin/inetd
   7 S   07    1   0 /bin/msh.real
   8 S   08    1   0 /bin/netd
"""
SESSION_CASES = (
    ("0-user", 880, 80, 40, 80, PS_0_USER),
    ("serial", 850, 110, 40, 100, PS_SERIAL),
    ("active-telnet", 860, 100, 40, 120, PS_TELNET),
)
with tempfile.TemporaryDirectory(prefix="a2-2969-idle-ratchet-") as td:
    for name, idle, kernel, active, poll, ps_text in SESSION_CASES:
        rows, occ, counts, verdict = run_session_fixture(
            td, name, idle, kernel, active, poll, ps_text,
            idle_floor, poll_max)
        ck(verdict["pass"] and verdict["idle_fraction"] >= IDLE_FLOOR_MIN,
           "%s session: idle %.1f%% >= 85%%" %
           (name, 100 * verdict["idle_fraction"]),
           "%d/%d cycles, poll %.1f/s" %
           (occ["idle"], occ["total"], verdict["poll_per_s"]))
        ck(verdict["spinning_daemons"] == 0
           and verdict["runnable_non_idle"] == 0,
           "%s session: 0 spinning daemons" % name,
           "daemons=%d runnable_non_idle=%d" %
           (verdict["spinning_daemons"], verdict["runnable_non_idle"]))

    # Negative controls: below-floor idle and an R-state daemon must fail.
    v_low = run_session_fixture(
        td, "low-idle", 840, 120, 40, 80, PS_0_USER,
        idle_floor, poll_max)[3]
    ck(not v_low["pass"] and v_low["idle_fraction"] < IDLE_FLOOR_MIN,
       "negative control: 84% idle fails the 85% floor",
       "%.3f" % v_low["idle_fraction"])
    PS_SPIN = PS_TELNET.replace("   6 S   06    1   0 /bin/inetd",
                                "   6 R   06    1   0 /bin/inetd")
    v_spin = run_session_fixture(
        td, "spin-daemon", 860, 100, 40, 120, PS_SPIN,
        idle_floor, poll_max)[3]
    ck(not v_spin["pass"] and v_spin["spinning_daemons"] == 1,
       "negative control: R-state inetd counts as a spinning daemon",
       v_spin["spinning_daemons"])

print("test-a2-2215-idle-gate-host: PASS=%d FAIL=%d"
      % (checks - len(failed), len(failed)))
if failed:
    for name in failed:
        print("  failed: " + name)
    sys.exit(1)
sys.exit(0)

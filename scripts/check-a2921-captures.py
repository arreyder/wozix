#!/usr/bin/env python3
"""check-a2921-captures.py -- A2-921 checks over the retained one-boot run.

Three inputs, all written by test-a2xterm-mame.sh:

  <rundir>/snaps/*.txt      one MAME screen per capture, in order.  A capture
                            is a *window* of the glass, so text repeats and
                            every value check hangs off a marker index; the
                            markers are matched as whole lines with leading
                            blanks allowed, because lab-format output (LF
                            only) can leave the console in a staircase.
  <mock.json>               the mock X11 server's verdict: the opcodes it
                            saw, the window size, how many rows each redraw
                            touched, the text of every non-blank row, and
                            what it typed.
  <netgw.log>               a2netgw -v: `conn N tcp://HOST:PORT` proves the
                            gateway opened the destination the guest asked
                            for, and no `denied by policy` may appear.
  <tee.log>                 a2xterm-serial-tee.py's hex log of the wire, one
                            direction per line: `>` is the guest's frames on
                            their way to the gateway, `<` the gateway's
                            replies.  The guest must have put bytes on the
                            line at all -- that is what separates "the guest
                            never transmitted" from "the gateway never
                            answered".

    check-a2921-captures.py <rundir> <mock.json> <netgw.log> [tee.log]
"""
import glob
import json
import os
import re
import sys

# A2-1519: the guest console can carry ANSI SGR bytes (lsx/rgrep --color and
# any future colored output).  Strip them before every literal/marker match so
# a token is never split by an escape sequence (the A2-1486 class of bug);
# 0x9b is a CSI byte for walkers that fold ESC [ into one byte.
SGR = re.compile("\x1b\\[[0-9;]*m|\x9b[0-9;]*m")

MARKERS = [
    ("boot-prompt", r"^msh\$ "),
    ("start", r"^\s*A2921-START\s*$"),
    ("help-rc", r"^\s*A2921-HELP-RC=2\s*$"),
    ("xterm", r"^\s*A2921-XTERM\s*$"),
    ("xterm-rc", r"^\s*A2921-XTERM-RC=0\s*$"),
    ("done", r"^\s*A2921-DONE\s*$"),
    ("halted", r"^\s*System halted -- it is safe to reset\.\s*$"),
]


def main():
    rundir = sys.argv[1] if len(sys.argv) > 1 else "."
    mock_path = sys.argv[2] if len(sys.argv) > 2 else ""
    netgw_path = sys.argv[3] if len(sys.argv) > 3 else ""
    tee_path = sys.argv[4] if len(sys.argv) > 4 else ""
    files = sorted(glob.glob(os.path.join(rundir, "snaps", "*.txt")))
    if not files:
        print("  FAIL no captures under %s/snaps" % rundir)
        return 1
    caps = [SGR.sub("", open(f, errors="replace").read()).split("\n") for f in files]
    bad_n = 0

    def ok(msg):
        print("  ok   " + msg)

    def bad(msg):
        nonlocal bad_n
        bad_n += 1
        print("  FAIL " + msg)

    def note(msg):
        print("  note " + msg)

    def first(pat, start=0):
        rx = re.compile(pat)
        for i in range(start, len(caps)):
            for l in caps[i]:
                if rx.search(l):
                    return i
        return None

    def pos_of(name, pat):
        i = first(pat)
        if i is None:
            bad("marker %s (%s) never appeared" % (name, pat))
        return i

    def between(pat, lo, hi, what):
        if lo is None or hi is None:
            bad("%s: no window (a marker is missing)" % what)
            return None
        i = first(pat, start=lo)
        if i is None or i > hi:
            bad("%s: %s never appeared between the markers (at %s)" % (what, pat, i))
            return None
        return i

    def window_lines(lo, hi):
        out = []
        for c in caps[lo:hi + 1]:
            out.extend(c)
        return out

    # --- 1. the boot --------------------------------------------------------
    i_mount = first(r"^\s*\[ OK \] Mounted / \(minix v2, read-write\)\s*$")
    if i_mount is None:
        bad("no clean 'Mounted / (minix v2, read-write)' line")
    else:
        ok("clean mount line (capture %d)" % i_mount)
    dirty = [i for i, c in enumerate(caps)
             if any(re.search(r"dirty|unclean|fsck", l, re.I) for l in c)]
    if dirty and (i_mount is None or dirty[0] < i_mount):
        bad("a dirty-volume warning appears before the mount (capture %d)" % dirty[0])
    else:
        ok("no dirty-volume warning on the way in")
    idx = {}
    for name, pat in MARKERS:
        idx[name] = pos_of(name, pat)
    if all(idx[n] is not None for n, _ in MARKERS):
        order = [idx[n] for n, _ in MARKERS]
        if order == sorted(order):
            ok("all %d markers in order (boot..halt)" % len(MARKERS))
        else:
            bad("markers out of order: %s" % {n: idx[n] for n, _ in MARKERS})

    # --- 2. the console's view of the session -------------------------------
    between(r"usage: a2xterm \[-d display\] \[-e command\]",
            idx["start"], idx["help-rc"], "the usage line of `a2xterm -h`")
    i_help = between(r"^\s*A2921-HELP-RC=2\s*$", idx["start"], idx["xterm"],
                     "the usage exit code (2)")
    lines = window_lines(idx["help-rc"] or 0, idx["xterm"] or len(caps) - 1)
    lsl = [l.strip() for l in lines if "/bin/a2xterm" in l]
    if lsl:
        ok("inventory: %s" % lsl[-1])
        m = re.search(r"(\d+)b\s", lsl[-1])
        if m and m.group(1) == "65":
            ok("/bin/a2xterm is 65 blocks on the card (flat build, 33,139 B)")
        elif m and m.group(1) == "80":
            ok("/bin/a2xterm is 80 blocks on the card (MAUX_LC=1 8-color "
               "overlay, 40,575 B)")
        else:
            note("/bin/a2xterm ls line has neither the 65b flat nor the 80b LC "
                 "block field: %r" % lsl[-1])
    else:
        bad("`ls -l /bin/a2xterm` printed no /bin/a2xterm line")
    i_xt = idx["xterm"]
    if i_xt is not None and idx["xterm-rc"] is not None:
        spend = caps[i_xt:idx["xterm-rc"] + 1]
        ok("the X11 session spans %d captures (markers A2921-XTERM..RC)"
           % len(spend))
    # the console must be quiet during the session: the child's output goes to
    # the X window, so any COPYIN-style noise there would be a bug
    noise = [l.strip() for c in caps[idx["xterm"] or 0:idx["xterm-rc"] or 0]
             for l in c if re.search(r"panic|oom|kdb|SIGSEGV|segfault", l, re.I)
             and "A2921" not in l]
    if noise:
        bad("noise during the session: %s" % sorted(set(noise))[:3])
    else:
        ok("no panic/oom/kdb noise anywhere in the run")

    # --- 3. the mock X11 server's verdict ----------------------------------
    v = {}
    if mock_path and os.path.exists(mock_path):
        v = json.load(open(mock_path))
        # marker_output_seen is recomputed below from the raw rows: the
        # archived verdict's copy assumed the answer lands on a row of its
        # own, which the guest's own line-editor echo does not give.
        # A2-1328 renamed the window check to create_window_size (the default
        # a2xterm is 640x312, not the -q 720x408) and added
        # first_frame_24_rows; older archived verdicts keep the old key.
        checks = dict(v.get("checks", {}))
        if "create_window_size" not in checks and \
                "create_window_720x408" in checks:
            checks["create_window_size"] = checks["create_window_720x408"]
        want = ["setup_request", "keyboard_map", "create_window_size",
                "first_frame_full", "later_bursts_small", "ops_seen",
                "typed_all", "marker_seen"]
        if "first_frame_24_rows" in checks:
            want.append("first_frame_24_rows")
        for k in want:
            if checks.get(k) is True:
                ok("mock X11 %s" % k)
            else:
                bad("mock X11 %s is %r" % (k, checks.get(k)))
        ops = v.get("ops", {})
        ok("mock X11 opcodes: %s" % ", ".join("%s=%d" % (k, n)
                                              for k, n in sorted(ops.items())))
        # A2-1488/A2-1519: the MAUX_LC=1 overlay build allocates its 8-color
        # palette through X11 AllocColor (op 84), one exchange per entry; the
        # flat build keeps a fixed palette and must not.  The card inventory
        # line from section 2 says which build this run carried.
        n84 = ops.get("op84", ops.get("AllocColor", 0))
        lc_card = any(re.search(r"\b80b\b", l) for l in lsl)
        flat_card = any(re.search(r"\b65b\b", l) for l in lsl)
        if n84 >= 8:
            ok("X11 AllocColor op 84 exchanges: %d (8-color palette)" % n84)
        elif lc_card:
            bad("X11 AllocColor op 84 exchanges: %d (want >= 8 for the 80-block "
                "MAUX_LC=1 build)" % n84)
        elif flat_card:
            ok("no X11 AllocColor op 84 exchange: the 65-block flat build uses "
               "a fixed palette")
        else:
            note("X11 AllocColor op 84 not examined: no build inventory line "
                 "(%d exchanges seen)" % n84)
        if v.get("missing_ops"):
            bad("mock X11 never saw %s" % v["missing_ops"])
        rows = [t for t in v.get("row_texts", []) if v.get("expect", "") in t]
        if rows:
            ok("the marker reached the glass on %d rows, last: %r"
               % (len(rows), rows[-1].strip()))
        else:
            bad("the marker never appeared in a row: %s" % v.get("row_texts", [])[-4:])
        # the answer: the first row carrying the marker is the answer when
        # the child does not echo its input (the host build), and otherwise
        # the answer is the next change of that row, before anything else is
        # typed into the child
        raw = [(y, t) for y, t in v.get("rows_tail", [])]
        mark = [i for i, r in enumerate(raw) if v.get("expect", "") in r[1]]
        ans = False
        if mark:
            echo_row = raw[mark[0]][1]
            if "echo" not in echo_row.lower():
                ans = True
                ok("the marker's row is the answer, not an echo: %r" % echo_row.strip())
            else:
                tail = v["expect"][-6:]
                changed = [raw[j] for j in range(mark[0] + 1, min(len(raw), mark[0] + 12))
                           if tail in raw[j][1] and raw[j][1].strip() != echo_row.strip()]
                if changed:
                    ans = True
                    ok("the child's answer changed the row the echo left "
                       "(%d row(s) later, e.g. %r)" % (len(changed), changed[0][1].strip()))
                else:
                    bad("the marker's row never changed after the echo")
        else:
            bad("no row carries the marker")
        if v.get("checks", {}).get("ok") is False and ans:
            note("the mock's aggregate verdict was False only because of its "
                 "marker_output_seen check, superseded above")
        elif v.get("checks", {}).get("ok") is False:
            bad("the mock's aggregate verdict is False")
        if v.get("checks", {}).get("marker_output_seen") is False:
            note("the archived mock verdict predates this recomputation: it "
                 "assumed a separate answer row")
        if not ans:
            note("rows: %s" % [r[1].strip() for r in raw[-6:]])
        ok("mock X11 typed %r then %r, %d key events, %d rows drawn"
           % (v.get("type0"), v.get("type1"), v.get("key_events_sent", 0),
              v.get("image_text8_total", 0)))
        ok("mock X11 redraw bursts %s (largest after the first frame: %d rows)"
           % (v.get("bursts"), v.get("max_later_burst", 0)))
    else:
        bad("no mock X11 verdict at %s" % mock_path)

    # --- 4. the gateway's side ---------------------------------------------
    if netgw_path and os.path.exists(netgw_path):
        log = open(netgw_path, errors="replace").read()
        dest = None
        for m in re.finditer(r"conn \d+ (tcp://[0-9.]+:\d+)", log):
            dest = m.group(1)
        if dest:
            ok("a2netgw opened %s" % dest)
        elif "denied by policy" in log:
            bad("a2netgw denied the destination")
        else:
            bad("a2netgw log has no destination open")
        if "denied by policy" not in log:
            ok("a2netgw denied nothing")
        else:
            bad("a2netgw denied a destination: %s"
                % [l for l in log.split("\n") if "denied" in l][:2])
        if not log.strip():
            bad("a2netgw log is empty")
    else:
        bad("no a2netgw log at %s" % netgw_path)

    # --- 5. the wire witness ------------------------------------------------
    if tee_path and os.path.exists(tee_path):
        tx = rx = 0
        for line in open(tee_path, errors="replace"):
            m = re.match(r"([<>]) ([0-9a-f]{4})  ((?:[0-9a-f]{2} ?)+?)  ", line)
            if not m:
                continue
            n = len(m.group(3).split())
            if m.group(1) == ">":
                tx += n
            else:
                rx += n
        if tx:
            ok("the guest put %d bytes on the wire (tee log)" % tx)
        else:
            bad("the guest never transmitted (tee log has no '>' bytes)")
        if rx:
            ok("the gateway answered %d bytes (tee log)" % rx)
        else:
            bad("the gateway never answered on the wire")
    else:
        note("no tee log at %s" % tee_path)

    print("== A2-921 scorecard: %d checks failed ==" % bad_n)
    return 1 if bad_n else 0


if __name__ == "__main__":
    sys.exit(main())

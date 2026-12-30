#!/usr/bin/env python3
"""A2-1247 (P6.17): default-on SSC getty service, end to end in sim.c.

Boots the workstation card in os/maux/a2boot/test/sim.c (the vrEmu6502
Apple //e harness: no MAME, no Docker) with an SSC in slot 2 -- the
--ssc wire file plus timed --ssc-in peer bytes, the pattern
check-direct-workstation.py uses for its getty session -- and pins:

  * AUTO autostart: banks=64 default card (ENABLE_GETTY=AUTO,
    ENABLE_NETD=NO) banners "press Return" on the wire with nobody
    typing anything; a peer session runs echo, ls /bin, sleep + ^C
    (the shell stays), exit, getty respawns (second banner) and a
    second session answers. Console `service getty status` says
    running.
  * service getty stop/start/status on the console: stopped, then
    started again -- the restarted getty banners and answers.
  * ENABLE_NETD=YES suppresses the autostart: no banner on the wire,
    console status says stopped.
  * AUTO below 8 banks suppresses the autostart (--banks 7), and a
    manual `service getty start` still brings the line up.
  * A2-1252: with the 6551 RX-IRQ enabled by the kernel ttyS0 driver
    (a head(1) read of /dev/ttya0 leaves it in $01/$09 kernel mode)
    and no netd/pppnetd running, getty starts cleanly and never
    writes the polled command $0B (tap-checked); with netd actually
    holding the line (kernel line-lock holder set), plain getty
    refuses and getty -F banners.

usage: check-getty-service-sim.py SIM SPROM CARD WORKDIR ROOT
"""
import os
import shutil
import subprocess
import sys

fails = []


def check(ok, what, detail=""):
    print("  %s %s" % ("ok " if ok else "BAD", what))
    if not ok:
        fails.append(what)
        if detail:
            print("      | " + detail[:600].replace("\n", "\n      | "))


def screen(b):
    return bytes(c & 0x7F for c in b).replace(b"\r", b"\n").decode("latin1")


def stage(sim_card, work, root, name, edits=None):
    """Copy the card, optionally rewriting /etc/rc.conf lines."""
    scratch = os.path.join(work, name + ".hdv")
    boot = os.path.join(work, name + ".boot")
    shutil.copyfile(sim_card, scratch)
    if edits:
        a2m = os.path.join(root, "build/tools/a2minix")
        r = subprocess.run([a2m, "cat", scratch, "/etc/rc.conf"],
                           capture_output=True, check=True)
        lines = r.stdout.decode("latin1").splitlines()
        out = []
        for line in lines:
            done = False
            for key, val in edits.items():
                if line.startswith(key + "="):
                    out.append("%s=%s" % (key, val))
                    done = True
                    break
            if not done:
                out.append(line)
        local = os.path.join(work, name + ".rc.conf")
        with open(local, "w") as f:
            f.write("\n".join(out) + "\n")
        # a2minix put will not overwrite: remove first (the boot sector
        # in `boot` is taken from the staged copy below, after edits).
        subprocess.run([a2m, "rm", scratch, "/etc/rc.conf"],
                       capture_output=True)
        subprocess.run([a2m, "put", scratch, local, "/etc/rc.conf",
                        "--mode", "0644"], check=True, capture_output=True)
    with open(scratch, "rb") as f, open(boot, "wb") as g:
        g.write(f.read(512))
    return scratch, boot


def sim(sim_bin, sprom, scratch, boot, work, name, banks, extra, timeout=1200):
    wire = os.path.join(work, name + ".ssc-out")
    tap = os.path.join(work, name + ".tap")
    args = [sim_bin, boot, sprom, scratch, "--mockingboard",
            "--banks", str(banks), "--settle", "6000000",
            "--max", "3000000000", "--ssc", wire, "--ssc-tap", tap]
    args += extra
    r = subprocess.run(args, capture_output=True, timeout=timeout)
    wire_b = open(wire, "rb").read() if os.path.exists(wire) else b""
    tap_s = open(tap).read() if os.path.exists(tap) else ""
    return screen(r.stdout), screen(wire_b), tap_s


def on(*pairs):
    args = []
    for trigger, keys in pairs:
        args += ["--on", trigger, keys]
    return args


def boot_auto_session(sim_bin, sprom, card, work, root):
    scratch, boot = stage(card, work, root, "getty-auto")
    scr, wire, _tap = sim(sim_bin, sprom, scratch, boot, work, "getty-auto", 64,
                    on(("a2e0$", "service getty status\\r"),
                       ("getty: running", "echo CONSOLEOK\\r"),
                       ("+400000000", "echo ZZDONE\\r")) + [
                     # sim.c takes at most 8 --ssc-in steps: combine
                     # echo+ls and exit+Return into single deliveries
                     # (the receiver queue holds early bytes).
                     "--ssc-in", "+50000000", "\\r",
                     "--ssc-in", "+30000000", "echo GETTYOK\\rls /bin\\r",
                     "--ssc-in", "+100000000", "sleep 3000\\r",
                     "--ssc-in", "+70000000", "\\x03",
                     "--ssc-in", "+20000000", "echo AFTERC\\r",
                     "--ssc-in", "+30000000", "exit\\r",
                     "--ssc-in", "+30000000", "\\r",
                     "--ssc-in", "+30000000", "echo RESPAWNOK\\r",
                     "--until", "ZZDONE"])
    check("getty: running" in scr, "AUTO: console status says running", scr[-400:])
    check(wire.count("press Return") >= 2, "AUTO: banner, then respawn banner", wire[:400])
    check("GETTYOK" in wire, "AUTO: echo on the serial shell", wire[:400])
    check("getty" in wire and "service" in wire, "AUTO: ls /bin on the serial shell", wire[:600])
    check("AFTERC" in wire, "AUTO: ^C killed sleep, shell stayed", wire[:600])
    check("RESPAWNOK" in wire, "AUTO: second session after exit/respawn", wire[:600])
    check("ZZDONE" in scr, "AUTO: clean finish", scr[-200:])


def boot_stop_start(sim_bin, sprom, card, work, root):
    scratch, boot = stage(card, work, root, "getty-restart")
    scr, wire, _tap = sim(sim_bin, sprom, scratch, boot, work, "getty-restart", 64,
                    on(("a2e0$", "service getty stop\\r"),
                       ("getty: stopped", "service getty start\\r"),
                       ("getty: started", "service getty status\\r"),
                       ("+700000000", "echo ZZDONE\\r")) + [
                     "--ssc-in", "+50000000", "\\r",
                     "--ssc-in", "+350000000", "\\r",
                     "--ssc-in", "+30000000", "echo RESTARTEDOK\\r",
                     "--until", "ZZDONE"])
    check("getty: stopped" in scr and "getty: started" in scr and
          "getty: running" in scr,
          "restart: console stop/start/status all answer", scr[-500:])
    check(wire.count("press Return") >= 2, "restart: banner before stop and after start", wire[:400])
    check("RESTARTEDOK" in wire, "restart: restarted getty answers on SSC", wire[:600])


def boot_netd_suppress(sim_bin, sprom, card, work, root):
    scratch, boot = stage(card, work, root, "getty-netd",
                          edits={"ENABLE_NETD": "YES"})
    scr, wire, _tap = sim(sim_bin, sprom, scratch, boot, work, "getty-netd", 64,
                    on(("a2e0$", "service getty status\\r"),
                       ("+200000000", "echo ZZDONE\\r")) + ["--until", "ZZDONE"])
    check("getty: stopped" in scr, "netd: console status says stopped", scr[-400:])
    check("press Return" not in wire, "netd: ENABLE_NETD=YES suppresses autostart (no banner)", wire[:400])


def boot_lowbanks(sim_bin, sprom, card, work, root):
    scratch, boot = stage(card, work, root, "getty-lowbank")
    scr, wire, _tap = sim(sim_bin, sprom, scratch, boot, work, "getty-lowbank", 7,
                    on(("a2e0$", "service getty status\\r"),
                       ("getty: stopped", "service getty start\\r"),
                       ("+300000000", "echo ZZDONE\\r")) + [
                     # At 7 banks the first shell spawn can fail
                     # ("cannot run msh"); getty banners again, so
                     # offer Return+echo twice, well separated.
                     "--ssc-in", "+50000000", "\\r",
                     "--ssc-in", "+30000000", "echo MANUALOK\\r",
                     "--ssc-in", "+200000000", "\\r",
                     "--ssc-in", "+30000000", "echo MANUALOK\\r",
                     "--until", "ZZDONE"])
    check("getty: stopped" in scr, "banks=7: AUTO suppressed at boot", scr[-400:])
    check("getty: started" in scr, "banks=7: manual start works", scr[-400:])
    check("MANUALOK" in wire, "banks=7: manually started getty answers", wire[:600])
    check(wire.count("press Return") >= 1, "banks=7: banner after manual start", wire[:400])


def boot_irq_on_free(sim_bin, sprom, card, work, root):
    # A2-1252: ENABLE_GETTY=NO card; a head(1) read puts the 6551 in
    # kernel interrupt mode ($01/$09, RX IRQ on, nobody holding).
    # Old getty refused here ($09 "owned") and wrote $0B polled.
    scratch, boot = stage(card, work, root, "getty-irqfree",
                          edits={"ENABLE_GETTY": "NO"})
    scr, wire, tap = sim(sim_bin, sprom, scratch, boot, work, "getty-irqfree", 64,
                    on(("a2e0$", "head -c 1 /dev/ttya0; echo HDONE\\r"),
                       ("HDONE", "getty -1 &\\r"),
                       ("+300000000", "echo ZZDONE\\r")) +
                    ["--ssc-in", "+50000000", "X",
                     "--ssc-in", "+200000000", "\\r",
                     "--ssc-in", "+30000000", "echo IRQOK\\r",
                     "--ssc-in", "+30000000", "exit\\r",
                     "--until", "ZZDONE"])
    check("HDONE" in scr, "irqfree: head read the line (kernel RX-IRQ mode on)", scr[-300:])
    check(wire.count("press Return") >= 1, "irqfree: getty banners on an RX-IRQ-on free line", wire[:300])
    check("IRQOK" in wire, "irqfree: session answers", wire[:400])
    check("CMD 0B" not in tap, "irqfree: getty never writes polled $0B", tap[:400])
    check("CMD 09" in tap, "irqfree: interrupt-mode $09 written", tap[:400])


def boot_netd_held(sim_bin, sprom, card, work, root):
    # A2-1252: netd autostarted by service boot runs as a live
    # process (the ownership test); plain getty must refuse, getty
    # -F must banner. (msh `&` does not reliably spawn netd --
    # A2-687 -- so the card starts it the supported way.)
    scratch, boot = stage(card, work, root, "getty-held",
                          edits={"ENABLE_GETTY": "NO", "ENABLE_NETD": "YES"})
    scr, wire, _tap = sim(sim_bin, sprom, scratch, boot, work, "getty-held", 64,
                    on(("a2e0$", "service netd status\\r"),
                       ("netd: running", "getty -1\\r"),
                       ("holds the line", "getty -F -1 &\\r"),
                       ("+300000000", "echo ZZDONE\\r")) +
                    ["--until", "ZZDONE"])
    check("netd: running" in scr, "held: precondition -- netd process live", scr[-400:])
    check("holds the line" in scr, "held: plain getty refuses while netd holds", scr[-400:])
    check(wire.count("press Return") >= 1, "held: getty -F banners", wire[:300])


def main():
    if len(sys.argv) != 6:
        print(__doc__.strip().splitlines()[-1], file=sys.stderr)
        return 2
    sim_bin, sprom, card, work, root = sys.argv[1:6]
    for name, fn in [("AUTO autostart session", boot_auto_session),
                     ("stop/start/status", boot_stop_start),
                     ("ENABLE_NETD=YES suppression", boot_netd_suppress),
                     ("banks=7 suppression + manual start", boot_lowbanks),
                     ("RX-IRQ-on free line (A2-1252)", boot_irq_on_free),
                     ("netd-held line (A2-1252)", boot_netd_held)]:
        print("== %s ==" % name)
        try:
            fn(sim_bin, sprom, card, work, root)
        except subprocess.TimeoutExpired:
            check(False, "%s: sim boot timed out" % name)
    if fails:
        print("check-getty-service-sim: FAIL (%d)" % len(fails))
        return 1
    print("check-getty-service-sim: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())

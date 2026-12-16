#!/usr/bin/env python3
"""Explicit check of a `a2-ephyra campaign` manifest (A2-1140, Tier 1).

The Tier-1 smoke writes `tests/ephyra/campaign-manifest.json` (gitignored:
the campaign never writes a tracked file) and this script gates it:

* schema is `a2-ephyra-campaign-v1`,
* every slice ran at least one case and the campaign is all-green
  (`failed == 0` for every slice),
* the pins the CI depends on are present (`dut_pin`, `dut_sha`,
  `base_sha`, `ephyra_rev`, `seeds`, `replay_commands`),
* the manifest records the guest-coverage counts.

Usage:
    python3 -I -B tests/ephyra/scripts/check-campaign-manifest.py PATH
"""
import json
import sys
from pathlib import Path

REQUIRED_PINS = ("dut_pin", "dut_sha", "ephyra_rev", "baseline_sha")


def check(path):
    manifest = json.loads(Path(path).read_text(encoding="utf-8"))
    errors = []

    if manifest.get("schema") != "a2-ephyra-campaign-v1":
        errors.append("schema: %r" % (manifest.get("schema"),))

    slices = manifest.get("slices")
    if not isinstance(slices, list) or not slices:
        errors.append("slices: missing/empty")
        slices = []

    for required in ("copy", "bank1", "b1c", "kstat", "diff", "proc", "vfs",
                     "net", "ssc", "ramworks", "runlevel", "kstat_mask",
                     "doas", "zx02", "pkg", "perf", "sched", "comp",
                     "nfscp_xdr", "msh_redir", "prodoscp_fatcp", "nfscp",
                     "chime_ay", "a2minix_populate", "bc_zpage",
                     "a2minix_diff", "waitcore_childcount", "httpd_guestbook",
                     "dirty_mount_fsck", "fd_bitmap", "dirty_cycle",
                     "a2boot_select", "svc_inetd_auto", "getty_service_irq",
                     "a2xterm_cr_font", "lsslot_via_probe",
                     "ping_telnet_guard", "ed_dirty_write", "getty_ssc_irq",
                     "tmpfs_dispatch_ops", "telnet_iac_codec",
                     "inetd_conf_parse", "cb_pool_geom", "rc_conf_parse",
                     "httpd_core_parse", "telnet_iac_proto", "pwdb_pwhash",
                     "spflash_core", "inetd_telnet_text", "bye_unit_handoff", "idle_t1_rearm"):
        if required not in {s.get("slice") for s in slices}:
            errors.append("slice missing: %s" % required)

    total_failed = 0
    for s in slices:
        name = s.get("slice", "?")
        failed = s.get("failed", 0)
        total_failed += failed
        if failed:
            errors.append("slice %s: %d failure(s)" % (name, failed))
        if s.get("cases_run", 0) < 1:
            errors.append("slice %s: 0 cases run" % name)
    if total_failed:
        errors.append("campaign failed: %d failure(s)" % total_failed)

    pins = manifest.get("pins", {})
    for pin in REQUIRED_PINS:
        if not manifest.get(pin):
            errors.append("pin missing: %s" % pin)
    for pin in ("dut_pin", "simulator_sha256", "ca65_sha256"):
        if not pins.get(pin):
            errors.append("pins entry missing: %s" % pin)
    if len(manifest.get("seeds", [])) < 2:
        errors.append("seeds: fewer than 2")
    if not manifest.get("replay_commands"):
        errors.append("replay_commands: missing/empty")
    if manifest.get("guest_runs", 0) < 1:
        errors.append("guest_runs: 0 (guest coverage did not run)")

    if errors:
        for e in errors:
            print("check-campaign-manifest: FAIL %s" % e)
        return 1
    print("check-campaign-manifest: PASS %s: %d slices, %d cases, "
          "0 failures, %d guest runs, dut_pin=%s"
          % (path, len(slices),
             sum(s.get("cases_run", 0) for s in slices),
             manifest.get("guest_runs", 0),
             str(manifest.get("dut_pin", ""))[:12]))
    return 0


if __name__ == "__main__":
    if len(sys.argv) != 2:
        print(__doc__)
        sys.exit(2)
    sys.exit(check(sys.argv[1]))

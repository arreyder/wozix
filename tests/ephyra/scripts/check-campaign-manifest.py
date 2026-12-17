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
    python3 -I -B tests/ephyra/scripts/check-campaign-manifest.py [PATH]
    python3 -I -B tests/ephyra/scripts/check-campaign-manifest.py --compare A B

``--compare`` gates both manifests, then compares them after stripping
environment/wall-clock fields (``wall_seconds``, ``cases_per_second``,
``total_wall_seconds``, ``rustc_version``) so two `--smoke` runs under
different PATHs compare equal; ``rustc_version`` stays recorded in the
raw manifests either way.

With no PATH, the latest campaign manifest is resolved from
$A2_CAMPAIGN_MANIFEST, the pointer file run-campaign.sh leaves at
/tmp/wozix-campaign-manifest.latest, ./campaign-manifest.json,
tests/ephyra/campaign-manifest.json, or the newest
/tmp/a2ephyra-campaign-*/campaign-manifest.json. If none exists a
concise usage error is printed (exit 2, no traceback).
"""
import hashlib
import json
import os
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
                     "spflash_core", "inetd_telnet_text", "bye_unit_handoff", "idle_t1_rearm", "a2bench_boot", "bye_root_handoff", "ssc_hold_tx_dirty", "a2benchctl_wire", "a2boot_auto_select", "ksock_udp_reply", "ksock_udp_mailbox", "a2boot_c010_uname", "msh_line_edit", "userdb_core", "spflash_direct_root", "a2bench_by_handoff", "a2boot_c010_release", "bye_unit_chainboot", "spflash_kernel_root", "cogsbench_math_framing", "cogsctl_framing", "cogs_timesync_rtc", "a2hud_progress", "cogs_drv_fifo", "lsslot_hw_ids", "maux_resolve_route", "cogs_async_fetch", "cogs_offload_callers", "pty_a2xterm_poll", "cogs_hash_pkg_manifest", "ls_shellsort_readdir", "cogs_resolve_fallthrough", "cogs_phasec_stepb_contract", "bench_cmd_audit_contract", "vfs_mount_fallback", "verbose_boot_rc_conf", "a2xterm_mock_x11_spans", "ansi_color_remote", "top_coproc_panel", "wozix_ssh_bridge", "crtblank_screensaver", "lsslot_cleanroom_sigs", "crtblank_color_gate", "a2xterm_sgr_lc_overlay",
                     "dead_code_trampolines", "rc3_p0_fixes", "crt_auto_blank_contract", "cogs_xport_lifetime_contract", "oft_tag_ksock_pty_contract", "cogs_xport_lifetime_harness_contract"):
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


POINTER = Path("/tmp/wozix-campaign-manifest.latest")


VOLATILE_FIELDS = {"wall_seconds", "cases_per_second", "total_wall_seconds", "rustc_version"}


def normalize_manifest(obj):
    """Strip environment/wall-clock fields recursively (A2-1419)."""
    if isinstance(obj, dict):
        return {k: normalize_manifest(v) for k, v in obj.items()
                if k not in VOLATILE_FIELDS}
    if isinstance(obj, list):
        return [normalize_manifest(v) for v in obj]
    return obj


def normalized_sha256(path):
    manifest = json.loads(Path(path).read_text(encoding="utf-8"))
    canon = json.dumps(normalize_manifest(manifest), sort_keys=True,
                       separators=(",", ":")).encode("utf-8")
    return hashlib.sha256(canon).hexdigest()


def resolve_default():
    env = os.environ.get("A2_CAMPAIGN_MANIFEST")
    if env:
        return Path(env) if Path(env).is_file() else None
    script_dir = Path(__file__).resolve().parent
    cands = []
    try:
        pointed = POINTER.read_text(encoding="utf-8").strip()
        if pointed:
            cands.append(Path(pointed))
    except OSError:
        pass
    cands += [
        Path.cwd() / "campaign-manifest.json",
        Path.cwd() / "tests/ephyra/campaign-manifest.json",
        script_dir.parent / "campaign-manifest.json",
    ]
    for c in cands:
        if c.is_file():
            return c
    newest = None
    for c in Path("/tmp").glob("a2ephyra-campaign-*/campaign-manifest.json"):
        if c.is_file() and (newest is None or c.stat().st_mtime > newest.stat().st_mtime):
            newest = c
    return newest


def main(argv):
    if len(argv) >= 2 and argv[1] == "--compare":
        if len(argv) != 4:
            print("usage: check-campaign-manifest.py --compare A B", file=sys.stderr)
            return 2
        paths = [Path(argv[2]), Path(argv[3])]
        for path in paths:
            if not path.is_file():
                print("check-campaign-manifest: no such manifest: %s" % path, file=sys.stderr)
                return 2
        for path in paths:
            rc = check(path)
            if rc != 0:
                return rc
        sha_a, sha_b = normalized_sha256(paths[0]), normalized_sha256(paths[1])
        if sha_a == sha_b:
            print("check-campaign-manifest: compare IDENTICAL normalized sha256=%s" % sha_a)
            return 0
        print("check-campaign-manifest: compare DIFFER normalized sha256 %s != %s"
              % (sha_a, sha_b), file=sys.stderr)
        return 1
    if len(argv) > 2:
        print("usage: check-campaign-manifest.py [MANIFEST_PATH]", file=sys.stderr)
        return 2
    if len(argv) == 2:
        path = Path(argv[1])
        if not path.is_file():
            print("check-campaign-manifest: no such manifest: %s" % path, file=sys.stderr)
            print("usage: check-campaign-manifest.py [MANIFEST_PATH]", file=sys.stderr)
            return 2
    else:
        path = resolve_default()
        if path is None:
            print("check-campaign-manifest: no campaign manifest found "
                  "(run scripts/run-campaign.sh first, or pass a path)", file=sys.stderr)
            print("usage: check-campaign-manifest.py [MANIFEST_PATH]", file=sys.stderr)
            return 2
    try:
        return check(path)
    except (OSError, ValueError) as e:
        print("check-campaign-manifest: cannot read %s: %s" % (path, e), file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))

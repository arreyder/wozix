#!/usr/bin/env python3
"""Explicit check of a `a2-ephyra campaign` manifest (A2-1140, Tier 1).

The Tier-1 smoke writes `tests/ephyra/campaign-manifest.json` (gitignored:
the campaign never writes a tracked file) and this script gates it:

* schema is `a2-ephyra-campaign-v1`,
* no slice name is duplicated (A2-1518: a duplicated ROCK slice
  name otherwise passes the required-set gate silently),
* the slice set matches REQUIRED_SLICES exactly (A2-1520: extra
  or unlisted slices are rejected by name, not just missing ones),
* every slice ran at least one case and the campaign is all-green
  (`failed == 0` for every slice),
* the pins the CI depends on are present (`dut_pin`, `dut_sha`,
  `base_sha`, `ephyra_rev`, `seeds`, `replay_commands`),
* the manifest records the guest-coverage counts.

Usage:
    python3 -I -B tests/ephyra/scripts/check-campaign-manifest.py [PATH]
    python3 -I -B tests/ephyra/scripts/check-campaign-manifest.py --compare A B
    python3 -I -B tests/ephyra/scripts/check-campaign-manifest.py --self-test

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
import contextlib
import copy
import hashlib
import io
import json
import os
import sys
import tempfile
from collections import Counter
from pathlib import Path

REQUIRED_PINS = ("dut_pin", "dut_sha", "ephyra_rev", "baseline_sha")

REQUIRED_SLICES = ("copy", "bank1", "b1c", "kstat", "diff", "proc", "vfs",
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
                     "spflash_core", "inetd_telnet_text", "bye_unit_handoff", "idle_t1_rearm", "a2bench_boot", "bye_root_handoff", "ssc_hold_tx_dirty", "a2benchctl_wire", "a2boot_auto_select", "ksock_udp_reply", "ksock_udp_mailbox", "a2boot_c010_uname", "msh_line_edit", "userdb_core", "spflash_direct_root", "a2bench_by_handoff", "a2boot_c010_release", "bye_unit_chainboot", "spflash_kernel_root", "cogsbench_math_framing", "cogsctl_framing", "cogs_timesync_rtc", "a2hud_progress", "cogs_drv_fifo", "lsslot_hw_ids", "maux_resolve_route", "cogs_async_fetch", "cogs_offload_callers", "pty_a2xterm_poll", "cogs_aq_once_lease", "cogs_hash_pkg_manifest", "ls_shellsort_readdir", "cogs_resolve_fallthrough", "cogs_phasec_stepb_contract", "bench_cmd_audit_contract", "vfs_mount_fallback", "verbose_boot_rc_conf", "a2xterm_mock_x11_spans", "ansi_color_remote", "top_coproc_panel", "wozix_ssh_bridge", "crtblank_screensaver", "lsslot_cleanroom_sigs", "crtblank_color_gate", "a2xterm_sgr_lc_overlay",
                     "dead_code_trampolines", "rc3_p0_fixes", "crt_auto_blank_contract", "cogs_xport_lifetime_contract", "oft_tag_ksock_pty_contract", "cogs_xport_lifetime_harness_contract", "crt_auto_blank_wake_contract", "pty_sync_ptmp_contract", "ptmp_clobber_guard_contract", "oft_tags_and_poll_gate_contract", "inetd_disconnect_relisten_contract", "a2prof_folded_and_buildvcs_contract", "pty_open_exclusivity_contract", "inetd_multisession_and_pty_audit_contract", "bulkio_page_bound_and_bench_contract", "msh_fork_lc_reload_and_stage_runner_contract", "pty_open_exclusivity_and_inetd_reaccept_contract", "mshwrap_poll_16bit_clamp_contract", "a2mux_core_state_contract", "wpu_rp2350_bsp_contract", "wpu_fpga_bus_trace_contract", "wpu_offload_runtime_contract", "maux_rescue_image_contract", "wpuasm_and_wpuctl_file_offload_contract",
                     "pdos_neg_cache_contract", "a2mux_phase2_detach_reattach_contract", "wpu_runtime_verifier_contract", "wpu_trace_wsp_and_wpuctl_contract", "wpu_pack_and_slots_contract", "wpu_multiframe_exec_contract", "a2mux_phase34_lifecycle_and_geom_contract", "wpu_exec_read_4k_output_contract",
                     "w5100_ipraw_icmp_ping_contract", "wpu_rle_4k_staged_exec_contract",
                     "maux_resolve_clients_contract", "mshwrap_test_t_sigint_contract",
                     "userland_polish_contract", "process_nice_contract",
                     "timezone_parser_and_consumers_contract", "coproc_offload_hotspot_map_contract",
                     "time_cmd_and_offload_switch_contract",
                     "wpu_pqc_uov_verify_contract", "wpu_e2e_predictive_offload_contract", "wpu_shake_uov_contract", "a2fpga_reducer_rtl_contract", "wpu_bus_snoop_coherence_contract", "bank1_pty_busy_refusal_contract", "fpga_crc_seed_streaming_contract", "wpu_wpupred_multibank_contract", "fpga_multilane_reducer_contract", "wpu_multiwindow_prefetch_contract", "drive4_master_fold_contract", "harness_failfast_and_a2xterm_scorer_contract", "userland_cycle_opt_waves12_contract", "tinyfmt_wave9_headroom_contract", "direct_pty_console_busy_contract", "tinyfmt_wave10_headroom_contract", "cycle_opt_service_sysmon_top_contract",
                     "cycle_opt_ed_and_lc_bench_contract", "pty_pair0_isolation_contract",
                     "headroom_tinyfmt_net_wave11_contract", "guest_fopen_raw_io_contract",
                     "headroom_wave13_tui_sscstat_contract", "headroom_wave14_base64_cp_contract",
                     "headroom_wave15_jq_cron_w5100_contract", "headroom_wave16_cogs_spflash_blkbench_contract",
                     "msh_prefix_env_export_contract", "headroom_wave17_oz_recipe_sweep_contract",
                     "msh_bigscript_4k_buffer_contract",
                     "msh_unified_headroom_prefix_contract", "stream_tools_cmp_strings_comm_cycle_contract",
                     "service_heap_guard_and_reclaim_contract", "native_sbase_text_tools_cycle_contract",
                     "jq_raw_io_no_stdio_contract", "maux_fd3_text_decode_contract",
                     "kernel_headroom_patch0056_deadcode_contract", "awk_stack_guard_and_text_decode_contract",
                     "hostname_woz0_and_uname_contract", "tar_fsck_pkill_cycle_opt_contract",
                     "woz0_ps1_profile_contract", "wpu_output_ceiling_isolation_contract",
                     "wpu_slot_addr_abi_contract", "fpga_rw_polarity_observability_contract",
                     "wpu_output_ceiling_boundary_isolation_contract", "cogs_ab_scorer_manifest_contract",
                     "fpga_observability_polarity_contract", "cogs_sha256_frame_cap_contract",
                     "ls_multicol_fast_stat_contract", "predictor_masked_replay_contract",
                     "msh_prefix_env_assignment_contract", "lsx_recursive_slice_contract",
                     "wpu_cdc_frame_link_contract", "predictor_prime_eval_split_contract",
                     "dirent_boundary_roundtrip", "msh_edfix_staging_safety",
                     "wpu_mmio_and_svc_offload_contract",
                     "a2mux_phase5_lc_reload_and_margin_contract",
                     "find_cmd_path_bound",
                     "msh_cmd_pos_reserved",
                     "direct_drv_stride",
                     "timeout_nap_and_vfs_mode",
                     "find_wide_dirent_readdirw", "msh_cmd_pos_word_boundary",
                     "dirty_mem_process_contract",
                     "pd_stat_contract")


def check(path):
    manifest = json.loads(Path(path).read_text(encoding="utf-8"))
    errors = []

    if manifest.get("schema") != "a2-ephyra-campaign-v1":
        errors.append("schema: %r" % (manifest.get("schema"),))

    slices = manifest.get("slices")
    if not isinstance(slices, list) or not slices:
        errors.append("slices: missing/empty")
        slices = []

    seen = Counter(s.get("slice") for s in slices)
    for dup_name in sorted(n for n, c in seen.items() if c > 1):
        errors.append("duplicate slice: %s (x%d)" % (dup_name, seen[dup_name]))
    required_set = set(REQUIRED_SLICES)
    for extra_name in sorted(set(s.get("slice") for s in slices) - required_set):
        errors.append("unlisted slice: %s (not in REQUIRED_SLICES)" % extra_name)

    for required in REQUIRED_SLICES:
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
        # A2-2179: a required slice must pass, not be skipped.  SKIP is never
        # accepted as PASS (explicit status or skip/skipped true).
        status = str(s.get("status", "")).strip().upper()
        skipped = s.get("skipped", False) is True or s.get("skip", False) is True
        if status in ("SKIP", "SKIPPED", "NOTRUN") or skipped or s.get("skipped_count", 0):
            errors.append("slice %s: SKIP is not PASS for a required slice" % name)
    if total_failed:
        errors.append("campaign failed: %d failure(s)" % total_failed)
    if manifest.get("skipped", False) is True or manifest.get("skip", False) is True:
        errors.append("campaign: SKIP is not PASS for a required campaign")
    if str(manifest.get("status", "")).strip().upper() in ("SKIP", "SKIPPED", "NOTRUN"):
        errors.append("campaign: SKIP is not PASS for a required campaign")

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


def _synthetic_manifest():
    return {
        "schema": "a2-ephyra-campaign-v1",
        "slices": [{"slice": name, "cases_run": 1, "failed": 0}
                   for name in REQUIRED_SLICES],
        "dut_pin": "6f540b342bae44984065c57b8138c4de3554b727",
        "dut_sha": "6f540b342bae",
        "ephyra_rev": "d39a4cfd46596fa921cd5526084b44ca78187368",
        "baseline_sha": "eb0db9fb8f50ef709364b52ad1580edca379c04b",
        "pins": {"dut_pin": "6f540b342bae", "simulator_sha256": "x",
                 "ca65_sha256": "x"},
        "seeds": [1, 2],
        "replay_commands": ["self-test"],
        "guest_runs": 1,
    }


def self_test():
    """A2-1518/A2-1520/A2-2179: a valid full manifest passes; a duplicated
    slice name and an unlisted/extra slice are rejected by name; a required
    slice or campaign marked SKIP is rejected (SKIP is not PASS).
    Deterministic, no campaign."""
    valid = _synthetic_manifest()
    dup = copy.deepcopy(valid)
    dup["slices"].append(dict(dup["slices"][0]))
    dup_name = dup["slices"][0]["slice"]
    extra = copy.deepcopy(valid)
    extra["slices"].append({"slice": "bogus_unlisted_slice", "cases_run": 1, "failed": 0})
    skipped = copy.deepcopy(valid)
    skipped["slices"][0]["status"] = "SKIP"
    skipped_flag = copy.deepcopy(valid)
    skipped_flag["slices"][0]["skipped"] = True
    skipped_doc = copy.deepcopy(valid)
    skipped_doc["skipped"] = True
    failures = []
    with tempfile.TemporaryDirectory() as td:
        for label, manifest, expect_ok in (("valid", valid, True),
                                           ("duplicate", dup, False),
                                           ("unlisted", extra, False),
                                           ("skipped", skipped, False),
                                           ("skipped-flag", skipped_flag, False),
                                           ("skipped-campaign", skipped_doc, False)):
            path = Path(td) / ("%s.json" % label)
            path.write_text(json.dumps(manifest), encoding="utf-8")
            buf = io.StringIO()
            with contextlib.redirect_stdout(buf):
                rc = check(path)
            out = buf.getvalue()
            if expect_ok and (rc != 0 or "PASS" not in out):
                failures.append("valid %d-slice manifest rejected: %s" % (len(REQUIRED_SLICES), out.strip()))
            if not expect_ok and label == "duplicate":
                if rc == 0:
                    failures.append("duplicate slice %s was accepted" % dup_name)
                if "duplicate slice: %s" % dup_name not in out:
                    failures.append("duplicate diagnostic missing %s: %s" % (dup_name, out.strip()))
            if not expect_ok and label == "unlisted":
                if rc == 0:
                    failures.append("unlisted slice bogus_unlisted_slice was accepted")
                if "unlisted slice: bogus_unlisted_slice" not in out:
                    failures.append("unlisted diagnostic missing: %s" % out.strip())
            if not expect_ok and label in ("skipped", "skipped-flag", "skipped-campaign"):
                if rc == 0 or "SKIP is not PASS" not in out:
                    failures.append("%s slice was not rejected as SKIP != PASS: %s"
                                    % (label, out.strip()))
    if failures:
        for f in failures:
            print("check-campaign-manifest: self-test FAIL %s" % f)
        return 1
    print("check-campaign-manifest: self-test PASS (valid %d-slice manifest accepted; duplicate %s rejected; unlisted slice rejected; SKIP rejected)"
          % (len(REQUIRED_SLICES), dup_name))
    return 0


def main(argv):
    if len(argv) >= 2 and argv[1] == "--self-test":
        if len(argv) != 2:
            print("usage: check-campaign-manifest.py --self-test", file=sys.stderr)
            return 2
        return self_test()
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

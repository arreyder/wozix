//! A2-1100: campaign manifest smoke — bounded 2-seed run over all registered
//! slices must emit a HOST/model manifest with per-slice counts,
//! coverage classes, mutation-kill and 2x replay status. The full
//! bounded discovery run (>=150 cases/slice) is the `campaign`
//! subcommand, exercised in the task report, not in CI-fast tests.

use a2_ephyra_adapter::campaign::run_campaign;

#[test]
fn campaign_smoke_manifest_shape() {
    let m = run_campaign(&[0xA21100, 0xA21101], 2);
    assert_eq!(m.evidence_tier, "HOST/model+guest-PC");
    assert_eq!(m.baseline_sha, "03b763c61e296c1c0bdcaf346f2db3704a5382a5");
    // A2-1135: exact MAME-qualified DUT pin + real guest-PC coverage.
    assert!(m.dut_sha.starts_with("c6956ef4aa2b"), "dut_sha {}", m.dut_sha);
    assert_eq!(m.dut_pin, "c6956ef4aa2b1028784f09f1d932092ea1a9c14b");
    assert!(m.guest_runs > 0, "guest pass must execute real fixtures");
    assert!(m.guest_pcs_distinct > 0, "bank-qualified guest PCs required");
    assert!(m.guest_classes_distinct > 0, "guest classes required");
    assert_eq!(m.guest_slices.len(), 4, "copy/bank1/b1c/kstat guest coverage");
    assert!(m.pins.contains_key("simulator_sha256"), "simulator pin required");
    assert!(!m.replay_commands.is_empty());
    assert_eq!(m.ephyra_rev, "d39a4cfd46596fa921cd5526084b44ca78187368");
    assert!(m.seeds.len() >= 2);
    assert_eq!(m.slices.len(), a2_ephyra_adapter::campaign::SLICE_COUNT, "all registered ROCK slices must be present");
    let names: Vec<&str> = m.slices.iter().map(|s| s.slice.as_str()).collect();
    assert_eq!(
        names,
        ["copy", "bank1", "b1c", "kstat", "diff", "proc", "vfs", "net", "ssc", "ramworks", "runlevel", "kstat_mask", "doas", "zx02", "pkg", "perf", "sched", "comp", "nfscp_xdr", "msh_redir", "prodoscp_fatcp", "nfscp", "chime_ay", "a2minix_populate", "bc_zpage", "a2minix_diff", "waitcore_childcount", "httpd_guestbook", "dirty_mount_fsck", "fd_bitmap", "dirty_cycle", "a2boot_select", "svc_inetd_auto", "getty_service_irq", "a2xterm_cr_font", "lsslot_via_probe", "ping_telnet_guard", "ed_dirty_write", "getty_ssc_irq", "tmpfs_dispatch_ops", "telnet_iac_codec", "inetd_conf_parse", "cb_pool_geom", "rc_conf_parse", "httpd_core_parse", "telnet_iac_proto", "pwdb_pwhash", "spflash_core", "inetd_telnet_text", "bye_unit_handoff", "idle_t1_rearm", "a2bench_boot", "bye_root_handoff", "ssc_hold_tx_dirty", "a2benchctl_wire", "a2boot_auto_select", "ksock_udp_reply", "ksock_udp_mailbox", "a2boot_c010_uname", "msh_line_edit", "userdb_core", "spflash_direct_root", "a2bench_by_handoff", "a2boot_c010_release", "bye_unit_chainboot", "spflash_kernel_root", "cogsbench_math_framing", "cogsctl_framing", "cogs_timesync_rtc", "a2hud_progress", "cogs_drv_fifo", "lsslot_hw_ids", "maux_resolve_route", "cogs_async_fetch", "cogs_offload_callers", "pty_a2xterm_poll", "cogs_aq_once_lease", "cogs_hash_pkg_manifest", "ls_shellsort_readdir", "cogs_resolve_fallthrough", "cogs_phasec_stepb_contract", "bench_cmd_audit_contract", "vfs_mount_fallback", "verbose_boot_rc_conf", "a2xterm_mock_x11_spans", "ansi_color_remote", "top_coproc_panel", "wozix_ssh_bridge", "crtblank_screensaver", "lsslot_cleanroom_sigs", "crtblank_color_gate", "a2xterm_sgr_lc_overlay", "dead_code_trampolines", "rc3_p0_fixes", "crt_auto_blank_contract", "cogs_xport_lifetime_contract", "oft_tag_ksock_pty_contract", "cogs_xport_lifetime_harness_contract", "crt_auto_blank_wake_contract", "pty_sync_ptmp_contract", "ptmp_clobber_guard_contract", "oft_tags_and_poll_gate_contract", "inetd_disconnect_relisten_contract", "a2prof_folded_and_buildvcs_contract", "pty_open_exclusivity_contract", "inetd_multisession_and_pty_audit_contract", "bulkio_page_bound_and_bench_contract", "msh_fork_lc_reload_and_stage_runner_contract", "pty_open_exclusivity_and_inetd_reaccept_contract", "mshwrap_poll_16bit_clamp_contract", "a2mux_core_state_contract", "wpu_rp2350_bsp_contract", "wpu_fpga_bus_trace_contract", "wpu_offload_runtime_contract", "maux_rescue_image_contract", "wpuasm_and_wpuctl_file_offload_contract", "pdos_neg_cache_contract", "a2mux_phase2_detach_reattach_contract", "wpu_runtime_verifier_contract", "wpu_trace_wsp_and_wpuctl_contract", "wpu_pack_and_slots_contract", "wpu_multiframe_exec_contract", "a2mux_phase34_lifecycle_and_geom_contract", "wpu_exec_read_4k_output_contract", "a2mux_phase5_lc_reload_and_margin_contract", "w5100_ipraw_icmp_ping_contract", "wpu_rle_4k_staged_exec_contract", "maux_resolve_clients_contract", "mshwrap_test_t_sigint_contract", "userland_polish_contract", "process_nice_contract", "timezone_parser_and_consumers_contract", "coproc_offload_hotspot_map_contract", "time_cmd_and_offload_switch_contract", "wpu_mmio_and_svc_offload_contract", "wpu_pqc_uov_verify_contract", "wpu_e2e_predictive_offload_contract", "wpu_shake_uov_contract"]
        ["copy", "bank1", "b1c", "kstat", "diff", "proc", "vfs", "net", "ssc", "ramworks", "runlevel", "kstat_mask", "doas", "zx02", "pkg", "perf", "sched", "comp", "nfscp_xdr", "msh_redir", "prodoscp_fatcp", "nfscp", "chime_ay", "a2minix_populate", "bc_zpage", "a2minix_diff", "waitcore_childcount", "httpd_guestbook", "dirty_mount_fsck", "fd_bitmap", "dirty_cycle", "a2boot_select", "svc_inetd_auto", "getty_service_irq", "a2xterm_cr_font", "lsslot_via_probe", "ping_telnet_guard", "ed_dirty_write", "getty_ssc_irq", "tmpfs_dispatch_ops", "telnet_iac_codec", "inetd_conf_parse", "cb_pool_geom", "rc_conf_parse", "httpd_core_parse", "telnet_iac_proto", "pwdb_pwhash", "spflash_core", "inetd_telnet_text", "bye_unit_handoff", "idle_t1_rearm", "a2bench_boot", "bye_root_handoff", "ssc_hold_tx_dirty", "a2benchctl_wire", "a2boot_auto_select", "ksock_udp_reply", "ksock_udp_mailbox", "a2boot_c010_uname", "msh_line_edit", "userdb_core", "spflash_direct_root", "a2bench_by_handoff", "a2boot_c010_release", "bye_unit_chainboot", "spflash_kernel_root", "cogsbench_math_framing", "cogsctl_framing", "cogs_timesync_rtc", "a2hud_progress", "cogs_drv_fifo", "lsslot_hw_ids", "maux_resolve_route", "cogs_async_fetch", "cogs_offload_callers", "pty_a2xterm_poll", "cogs_aq_once_lease", "cogs_hash_pkg_manifest", "ls_shellsort_readdir", "cogs_resolve_fallthrough", "cogs_phasec_stepb_contract", "bench_cmd_audit_contract", "vfs_mount_fallback", "verbose_boot_rc_conf", "a2xterm_mock_x11_spans", "ansi_color_remote", "top_coproc_panel", "wozix_ssh_bridge", "crtblank_screensaver", "lsslot_cleanroom_sigs", "crtblank_color_gate", "a2xterm_sgr_lc_overlay", "dead_code_trampolines", "rc3_p0_fixes", "crt_auto_blank_contract", "cogs_xport_lifetime_contract", "oft_tag_ksock_pty_contract", "cogs_xport_lifetime_harness_contract", "crt_auto_blank_wake_contract", "pty_sync_ptmp_contract", "ptmp_clobber_guard_contract", "oft_tags_and_poll_gate_contract", "inetd_disconnect_relisten_contract", "a2prof_folded_and_buildvcs_contract", "pty_open_exclusivity_contract", "inetd_multisession_and_pty_audit_contract", "bulkio_page_bound_and_bench_contract", "msh_fork_lc_reload_and_stage_runner_contract", "pty_open_exclusivity_and_inetd_reaccept_contract", "mshwrap_poll_16bit_clamp_contract", "a2mux_core_state_contract", "wpu_rp2350_bsp_contract", "wpu_fpga_bus_trace_contract", "wpu_offload_runtime_contract", "maux_rescue_image_contract", "wpuasm_and_wpuctl_file_offload_contract", "pdos_neg_cache_contract", "a2mux_phase2_detach_reattach_contract", "wpu_runtime_verifier_contract", "wpu_trace_wsp_and_wpuctl_contract", "wpu_pack_and_slots_contract", "wpu_multiframe_exec_contract", "a2mux_phase34_lifecycle_and_geom_contract", "wpu_exec_read_4k_output_contract", "a2mux_phase5_lc_reload_and_margin_contract", "w5100_ipraw_icmp_ping_contract", "wpu_rle_4k_staged_exec_contract", "maux_resolve_clients_contract", "mshwrap_test_t_sigint_contract", "userland_polish_contract", "process_nice_contract", "timezone_parser_and_consumers_contract", "coproc_offload_hotspot_map_contract", "time_cmd_and_offload_switch_contract", "wpu_mmio_and_svc_offload_contract", "wpu_shake_uov_contract"]
    );
    for s in &m.slices {
        assert_eq!(s.cases_run, 4, "{}: 2 seeds x 2 cases", s.slice);
        assert_eq!(s.passed + s.failed + s.discarded, s.cases_run, "{}: counts must add up", s.slice);
        assert!(!s.coverage_classes.is_empty(), "{}: coverage classes required", s.slice);
        assert!(s.cases_per_second > 0.0, "{}: throughput required", s.slice);
    }
    // Manifest must round-trip as JSON (machine-readable contract).
    let text = serde_json::to_string(&m).expect("manifest serializes");
    let back: serde_json::Value = serde_json::from_str(&text).expect("manifest parses");
    assert_eq!(back["evidence_tier"], "HOST/model+guest-PC");
    assert_eq!(back["slices"].as_array().map(|a| a.len()), Some(a2_ephyra_adapter::campaign::SLICE_COUNT));
    assert!(back["guest_pcs_distinct"].as_u64().unwrap_or(0) > 0);
    assert!(back["guest_comparison"].is_object(), "comparison recorded");
}

/// A2-1202: every registered campaign slice must have a real
/// `find_failure` arm, or `--force-failure <slice>` silently no-ops.
#[test]
fn every_campaign_slice_has_a_find_failure_arm() {
    let mut registered = a2_ephyra_adapter::campaign::registered_slice_names();
    let mut arms = a2_ephyra_adapter::campaign::FIND_FAILURE_SLICES.to_vec();
    registered.sort_unstable();
    let mut dedup = arms.clone();
    dedup.sort_unstable();
    dedup.dedup();
    assert_eq!(dedup.len(), arms.len(), "duplicate find_failure arm: {arms:?}");
    arms.sort_unstable();
    assert_eq!(
        registered, arms,
        "a registered slice has no find_failure arm (--force-failure would no-op)"
    );
}

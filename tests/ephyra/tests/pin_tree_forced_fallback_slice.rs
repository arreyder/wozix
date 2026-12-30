//! A2-1453: forced git-object fallback closure guard. With
//! `A2_EPHYRA_FORCE_GIT_FALLBACK=1`, every pinned ROCK slice must
//! materialize its tree strictly from the git object store (no sibling
//! worktree, no repo root) and verify every pinned file -- so a slice
//! whose pin list is incomplete fails here instead of silently reading
//! an unpruned checkout. This test sets the switch itself; the
//! operational form is `A2_EPHYRA_FORCE_GIT_FALLBACK=1 cargo test`.

use std::path::{Path, PathBuf};

fn check(
    name: &str,
    tree: Result<PathBuf, String>,
    pins: impl FnOnce(&Path) -> Vec<(&'static str, bool)>,
) {
    let tree = tree.unwrap_or_else(|e| panic!("{name}: forced fallback failed: {e}"));
    assert!(
        tree.starts_with(std::env::temp_dir()),
        "{name}: forced fallback returned a checkout, not the git-object tree: {}",
        tree.display()
    );
    for (pin, ok) in pins(&tree) {
        assert!(ok, "{name}: pin {pin} failed on {}", tree.display());
    }
}

#[test]
fn forced_fallback_resolves_every_pinned_slice() {
    std::env::set_var("A2_EPHYRA_FORCE_GIT_FALLBACK", "1");
    use a2_ephyra_adapter as a2;
    check("bench_cmd_audit_contract", a2::bench_cmd_audit_contract::bc_tree(), a2::bench_cmd_audit_contract::bc_pins);
    check("vfs_mount_fallback", a2::vfs_mount_fallback::vf_tree(), a2::vfs_mount_fallback::vf_pins);
    check("verbose_boot_rc_conf", a2::verbose_boot_rc_conf::vb_tree(), a2::verbose_boot_rc_conf::vb_pins);
    check("a2xterm_mock_x11_spans", a2::a2xterm_mock_x11_spans::xm_tree(), a2::a2xterm_mock_x11_spans::xm_pins);
    check("ansi_color_remote", a2::ansi_color_remote::anc_tree(), a2::ansi_color_remote::anc_pins);
    check("top_coproc_panel", a2::top_coproc_panel::tpc_tree(), a2::top_coproc_panel::tpc_pins);
    check("wozix_ssh_bridge", a2::wozix_ssh_bridge::wsb_tree(), a2::wozix_ssh_bridge::wsb_pins);
    check("crtblank_screensaver", a2::crtblank_screensaver::crt_tree(), a2::crtblank_screensaver::crt_pins);
    check("lsslot_cleanroom_sigs", a2::lsslot_cleanroom_sigs::lsc_tree(), a2::lsslot_cleanroom_sigs::lsc_pins);
    check("crtblank_color_gate", a2::crtblank_color_gate::cbg_tree(), a2::crtblank_color_gate::cbg_pins);
    check("a2xterm_sgr_lc_overlay", a2::a2xterm_sgr_lc_overlay::asl_tree(), a2::a2xterm_sgr_lc_overlay::asl_pins);
    check("dead_code_trampolines", a2::dead_code_trampolines::dct_tree(), a2::dead_code_trampolines::dct_pins);
    check("rc3_p0_fixes", a2::rc3_p0_fixes::rc3_tree(), a2::rc3_p0_fixes::rc3_pins);
    check("crt_auto_blank_contract", a2::crt_auto_blank::cab_tree(), a2::crt_auto_blank::cab_pins);
    check("cogs_xport_lifetime_contract", a2::cogs_xport_lifetime::xt_tree(), a2::cogs_xport_lifetime::xt_pins);
    check("oft_tag_ksock_pty_contract", a2::oft_tag_ksock_pty::ot_tree(), a2::oft_tag_ksock_pty::ot_pins);
    check("cogs_xport_lifetime_harness_contract", a2::cogs_xport_lifetime_harness::hn_tree(), a2::cogs_xport_lifetime_harness::hn_pins);
    check("crt_auto_blank_wake_contract", a2::crt_auto_blank_wake::cw_tree(), a2::crt_auto_blank_wake::cw_pins);
    check("pty_sync_ptmp_contract", a2::pty_sync_ptmp::psp_tree(), a2::pty_sync_ptmp::psp_pins);
    check("ptmp_clobber_guard_contract", a2::ptmp_clobber_guard::pcg_tree(), a2::ptmp_clobber_guard::pcg_pins);
    check("oft_tags_and_poll_gate_contract", a2::oft_tags_poll_gate::otp_tree(), a2::oft_tags_poll_gate::otp_pins);
    check("inetd_disconnect_relisten_contract", a2::inetd_disconnect_relisten::idr_tree(), a2::inetd_disconnect_relisten::idr_pins);
    check("a2prof_folded_and_buildvcs_contract", a2::a2prof_folded_buildvcs::afb_tree(), a2::a2prof_folded_buildvcs::afb_pins);
    check("pty_open_exclusivity_contract", a2::pty_open_exclusivity::poe_tree(), a2::pty_open_exclusivity::poe_pins);
    check("inetd_multisession_and_pty_audit_contract", a2::inetd_multisession_pty_audit::ima_tree(), a2::inetd_multisession_pty_audit::ima_pins);
    check("bulkio_page_bound_and_bench_contract", a2::bulkio_page_bound::bpb_tree(), a2::bulkio_page_bound::bpb_pins);
    check("bye_root_handoff", a2::bye_root_handoff::brh_tree(), a2::bye_root_handoff::brh_pins);
    check("ssc_hold_tx_dirty", a2::ssc_hold_tx_dirty::sht_tree(), a2::ssc_hold_tx_dirty::sht_pins);
    check("msh_fork_lc_reload_and_stage_runner_contract", a2::msh_fork_lc_reload::mfr_tree(), a2::msh_fork_lc_reload::mfr_pins);
    check("inetd_telnet_text", a2::inetd_telnet_text::itt_tree(), a2::inetd_telnet_text::itt_pins);
    check("ksock_udp_reply", a2::ksock_udp_reply::kur_tree(), a2::ksock_udp_reply::kur_pins);
    check("inetd_conf_parse", a2::inetd_conf_parse::icp_tree(), a2::inetd_conf_parse::icp_pins);
    check("pty_open_exclusivity_and_inetd_reaccept_contract", a2::pty_exclusivity_reaccept::per_tree(), a2::pty_exclusivity_reaccept::per_pins);
    check("mshwrap_poll_16bit_clamp_contract", a2::mshwrap_poll_clamp::msp_tree(), a2::mshwrap_poll_clamp::msp_pins);
    check("a2mux_core_state_contract", a2::a2mux_core_state::amx_tree(), a2::a2mux_core_state::amx_pins);
    check("wpu_rp2350_bsp_contract", a2::wpu_rp2350_bsp_contract::wsp_tree(), a2::wpu_rp2350_bsp_contract::wsp_pins);
    check("wpu_fpga_bus_trace_contract", a2::wpu_fpga_bus_trace_contract::wfb_tree(), a2::wpu_fpga_bus_trace_contract::wfb_pins);
    check("wpu_offload_runtime_contract", a2::wpu_offload_runtime_contract::wrt_tree(), a2::wpu_offload_runtime_contract::wrt_pins);
    check("maux_rescue_image_contract", a2::maux_rescue_image_contract::mri_tree(), a2::maux_rescue_image_contract::mri_pins);
    check("msh_redir", a2::msh_redir::msh_redir_tree(), a2::msh_redir::msh_redir_pins);
    check("wpuasm_and_wpuctl_file_offload_contract", a2::wpuasm_wpuctl_file_offload::wao_tree(), a2::wpuasm_wpuctl_file_offload::wao_pins);
    check("pdos_neg_cache_contract", a2::pdos_neg_cache::pnc_tree(), a2::pdos_neg_cache::pnc_pins);
    check("pd_stat_contract", a2::pd_stat::pds_tree(), a2::pd_stat::pds_pins);
    check("a2mux_phase2_detach_reattach_contract", a2::a2mux_phase2_detach_reattach::am2_tree(), a2::a2mux_phase2_detach_reattach::am2_pins);
    check("wpu_runtime_verifier_contract", a2::wpu_runtime_verifier::wrv_tree(), a2::wpu_runtime_verifier::wrv_pins);
    check("wpu_trace_wsp_and_wpuctl_contract", a2::wpu_trace_wsp_and_wpuctl::wtw_tree(), a2::wpu_trace_wsp_and_wpuctl::wtw_pins);
    check("wpu_pack_and_slots_contract", a2::wpu_pack_and_slots::wps_tree(), a2::wpu_pack_and_slots::wps_pins);
    check("wpu_multiframe_exec_contract", a2::wpu_multiframe_exec::wmx_tree(), a2::wpu_multiframe_exec::wmx_pins);
    check("a2mux_phase34_lifecycle_and_geom_contract", a2::a2mux_phase34_lifecycle_and_geom::am4_tree(), a2::a2mux_phase34_lifecycle_and_geom::am4_pins);
    check("wpu_exec_read_4k_output_contract", a2::wpu_exec_read_4k_output::wxr_tree(), a2::wpu_exec_read_4k_output::wxr_pins);
    check("a2mux_phase5_lc_reload_and_margin_contract", a2::a2mux_phase5_lc_reload_and_margin::am5_tree(), a2::a2mux_phase5_lc_reload_and_margin::am5_pins);
    check("dmf", a2::dmf::dmf_tree(), a2::dmf::dmf_pins);
    check("dirty_cycle", a2::dirty_cycle::dc_tree(), a2::dirty_cycle::dc_pins);
    check("a2boot_select", a2::a2boot_select::ab_tree(), a2::a2boot_select::ab_pins);
    check("chime_ay", a2::chime_ay::chime_tree(), a2::chime_ay::chime_pins);
    check("doas", a2::doas::doas_tree(), a2::doas::doas_pins);
    check("httpd_guestbook", a2::httpd_guestbook::httpdh_tree(), a2::httpd_guestbook::httpdh_pins);
    check("nfscp", a2::nfscp::nfscp_tree(), a2::nfscp::nfscp_pins);
    check("nfscp_xdr", a2::nfscp_xdr::nfx_tree(), a2::nfscp_xdr::nfx_pins);
    check("pkg", a2::pkg::pkg_tree(), a2::pkg::pkg_pins);
    check("prodoscp_fatcp", a2::prodoscp_fatcp::dfs_tree(), a2::prodoscp_fatcp::dfs_pins);
    check("runlevel", a2::runlevel::rcconf_tree(), a2::runlevel::rcconf_pins);
    check("zx02", a2::zx02::unzx_tree(), a2::zx02::unzx_pins);
    check("cogs_aq_once_lease", a2::cogs_aq_once_lease::ca_tree(), a2::cogs_aq_once_lease::ca_pins);
    check("cogs_async_fetch", a2::cogs_async_fetch::caf_tree(), a2::cogs_async_fetch::caf_pins);
    check("cogs_hash_pkg_manifest", a2::cogs_hash_pkg_manifest::hp_tree(), a2::cogs_hash_pkg_manifest::hp_pins);
    check("cogs_offload_callers", a2::cogs_offload_callers::co_tree(), a2::cogs_offload_callers::co_pins);
    check("cogs_phasec_stepb_contract", a2::cogs_phasec_stepb_contract::ps_tree(), a2::cogs_phasec_stepb_contract::ps_pins);
    check("cogs_resolve_fallthrough", a2::cogs_resolve_fallthrough::rf_tree(), a2::cogs_resolve_fallthrough::rf_pins);
    check("cogs_timesync_rtc", a2::cogs_timesync_rtc::ct_tree(), a2::cogs_timesync_rtc::ct_pins);
    check("ls_shellsort_readdir", a2::ls_shellsort_readdir::ls_tree(), a2::ls_shellsort_readdir::ls_pins);
    check("pty_a2xterm_poll", a2::pty_a2xterm_poll::pt_tree(), a2::pty_a2xterm_poll::pt_pins);
}

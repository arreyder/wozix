//! A2-3194: fast HOST contract probes for `scripts/ci-parity-check.sh`.
//!
//! The ci CI checkout is a single-branch tree with no sibling
//! worktrees, and its steps export CI variables such as
//! `CI_STEP_NAME=trunk-ci`; ROCK's full gate also runs with
//! `A2_EPHYRA_FORCE_GIT_FALLBACK=1`.  These probes exercise the failure-ticket
//! metadata contract and the forced git-object fallback env contract without
//! running a campaign or touching guest bytes, so the local parity gate can
//! run them once per CI environment variant.
//!
//! The script runs this test with `A2_ROOT` pointing at the throwaway
//! single-branch clone, so `driver::root()` / `pin_tree` read that clone's
//! git history and verified fixture store rather than the developer checkout.

use a2_ephyra_adapter::campaign::{CampaignManifest, SliceReport};
use a2_ephyra_adapter::pin_tree::{self, PinFile};
use a2_ephyra_adapter::sha256::sha256_hex;
use a2_ephyra_adapter::ticket::{
    emit_failure_tickets, FailureRecord, TicketTarget, TICKET_SCHEMA,
};
use std::collections::BTreeMap;
use std::path::PathBuf;

fn temp_dir(tag: &str) -> PathBuf {
    std::env::temp_dir().join(format!(
        "a2-ephyra-ci-parity-{}-{tag}",
        std::process::id()
    ))
}

fn synthetic_failed_manifest() -> CampaignManifest {
    let failure = FailureRecord {
        signature: Some("b1c:pstat_model".into()),
        seed: 0xA21110,
        shrunk_case: serde_json::json!({"pstat_slot": 1}),
        shrunk_debug: "pstat_slot=1".into(),
        replay_identical: true,
    };
    let slice = SliceReport {
        slice: "b1c".into(),
        seeds: vec![0xA21110],
        cases_per_seed: 1,
        cases_run: 1,
        passed: 0,
        failed: 1,
        discarded: 0,
        wall_seconds: 0.0,
        cases_per_second: 0.0,
        guest_cycles: None,
        coverage_classes: Vec::new(),
        mutation_kill: None,
        replay_2x_identical: true,
        failure: Some(failure),
    };
    CampaignManifest {
        schema: "a2-ephyra-campaign-v1".into(),
        task: "A2-3194".into(),
        evidence_tier: "HOST".into(),
        baseline_sha: "0".repeat(40),
        ephyra_rev: "ci-parity-probe".into(),
        rustc_version: "ci-parity-probe".into(),
        dut_sha: "0".repeat(40),
        dut_pin: "ci-parity-probe".into(),
        dut_build_dir: None,
        pins: BTreeMap::new(),
        replay_commands: Vec::new(),
        cases_per_seed: 1,
        seeds: vec![0xA21110],
        total_wall_seconds: 0.0,
        artifact_sha256: BTreeMap::new(),
        guest_runs: 0,
        guest_pcs_distinct: 0,
        guest_classes_distinct: 0,
        guest_irq_runs: 0,
        guest_slices: Vec::new(),
        guest_comparison: None,
        slices: vec![slice],
    }
}

fn nonempty_env(name: &str) -> Option<String> {
    std::env::var(name).ok().filter(|v| !v.is_empty())
}

fn check_ticket_env_contract() {
    let dir = temp_dir("ticket");
    let _ = std::fs::remove_dir_all(&dir);
    let manifest = synthetic_failed_manifest();
    let paths = emit_failure_tickets(&manifest, &TicketTarget::Dir(dir.clone()))
        .expect("emit failure ticket");
    assert_eq!(paths.len(), 1, "one failing slice must emit one ticket");

    let text = std::fs::read_to_string(&paths[0]).expect("read ticket");
    let v: serde_json::Value = serde_json::from_str(&text).expect("ticket JSON");
    assert_eq!(v["schema"], TICKET_SCHEMA);
    assert_eq!(v["schema_version"], 1);
    assert_eq!(v["failing_slice"], "b1c");

    let want_step = nonempty_env("CI_STEP_NAME")
        .unwrap_or_else(|| "a2-ephyra-campaign:b1c".into());
    assert_eq!(
        v["failing_step"], want_step,
        "failing_step must honor non-empty CI_STEP_NAME and fall back when unset/empty"
    );
    let want_pipeline = nonempty_env("CI_PIPELINE_NUMBER").unwrap_or_else(|| "local".into());
    assert_eq!(
        v["pipeline_id"], want_pipeline,
        "pipeline_id must honor non-empty CI_PIPELINE_NUMBER and fall back to local"
    );
    assert!(
        !v["sha"].as_str().unwrap_or("").is_empty(),
        "ticket sha must be non-empty"
    );
    assert!(
        !v["branch"].as_str().unwrap_or("").is_empty(),
        "ticket branch must be non-empty"
    );
    let _ = std::fs::remove_dir_all(&dir);
}

fn check_force_fallback_env_contract() {
    let raw = std::env::var("A2_EPHYRA_FORCE_GIT_FALLBACK").unwrap_or_default();
    let want_forced = matches!(raw.as_str(), "1" | "true" | "TRUE" | "yes");
    assert_eq!(
        pin_tree::force_git_fallback(),
        want_forced,
        "force_git_fallback must match the truthy spellings for env value {raw:?}"
    );
    for (value, truthy) in [
        ("1", true),
        ("true", true),
        ("TRUE", true),
        ("yes", true),
        ("0", false),
        ("no", false),
        ("", false),
        ("2", false),
    ] {
        assert_eq!(
            pin_tree::parse_force_flag(value),
            truthy,
            "parse_force_flag({value:?})"
        );
    }

    // Pinned-tree resolution in the single-branch clone: a candidate tree that
    // satisfies the pin must be bypassed under forced fallback, while both
    // paths materialize byte-identical, SHA-256-verified content from the
    // clone's git history.  `A2_ROOT` points at the throwaway clone when run
    // by scripts/ci-parity-check.sh.
    let root = std::env::var("A2_ROOT")
        .map(PathBuf::from)
        .unwrap_or_else(|_| PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../.."));
    let root = root.canonicalize().unwrap_or(root);
    let rel = "README.md";
    let bytes = std::fs::read(root.join(rel)).expect("read README.md from A2_ROOT");
    let sha: &'static str = Box::leak(sha256_hex(&bytes).into_boxed_str());
    let files = [PinFile { rel, sha }];

    let candidate = temp_dir("candidate");
    let _ = std::fs::remove_dir_all(&candidate);
    std::fs::create_dir_all(&candidate).expect("create candidate");
    std::fs::write(candidate.join(rel), &bytes).expect("write candidate README");
    let resolved = pin_tree::resolve_pinned_tree(std::slice::from_ref(&candidate), "HEAD", &files)
        .expect("resolve pinned README from clone git history");
    let resolved_bytes =
        std::fs::read(resolved.join(rel)).expect("read resolved pinned README");
    assert_eq!(
        sha256_hex(&resolved_bytes),
        sha,
        "resolved pinned README must match its SHA-256 pin"
    );
    if want_forced {
        assert_ne!(
            resolved, candidate,
            "forced fallback must bypass a matching candidate checkout"
        );
    } else {
        assert_eq!(
            resolved, candidate,
            "unforced resolution should use the matching candidate checkout"
        );
    }
    let _ = std::fs::remove_dir_all(&candidate);
}

#[test]
fn ci_parity_contract() {
    check_ticket_env_contract();
    check_force_fallback_env_contract();
}

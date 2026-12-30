//! A2-1545: ROCK Slice 108 `msh_fork_lc_reload_and_stage_runner_contract`
//! -- pin A2-1530 (`67faa476`): `maux_lc_reload()` argv[0]-first
//! resolution (PATH fallback only when argv[0] will not open, so
//! `/bin/msh.real` fork children no longer exit 126), the
//! workstation `--list-stages`/`--stage`/`--continue` stage
//! runner, and the check-net-raw multi-FD poll audit. Ten
//! mutants, all killed behaviourally with an audit log (0
//! build-error, 0 struct-only kills).

use a2_ephyra_adapter::case::{MfrCase, MfrInput, mfr_gen};
use a2_ephyra_adapter::msh_fork_lc_reload::{
    MFR_MUTATIONS, MfrMut, MfrMutantAudit, mfr_audit_line, mfr_mutation_audit, mfr_pins,
    mfr_tree, mfr_witness_case, run_mfr, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &MfrCase) {
    match run_mfr(c, MfrMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}

fn inp(kind: u8, p0: u32) -> MfrInput {
    MfrInput { kind, p0, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = mfr_tree().expect("pinned tree resolves");
    for (name, ok) in mfr_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    pass(&mfr_witness_case());
    let case = mfr_witness_case();
    assert!(case.in_support());
    let a = run_mfr(&case, MfrMut::Clean).unwrap();
    let b = run_mfr(&case, MfrMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    // Clean witness first (SKILL rule), then the audit; every kill
    // must be behavioural (0 sig=build-error, 0 sig=struct-only).
    pass(&mfr_witness_case());
    let audit = mfr_mutation_audit();
    assert_eq!(audit.len(), MFR_MUTATIONS.len(), "one audit row per mutant");
    assert!(audit.len() >= 8, "need >=8 targeted mutants");
    for a in &audit {
        eprintln!("{}", mfr_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.is_empty(), "{}: kill reason required", a.mutant);
        assert!(
            !a.killed_by.starts_with("build-error:"),
            "{}: killed by build error, not behaviour: {}",
            a.mutant, a.killed_by
        );
        assert!(
            !a.killed_by.starts_with("mfr:struct:"),
            "{}: killed by struct pin only, not behaviour: {}",
            a.mutant, a.killed_by
        );
    }
    let families: std::collections::BTreeSet<&str> =
        audit.iter().map(|a| a.family.as_str()).collect();
    for want in ["reload_resolution", "stage_runner", "audit_contract"] {
        assert!(families.contains(want), "missing family {want}: {families:?}");
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-mfr-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<MfrMutantAudit> =
        serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
    let sigs: std::collections::BTreeSet<&str> = audit.iter().map(|a| a.killed_by.as_str()).collect();
    assert!(sigs.len() >= 5, "distinct kill reasons: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default()
        .name("mfr_cases")
        .seed(0xA2_1545)
        .tests(24)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let report = check(&cfg, mfr_gen(), |case: MfrCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "msh_fork_lc_reload_and_stage_runner_contract property failed:\n{report}");
    let base = Config::default()
        .seed(0xA2_1545)
        .tests(60)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("mfr_shrink"),
        mfr_gen(),
        |c: &MfrCase| c.in_support(),
        |c: &MfrCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("mfr_mutate"),
        mfr_gen(),
        |c: &MfrCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        // reload resolution: both open, argv0 fails, both fail, argv0 only, sig check
        MfrCase { inputs: vec![inp(0, 0), inp(0, 1), inp(0, 2), inp(0, 3), inp(0, 4)] },
        // stage runner probes
        MfrCase { inputs: vec![inp(1, 0), inp(1, 1), inp(1, 2), inp(1, 3), inp(1, 4)] },
        // netraw/poll audit + fork call probes
        MfrCase { inputs: vec![inp(2, 0), inp(2, 1), inp(2, 2), inp(2, 3), inp(2, 4), inp(2, 5)] },
    ];
    for case in cases {
        assert!(case.in_support(), "unsupported corner: {case:?}");
        pass(&case);
    }
}

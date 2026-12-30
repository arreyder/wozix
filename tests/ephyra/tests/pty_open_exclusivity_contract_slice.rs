//! A2-1538: ROCK Slice 105 `pty_open_exclusivity_contract` --
//! pin A2-1533 (`6aaba13d`): `b1_pty_open` one-end-per-direction
//! exclusivity (second same-direction open refuses `K_ERR_AGAIN`;
//! complementary direction coexists; re-open after close allowed),
//! the `check-direct-pty.py` exclusivity regression, the telnet
//! sim typeahead/flush/console invariants, and the bridge bytes
//! contract. Ten mutants, all killed behaviourally with an audit
//! log.

use a2_ephyra_adapter::case::{PoeCase, PoeInput, poe_gen};
use a2_ephyra_adapter::pty_open_exclusivity::{
    POE_MUTATIONS, PoeMut, PoeMutantAudit, poe_audit_line, poe_mutation_audit, poe_pins,
    poe_tree, poe_witness_case, run_poe, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &PoeCase) {
    match run_poe(c, PoeMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}

fn inp(kind: u8, p0: u32) -> PoeInput {
    PoeInput { kind, p0, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = poe_tree().expect("pinned tree resolves");
    for (name, ok) in poe_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    pass(&poe_witness_case());
    let case = poe_witness_case();
    assert!(case.in_support());
    let a = run_poe(&case, PoeMut::Clean).unwrap();
    let b = run_poe(&case, PoeMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    // Clean witness first (SKILL rule), then the audit; every kill
    // must be behavioural (0 sig=build-error).
    pass(&poe_witness_case());
    let audit = poe_mutation_audit();
    assert_eq!(audit.len(), POE_MUTATIONS.len(), "one audit row per mutant");
    assert!(audit.len() >= 8, "need >=8 targeted mutants");
    for a in &audit {
        eprintln!("{}", poe_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.is_empty(), "{}: kill reason required", a.mutant);
        assert!(
            !a.killed_by.starts_with("build-error:"),
            "{}: killed by build error, not behaviour: {}",
            a.mutant, a.killed_by
        );
    }
    let families: std::collections::BTreeSet<&str> =
        audit.iter().map(|a| a.family.as_str()).collect();
    for want in ["ref_checks", "direction_select", "busy_error", "checker_regression", "telnet_sim", "bridge_bytes"] {
        assert!(families.contains(want), "missing family {want}: {families:?}");
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-poe-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<PoeMutantAudit> =
        serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
    let sigs: std::collections::BTreeSet<&str> = audit.iter().map(|a| a.killed_by.as_str()).collect();
    assert!(sigs.len() >= 5, "distinct kill reasons: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default()
        .name("poe_cases")
        .seed(0xA2_1538)
        .tests(24)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let report = check(&cfg, poe_gen(), |case: PoeCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "pty_open_exclusivity_contract property failed:\n{report}");
    let base = Config::default()
        .seed(0xA2_1538)
        .tests(60)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("poe_shrink"),
        poe_gen(),
        |c: &PoeCase| c.in_support(),
        |c: &PoeCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("poe_mutate"),
        poe_gen(),
        |c: &PoeCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        // open decisions: busy master, busy slave, complementary master, fresh slave, complementary slave
        PoeCase { inputs: vec![inp(0, 0), inp(0, 1), inp(0, 2), inp(0, 3), inp(0, 4)] },
        // checker regression probes
        PoeCase { inputs: vec![inp(1, 0), inp(1, 1), inp(1, 2), inp(1, 3), inp(1, 4)] },
        // telnet sim + bridge bytes probes
        PoeCase { inputs: vec![inp(2, 0), inp(2, 1), inp(2, 2), inp(2, 3), inp(2, 4), inp(2, 5)] },
    ];
    for case in cases {
        assert!(case.in_support(), "unsupported corner: {case:?}");
        pass(&case);
    }
}

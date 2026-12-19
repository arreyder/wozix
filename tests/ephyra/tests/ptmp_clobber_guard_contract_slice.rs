//! A2-1527: ROCK Slice 101 `ptmp_clobber_guard_contract` -- pin the
//! A2-1524 (`ceccd438`) static P_TMP/P_TMP2-across-B1_CALL guard: a
//! miniature CFG analysis over the script's own synthetic shapes
//! (unpatched flagged, patched clean, caller-side save/restore,
//! dead rewrite, branch-exclusive arms, merged path), with the
//! cell set and preserves() recognition derived from the pinned
//! script text, plus self-test/live strings and failfast wiring
//! pins. Ten mutants, all killed with an audit log.

use a2_ephyra_adapter::case::{PcgCase, PcgInput, pcg_gen};
use a2_ephyra_adapter::ptmp_clobber_guard::{
    PCG_MUTATIONS, PcgMut, PcgMutantAudit, pcg_audit_line, pcg_mutation_audit, pcg_pins,
    pcg_tree, pcg_witness_case, run_pcg, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &PcgCase) {
    match run_pcg(c, PcgMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}

fn inp(kind: u8, p0: u32, p1: u32) -> PcgInput {
    PcgInput { kind, p0, p1, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = pcg_tree().expect("pinned tree resolves");
    for (name, ok) in pcg_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    // Clean witness first (A2-1525 rule): a broken probe helper must
    // fail here loudly, not masquerade as mutant kills.
    let case = pcg_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_pcg(&case, PcgMut::Clean).unwrap();
    let b = run_pcg(&case, PcgMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&pcg_witness_case());
    let audit = pcg_mutation_audit();
    assert_eq!(audit.len(), PCG_MUTATIONS.len(), "one audit row per mutant");
    assert!(audit.len() >= 8, "need >=8 targeted mutants");
    for a in &audit {
        eprintln!("{}", pcg_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.is_empty(), "{}: kill reason required", a.mutant);
    }
    let families: std::collections::BTreeSet<&str> =
        audit.iter().map(|a| a.family.as_str()).collect();
    for want in ["guard_core", "selftest_live", "wiring"] {
        assert!(families.contains(want), "missing family {want}: {families:?}");
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-pcg-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<PcgMutantAudit> =
        serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
    let sigs: std::collections::BTreeSet<&str> = audit.iter().map(|a| a.killed_by.as_str()).collect();
    assert!(sigs.len() >= 4, "distinct kill reasons: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default()
        .name("pcg_cases")
        .seed(0xA2_1527)
        .tests(24)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let report = check(&cfg, pcg_gen(), |case: PcgCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "ptmp_clobber_guard_contract property failed:\n{report}");
    let base = Config::default()
        .seed(0xA2_1527)
        .tests(60)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("pcg_shrink"),
        pcg_gen(),
        |c: &PcgCase| c.in_support(),
        |c: &PcgCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("pcg_mutate"),
        pcg_gen(),
        |c: &PcgCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        // every shape x cell: unpatched flags P_TMP2 only; merged flags P_TMP only; rest clean
        PcgCase { inputs: vec![
            inp(0, 0, 0), inp(0, 0, 1), inp(0, 1, 0), inp(0, 1, 1),
            inp(0, 2, 1), inp(0, 3, 0), inp(0, 4, 0), inp(0, 5, 0), inp(0, 5, 1),
        ] },
        // script probes: cells, B1 stop, preserves, self-test case names, 0045 skip, live PASS
        PcgCase { inputs: vec![inp(1, 0, 0), inp(1, 1, 0), inp(1, 2, 0), inp(1, 3, 0), inp(1, 4, 0), inp(1, 5, 0), inp(1, 6, 0)] },
        // wiring probes: failfast self-test + live runs, analyse entry
        PcgCase { inputs: vec![inp(2, 0, 0), inp(2, 1, 0), inp(2, 2, 0), inp(2, 3, 0), inp(2, 4, 0)] },
    ];
    for case in cases {
        assert!(case.in_support(), "unsupported corner: {case:?}");
        pass(&case);
    }
}

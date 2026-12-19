//! A2-1542: ROCK Slice 107 `bulkio_page_bound_and_bench_contract` --
//! pin A2-1539 (`7616875e`): the `bulkio.s copy` 256-B LC page
//! bound (descending candidate rejected at 296 B, window-scoped
//! to the `copy` routine), the three repaired bench invariants
//! plus cross-bank `aux42` cases, and the playbook rejection
//! record. Ten mutants, all killed behaviourally with an audit
//! log (0 build-error, 0 struct-only kills).

use a2_ephyra_adapter::case::{BpbCase, BpbInput, bpb_gen};
use a2_ephyra_adapter::bulkio_page_bound::{
    BPB_MUTATIONS, BpbMut, BpbMutantAudit, bpb_audit_line, bpb_mutation_audit, bpb_pins,
    bpb_tree, bpb_witness_case, run_bpb, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &BpbCase) {
    match run_bpb(c, BpbMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}

fn inp(kind: u8, p0: u32) -> BpbInput {
    BpbInput { kind, p0, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = bpb_tree().expect("pinned tree resolves");
    for (name, ok) in bpb_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    pass(&bpb_witness_case());
    let case = bpb_witness_case();
    assert!(case.in_support());
    let a = run_bpb(&case, BpbMut::Clean).unwrap();
    let b = run_bpb(&case, BpbMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    // Clean witness first (SKILL rule), then the audit; every kill
    // must be behavioural (0 sig=build-error, 0 sig=struct-only).
    pass(&bpb_witness_case());
    let audit = bpb_mutation_audit();
    assert_eq!(audit.len(), BPB_MUTATIONS.len(), "one audit row per mutant");
    assert!(audit.len() >= 8, "need >=8 targeted mutants");
    for a in &audit {
        eprintln!("{}", bpb_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.is_empty(), "{}: kill reason required", a.mutant);
        assert!(
            !a.killed_by.starts_with("build-error:"),
            "{}: killed by build error, not behaviour: {}",
            a.mutant, a.killed_by
        );
        assert!(
            !a.killed_by.starts_with("bpb:struct:"),
            "{}: killed by struct pin only, not behaviour: {}",
            a.mutant, a.killed_by
        );
    }
    let families: std::collections::BTreeSet<&str> =
        audit.iter().map(|a| a.family.as_str()).collect();
    for want in ["page_bound", "candidate_record", "bench_repair", "driver_seeds"] {
        assert!(families.contains(want), "missing family {want}: {families:?}");
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-bpb-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<BpbMutantAudit> =
        serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
    let sigs: std::collections::BTreeSet<&str> = audit.iter().map(|a| a.killed_by.as_str()).collect();
    assert!(sigs.len() >= 5, "distinct kill reasons: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default()
        .name("bpb_cases")
        .seed(0xA2_1542)
        .tests(24)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let report = check(&cfg, bpb_gen(), |case: BpbCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "bulkio_page_bound_and_bench_contract property failed:\n{report}");
    let base = Config::default()
        .seed(0xA2_1542)
        .tests(60)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("bpb_shrink"),
        bpb_gen(),
        |c: &BpbCase| c.in_support(),
        |c: &BpbCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("bpb_mutate"),
        bpb_gen(),
        |c: &BpbCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        // copy window + page arithmetic + penalty record
        BpbCase { inputs: vec![inp(0, 0), inp(0, 1), inp(0, 2), inp(0, 3), inp(0, 4)] },
        // bench repair invariants
        BpbCase { inputs: vec![inp(1, 0), inp(1, 1), inp(1, 2), inp(1, 3), inp(1, 4)] },
        // driver seeds + playbook rejection row
        BpbCase { inputs: vec![inp(2, 0), inp(2, 1), inp(2, 2), inp(2, 3), inp(2, 4), inp(2, 5)] },
    ];
    for case in cases {
        assert!(case.in_support(), "unsupported corner: {case:?}");
        pass(&case);
    }
}

//! A2-1695: ROCK slice `cycle_opt_ed_and_lc_bench_contract` -- see
//! src/ed_lc_bench.rs.

use a2_ephyra_adapter::case::{ElbCase, ElbInput, elb_gen};
use a2_ephyra_adapter::ed_lc_bench::{ELB_MUTATIONS, ElbMut, ElbMutantAudit, elb_audit_line, elb_mutation_audit, elb_pins, elb_tree, elb_witness_case, run_elb, write_audit_json};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &ElbCase) {
    match run_elb(c, ElbMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> ElbInput { ElbInput { kind, p0, p1: 0, p2: 0, p3: 0 } }
#[test]
fn pins_hold_on_pinned_tree() {
    let tree = elb_tree().expect("pinned tree resolves");
    for (name, ok) in elb_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}
#[test]
fn clean_witness_and_replay() {
    pass(&elb_witness_case());
    let case = elb_witness_case();
    assert!(case.in_support());
    let a = run_elb(&case, ElbMut::Clean).unwrap();
    let b = run_elb(&case, ElbMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}
#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&elb_witness_case());
    let audit = elb_mutation_audit();
    assert_eq!(audit.len(), ELB_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", elb_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("elb:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-elb-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<ElbMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}
#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("elb_cases").seed(0xA2_1738).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, elb_gen(), |case: ElbCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "ed_lc_bench_refusal_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1738).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("elb_shrink"), elb_gen(), |c: &ElbCase| c.in_support(), |c: &ElbCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("elb_mutate"), elb_gen(), |c: &ElbCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}
#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        ElbCase { inputs: vec![ElbInput{kind:0,p0:3,p1:3,p2:0,p3:0}] },
        ElbCase { inputs: vec![ElbInput{kind:0,p0:0,p1:0,p2:2,p3:0}] },
        ElbCase { inputs: vec![ElbInput{kind:0,p0:0,p1:0,p2:1,p3:1}] },
        ElbCase { inputs: vec![ElbInput{kind:1,p0:2,p1:0,p2:0,p3:0}] },
        ElbCase { inputs: vec![inp(2, 0), inp(2, 5)] },
        ElbCase { inputs: vec![ElbInput{kind:3,p0:0,p1:0,p2:0,p3:0}] },
    ];
    for case in cases { assert!(case.in_support(), "unsupported corner: {case:?}"); pass(&case); }
}

//! A2-1695: ROCK slice `headroom_wave16_cogs_spflash_blkbench_contract` -- see
//! src/wave16_cogs_spflash.rs.

use a2_ephyra_adapter::case::{W16Case, W16Input, w16_gen};
use a2_ephyra_adapter::wave16_cogs_spflash::{W16_MUTATIONS, W16Mut, W16MutantAudit, w16_audit_line, w16_mutation_audit, w16_pins, w16_tree, w16_witness_case, run_w16, write_audit_json};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &W16Case) {
    match run_w16(c, W16Mut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> W16Input { W16Input { kind, p0, p1: 0, p2: 0, p3: 0 } }
#[test]
fn pins_hold_on_pinned_tree() {
    let tree = w16_tree().expect("pinned tree resolves");
    for (name, ok) in w16_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}
#[test]
fn clean_witness_and_replay() {
    pass(&w16_witness_case());
    let case = w16_witness_case();
    assert!(case.in_support());
    let a = run_w16(&case, W16Mut::Clean).unwrap();
    let b = run_w16(&case, W16Mut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}
#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&w16_witness_case());
    let audit = w16_mutation_audit();
    assert_eq!(audit.len(), W16_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", w16_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("w16:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-w16-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<W16MutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}
#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("w16_cases").seed(0xA2_1758).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, w16_gen(), |case: W16Case| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "wave16_cogs_spflash_refusal_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1758).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("w16_shrink"), w16_gen(), |c: &W16Case| c.in_support(), |c: &W16Case| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("w16_mutate"), w16_gen(), |c: &W16Case| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}
#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        W16Case { inputs: vec![W16Input{kind:0,p0:0,p1:0,p2:0,p3:0}] },
        W16Case { inputs: vec![W16Input{kind:1,p0:2,p1:1,p2:0,p3:0}] },
        W16Case { inputs: vec![W16Input{kind:2,p0:1,p1:2,p2:0,p3:0}] },
        W16Case { inputs: vec![W16Input{kind:3,p0:2,p1:0,p2:0,p3:0}] },
        W16Case { inputs: vec![W16Input{kind:5,p0:0,p1:0,p2:0,p3:0}] },
        W16Case { inputs: vec![W16Input{kind:6,p0:1,p1:0,p2:0,p3:0}] },
        W16Case { inputs: vec![W16Input{kind:8,p0:0,p1:1,p2:0,p3:0}] },
        W16Case { inputs: vec![W16Input{kind:9,p0:3,p1:0,p2:0,p3:0}] },
        W16Case { inputs: vec![inp(10, 0)] },
    ];
    for case in cases { assert!(case.in_support(), "unsupported corner: {case:?}"); pass(&case); }
}

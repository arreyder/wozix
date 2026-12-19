//! A2-1302: ROCK Slice 52 `inetd_telnet_text` -- the A2-1293
//! `inetd.c` `untext()` folding, telnet NVT escaping, `is_telnet`
//! gating and `etc/inetd.conf` `-i` contract against independent
//! Rust models.

use a2_ephyra_adapter::case::{IttCase, IttInput, itt_gen};
use a2_ephyra_adapter::inetd_telnet_text::{
    ITT_MUTATIONS, IttMut, IttMutantAudit, itt_audit_line, itt_mutation_audit, itt_pins,
    itt_tree, itt_witness_case, run_itt, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &IttCase) {
    match run_itt(c, IttMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = itt_tree().expect("pinned tree resolves");
    for (name, ok) in itt_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = itt_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_itt(&case, IttMut::Clean).unwrap();
    let b = run_itt(&case, IttMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_kill() {
    // A2-1518: structured per-mutant audit (itt: mutation <tag> killed=<bool> sig=<kind>).
    let audit = itt_mutation_audit();
    assert_eq!(audit.len(), ITT_MUTATIONS.len(), "one audit row per mutant");
    let mut sigs = std::collections::BTreeSet::new();
    for a in &audit {
        eprintln!("{}", itt_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.is_empty(), "{}: kill reason required", a.mutant);
        sigs.insert(a.killed_by.clone());
    }
    assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-itt-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<IttMutantAudit> =
        serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("itt_cases").seed(0xA2_1302).tests(24).budget(Duration::from_secs(120)).no_regressions();
    let report = check(&cfg, itt_gen(), |case: IttCase| {
        if case.in_support() { pass(&case); }
    });
    assert!(report.passed(), "inetd_telnet_text property failed:\n{report}");
    let base = Config::default().seed(0xA2_1302).tests(60).budget(Duration::from_secs(120)).no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("itt_shrink"),
        itt_gen(),
        |c: &IttCase| c.in_support(),
        |c: &IttCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("itt_mutate"),
        itt_gen(),
        |c: &IttCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn single_ops_cover_each_kind() {
    for inp in [
        IttInput { kind: 0, a: 0, b: 1, c: 0, d: 0 },
        IttInput { kind: 0, a: 7, b: 0, c: 0, d: 0 },
        IttInput { kind: 1, a: 1, b: 0, c: 0, d: 0 },
        IttInput { kind: 1, a: 2, b: 0, c: 2, d: 0 },
        IttInput { kind: 1, a: 2, b: 0, c: 3, d: 0 },
        IttInput { kind: 2, a: 1, b: 2, c: 0, d: 0 },
        IttInput { kind: 2, a: 4, b: 5, c: 0, d: 0 },
        IttInput { kind: 3, a: 1, b: 0, c: 0, d: 0 },
        IttInput { kind: 3, a: 2, b: 0, c: 0, d: 0 },
        IttInput { kind: 3, a: 5, b: 0, c: 0, d: 0 },
        IttInput { kind: 3, a: 6, b: 0, c: 0, d: 0 },
    ] {
        let case = IttCase { inputs: vec![inp] };
        assert!(case.in_support());
        pass(&case);
    }
}

//! A2-1344: ROCK-67 `spflash_direct_root` -- the A2-1337 direct-Minix
//! `SYS_DEVLIST` root resolution, the fail-closed root guard and the
//! `spflash --status` reporting contract against independent Rust models.

use a2_ephyra_adapter::case::{SdrCase, SdrInput, sdr_gen};
use a2_ephyra_adapter::spflash_direct_root::{
    SDR_MUTATIONS, SdrMut, SdrMutantAudit, run_sdr, sdr_audit_line, sdr_mutation_audit,
    sdr_pins, sdr_tree, sdr_witness_case, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &SdrCase) {
    match run_sdr(c, SdrMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = sdr_tree().expect("pinned tree resolves");
    for (name, ok) in sdr_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = sdr_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_sdr(&case, SdrMut::Clean).unwrap();
    let b = run_sdr(&case, SdrMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn all_mutations_kill_on_witness() {
    // A2-1518: structured per-mutant audit (sdr: mutation <tag> killed=<bool> sig=<kind>).
    let audit = sdr_mutation_audit();
    assert_eq!(audit.len(), SDR_MUTATIONS.len(), "one audit row per mutant");
    let mut sigs = std::collections::BTreeSet::new();
    for a in &audit {
        eprintln!("{}", sdr_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.is_empty(), "{}: kill reason required", a.mutant);
        sigs.insert(a.killed_by.clone());
    }
    assert!(sigs.len() >= 5, "distinct signatures: {sigs:?}");
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-sdr-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<SdrMutantAudit> =
        serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("sdr_cases").seed(0xA2_1344).tests(24).budget(Duration::from_secs(120)).no_regressions();
    let report = check(&cfg, sdr_gen(), |case: SdrCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "spflash_direct_root property failed:\n{report}");
    let base = Config::default().seed(0xA2_1344).tests(60).budget(Duration::from_secs(120)).no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("sdr_shrink"),
        sdr_gen(),
        |c: &SdrCase| c.in_support(),
        |c: &SdrCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("sdr_mutate"),
        sdr_gen(),
        |c: &SdrCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn single_ops_cover_each_kind() {
    for inp in [
        SdrInput { kind: 0, a: 0x70, b: 0, c: 0, d: 0 },
        SdrInput { kind: 0, a: 0x00, b: 0, c: 0, d: 0 },
        SdrInput { kind: 1, a: 1, b: 0, c: 0, d: 0 },
        SdrInput { kind: 1, a: 5, b: 1, c: 0, d: 0 },
        SdrInput { kind: 2, a: 0, b: 0, c: 1, d: 4 },
        SdrInput { kind: 2, a: 2, b: 2, c: 2, d: 4 },
        SdrInput { kind: 3, a: 4, b: 2, c: 0, d: 0 },
        SdrInput { kind: 3, a: 6, b: 2, c: 0, d: 0 },
        SdrInput { kind: 3, a: 9, b: 2, c: 0, d: 0 },
        SdrInput { kind: 4, a: 0, b: 9, c: 0, d: 0 },
        SdrInput { kind: 4, a: 2, b: 2, c: 0, d: 0 },
    ] {
        let case = SdrCase { inputs: vec![inp] };
        assert!(case.in_support());
        pass(&case);
    }
}

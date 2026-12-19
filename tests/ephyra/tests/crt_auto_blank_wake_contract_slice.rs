//! A2-1520: ROCK Slice 99 `crt_auto_blank_wake_contract` -- pin the
//! A2-1494 (`cf4a3a17`) `/bin/mshwrap` wake-on-keypress and
//! timeout-precedence semantics ROCK-95 did not pin: prompt-only
//! expiry, foreground saver reap with the wake key consumed there,
//! prompt redraw + idle-clock reset after blank, relay key fold +
//! idle reset, and env > rc.conf > default precedence in
//! `mw_timeout`. Ten mutations, all killed with an audit log.

use a2_ephyra_adapter::case::{CwCase, CwInput, cw_gen};
use a2_ephyra_adapter::crt_auto_blank_wake::{
    CW_MUTATIONS, CwMut, CwMutantAudit, cw_audit_line, cw_mutation_audit, cw_pins, cw_tree,
    cw_witness_case, run_cw, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &CwCase) {
    match run_cw(c, CwMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}

fn inp(kind: u8, p0: u32) -> CwInput {
    CwInput { kind, p0, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = cw_tree().expect("pinned tree resolves");
    for (name, ok) in cw_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = cw_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_cw(&case, CwMut::Clean).unwrap();
    let b = run_cw(&case, CwMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    let audit = cw_mutation_audit();
    assert_eq!(audit.len(), CW_MUTATIONS.len(), "one audit row per mutant");
    assert!(audit.len() >= 8, "need >=8 targeted mutants");
    for a in &audit {
        eprintln!("{}", cw_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.is_empty(), "{}: kill reason required", a.mutant);
    }
    let families: std::collections::BTreeSet<&str> =
        audit.iter().map(|a| a.family.as_str()).collect();
    for want in ["blank_cycle", "idle_clock", "env_precedence", "core_constants"] {
        assert!(families.contains(want), "missing family {want}: {families:?}");
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-cw-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<CwMutantAudit> =
        serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
    let sigs: std::collections::BTreeSet<&str> = audit.iter().map(|a| a.killed_by.as_str()).collect();
    assert!(sigs.len() >= 4, "distinct kill reasons: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default()
        .name("cw_cases")
        .seed(0xA2_1520)
        .tests(24)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let report = check(&cfg, cw_gen(), |case: CwCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "crt_auto_blank_wake_contract property failed:\n{report}");
    let base = Config::default()
        .seed(0xA2_1520)
        .tests(60)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("cw_shrink"),
        cw_gen(),
        |c: &CwCase| c.in_support(),
        |c: &CwCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("cw_mutate"),
        cw_gen(),
        |c: &CwCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        // wake probes: argv, reap, redraw order, last_key resets, prompt-only expiry
        CwCase { inputs: vec![inp(0, 0), inp(0, 1), inp(0, 2), inp(0, 3), inp(0, 4), inp(0, 5)] },
        // env precedence probes: env first, immediate return, scan fallback, default, comment
        CwCase { inputs: vec![inp(1, 0), inp(1, 1), inp(1, 2), inp(1, 3), inp(1, 4)] },
        // modelled wake sequence: expiry blanks+consumes, awake key forwards, one tick early waits
        CwCase { inputs: vec![inp(2, 0), inp(2, 1), inp(2, 2)] },
    ];
    for case in cases {
        assert!(case.in_support(), "unsupported corner: {case:?}");
        pass(&case);
    }
}

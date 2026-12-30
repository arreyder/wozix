//! A2-1540: ROCK Slice 106 `inetd_multisession_and_pty_audit_contract`
//! -- pin A2-1537 (`8a579a39`): five-session back-to-back telnet
//! sim stress (abrupt hangup, re-accept, pair release, zero
//! console collision), the bridge host test's `HELLO\r\n` wait
//! before verdict, and the fail-closed PTY caller audit
//! (`pty_open_any` scan, both-ends-or-fail pair open, inetd drops
//! the session when no pair is free). Ten mutants, all killed
//! behaviourally with an audit log (0 build-error, 0 struct-only).

use a2_ephyra_adapter::case::{ImaCase, ImaInput, ima_gen};
use a2_ephyra_adapter::inetd_multisession_pty_audit::{
    IMA_MUTATIONS, ImaMut, ImaMutantAudit, ima_audit_line, ima_mutation_audit, ima_pins,
    ima_tree, ima_witness_case, run_ima, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &ImaCase) {
    match run_ima(c, ImaMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}

fn inp(kind: u8, p0: u32) -> ImaInput {
    ImaInput { kind, p0, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = ima_tree().expect("pinned tree resolves");
    for (name, ok) in ima_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    pass(&ima_witness_case());
    let case = ima_witness_case();
    assert!(case.in_support());
    let a = run_ima(&case, ImaMut::Clean).unwrap();
    let b = run_ima(&case, ImaMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    // Clean witness first (SKILL rule), then the audit; every kill
    // must be behavioural (0 sig=build-error, 0 sig=struct-only).
    pass(&ima_witness_case());
    let audit = ima_mutation_audit();
    assert_eq!(audit.len(), IMA_MUTATIONS.len(), "one audit row per mutant");
    assert!(audit.len() >= 8, "need >=8 targeted mutants");
    for a in &audit {
        eprintln!("{}", ima_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.is_empty(), "{}: kill reason required", a.mutant);
        assert!(
            !a.killed_by.starts_with("build-error:"),
            "{}: killed by build error, not behaviour: {}",
            a.mutant, a.killed_by
        );
        assert!(
            !a.killed_by.starts_with("ima:struct:"),
            "{}: killed by struct pin only, not behaviour: {}",
            a.mutant, a.killed_by
        );
    }
    let families: std::collections::BTreeSet<&str> =
        audit.iter().map(|a| a.family.as_str()).collect();
    for want in ["pty_allocator", "hello_crlf_wait", "sim_stress", "inetd_fail_closed"] {
        assert!(families.contains(want), "missing family {want}: {families:?}");
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-ima-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<ImaMutantAudit> =
        serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
    let sigs: std::collections::BTreeSet<&str> = audit.iter().map(|a| a.killed_by.as_str()).collect();
    assert!(sigs.len() >= 5, "distinct kill reasons: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default()
        .name("ima_cases")
        .seed(0xA2_1540)
        .tests(24)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let report = check(&cfg, ima_gen(), |case: ImaCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "inetd_multisession_and_pty_audit_contract property failed:\n{report}");
    let base = Config::default()
        .seed(0xA2_1540)
        .tests(60)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("ima_shrink"),
        ima_gen(),
        |c: &ImaCase| c.in_support(),
        |c: &ImaCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("ima_mutate"),
        ima_gen(),
        |c: &ImaCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        // allocator: 5-session sequence on free pairs, all busy, pair0 free, slave-held pair0, pairs 0-1 busy
        ImaCase { inputs: vec![inp(0, 0), inp(0, 1), inp(0, 2), inp(0, 3), inp(0, 4)] },
        // HELLO CRLF wait + sim stress probes
        ImaCase { inputs: vec![inp(1, 0), inp(1, 1), inp(1, 2), inp(1, 3), inp(1, 4)] },
        // sim exhaustion + inetd/pty fail-closed probes
        ImaCase { inputs: vec![inp(2, 0), inp(2, 1), inp(2, 2), inp(2, 3), inp(2, 4), inp(2, 5)] },
    ];
    for case in cases {
        assert!(case.in_support(), "unsupported corner: {case:?}");
        pass(&case);
    }
}

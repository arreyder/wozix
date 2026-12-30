//! A2-1535: ROCK Slice 103 `inetd_disconnect_relisten_contract` --
//! pin A2-1531 (`f4ab83b2`) Part 1: bounded `child_terminate`
//! teardown on abrupt disconnect (WNOHANG grace poll, SIGTERM,
//! SIGKILL at the reap deadline, no unbounded blocking waitpid)
//! and the bounded `relisten` retry loop, modelled tick-exactly
//! over constants parsed from the pinned `inetd.c`. Ten mutants,
//! all killed behaviourally with an audit log.

use a2_ephyra_adapter::case::{IdrCase, IdrInput, idr_gen};
use a2_ephyra_adapter::inetd_disconnect_relisten::{
    IDR_MUTATIONS, IdrMut, IdrMutantAudit, idr_audit_line, idr_mutation_audit, idr_pins,
    idr_tree, idr_witness_case, run_idr, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &IdrCase) {
    match run_idr(c, IdrMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}

fn inp(kind: u8, p0: u32) -> IdrInput {
    IdrInput { kind, p0, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = idr_tree().expect("pinned tree resolves");
    for (name, ok) in idr_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    pass(&idr_witness_case());
    let case = idr_witness_case();
    assert!(case.in_support());
    let a = run_idr(&case, IdrMut::Clean).unwrap();
    let b = run_idr(&case, IdrMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    // Clean witness first (SKILL rule), then the audit; every kill
    // must be behavioural (0 sig=build-error).
    pass(&idr_witness_case());
    let audit = idr_mutation_audit();
    assert_eq!(audit.len(), IDR_MUTATIONS.len(), "one audit row per mutant");
    assert!(audit.len() >= 8, "need >=8 targeted mutants");
    for a in &audit {
        eprintln!("{}", idr_audit_line(a));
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
    for want in ["grace", "reap_deadline", "escalation", "relisten_bound", "anchors"] {
        assert!(families.contains(want), "missing family {want}: {families:?}");
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-idr-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<IdrMutantAudit> =
        serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
    let sigs: std::collections::BTreeSet<&str> = audit.iter().map(|a| a.killed_by.as_str()).collect();
    assert!(sigs.len() >= 4, "distinct kill reasons: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default()
        .name("idr_cases")
        .seed(0xA2_1535)
        .tests(24)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let report = check(&cfg, idr_gen(), |case: IdrCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "inetd_disconnect_relisten_contract property failed:\n{report}");
    let base = Config::default()
        .seed(0xA2_1535)
        .tests(60)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("idr_shrink"),
        idr_gen(),
        |c: &IdrCase| c.in_support(),
        |c: &IdrCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("idr_mutate"),
        idr_gen(),
        |c: &IdrCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        // child_terminate scenarios: own exit, TERM exit, stubborn, grace-boundary, late exit
        IdrCase { inputs: vec![inp(0, 0), inp(0, 1), inp(0, 2), inp(0, 3), inp(0, 4)] },
        // relisten attempts: immediate, host-test settle (3 calls), boundary 16, exhausted
        IdrCase { inputs: vec![inp(1, 0), inp(1, 2), inp(1, 15), inp(1, 16), inp(1, 17)] },
        // controlling-statement probes on child_terminate/relisten bodies + anchors
        IdrCase { inputs: vec![inp(2, 0), inp(2, 1), inp(2, 2), inp(2, 3), inp(2, 4), inp(2, 5)] },
    ];
    for case in cases {
        assert!(case.in_support(), "unsupported corner: {case:?}");
        pass(&case);
    }
}

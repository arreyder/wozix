//! A2-1525: ROCK Slice 100 `pty_sync_ptmp_contract` -- pin the
//! A2-1521 (`8a9948d5`) patch-0045 `P_TMP`/`P_TMP2` preservation
//! around `PRC_PTY_SYNC` in `PRC_INC_OBJ_A`, the hardened
//! `check-crtidle-sim.py` external-output gate, and the
//! `/bin/msh` wiring. Ten mutations, all killed with an audit log.

use a2_ephyra_adapter::case::{PspCase, PspInput, psp_gen};
use a2_ephyra_adapter::pty_sync_ptmp::{
    PSP_MUTATIONS, PspMut, PspMutantAudit, psp_audit_line, psp_mutation_audit, psp_pins,
    psp_tree, psp_witness_case, run_psp, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &PspCase) {
    match run_psp(c, PspMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}

fn inp(kind: u8, p0: u32) -> PspInput {
    PspInput { kind, p0, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = psp_tree().expect("pinned tree resolves");
    for (name, ok) in psp_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = psp_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_psp(&case, PspMut::Clean).unwrap();
    let b = run_psp(&case, PspMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    let audit = psp_mutation_audit();
    assert_eq!(audit.len(), PSP_MUTATIONS.len(), "one audit row per mutant");
    assert!(audit.len() >= 8, "need >=8 targeted mutants");
    for a in &audit {
        eprintln!("{}", psp_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.is_empty(), "{}: kill reason required", a.mutant);
    }
    let families: std::collections::BTreeSet<&str> =
        audit.iter().map(|a| a.family.as_str()).collect();
    for want in ["save", "restore_lifo", "pty_arm", "harness", "wiring"] {
        assert!(families.contains(want), "missing family {want}: {families:?}");
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-psp-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<PspMutantAudit> =
        serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
    let sigs: std::collections::BTreeSet<&str> = audit.iter().map(|a| a.killed_by.as_str()).collect();
    assert!(sigs.len() >= 4, "distinct kill reasons: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default()
        .name("psp_cases")
        .seed(0xA2_1525)
        .tests(24)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let report = check(&cfg, psp_gen(), |case: PspCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "pty_sync_ptmp_contract property failed:\n{report}");
    let base = Config::default()
        .seed(0xA2_1525)
        .tests(60)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("psp_shrink"),
        psp_gen(),
        |c: &PspCase| c.in_support(),
        |c: &PspCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("psp_mutate"),
        psp_gen(),
        |c: &PspCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        // save/restore order probes anchored on jsr/pla/sta controlling statements
        PspCase { inputs: vec![inp(0, 0), inp(0, 1), inp(0, 2), inp(0, 3), inp(0, 4), inp(0, 5)] },
        // modelled inherit scenarios: master, slave, socket
        PspCase { inputs: vec![inp(1, 0), inp(1, 1), inp(1, 2)] },
        // harness + wiring probes
        PspCase { inputs: vec![inp(2, 0), inp(2, 1), inp(2, 2), inp(2, 3), inp(2, 4)] },
    ];
    for case in cases {
        assert!(case.in_support(), "unsupported corner: {case:?}");
        pass(&case);
    }
}

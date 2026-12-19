//! A2-1500: ROCK Slice 95 `crt_auto_blank_contract` -- pin the A2-1494
//! (`cf4a3a17`) `P2-CRT-AUTO-BLANK` invariants. The pinned
//! `crtidle_core.h` runs as a generated host driver over timeout
//! parsing, the byte-wise `/etc/rc.conf` scanner, the local-console
//! device gate, idle deadline / poll arithmetic and the clean-prompt
//! tail matcher; `mshwrap.c` call sites and the `etc/rc.conf` default
//! are text-pinned. Sixteen mutations, all killed with an audit log.

use a2_ephyra_adapter::case::{CabCase, CabInput, cab_gen};
use a2_ephyra_adapter::crt_auto_blank::{
    CAB_MUTATIONS, CabMut, CabMutantAudit, cab_audit_line, cab_mutation_audit, cab_pins,
    cab_tree, cab_witness_case, run_cab, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &CabCase) {
    match run_cab(c, CabMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}

fn inp(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32) -> CabInput {
    CabInput { kind, p0, p1, p2, p3, p4: 0, p5: 0, p6: 0, p7: 0 }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = cab_tree().expect("pinned tree resolves");
    for (name, ok) in cab_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = cab_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_cab(&case, CabMut::Clean).unwrap();
    let b = run_cab(&case, CabMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    let audit = cab_mutation_audit();
    assert_eq!(audit.len(), CAB_MUTATIONS.len(), "one audit row per mutant");
    assert!(audit.len() >= 8, "need >=8 targeted mutants");
    for a in &audit {
        eprintln!("{}", cab_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.is_empty(), "{}: kill reason required", a.mutant);
    }
    let families: std::collections::BTreeSet<&str> =
        audit.iter().map(|a| a.family.as_str()).collect();
    for want in ["parse", "scan", "console", "deadline", "tail", "mshwrap_text", "rc_conf"] {
        assert!(families.contains(want), "missing family {want}: {families:?}");
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-cab-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<CabMutantAudit> =
        serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
    let sigs: std::collections::BTreeSet<&str> = audit.iter().map(|a| a.killed_by.as_str()).collect();
    assert!(sigs.len() >= 4, "distinct kill reasons: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default()
        .name("cab_cases")
        .seed(0xA2_1500)
        .tests(24)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let report = check(&cfg, cab_gen(), |case: CabCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "crt_auto_blank_contract property failed:\n{report}");
    let base = Config::default()
        .seed(0xA2_1500)
        .tests(60)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("cab_shrink"),
        cab_gen(),
        |c: &CabCase| c.in_support(),
        |c: &CabCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("cab_mutate"),
        cab_gen(),
        |c: &CabCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        // parse: default, zero-disables, negative/invalid, clamp, leading zeros
        CabCase { inputs: vec![inp(0, 0, 0, 0, 0), inp(0, 1, 0, 0, 0), inp(0, 3, 0, 0, 0), inp(0, 4, 0, 0, 0), inp(0, 5, 0, 0, 0), inp(0, 9, 0, 0, 0), inp(0, 11, 0, 0, 0)] },
        // scan: comment line, first-wins, EOF no newline, CR, high-bit, clamp, bad value
        CabCase { inputs: vec![inp(1, 1, 0, 0, 0), inp(1, 2, 0, 0, 0), inp(1, 6, 0, 0, 0), inp(1, 8, 0, 0, 0), inp(1, 9, 0, 0, 0), inp(1, 10, 0, 0, 0), inp(1, 5, 0, 0, 0), inp(1, 11, 0, 0, 0), inp(1, 12, 0, 0, 0)] },
        // console gate: $80-$83 local, $84/$85 serial/$86-$8D PTY/file bytes bypass
        CabCase { inputs: vec![inp(2, 0x80, 0, 0, 0), inp(2, 0x83, 0, 0, 0), inp(2, 0x84, 0, 0, 0), inp(2, 0x85, 0, 0, 0), inp(2, 0x86, 0, 0, 0), inp(2, 0x8D, 0, 0, 0), inp(2, 0, 0, 0, 0)] },
        // deadline: exact expiry, one tick early, zero disables, tick wraparound, poll ceil
        CabCase { inputs: vec![inp(3, 2, 0, 18000, 0), inp(3, 2, 0, 17999, 0), inp(3, 0, 0, 999999, 0), inp(3, 1, 0xFFFF_FFF0, 100, 0), inp(3, 2, 1000, 61, 0), inp(3, 3, 0, 100, 0)] },
        // prompt tail: clean prompt, mid-command non-match, short tail, empty prompt, masked high-bit
        CabCase { inputs: vec![inp(4, 0, 0, 0, 0), inp(4, 1, 0, 0, 0), inp(4, 2, 0, 0, 0), inp(4, 3, 0, 0, 0), inp(4, 4, 0, 0, 0), inp(4, 5, 0, 0, 0), inp(4, 7, 0, 0, 0)] },
        // full gate: local+expired blanks; serial or disabled never blanks; wrap-safe
        CabCase { inputs: vec![inp(5, 2, 0x80, 18000, 0), inp(5, 2, 0x85, 18000, 0), inp(5, 0, 0x80, 18000, 0), inp(5, 1, 0x83, 100, 1), inp(5, 2, 0x8D, 99999, 0)] },
    ];
    for case in cases {
        assert!(case.in_support(), "unsupported corner: {case:?}");
        pass(&case);
    }
}

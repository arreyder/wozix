//! A2-1532: ROCK Slice 102 `oft_tags_and_poll_gate_contract` -- pin
//! A2-1509 (`c81ad644`): pairwise-distinct `OFT_*` tags via the
//! `check-oft-tags.py` scan model over its self-test fixture shapes
//! (good, PTYM=SOCK dup, PTYS=PTYM dup, hex forms, same-name
//! redefinition), and the a2xterm multi-fd poll gate that reads the
//! PTY only when its own bit is set. Ten mutants, all killed.

use a2_ephyra_adapter::case::{OtpCase, OtpInput, otp_gen};
use a2_ephyra_adapter::oft_tags_poll_gate::{
    OTP_MUTATIONS, OtpMut, OtpMutantAudit, otp_audit_line, otp_mutation_audit, otp_pins,
    otp_tree, otp_witness_case, run_otp, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &OtpCase) {
    match run_otp(c, OtpMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}

fn inp(kind: u8, p0: u32) -> OtpInput {
    OtpInput { kind, p0, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = otp_tree().expect("pinned tree resolves");
    for (name, ok) in otp_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    pass(&otp_witness_case());
    let case = otp_witness_case();
    assert!(case.in_support());
    let a = run_otp(&case, OtpMut::Clean).unwrap();
    let b = run_otp(&case, OtpMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&otp_witness_case());
    let audit = otp_mutation_audit();
    assert_eq!(audit.len(), OTP_MUTATIONS.len(), "one audit row per mutant");
    assert!(audit.len() >= 8, "need >=8 targeted mutants");
    for a in &audit {
        eprintln!("{}", otp_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.is_empty(), "{}: kill reason required", a.mutant);
    }
    let families: std::collections::BTreeSet<&str> =
        audit.iter().map(|a| a.family.as_str()).collect();
    for want in ["tag_scan", "poll_gate", "wiring"] {
        assert!(families.contains(want), "missing family {want}: {families:?}");
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-otp-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<OtpMutantAudit> =
        serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
    let sigs: std::collections::BTreeSet<&str> = audit.iter().map(|a| a.killed_by.as_str()).collect();
    assert!(sigs.len() >= 4, "distinct kill reasons: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default()
        .name("otp_cases")
        .seed(0xA2_1532)
        .tests(24)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let report = check(&cfg, otp_gen(), |case: OtpCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "oft_tags_and_poll_gate_contract property failed:\n{report}");
    let base = Config::default()
        .seed(0xA2_1532)
        .tests(60)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("otp_shrink"),
        otp_gen(),
        |c: &OtpCase| c.in_support(),
        |c: &OtpCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("otp_mutate"),
        otp_gen(),
        |c: &OtpCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        // tag-scan fixtures: good, PTYM=SOCK, PTYS=PTYM, hex clash, hex distinct, same-name
        OtpCase { inputs: vec![inp(0, 0), inp(0, 1), inp(0, 2), inp(0, 3), inp(0, 4), inp(0, 5)] },
        // poll-gate probes: gate before read, own bit, read inside gate, note, single-fd, wmask
        OtpCase { inputs: vec![inp(1, 0), inp(1, 1), inp(1, 2), inp(1, 3), inp(1, 4), inp(1, 5)] },
        // script/wiring probes: wiring, TAG regex, clash condition, hex parse, dup fixture, message
        OtpCase { inputs: vec![inp(2, 0), inp(2, 1), inp(2, 2), inp(2, 3), inp(2, 4), inp(2, 5)] },
    ];
    for case in cases {
        assert!(case.in_support(), "unsupported corner: {case:?}");
        pass(&case);
    }
}

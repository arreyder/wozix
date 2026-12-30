//! A2-1511: ROCK Slice 97 `oft_tag_ksock_pty_contract` -- pin the
//! A2-1498 (`4a22fb1c`) OFT tag-collision fix. The slice parses every
//! `OFT_* equ` in the pinned 0039 patch, extracts the ordered
//! `cmp #OFT_*` dispatch compares for read/write/poll/inc-obj/dec,
//! and simulates value routing: a socket fd must reach the socket
//! (or non-PTY) arm on every operation, PTY ends only their PTY
//! arms. Thirteen faithful mutants, all killed with an audit log.

use a2_ephyra_adapter::case::{OtCase, OtInput, ot_gen};
use a2_ephyra_adapter::oft_tag_ksock_pty::{
    OT_MUTATIONS, OtMut, OtMutantAudit, ot_mutation_audit, ot_pins, ot_tree,
    ot_witness_case, run_ot, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &OtCase) {
    match run_ot(c, OtMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}

fn inp(kind: u8, p0: u32, p1: u32) -> OtInput {
    OtInput { kind, p0, p1, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = ot_tree().expect("pinned tree resolves");
    for (name, ok) in ot_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = ot_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_ot(&case, OtMut::Clean).unwrap();
    let b = run_ot(&case, OtMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    let audit = ot_mutation_audit();
    assert_eq!(audit.len(), OT_MUTATIONS.len(), "one audit row per mutant");
    assert!(audit.len() >= 8, "need >=8 targeted mutants");
    for a in &audit {
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.is_empty(), "{}: kill reason required", a.mutant);
    }
    let families: std::collections::BTreeSet<&str> =
        audit.iter().map(|a| a.family.as_str()).collect();
    for want in ["tags", "rw_dispatch", "poll_dispatch", "inc_dec", "abi_script"] {
        assert!(families.contains(want), "missing family {want}: {families:?}");
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-ot-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<OtMutantAudit> =
        serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
    let sigs: std::collections::BTreeSet<&str> = audit.iter().map(|a| a.killed_by.as_str()).collect();
    assert!(sigs.len() >= 4, "distinct kill reasons: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default()
        .name("ot_cases")
        .seed(0xA2_1511)
        .tests(24)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let report = check(&cfg, ot_gen(), |case: OtCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "oft_tag_ksock_pty_contract property failed:\n{report}");
    let base = Config::default()
        .seed(0xA2_1511)
        .tests(60)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("ot_shrink"),
        ot_gen(),
        |c: &OtCase| c.in_support(),
        |c: &OtCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("ot_mutate"),
        ot_gen(),
        |c: &OtCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    // tag indices: 0=BLK 1=SOCK 2=PTYM 3=PTYS; route tags: 0=SOCK 1=PTYM 2=PTYS
    let cases = [
        // every tag value
        OtCase { inputs: vec![inp(0, 0, 0), inp(0, 1, 0), inp(0, 2, 0), inp(0, 3, 0)] },
        // read + write routing for all three ends (ops 0,1)
        OtCase { inputs: vec![inp(1, 0, 0), inp(1, 0, 1), inp(1, 0, 2), inp(1, 1, 0), inp(1, 1, 1), inp(1, 1, 2)] },
        // poll routing: PTY ends answered by PRC_POLL_PTY, socket never
        OtCase { inputs: vec![inp(1, 2, 0), inp(1, 2, 1), inp(1, 2, 2)] },
        // inc-obj refcount routing + PTY_DEC direction + close fallthrough
        OtCase { inputs: vec![inp(1, 3, 0), inp(1, 3, 1), inp(1, 3, 2), inp(1, 4, 0), inp(1, 4, 1), inp(1, 4, 2)] },
        // uniqueness + abi staging tag
        OtCase { inputs: vec![inp(2, 0, 0), inp(3, 0, 0)] },
    ];
    for case in cases {
        assert!(case.in_support(), "unsupported corner: {case:?}");
        pass(&case);
    }
}

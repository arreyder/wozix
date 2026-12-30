//! A2-1493: ROCK Slice 93 `dead_code_trampolines` -- pin the
//! A2-1490 (`16886614`) `check-dead-code.py` trampoline rooting and
//! the 0043 dead-routine reclaim. The pinned gate runs under
//! `python3 -I -B` against synthetic Merlin/ca65 listings rendered
//! from generated cases and its JSON report is compared against the
//! independent Rust model. Ten mutations, all killed with per-mutant
//! audit logging.

use a2_ephyra_adapter::case::{DctCase, DctInput, DCT_NONE, dct_gen};
use a2_ephyra_adapter::dead_code_trampolines::{
    DCT_MUTATIONS, DCT_REMOVED_BYTES, DctMut, DctMutantAudit, dct_mutation_audit, dct_pins,
    dct_tree, dct_witness_case, run_dct,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &DctCase) {
    match run_dct(c, DctMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}

fn inp(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> DctInput {
    DctInput { kind, p0, p1, p2, p3, p4, p5, p6, p7 }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = dct_tree().expect("pinned tree resolves");
    for (name, ok) in dct_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
    assert_eq!(DCT_REMOVED_BYTES, 382);
}

#[test]
fn clean_witness_and_replay() {
    let case = dct_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_dct(&case, DctMut::Clean).unwrap();
    let b = run_dct(&case, DctMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
    assert!(a.selftest, "pinned --self-test must pass");
}

#[test]
fn mutations_all_killed_with_audit_log() {
    let audit = dct_mutation_audit();
    assert_eq!(audit.len(), DCT_MUTATIONS.len(), "one audit row per mutant");
    for a in &audit {
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.is_empty(), "{}: kill reason required", a.mutant);
    }
    let families: std::collections::BTreeSet<&str> =
        audit.iter().map(|a| a.family.as_str()).collect();
    for want in ["trampoline", "allowlist", "dead_detection", "self_test"] {
        assert!(families.contains(want), "missing family {want}: {families:?}");
    }
    // Durable per-mutant audit log round-trips.
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-dct-audit-{}.json", std::process::id())));
    std::fs::write(&path, serde_json::to_string_pretty(&audit).unwrap()).expect("audit write");
    let back: Vec<DctMutantAudit> =
        serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
    let mut sigs = std::collections::BTreeSet::new();
    for a in &audit {
        sigs.insert(a.killed_by.clone());
    }
    assert!(sigs.len() >= 4, "distinct kill reasons: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default()
        .name("dct_cases")
        .seed(0xA2_1493)
        .tests(24)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let report = check(&cfg, dct_gen(), |case: DctCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "dead_code_trampolines property failed:\n{report}");
    let base = Config::default()
        .seed(0xA2_1493)
        .tests(60)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("dct_shrink"),
        dct_gen(),
        |c: &DctCase| c.in_support(),
        |c: &DctCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("dct_mutate"),
        dct_gen(),
        |c: &DctCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    // KSEG sym trampoline root: RT_1 dead >=16 must stay live.
    let kseg_sym = DctCase {
        inputs: vec![
            inp(0, 0, 16, 1, 1, 0, 0, DCT_NONE, 0),
            inp(0, 1, 30, DCT_NONE, 0, 0, 0, DCT_NONE, 0),
        ],
    };
    // B1 sym trampoline root.
    let b1_sym = DctCase {
        inputs: vec![
            inp(0, 0, 16, 1, 2, 0, 0, DCT_NONE, 0),
            inp(0, 1, 30, DCT_NONE, 0, 0, 0, DCT_NONE, 0),
        ],
    };
    // Address-form trampoline root (target in the listing's last file).
    let addr_form = DctCase {
        inputs: vec![
            inp(0, 0, 16, 1, 3, 0, 0, DCT_NONE, 0),
            inp(0, 1, 30, DCT_NONE, 0, 0, 0, DCT_NONE, 0),
        ],
    };
    // Gap/comment trampolines must NOT root: RT_1 stays a finding.
    let gap = DctCase {
        inputs: vec![
            inp(0, 0, 16, DCT_NONE, 4, 0, 0, 1, 0),
            inp(0, 1, 30, DCT_NONE, 0, 0, 0, DCT_NONE, 0),
        ],
    };
    let commented = DctCase {
        inputs: vec![
            inp(0, 0, 16, DCT_NONE, 5, 0, 0, 1, 0),
            inp(0, 1, 30, DCT_NONE, 0, 0, 0, DCT_NONE, 0),
        ],
    };
    // Comment-separated operand still roots.
    let sep = DctCase {
        inputs: vec![
            inp(0, 0, 16, 1, 6, 0, 0, DCT_NONE, 0),
            inp(0, 1, 30, DCT_NONE, 0, 0, 0, DCT_NONE, 0),
        ],
    };
    // Allowlist: VR_INS out of findings, retired LP_BYEDET flagged.
    let allow = DctCase {
        inputs: vec![
            inp(0, 0, 30, DCT_NONE, 0, 0, 0, DCT_NONE, 0),
            inp(0, 1, 30, DCT_NONE, 0, 1, 0, DCT_NONE, 0),
            inp(0, 2, 30, DCT_NONE, 0, 2, 0, DCT_NONE, 0),
            inp(2, 0, 0, 0, 0, 0, 0, 0, 0),
        ],
    };
    // Min-size boundary: code 16 flagged, code 13 below the threshold.
    let boundary = DctCase {
        inputs: vec![
            inp(0, 0, 16, DCT_NONE, 0, 0, 0, DCT_NONE, 0),
            inp(0, 1, 15, DCT_NONE, 0, 0, 0, DCT_NONE, 0),
        ],
    };
    // Fall-through: RT_8 live only through RT_7's fall-through.
    let fallthrough = DctCase {
        inputs: vec![
            inp(0, 0, 30, 7, 0, 0, 0, DCT_NONE, 0),
            inp(0, 1, 30, DCT_NONE, 0, 0, 0, DCT_NONE, 0),
            inp(0, 2, 30, DCT_NONE, 0, 0, 0, DCT_NONE, 0),
            inp(0, 3, 30, DCT_NONE, 0, 0, 0, DCT_NONE, 0),
            inp(0, 4, 30, DCT_NONE, 0, 0, 0, DCT_NONE, 0),
            inp(0, 5, 30, DCT_NONE, 0, 0, 0, DCT_NONE, 0),
            inp(0, 6, 30, DCT_NONE, 0, 0, 0, DCT_NONE, 0),
            inp(0, 7, 6, DCT_NONE, 0, 0, 1, DCT_NONE, 0),
            inp(0, 8, 30, DCT_NONE, 0, 0, 0, DCT_NONE, 0),
            inp(1, 0, 0, 0, 0, 0, 0, 0, 0),
        ],
    };
    // Bank-1 export roots: extra dead island labels must be caught.
    let bank1 = DctCase {
        inputs: vec![
            inp(0, 0, 30, DCT_NONE, 0, 0, 0, DCT_NONE, 0),
            inp(1, 0, 0, 0, 0, 0, 0, 0, 0),
            inp(4, 3, 0, 0, 0, 0, 0, 0, 0),
        ],
    };
    for case in [kseg_sym, b1_sym, addr_form, gap, commented, sep, allow, boundary, fallthrough, bank1] {
        assert!(case.in_support(), "unsupported corner: {case:?}");
        pass(&case);
    }
}

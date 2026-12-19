//! A2-1986: ROCK slice `find_wide_dirent_readdirw` -- see
//! src/find_wide_dirent_readdirw.rs.
use a2_ephyra_adapter::case::{FwdCase, FwdInput, fwd_gen, fwd_shrink_candidates};
use a2_ephyra_adapter::find_wide_dirent_readdirw::{
    FWD_MUTATIONS, FwdMut, FwdMutantAudit, Door, fwd_audit_line, fwd_clean_shape, fwd_fixture,
    fwd_mutation_audit, fwd_pins, fwd_read, fwd_tree, fwd_witness_case, run_fwd, write_audit_json,
    RdState,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &FwdCase) {
    match run_fwd(c, FwdMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, a: u32, b: u32, c: u32) -> FwdInput {
    FwdInput { kind, a, b, c }
}

#[test]
fn pins_hold_on_pinned_tree() {
    // TCB boundary: the patch and the synthesizer come from 656ee89d, and
    // the model's wide offsets are derived from the patch's own equates.
    let tree = fwd_tree().expect("pinned tree resolves");
    for (name, ok) in fwd_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_shape_truth_table() {
    assert_eq!(
        fwd_clean_shape().expect("clean shape"),
        "witness[inputs=13 calls=15 classic=7 wide=8]"
    );
}

#[test]
fn truth_table() {
    // One killer per mutant: the failure class each defect represents.
    let kills = [
        (inp(3, 2, 4, 0), FwdMut::Len15Cap),
        (inp(2, 0, 3, 0), FwdMut::NoFoff),
        (inp(9, 0, 10, 0), FwdMut::FoffNotReset),
        (inp(10, 0, 11, 0), FwdMut::Shpth2NoReset),
        (inp(2, 0, 3, 0), FwdMut::NoContinuation),
        (inp(2, 0, 3, 0), FwdMut::ContOff1),
        (inp(7, 0, 8, 0), FwdMut::NoClamp30),
        (inp(5, 9, 6, 0), FwdMut::NoEntlenGuard),
        (inp(6, 0, 7, 0), FwdMut::WideAtAnyLen),
        (inp(3, 2, 4, 0), FwdMut::FoldContinuation),
        (inp(2, 0, 3, 0), FwdMut::StTypeNibble),
        (inp(0, 3, 1, 0), FwdMut::NoNul),
        (inp(2, 0, 3, 0), FwdMut::NoWideFlag),
    ];
    for (case, m) in kills {
        let c = FwdCase { inputs: vec![case] };
        assert!(c.in_support());
        let r = run_fwd(&c, m).unwrap();
        assert!(!r.passed, "{} survived on kind {}", m.tag(), case.kind);
    }
}

#[test]
fn record_layout_boundaries() {
    // The door, not the entry, selects the layout: a classic consumer of a
    // 56-byte entry still gets 15 characters and classic field offsets.
    let (src, steps) = fwd_fixture(&inp(8, 0, 9, 0));
    assert_eq!(steps[0].door, Door::Classic);
    let mut st = RdState::default();
    let r = fwd_read(&mut st, &steps[0], FwdMut::Clean).expect("classic read");
    assert_eq!(r.len, 15, "classic record must cap at 15");
    assert!(!r.wide);
    assert_eq!(r.name.len(), 15);
    assert_eq!(r.ftype, src.ftype);
    assert_eq!(r.stype, src.stype);
    assert!(r.nul_ok && !r.overflow);
    // ... while the wide door on the same entry carries all 18 characters.
    let (src, steps) = fwd_fixture(&inp(3, 2, 4, 0));
    let mut st = RdState::default();
    let r = fwd_read(&mut st, &steps[0], FwdMut::Clean).expect("wide read");
    assert_eq!(r.len as usize, src.name.len());
    assert!(r.wide);
    assert_eq!(r.name, src.name.as_bytes().iter().map(|c| c | 0x80).collect::<Vec<u8>>());
    assert_eq!(r.blocks, src.blocks);
    // A wide door on a 39-byte block must ignore the next entry's byte 0.
    let (_, steps) = fwd_fixture(&inp(5, 9, 6, 0));
    let mut st = RdState::default();
    let r = fwd_read(&mut st, &steps[0], FwdMut::Clean).expect("guarded read");
    assert_eq!(r.len, 10, "e[39] of a narrow block is not a length");
    // shpth2's direct classic call after a wide door must reset RD_FOFF.
    let (_, steps) = fwd_fixture(&inp(10, 0, 11, 0));
    let mut st = RdState::default();
    let _ = fwd_read(&mut st, &steps[0], FwdMut::Clean).expect("wide first");
    let r = fwd_read(&mut st, &steps[1], FwdMut::Clean).expect("shpth2 second");
    assert_eq!(r.len, 15);
    assert_eq!(r.ftype, 0x04);
}

#[test]
fn clean_witness_and_replay() {
    pass(&fwd_witness_case());
    let case = fwd_witness_case();
    assert!(case.in_support());
    let a = run_fwd(&case, FwdMut::Clean).unwrap();
    let b = run_fwd(&case, FwdMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&fwd_witness_case());
    let audit = fwd_mutation_audit();
    assert_eq!(audit.len(), FWD_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", fwd_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        // a `sig=build-error` kill never exercised the behaviour
        assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-fwd-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<FwdMutantAudit> =
        serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("fwd_cases").seed(0xA2_1986).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, fwd_gen(), |case: FwdCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "find_wide_dirent_readdirw property failed:\n{report}");
    let base = Config::default().seed(0xA2_1986).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("fwd_shrink"), fwd_gen(), |c: &FwdCase| c.in_support(), |c: &FwdCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("fwd_mutate"), fwd_gen(), |c: &FwdCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn shrink_candidates_are_bounded_and_smaller() {
    let c = FwdCase { inputs: vec![inp(3, 5, 4, 2), inp(9, 0, 10, 1)] };
    let cands = fwd_shrink_candidates(&c);
    assert!(!cands.is_empty() && cands.len() <= 16, "candidate count {} must be bounded", cands.len());
    for cand in &cands {
        assert!(cand.size() < c.size(), "candidate not smaller");
        assert!(cand.in_support(), "candidate out of support");
    }
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        inp(0, 3, 1, 0),
        inp(1, 0, 2, 1),
        inp(2, 0, 3, 0),
        inp(3, 2, 4, 0),
        inp(4, 0, 5, 0),
        inp(5, 9, 6, 0),
        inp(6, 0, 7, 0),
        inp(7, 0, 8, 0),
        inp(8, 0, 9, 0),
        inp(9, 0, 10, 0),
        inp(10, 0, 11, 0),
    ];
    for case in cases {
        let c = FwdCase { inputs: vec![case] };
        assert!(c.in_support());
        pass(&c);
    }
}

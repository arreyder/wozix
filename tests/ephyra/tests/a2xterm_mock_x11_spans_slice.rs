//! A2-1464: ROCK Slice 85 `a2xterm_mock_x11_spans` -- the A2-1428
//! (`776ec092`) `scripts/a2xterm-mock-x11.py` span-to-row assembly,
//! span-aware exit trigger and finalize-on-timeout. The pinned mock's
//! real `Mock.row()`/`Mock.serve()` run under `python3 -I -B` against
//! synthetic X11 request streams and every observable is compared with
//! the independent Rust model: assembled 80-column rows (`col = x/8`,
//! clamped, later spans overwrite, out-of-order), the marker firing on
//! the assembled row exactly once in either draw order and on either
//! cell row, the incomplete marker never firing, and `finalize()` always
//! running when the stream ends. Seven mutations, all killed.

use a2_ephyra_adapter::a2xterm_mock_x11_spans::{
    XM_MUTATIONS, XmMut, run_xm, xm_pins, xm_tree, xm_witness_case,
};
use a2_ephyra_adapter::case::{XmCase, XmInput, xm_gen};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &XmCase) {
    match run_xm(c, XmMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

fn asm(p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> XmInput {
    XmInput { kind: 0, p0, p1, p2, p3, p4, p5, p6, p7 }
}

fn trig(split: u32, order: u32, row: u32, mode: u32) -> XmInput {
    XmInput { kind: 1, p0: split, p1: order, p2: row, p3: mode, p4: 0, p5: 0, p6: 0, p7: 0 }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = xm_tree().expect("pinned tree resolves");
    for (name, ok) in xm_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = xm_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_xm(&case, XmMut::Clean).unwrap();
    let b = run_xm(&case, XmMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_kill() {
    let case = xm_witness_case();
    let mut sigs = std::collections::BTreeSet::new();
    for m in XM_MUTATIONS {
        let r = run_xm(&case, m).expect("run mutant");
        assert!(!r.passed, "mutation {m:?} survived");
        sigs.insert(r.failure_signature.expect("signature"));
    }
    assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default()
        .name("xm_cases")
        .seed(0xA2_1464)
        .tests(24)
        .budget(Duration::from_secs(240))
        .no_regressions();
    let report = check(&cfg, xm_gen(), |case: XmCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "a2xterm_mock_x11_spans property failed:\n{report}");
    let base = Config::default()
        .seed(0xA2_1464)
        .tests(60)
        .budget(Duration::from_secs(240))
        .no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("xm_shrink"),
        xm_gen(),
        |c: &XmCase| c.in_support(),
        |c: &XmCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("xm_mutate"),
        xm_gen(),
        |c: &XmCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        // Assembly: overlap, right clamp, out-of-order, row 1, single span.
        asm(0, 40, 10, 40, 20, 40, 0, 0),
        asm(60, 40, 70, 40, 76, 40, 0, 0),
        asm(0, 40, 10, 40, 20, 40, 1, 0),
        asm(0, 5, 5, 5, 10, 5, 0, 1),
        asm(79, 1, 0, 0, 0, 0, 0, 0),
        // Trigger: both draw orders, both rows, every split.
        trig(1, 0, 0, 0),
        trig(2, 0, 0, 0),
        trig(2, 1, 0, 0),
        trig(3, 0, 1, 0),
        trig(3, 1, 1, 0),
        trig(4, 0, 0, 0),
        // The incomplete marker must never fire and still finalizes.
        trig(2, 0, 0, 1),
        trig(2, 1, 1, 1),
    ];
    for c in cases {
        let case = XmCase { inputs: vec![c] };
        assert!(case.in_support(), "unsupported single op: {case:?}");
        pass(&case);
    }
}

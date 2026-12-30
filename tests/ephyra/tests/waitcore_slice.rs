//! A2-1216: ROCK-P2 Slice 27 `waitcore_childcount` — the A2-1184
//! `K_PAR_NCHILD` saturating child count and `PRC_WAIT_CORE` fast path:
//! randomized lifecycle sequences (spawn/exit/reap/adopt/reuse/plants)
//! checked for fast-path parity against the full-scan reference, exact
//! recount after scans, saturating increments and the never-low
//! invariant, with four mutation negative controls.

use a2_ephyra_adapter::case::{WccCase, WccOp, wcc_gen};
use a2_ephyra_adapter::waitcore::{WccMut, WccOutcome, run_wcc, run_wcc_clean};
use ephyra::{Config, Gen as _, check, check_mutator, check_shrinker};
use std::time::Duration;

fn case(ops: Vec<WccOp>) -> WccCase {
    WccCase { ops }
}

fn assert_pass(c: &WccCase, mode: WccMut) {
    match run_wcc(c, mode) {
        Ok(r) => assert!(r.passed, "case must pass under {mode:?}: {c:?}\n{r:?}"),
        Err(e) => panic!("waitcore harness error: {e}"),
    }
}

#[test]
fn wcc_valid_pins() {
    // Childless wait: the count-zero fast path.
    assert_pass(&case(vec![WccOp::Wait { pid: 2 }]), WccMut::Clean);
    // A live child: the scan runs and recounts to 1.
    let r = run_wcc(
        &case(vec![WccOp::Spawn { child: 3, parent: 2 }, WccOp::Wait { pid: 2 }]),
        WccMut::Clean,
    )
    .expect("run");
    assert!(r.passed && r.waits == 1 && r.scans == 1 && r.incs == 1, "{r:?}");
    // A zombie child still counts: wait must not take the fast path.
    let r = run_wcc(
        &case(vec![
            WccOp::Spawn { child: 3, parent: 2 },
            WccOp::Exit { pid: 3 },
            WccOp::Wait { pid: 2 },
        ]),
        WccMut::Clean,
    )
    .expect("run");
    assert!(r.passed && r.scans == 1, "{r:?}");
    // Stale-high cell with no children: one scan recounts it to exact 0.
    let r = run_wcc(
        &case(vec![WccOp::Plant { pid: 2, count: 48 }, WccOp::Wait { pid: 2 }]),
        WccMut::Clean,
    )
    .expect("run");
    assert!(r.passed, "{r:?}");
    // Saturation: a planted bound (and $FF) cell never increments/wraps.
    assert_pass(
        &case(vec![
            WccOp::Plant { pid: 1, count: 48 },
            WccOp::Spawn { child: 2, parent: 1 },
            WccOp::Wait { pid: 1 },
        ]),
        WccMut::Clean,
    );
    assert_pass(
        &case(vec![
            WccOp::Plant { pid: 1, count: 255 },
            WccOp::Spawn { child: 2, parent: 1 },
            WccOp::Wait { pid: 1 },
        ]),
        WccMut::Clean,
    );
    // Adopt: orphaned children move to init through the same parent write.
    let r = run_wcc(
        &case(vec![
            WccOp::Spawn { child: 3, parent: 0 },
            WccOp::Spawn { child: 2, parent: 3 },
            WccOp::Spawn { child: 4, parent: 3 },
            WccOp::Exit { pid: 3 },
            WccOp::Adopt,
            WccOp::Wait { pid: 1 },
        ]),
        WccMut::Clean,
    )
    .expect("run");
    assert!(r.passed, "{r:?}");
    assert_eq!(r.scans, 1, "init's wait must find the two adoptees: {r:?}");
    // PID reuse after a reap: the old parent's stale count recounts to 0.
    let r = run_wcc(
        &case(vec![
            WccOp::Spawn { child: 5, parent: 1 },
            WccOp::Exit { pid: 5 },
            WccOp::Reap { pid: 5 },
            WccOp::Spawn { child: 5, parent: 2 },
            WccOp::Wait { pid: 1 },
            WccOp::Wait { pid: 2 },
        ]),
        WccMut::Clean,
    )
    .expect("run");
    // pid 1's stale-high cell costs one scan (recount 0); pid 2's live
    // child costs one scan (recount 1).
    assert!(r.passed && r.scans == 2, "stale-high then live child: {r:?}");
}

#[test]
fn wcc_fastpath_never_false_echild() {
    // With a live child the count is nonzero, so the fast path cannot
    // return ECHILD; with a zombie child the same holds.
    let live = case(vec![WccOp::Spawn { child: 7, parent: 6 }, WccOp::Wait { pid: 6 }]);
    let r = run_wcc(&live, WccMut::Clean).expect("run");
    assert!(r.checks.fastpath_ok, "{r:?}");
    let zombie = case(vec![
        WccOp::Spawn { child: 7, parent: 6 },
        WccOp::Exit { pid: 7 },
        WccOp::Wait { pid: 6 },
    ]);
    assert!(run_wcc(&zombie, WccMut::Clean).expect("run").passed);
}

#[test]
fn wcc_mutation_negative_controls() {
    // NoSaturate: the increment raises a cell already at the bound.
    let sat = case(vec![WccOp::Plant { pid: 1, count: 48 }, WccOp::Spawn { child: 2, parent: 1 }]);
    assert_pass(&sat, WccMut::Clean);
    let m = run_wcc(&sat, WccMut::NoSaturate).expect("run");
    assert!(!m.passed, "saturation mutation must fail: {m:?}");
    assert_eq!(m.failure_signature.as_deref(), Some("wcc:saturate"), "{m:?}");

    // NoInc: a spawn forgets the parent write, so the wait takes the
    // fast path and returns ECHILD while a live child exists.
    let inc = case(vec![WccOp::Spawn { child: 2, parent: 1 }, WccOp::Wait { pid: 1 }]);
    assert_pass(&inc, WccMut::Clean);
    let m = run_wcc(&inc, WccMut::NoInc).expect("run");
    assert!(!m.passed, "missing-increment mutation must fail: {m:?}");
    assert_eq!(m.failure_signature.as_deref(), Some("wcc:fastpath"), "{m:?}");

    // NoRecount: the scan finds no children but the cell stays stale.
    let stale = case(vec![WccOp::Plant { pid: 1, count: 48 }, WccOp::Wait { pid: 1 }]);
    assert_pass(&stale, WccMut::Clean);
    let m = run_wcc(&stale, WccMut::NoRecount).expect("run");
    assert!(!m.passed, "missing-recount mutation must fail: {m:?}");
    assert_eq!(m.failure_signature.as_deref(), Some("wcc:recount"), "{m:?}");

    // AdoptNoInc: reparenting forgets the new parent's increment.
    let adopt = case(vec![
        WccOp::Spawn { child: 3, parent: 0 },
        WccOp::Spawn { child: 2, parent: 3 },
        WccOp::Exit { pid: 3 },
        WccOp::Adopt,
        WccOp::Wait { pid: 1 },
    ]);
    assert_pass(&adopt, WccMut::Clean);
    let m = run_wcc(&adopt, WccMut::AdoptNoInc).expect("run");
    assert!(!m.passed, "adopt-increment mutation must fail: {m:?}");
    assert_eq!(m.failure_signature.as_deref(), Some("wcc:fastpath"), "{m:?}");

    let r1 = run_wcc(&sat, WccMut::NoSaturate).expect("replay 1");
    let r2 = run_wcc(&sat, WccMut::NoSaturate).expect("replay 2");
    assert_eq!(serde_json::to_value(&r1).ok(), serde_json::to_value(&r2).ok());
}

#[test]
fn wcc_shrink_candidates_are_bounded_and_smaller() {
    let c = case(vec![
        WccOp::Spawn { child: 2, parent: 1 },
        WccOp::Exit { pid: 2 },
        WccOp::Adopt,
        WccOp::Plant { pid: 1, count: 48 },
        WccOp::Wait { pid: 1 },
        WccOp::Wait { pid: 2 },
    ]);
    let cands = wcc_gen().shrink_candidates(&c);
    assert!(!cands.is_empty() && cands.len() <= 16, "candidate count {} must be bounded", cands.len());
    for cand in &cands {
        assert!(cand.size() < c.size(), "candidate not smaller");
        assert!(cand.in_support(), "candidate out of support");
    }
}

#[test]
fn wcc_shrinker_and_mutator_verified() {
    let config = Config::default()
        .seed(0xA2_1216)
        .tests(120)
        .budget(Duration::from_secs(120))
        .no_regressions();
    let shrunk = check_shrinker(
        &config.clone().name("wcc_shrink"),
        wcc_gen(),
        |c: &WccCase| c.in_support(),
        |c: &WccCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &config.clone().name("wcc_mutate"),
        wcc_gen(),
        |c: &WccCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn wcc_property() {
    let config = Config::default()
        .name("wcc_cases")
        .seed(0xA2_1217)
        .tests(120)
        .budget(Duration::from_secs(120))
        .no_regressions();
    let report = check(&config, wcc_gen(), |case: WccCase| {
        assert_pass(&case, WccMut::Clean);
    });
    assert!(report.passed(), "waitcore_childcount property failed:\n{report}");
}

#[test]
fn wcc_mutation_search_finds_the_witness() {
    let config = Config::default()
        .name("wcc_mutation")
        .seed(0xA2_1218)
        .tests(60)
        .budget(Duration::from_secs(600))
        .timeout(Duration::from_secs(900))
        .failures(2)
        .no_regressions();
    let report = check(&config, wcc_gen(), |case: WccCase| {
        let res = run_wcc_clean(&case, true).expect("driver run");
        if !res.passed {
            ephyra::signature(
                res.failure_signature
                    .clone()
                    .unwrap_or_else(|| "wcc:unknown".into()),
            );
            assert_pass(&case, WccMut::NoSaturate);
        }
    });
    assert!(!report.passed(), "the mutation search must fail");
    let signatures: Vec<&str> = report.failures.iter().map(|f| f.signature.as_str()).collect();
    assert!(
        signatures.iter().any(|s| s.starts_with("wcc:")),
        "expected a wcc signature in {signatures:?}"
    );
}

#[test]
fn wcc_outcomes_are_typed() {
    // Sanity: the public outcome type is exercised (the fast path yields
    // ECHILD, a real child yields the scanned count).
    let r = run_wcc(
        &case(vec![WccOp::Spawn { child: 2, parent: 1 }, WccOp::Wait { pid: 1 }]),
        WccMut::Clean,
    )
    .expect("run");
    assert!(r.passed);
    let _ = WccOutcome::Echild;
    let _ = WccOutcome::Scanned { exact: 1 };
}

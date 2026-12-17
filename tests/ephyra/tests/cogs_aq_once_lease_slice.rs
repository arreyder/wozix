//! A2-1417: ROCK Slice 77 `cogs_aq_once_lease` -- the A2-1413/A2-1415
//! `cogs_aq_*_once()` helpers and the A2-1361 `cogs_time.h` clock
//! conversion pinned HOST-side from the sha-pinned sources: the real
//! `cogs_async.c` + `cogs_time.h` compile from a temp copy against a
//! scripted fake FIFO, and independent Rust models predict every
//! transcript line (lease counters included).

use a2_ephyra_adapter::case::{CaCase, CaInput, ca_gen};
use a2_ephyra_adapter::cogs_aq_once_lease::{
    CA_MUTATIONS, CaMut, ca_pins, ca_tree, ca_witness_case, run_ca,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &CaCase) {
    match run_ca(c, CaMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

fn mk(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32) -> CaInput {
    CaInput { kind, p0, p1, p2, p3, p4, p5: 0, p6: 0, p7: 0 }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = ca_tree().expect("pinned tree resolves");
    for (name, ok) in ca_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = ca_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_ca(&case, CaMut::Clean).unwrap();
    let b = run_ca(&case, CaMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_kill() {
    let case = ca_witness_case();
    let mut sigs = std::collections::BTreeSet::new();
    for m in CA_MUTATIONS {
        let r = run_ca(&case, m).expect("run mutant");
        assert!(!r.passed, "mutation {m:?} survived");
        sigs.insert(r.failure_signature.expect("signature"));
    }
    assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
}

#[test]
fn short_hash_reply_falls_back() {
    // A2-1422 fixed the A2-1417 hang: a short $B0 reply is terminal. The
    // clean path returns -1 immediately with the lease released, and the
    // reverted fix (HashShortReplyNoBreak) is killed by the bounded
    // watchdog with the ca:timeout signature -- no OOM, no hang.
    let case = CaCase { inputs: vec![mk(3, 0, 1, 3, 0, 0)] };
    assert!(case.in_support());
    pass(&case);
    let r = run_ca(&case, CaMut::HashShortReplyNoBreak).unwrap();
    assert!(!r.passed, "the no-break mutation must be killed");
    assert_eq!(r.failure_signature.as_deref(), Some("ca:timeout"));
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default()
        .name("ca_cases")
        .seed(0xA2_1417)
        .tests(24)
        .budget(Duration::from_secs(240))
        .no_regressions();
    let report = check(&cfg, ca_gen(), |case: CaCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "cogs_aq_once_lease property failed:\n{report}");
    let base = Config::default()
        .seed(0xA2_1417)
        .tests(60)
        .budget(Duration::from_secs(240))
        .no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("ca_shrink"),
        ca_gen(),
        |c: &CaCase| c.in_support(),
        |c: &CaCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("ca_mutate"),
        ca_gen(),
        |c: &CaCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn single_ops_cover_each_kind() {
    let cases = [
        mk(0, 0, 0, 0, 3, 0),
        mk(0, 0, 0, 2, 2, 0),
        mk(0, 0, 2, 0, 3, 0),
        mk(0, 0, 5, 0, 3, 1),
        mk(0, 1, 0, 0, 3, 0),
        mk(0, 2, 0, 0, 3, 0),
        mk(1, 0, 0, 0, 0, 0),
        mk(1, 0, 0, 255, 0, 0),
        mk(1, 0, 0, 300, 0, 0),
        mk(1, 0, 1, 300, 0, 0),
        mk(1, 0, 2, 255, 0, 0),
        mk(1, 0, 5, 255, 0, 1),
        mk(2, 0, 0, 0, 0, 0),
        mk(2, 1, 0, 0, 0, 0),
        mk(2, 2, 0, 0, 0, 0),
        mk(3, 0, 0, 3, 0, 0),
        mk(3, 0, 1, 3, 0, 0),
        mk(3, 0, 3, 0, 0, 0),
        mk(3, 0, 5, 1037, 0, 1),
        mk(4, 3, 0, 0, 0, 0),
        mk(4, 5, 1, 0, 0, 0),
        mk(4, 8, 0, 0, 0, 0),
    ];
    for c in cases {
        let case = CaCase { inputs: vec![c] };
        assert!(case.in_support(), "unsupported single op: {case:?}");
        pass(&case);
    }
}

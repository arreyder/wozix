//! A2-1405: ROCK Slice 76 `pty_a2xterm_poll` -- the A2-1399
//! `net_poll_fd()` and tickless dual-fd no-deadline `maux_poll`
//! contracts, extracted brace-verbatim from the pinned sources and
//! driven against stub conn/poll state, plus the PTY master-POLLIN
//! fixture semantics and kernel-island stamp pins.

use a2_ephyra_adapter::case::{PtCase, PtInput, pt_gen};
use a2_ephyra_adapter::pty_a2xterm_poll::{
    PT_MUTATIONS, PtMut, pt_pins, pt_tree, pt_witness_case, run_pt,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &PtCase) {
    match run_pt(c, PtMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

fn mk(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> PtInput {
    PtInput { kind, p0, p1, p2, p3, p4, p5, p6, p7 }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = pt_tree().expect("pinned tree resolves");
    for (name, ok) in pt_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = pt_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_pt(&case, PtMut::Clean).unwrap();
    let b = run_pt(&case, PtMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_kill() {
    let case = pt_witness_case();
    let mut sigs = std::collections::BTreeSet::new();
    for m in PT_MUTATIONS {
        let r = run_pt(&case, m).expect("run mutant");
        assert!(!r.passed, "mutation {m:?} survived");
        sigs.insert(r.failure_signature.expect("signature"));
    }
    assert!(sigs.len() >= 2, "distinct signatures: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default()
        .name("pt_cases")
        .seed(0xA2_1405)
        .tests(24)
        .budget(Duration::from_secs(240))
        .no_regressions();
    let report = check(&cfg, pt_gen(), |case: PtCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "pty_a2xterm_poll property failed:\n{report}");
    let base = Config::default()
        .seed(0xA2_1405)
        .tests(60)
        .budget(Duration::from_secs(240))
        .no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("pt_shrink"),
        pt_gen(),
        |c: &PtCase| c.in_support(),
        |c: &PtCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("pt_mutate"),
        pt_gen(),
        |c: &PtCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn single_ops_cover_each_kind() {
    let cases = [
        // net_poll_fd: closed (-1, never fd 0), chip fd0, chip fd5, gateway.
        mk(0, 0, 0, 0, 0, 0, 0, 0, 0),
        mk(0, 1, 0, 0, 0, 0, 0, 0, 0),
        mk(0, 2, 0, 0, 0, 0, 0, 0, 0),
        mk(0, 3, 0, 0, 0, 0, 0, 0, 0),
        // Loop head: dual-fd mask, fd0 net side, closed net side.
        mk(1, 1, 2, 2, 0, 0, 0, 0, 0),
        mk(1, 0, 1, 2, 0, 0, 0, 0, 0),
        mk(1, 2, 0, 2, 0, 0, 0, 0, 0),
        mk(1, 3, 3, 0, 0, 0, 0, 0, 0),
        // Loop exit: poll error, EOF, disconnect, event paths.
        mk(2, 0, 0, 0, 1, 0, 0, 0, 0),
        mk(2, 2, 0, 0, 1, 0, 0, 0, 0),
        mk(2, 2, 2, 0, 0, 0, 0, 0, 0),
        mk(2, 1, 1, 0, 1, 1, 1, 0, 0),
        mk(2, 1, 1, 0, 1, 3, 2, 2, 0),
        // PTY pipe.
        mk(3, 1, 0, 0, 0, 0, 0, 0, 0),
        mk(3, 0, 0, 0, 0, 0, 0, 0, 0),
    ];
    for c in cases {
        let case = PtCase { inputs: vec![c] };
        assert!(case.in_support(), "unsupported single op: {case:?}");
        pass(&case);
    }
}

//! A2-1401: ROCK Slice 75 `cogs_offload_callers` -- the A2-1397 CoGS
//! offload callers (`httpget https://`, RESOLVE `$0B`, RANDOM `$31`)
//! pinned HOST-side from the sha-pinned sources: the framing/parse
//! sources compile verbatim against a scripted host driver, the
//! LLVM-MOS-only dispatch/fallback glue is pinned by SHA-256 and
//! mirrored, and independent Rust models predict every transcript line.

use a2_ephyra_adapter::case::{CoCase, CoInput, co_gen};
use a2_ephyra_adapter::cogs_offload_callers::{
    CO_MUTATIONS, CoMut, co_pins, co_tree, co_witness_case, run_co,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &CoCase) {
    match run_co(c, CoMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

fn mk(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> CoInput {
    CoInput { kind, p0, p1, p2, p3, p4, p5, p6, p7 }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = co_tree().expect("pinned tree resolves");
    for (name, ok) in co_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = co_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_co(&case, CoMut::Clean).unwrap();
    let b = run_co(&case, CoMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_kill() {
    let case = co_witness_case();
    let mut sigs = std::collections::BTreeSet::new();
    for m in CO_MUTATIONS {
        let r = run_co(&case, m).expect("run mutant");
        assert!(!r.passed, "mutation {m:?} survived");
        sigs.insert(r.failure_signature.expect("signature"));
    }
    assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default()
        .name("co_cases")
        .seed(0xA2_1401)
        .tests(24)
        .budget(Duration::from_secs(240))
        .no_regressions();
    let report = check(&cfg, co_gen(), |case: CoCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "cogs_offload_callers property failed:\n{report}");
    let base = Config::default()
        .seed(0xA2_1401)
        .tests(60)
        .budget(Duration::from_secs(240))
        .no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("co_shrink"),
        co_gen(),
        |c: &CoCase| c.in_support(),
        |c: &CoCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("co_mutate"),
        co_gen(),
        |c: &CoCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn single_ops_cover_each_kind() {
    let cases = [
        // Resolve: ok, NOT_JOINED, DNS_FAIL, exact-fit build, naddr bounds.
        mk(0, 1, 4, 0, 1, 0, 2, 1, 0),
        mk(0, 1, 4, 1, 0, 0, 2, 1, 0),
        mk(0, 1, 4, 2, 0, 0, 2, 1, 0),
        mk(0, 2, 2, 0, 2, 0, 2, 1, 0),
        mk(0, 3, 3, 0, 3, 0, 2, 1, 0),
        // Random: bounds and short reply.
        mk(1, 2, 1, 3, 2, 1, 0, 0, 0),
        mk(1, 0, 1, 3, 1, 1, 0, 0, 0),
        mk(1, 1, 2, 2, 2, 1, 0, 0, 0),
        // httpget dispatch: https, plain+port, colon-in-path, ftp.
        mk(2, 1, 2, 0, 2, 0, 0, 0, 0),
        mk(2, 0, 2, 3, 2, 0, 0, 0, 0),
        mk(2, 0, 2, 7, 2, 0, 0, 0, 0),
        mk(2, 2, 2, 0, 2, 0, 0, 0, 0),
        mk(2, 0, 2, 4, 2, 0, 0, 0, 0),
        // Status/head/location.
        mk(3, 6, 0, 0, 0, 0, 0, 0, 0),
        mk(3, 0, 0, 0, 0, 0, 0, 0, 0),
        // Chunking.
        mk(4, 4, 1, 0, 0, 0, 0, 0, 0),
        mk(4, 2, 0, 0, 0, 0, 0, 0, 0),
    ];
    for c in cases {
        let case = CoCase { inputs: vec![c] };
        assert!(case.in_support(), "unsupported single op: {case:?}");
        pass(&case);
    }
}

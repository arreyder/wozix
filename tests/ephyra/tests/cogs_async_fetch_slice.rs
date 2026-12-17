//! A2-1394: ROCK Slice 74 `cogs_async_fetch` -- the A2-1390 owned async
//! CoGS FIFO service (`cogs_aq`) and `cogsfetch --json` framing pinned
//! HOST-side from the sha-pinned sources, compiled verbatim against a
//! scripted transport and compared with independent Rust models of the
//! frame gate, the single-owner busy rules, the DATA/HTTP_DONE/ERROR
//! routing, the deadline, and the HTTP/JSON_GET/parse/hash builders.

use a2_ephyra_adapter::case::{CafCase, CafInput, caf_gen};
use a2_ephyra_adapter::cogs_async_fetch::{
    CAF_MUTATIONS, CafMut, caf_pins, caf_tree, caf_witness_case, run_caf,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &CafCase) {
    match run_caf(c, CafMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

fn mk(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> CafInput {
    CafInput { kind, p0, p1, p2, p3, p4, p5, p6, p7 }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = caf_tree().expect("pinned tree resolves");
    for (name, ok) in caf_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = caf_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_caf(&case, CafMut::Clean).unwrap();
    let b = run_caf(&case, CafMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_kill() {
    let case = caf_witness_case();
    let mut sigs = std::collections::BTreeSet::new();
    for m in CAF_MUTATIONS {
        let r = run_caf(&case, m).expect("run mutant");
        assert!(!r.passed, "mutation {m:?} survived");
        sigs.insert(r.failure_signature.expect("signature"));
    }
    assert!(sigs.len() >= 5, "distinct signatures: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default()
        .name("caf_cases")
        .seed(0xA2_1394)
        .tests(24)
        .budget(Duration::from_secs(240))
        .no_regressions();
    let report = check(&cfg, caf_gen(), |case: CafCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "cogs_async_fetch property failed:\n{report}");
    let base = Config::default()
        .seed(0xA2_1394)
        .tests(60)
        .budget(Duration::from_secs(240))
        .no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("caf_shrink"),
        caf_gen(),
        |c: &CafCase| c.in_support(),
        |c: &CafCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("caf_mutate"),
        caf_gen(),
        |c: &CafCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn single_ops_cover_each_kind() {
    let cases = [
        // AQ: done match, data stream, error, deadline equality, frame edges.
        mk(0, 0, 3, 2, 0, 2, 3, 0, 0),
        mk(0, 0, 3, 2, 0, 1, 3, 0, 0),
        mk(0, 0, 3, 0, 0, 3, 3, 0, 0),
        mk(0, 0, 3, 2, 2, 2, 3, 0, 0),
        mk(0, 0, 4, 2, 0, 2, 3, 0, 0),
        mk(0, 0, 5, 2, 0, 2, 3, 0, 0),
        mk(0, 1, 3, 2, 0, 2, 3, 0, 0),
        mk(0, 2, 3, 2, 0, 2, 3, 0, 0),
        // HTTP build + URL.
        mk(1, 5, 1, 5, 0, 0, 0, 0, 0),
        mk(1, 6, 0, 5, 0, 0, 0, 0, 0),
        mk(1, 0, 0, 5, 0, 0, 0, 0, 0),
        // JSON build + accumulator.
        mk(2, 2, 3, 0, 2, 3, 1, 0, 0),
        mk(2, 2, 3, 0, 2, 3, 1, 1, 0),
        mk(2, 2, 3, 1, 2, 3, 1, 0, 0),
        // Parses.
        mk(3, 3, 0, 2, 0x1234, 2, 2, 0, 9),
        mk(3, 2, 1, 1, 200, 3, 3, 1, 11),
        // Hash helpers.
        mk(4, 3, 4, 1, 2, 0, 0, 0, 0),
        mk(4, 4, 5, 1, 2, 0, 0, 0, 0),
        mk(4, 3, 4, 0, 2, 0, 0, 0, 0),
        // URL variants.
        mk(5, 0, 0, 0, 0, 0, 0, 0, 0),
        mk(5, 2, 0, 0, 0, 0, 0, 0, 0),
        mk(5, 3, 0, 0, 0, 0, 0, 0, 0),
    ];
    for c in cases {
        let case = CafCase { inputs: vec![c] };
        assert!(case.in_support(), "unsupported single op: {case:?}");
        pass(&case);
    }
}

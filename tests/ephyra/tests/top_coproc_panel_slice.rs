//! A2-1475: ROCK Slice 87 `top_coproc_panel` -- pin the A2-1469
//! (`b898d6da`) `top -c` coprocessor/expansion panel. The pinned
//! `top_core.h` formatters/parser run in a host C driver and the
//! real `top.c` runs under `top_host_stub.c` scenarios, every
//! observable compared with the independent Rust model: HW caps
//! bitmask decoding, slot publication, mem/timer/net rows with
//! NULL-map fallbacks, CoGS states and detail row, STATUS parse
//! shapes, `-c` panel presence, batch-without-panel, usage exit,
//! and the <=80-column bound. Nine mutations, all killed.

use a2_ephyra_adapter::case::{TpcCase, TpcInput, tpc_gen};
use a2_ephyra_adapter::top_coproc_panel::{
    TPC_MUTATIONS, TpcMut, run_tpc, tpc_pins, tpc_tree, tpc_witness_case,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &TpcCase) {
    match run_tpc(c, TpcMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

fn inp(kind: u8, p: [u32; 8]) -> TpcInput {
    TpcInput {
        kind,
        p0: p[0], p1: p[1], p2: p[2], p3: p[3],
        p4: p[4], p5: p[5], p6: p[6], p7: p[7],
    }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = tpc_tree().expect("pinned tree resolves");
    for (name, ok) in tpc_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = tpc_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_tpc(&case, TpcMut::Clean).unwrap();
    let b = run_tpc(&case, TpcMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_kill() {
    let case = tpc_witness_case();
    let mut sigs = std::collections::BTreeSet::new();
    for m in TPC_MUTATIONS {
        let r = run_tpc(&case, m).expect("run mutant");
        assert!(!r.passed, "mutation {m:?} survived");
        sigs.insert(r.failure_signature.expect("signature"));
    }
    assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default()
        .name("tpc_cases")
        .seed(0xA2_1475)
        .tests(24)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let report = check(&cfg, tpc_gen(), |case: TpcCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "top_coproc_panel property failed:\n{report}");
    let base = Config::default()
        .seed(0xA2_1475)
        .tests(60)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("tpc_shrink"),
        tpc_gen(),
        |c: &TpcCase| c.in_support(),
        |c: &TpcCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("tpc_mutate"),
        tpc_gen(),
        |c: &TpcCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        inp(0, [0, 0, 0x3F, 1, 3, 0, 0, 0]),
        inp(0, [0, 1, 0x3F, 1, 3, 0, 0, 0]),
        inp(0, [0, 0, 0xC1, 1, 0, 0, 0, 0]),
        inp(0, [1, 0, 0x3210, 0x1092, 0, 0, 0, 0]),
        inp(0, [2, 0, 48, 10, 2, 8, 5, 0]),
        inp(0, [2, 1, 48, 10, 2, 8, 5, 0]),
        inp(0, [3, 2, 0, 0, 0, 0, 0, 0]),
        inp(1, [0, 0x11, 0, 0x2000, 0, 10, 42, 1 | 2 << 8]),
        inp(1, [1, 0xFF, 0, 0, 0, 0, 0, 0]),
        inp(2, [0, 2, 10, 42, 0, 23, 204, 212 | 1 << 16]),
        inp(2, [3, 2, 10, 42, 0, 23, 204, 212 | 1 << 16]),
        inp(2, [5, 9, 10, 42, 0, 23, 204, 212 | 1 << 16]),
        inp(3, [1, ((-35i32) as u16) as u32, 0, 0, 0, 0, 0, 0]),
        inp(3, [7, 412, 5012, 123, 0, 0, 0, 0]),
        inp(4, [8, 7, 0, 0, 0, 0, 0, 0]),
        inp(4, [17, 7, 0, 0, 0, 0, 0, 0]),
        inp(5, [0, 0, 0, 0, 0, 0, 0, 0]),
        inp(5, [1, 0, 0, 0, 0, 0, 0, 0]),
        inp(5, [4, 0, 0, 0, 0, 0, 0, 0]),
        inp(5, [0, 1, 0, 0, 0, 0, 0, 0]),
        inp(5, [0, 2, 0, 0, 0, 0, 0, 0]),
    ];
    for c in cases {
        let case = TpcCase { inputs: vec![c] };
        assert!(case.in_support(), "unsupported single op: {case:?}");
        pass(&case);
    }
}

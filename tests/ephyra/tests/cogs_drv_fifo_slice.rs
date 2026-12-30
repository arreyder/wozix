//! A2-1371: ROCK Slice 68 `cogs_drv_fifo` -- the A2-1360 A2CoGS
//! Slot 6 FIFO driver (`os/maux/direct/drv/cogs.s` @ `19b3c69a`) pinned
//! HOST-side from the sha-pinned source, its register/frame contract and
//! its vrEmu6502 host test, and driven as a host transcription against a
//! deterministic mock card compared with independent Rust models of the
//! slot map, the buffer bound, the length gate and the transaction state
//! machine.

use a2_ephyra_adapter::case::{CdfCase, CdfInput, cdf_gen};
use a2_ephyra_adapter::cogs_drv_fifo::{
    CDF_MUTATIONS, CdfMut, cdf_pins, cdf_tree, cdf_witness_case, run_cdf,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &CdfCase) {
    match run_cdf(c, CdfMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

fn mk(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32, p8: u32, p9: u32) -> CdfInput {
    CdfInput { kind, p0, p1, p2, p3, p4, p5, p6, p7, p8, p9 }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = cdf_tree().expect("pinned tree resolves");
    for (name, ok) in cdf_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = cdf_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_cdf(&case, CdfMut::Clean).unwrap();
    let b = run_cdf(&case, CdfMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_kill() {
    let case = cdf_witness_case();
    let mut sigs = std::collections::BTreeSet::new();
    for m in CDF_MUTATIONS {
        let r = run_cdf(&case, m).expect("run mutant");
        assert!(!r.passed, "mutation {m:?} survived");
        sigs.insert(r.failure_signature.expect("signature"));
    }
    assert!(sigs.len() >= 5, "distinct signatures: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default()
        .name("cdf_cases")
        .seed(0xA2_1371)
        .tests(24)
        .budget(Duration::from_secs(240))
        .no_regressions();
    let report = check(&cfg, cdf_gen(), |case: CdfCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "cogs_drv_fifo property failed:\n{report}");
    let base = Config::default()
        .seed(0xA2_1371)
        .tests(60)
        .budget(Duration::from_secs(240))
        .no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("cdf_shrink"),
        cdf_gen(),
        |c: &CdfCase| c.in_support(),
        |c: &CdfCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("cdf_mutate"),
        cdf_gen(),
        |c: &CdfCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn single_ops_cover_each_kind() {
    let cases = [
        // P: every slot's register map.
        mk(0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0),
        mk(0, 7, 0, 0, 0, 0, 0, 0, 0, 0, 0),
        // B: the four bound corners.
        mk(1, 0x01FF, 0, 0, 0, 0, 0, 0, 0, 0, 0),
        mk(1, 0x0200, 0, 0, 0, 0, 0, 0, 0, 0, 0),
        mk(1, 0xBFFF, 0x0001, 0, 0, 0, 0, 0, 0, 0, 0),
        mk(1, 0xBFFF, 0x0101, 0, 0, 0, 0, 0, 0, 0, 0),
        mk(1, 0xC000, 0, 0, 0, 0, 0, 0, 0, 0, 0),
        // L: both sides of 2048.
        mk(2, 2048, 0, 0, 0, 0, 0, 0, 0, 0, 0),
        mk(2, 2049, 0, 0, 0, 0, 0, 0, 0, 0, 0),
        // E: PING, command, poll, resync, status, absent, badop.
        mk(3, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0),
        mk(3, 1, 0, 1, 1, 0, 0, 0, 0, 0, 0),
        mk(3, 1, 0, 2, 1, 0, 0, 0, 0, 0, 0),
        mk(3, 1, 0, 3, 1, 0, 0, 0, 0, 0, 0),
        mk(3, 1, 0, 4, 1, 0, 0, 0, 0, 0, 0),
        mk(3, 0, 0, 1, 1, 0, 0, 0, 0, 0, 0),
        mk(3, 1, 0, 5, 1, 0, 0, 0, 0, 0, 0),
        // T: echo, mute, error refusal, truncation.
        mk(4, 1, 0, 0x30, 0xB0, 4, 255, 0, 0xB0, 4, 1 | (8 << 8)),
        mk(4, 1, 0, 0x30, 0xB0, 0, 255, 0, 0, 0, 1),
        mk(4, 1, 0, 0x30, 0xB0, 4, 255, 3, 0, 0, 1),
        mk(4, 1, 0, 0x30, 0xB0, 4, 255, 0, 0xB0, 300, 1 | (8 << 8)),
    ];
    for c in cases {
        let case = CdfCase { inputs: vec![c] };
        assert!(case.in_support(), "unsupported single op: {case:?}");
        pass(&case);
    }
}

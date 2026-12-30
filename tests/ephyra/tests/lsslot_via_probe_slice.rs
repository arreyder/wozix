//! A2-1268: ROCK Slice 37 `lsslot_via_probe` — the A2-1250 lsslot 6522 VIA
//! safe-probing contract (`lss_via()`'s T1L-L latch echo, IER signature,
//! and the $06 write-back; the forbidden $04 read / $05 write) and
//! `lss_wants_via()`'s gating, against the real guest code and an
//! independent Rust reference model.

use a2_ephyra_adapter::case::{LVP_MAX_INPUTS, LvpCase, LvpInput, lvp_gen};
use a2_ephyra_adapter::lsslot_via_probe::{
    LVP_RD_ALLOWED, LVP_WR_ALLOWED, LvpMut, diff_report, lvp_pins, lvp_tree, ref_gate, ref_via,
    run_lvp, run_lvp_clean,
};
use ephyra::{Config, Gen as _, check, check_mutator, check_shrinker};
use std::time::Duration;

fn via(a: u8, b: u8, c: u8, d: u8) -> LvpInput {
    LvpInput { kind: 0, a, b, c, d }
}

fn gate(a: u8, b: u8, c: u8, d: u8) -> LvpInput {
    LvpInput { kind: 1, a, b, c, d }
}

fn case(inputs: Vec<LvpInput>) -> LvpCase {
    LvpCase { inputs }
}

fn pass(c: &LvpCase) {
    match run_lvp(c, LvpMut::Clean) {
        Ok(r) => {
            if !r.passed {
                panic!(
                    "clean case failed: {r:?}\n{}",
                    diff_report(c).unwrap_or_default()
                );
            }
        }
        Err(e) => panic!("harness error: {e}"),
    }
}

#[test]
fn lvp_parity_pins() {
    // The four bus models over the latch and IER corners: only the full 6522
    // produces ok = 1, and the latch is always written back.
    for (a, b, c, d) in [
        (0u8, 0x00u8, 0x00u8, 0x10u8),
        (0, 0x33, 0x00, 0x10),
        (0, 0xA5, 0x00, 0x00),
        (0, 0x5A, 0x7F, 0x40),
        (0, 0xFF, 0xFF, 0xFF),
        (1, 0x33, 0x00, 0x10),
        (1, 0x33, 0x80, 0x10),
        (2, 0x00, 0x00, 0x00),
        (2, 0xFF, 0xFF, 0xFF),
        (3, 0x33, 0xFF, 0x55),
        (3, 0x00, 0x00, 0x00),
    ] {
        pass(&case(vec![via(a, b, c, d)]));
    }
    // The gate space: every slot type x W5100 x internal combination.
    for a in 0u8..=8 {
        for b in 0u8..=1 {
            for c in 0u8..=1 {
                pass(&case(vec![gate(a, b, c, 0)]));
            }
        }
    }
    // The source pins: the probe shape, the constants, the gate, the call
    // sites and the pinned header sha256.
    let tree = lvp_tree().expect("tree");
    for (name, ok) in lvp_pins(&tree) {
        assert!(ok, "pin {name} failed in {tree:?}");
    }
}

#[test]
fn lvp_contract_pins() {
    // The full-VIA witness: both echoes, the IER read, and the latch back.
    let r = run_lvp(&case(vec![via(0, 0x33, 0, 0x10)]), LvpMut::Clean).expect("run");
    assert!(r.passed, "{r:?}");
    let d = &r.dut[0];
    assert_eq!(d.ok, 1, "{r:?}");
    assert_eq!(d.rd_mask, LVP_RD_ALLOWED, "reads $06 and $0E only: {r:?}");
    assert_eq!(d.wr_mask, LVP_WR_ALLOWED, "writes $06 only: {r:?}");
    assert_eq!((d.nwr6, d.first6, d.last6), (3, 0x33, 0x33), "restore: {r:?}");
    assert_eq!(
        (d.t1r, d.t1w, d.t1ch, d.nrd6, d.nrd14),
        (0, 0, 0, 3, 1),
        "access counters: {r:?}"
    );
    assert_eq!(ref_via(0, 0x33, 0, 0x10), *d, "reference agrees: {r:?}");
    // An echo with an IER bit-7 clear is not a card.
    let r = run_lvp(&case(vec![via(1, 0x33, 0, 0x10)]), LvpMut::Clean).expect("run");
    assert!(r.passed, "{r:?}");
    assert_eq!((r.dut[0].ok, r.dut[0].nrd14), (0, 1), "{r:?}");
    // A bus stuck at $A5 passes one echo and fails the second: no IER read.
    let r = run_lvp(&case(vec![via(2, 0, 0, 0)]), LvpMut::Clean).expect("run");
    assert!(r.passed, "{r:?}");
    assert_eq!((r.dut[0].ok, r.dut[0].nrd6, r.dut[0].nrd14), (0, 3, 0), "{r:?}");
    assert_eq!(r.dut[0].first6, 0xA5, "{r:?}");
    // Floating zeros fail the very first echo.
    let r = run_lvp(&case(vec![via(3, 0, 0, 0)]), LvpMut::Clean).expect("run");
    assert!(r.passed, "{r:?}");
    assert_eq!((r.dut[0].ok, r.dut[0].nrd6, r.dut[0].nrd14), (0, 2, 0), "{r:?}");
    // The gate truth table, longhand.
    assert_eq!(ref_gate(0, 0, 0, 0), 1);
    for (a, b, c) in [
        (0u8, 1u8, 0u8),
        (0, 0, 1),
        (0, 1, 1),
        (1, 0, 0),
        (2, 0, 0),
        (4, 0, 0),
        (8, 0, 0),
    ] {
        assert_eq!(ref_gate(a, b, c, 0), 0, "gate({a},{b},{c})");
    }
    // The clean replay is byte-identical for a mixed multi-input case.
    let multi = case(vec![
        via(0, 0x33, 0, 0x10),
        via(1, 0xFF, 0x7F, 0x40),
        via(2, 0, 0, 0),
        via(3, 0xA5, 0x80, 0x55),
        gate(0, 0, 0, 0),
        gate(0, 1, 0, 0),
        gate(4, 0, 0, 0),
        gate(8, 1, 1, 1),
    ]);
    assert!(multi.inputs.len() <= LVP_MAX_INPUTS, "in support");
    let r = run_lvp(&multi, LvpMut::Clean).expect("run");
    assert!(r.passed && r.checks.replay, "{r:?}");
    assert_eq!(r.records, 8, "{r:?}");
}

#[test]
fn lvp_mutation_negative_controls() {
    let vw = case(vec![via(0, 0x33, 0, 0x10)]);
    let stuck = case(vec![via(2, 0, 0, 0)]);
    pass(&vw);
    pass(&stuck);
    let expect = |c: &LvpCase, m: LvpMut, sig: &str| {
        let r = run_lvp(c, m).expect("run");
        assert!(!r.passed, "{m:?} must fail: {r:?}");
        assert_eq!(r.failure_signature.as_deref(), Some(sig), "{m:?}: {r:?}");
    };
    // The forbidden accesses: a T1C-L read, a T1C-H write.
    expect(&vw, LvpMut::ViaReadsT1C, "lvp:access");
    expect(&vw, LvpMut::ViaWritesT1CH, "lvp:access");
    // The $06 write-back.
    expect(&vw, LvpMut::ViaNoRestore, "lvp:restore");
    expect(&vw, LvpMut::ViaRestoresEcho1, "lvp:restore");
    // The echo and IER signature.
    expect(&vw, LvpMut::ViaSkipsIer, "lvp:echo");
    expect(&vw, LvpMut::ViaOneEcho, "lvp:echo");
    expect(&stuck, LvpMut::ViaEcho2IsEcho1, "lvp:echo");
    // The gating rule.
    expect(&case(vec![gate(0, 1, 0, 0)]), LvpMut::GateIgnoresW5100, "lvp:gate");
    expect(&case(vec![gate(0, 0, 1, 0)]), LvpMut::GateIgnoresInternal, "lvp:gate");
    expect(&case(vec![gate(4, 0, 0, 0)]), LvpMut::GateAnySlot, "lvp:gate");
}

#[test]
fn lvp_shrink_candidates_are_bounded_and_smaller() {
    let c = case(vec![
        via(0, 0x33, 0, 0x10),
        gate(4, 0, 0, 0),
        via(2, 0, 0, 0),
        via(1, 0xFF, 0x7F, 0x40),
    ]);
    let cands = ephyra::Gen::shrink_candidates(&lvp_gen(), &c);
    assert!(!cands.is_empty() && cands.len() <= 16, "candidates {}", cands.len());
    for cand in &cands {
        assert!(cand.size() < c.size(), "candidate not smaller");
        assert!(cand.in_support(), "candidate out of support");
    }
}

#[test]
fn lvp_shrinker_and_mutator_verified() {
    let config = Config::default()
        .seed(0xA2_1268)
        .tests(60)
        .budget(Duration::from_secs(120))
        .no_regressions();
    let shrunk = check_shrinker(
        &config.clone().name("lvp_shrink"),
        lvp_gen(),
        |c: &LvpCase| c.in_support(),
        |c: &LvpCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &config.clone().name("lvp_mutate"),
        lvp_gen(),
        |c: &LvpCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn lvp_property() {
    let config = Config::default()
        .name("lvp_cases")
        .seed(0xA2_1269)
        .tests(60)
        .budget(Duration::from_secs(600))
        .timeout(Duration::from_secs(900))
        .no_regressions();
    let report = check(&config, lvp_gen(), |case: LvpCase| {
        pass(&case);
    });
    assert!(report.passed(), "lsslot_via_probe property failed:\n{report}");
}

#[test]
fn lvp_mutation_search_finds_the_witness() {
    let config = Config::default()
        .name("lvp_mutation")
        .seed(0xA2_1270)
        .tests(40)
        .budget(Duration::from_secs(600))
        .timeout(Duration::from_secs(900))
        .failures(2)
        .no_regressions();
    let report = check(&config, lvp_gen(), |case: LvpCase| {
        let res = run_lvp_clean(&case, true).expect("driver run");
        if !res.passed {
            let sig = res
                .failure_signature
                .clone()
                .unwrap_or_else(|| "lvp:unknown".into());
            ephyra::signature(sig.clone());
            panic!("mutation killed: {sig} ({res:?})");
        }
    });
    assert!(!report.passed(), "the mutation search must fail");
    let signatures: Vec<&str> = report.failures.iter().map(|f| f.signature.as_str()).collect();
    assert!(
        signatures.iter().any(|s| s.starts_with("lvp:")),
        "expected a lvp signature in {signatures:?}"
    );
}

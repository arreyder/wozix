//! A2-1265: ROCK Slice 35 `cb_pool_geom` — the A2-1254 RamWorks data-pool
//! geometry (`pool(b) = max(0, b - 48)`, 190 pages/bank) and the `cbank`
//! bare-adapt / explicit-exact / zero-pool / child contract, checked
//! against an independent Rust reference model and pinned to the real
//! `9e7f1c0` sources.

use a2_ephyra_adapter::case::{CB_ARG_POOL, CbCase, CbInput, cb_gen};
use a2_ephyra_adapter::cb_pool_geom::{
    CbMut, arg_pool, cb_source_pin, cb_tree, ref_atoi, ref_kib, ref_pool, ref_want_u8, run_cb,
    run_cb_clean,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::collections::BTreeSet;
use std::time::Duration;

fn case(inputs: &[(u8, u8)]) -> CbCase {
    CbCase {
        inputs: inputs
            .iter()
            .map(|&(banks, arg)| CbInput { banks, arg })
            .collect(),
    }
}

/// Arg-pool indices for readability.
const BARE: u8 = 0;
const CHILD: u8 = 18;

fn pass(c: &CbCase) {
    match run_cb(c, CbMut::Clean) {
        Ok(r) => {
            if !r.passed {
                panic!("clean case failed: {r:?}");
            }
        }
        Err(e) => panic!("harness error: {e}"),
    }
}

#[test]
fn cb_arg_pool_matches_the_case_model() {
    assert_eq!(arg_pool().len(), CB_ARG_POOL.len());
    assert_eq!(arg_pool()[0], "");
    assert_eq!(arg_pool()[CHILD as usize], "child");
}

#[test]
fn cb_geometry_pins() {
    // pool(b) = max(0, b - 48): nothing at or below 48 probed banks,
    // one bank at 49, the 62-bank direct live model gives 14, the
    // 64-bank 4 MiB card 16, the 128-bank model 80.
    for (banks, pool) in [
        (0u8, 0u32), (1, 0), (8, 0), (47, 0), (48, 0), (49, 1), (50, 2),
        (62, 14), (63, 15), (64, 16), (65, 17), (128, 80), (255, 207),
    ] {
        assert_eq!(ref_pool(banks as u32), pool, "pool({banks})");
        let r = run_cb(&case(&[(banks, BARE)]), CbMut::Clean).expect("run");
        assert!(r.passed, "banks {banks}: {r:?}");
        assert_eq!(r.records[0].pool, pool);
        assert_eq!(r.records[0].pages, 190);
        assert_eq!(r.records[0].kib, ref_kib(pool));
    }
    // KiB pins: 14 banks = 665 KiB (the A2-1254 live line), 16 = 760,
    // 80 = 3800, 15 = 712 (floor of 712.5; the a2945 capture line).
    assert_eq!(ref_kib(14), 665);
    assert_eq!(ref_kib(16), 760);
    assert_eq!(ref_kib(80), 3800);
    assert_eq!(ref_kib(15), 712);
    assert_eq!(ref_kib(0), 0);
}

#[test]
fn cb_bare_and_explicit_contract_pins() {
    // Bare adapts everywhere, including the zero pool (graceful
    // ENOMEM branch, still CBANK OK) and both live models.
    for banks in [0u8, 8, 48, 49, 62, 64, 128, 255] {
        pass(&case(&[(banks, BARE)]));
    }
    // Explicit exact N passes on its own pool.
    pass(&case(&[(8, 1)])); // cbank 0 on an 8-bank machine
    pass(&case(&[(62, 3)])); // cbank 14 on the direct live model
    pass(&case(&[(64, 5)])); // cbank 16 on a 4 MiB card
    pass(&case(&[(128, 10)])); // cbank 80 on the 128-bank model
    // Explicit wrong N: the guest records FAIL stat values and exits
    // CBANK FAILED, and the reference agrees that is the verdict --
    // the slice passes on agreement, with the modelled failure in
    // the record itself.
    let r = run_cb(&case(&[(64, 4)]), CbMut::Clean).expect("run"); // cbank 15 on 16-pool
    assert_eq!(r.records[0].want, Some(15));
    assert!(!r.records[0].stat_values_pass && !r.records[0].verdict_ok, "{r:?}");
    assert_eq!(r.records[0].exit_code, 1);
    assert!(r.passed, "agreement with the reference verdict: {r:?}");
    let r = run_cb(&case(&[(62, BARE)]), CbMut::Clean).expect("run");
    assert_eq!(r.records[0].want, Some(14), "bare takes the live pool: {r:?}");
    assert!(r.passed);
}

#[test]
fn cb_atoi_and_child_pins() {
    // (unsigned char)atoi: modulo-256 wrap, sign, junk -> 0.
    assert_eq!(ref_want_u8("256"), 0);
    assert_eq!(ref_want_u8("270"), 14);
    assert_eq!(ref_want_u8("-1"), 255);
    assert_eq!(ref_want_u8("abc"), 0);
    assert_eq!(ref_want_u8("14x"), 14);
    assert_eq!(ref_want_u8(" 14"), 14);
    assert_eq!(ref_atoi("-1"), -1);
    // Wrapped values land exactly where the guest lands them.
    pass(&case(&[(8, 12)])); // "256" -> 0 on a zero pool
    pass(&case(&[(62, 13)])); // "270" -> 14 on the live pool
    pass(&case(&[(62, 17)])); // " 14" -> 14
    // Child: holds 2 banks when the pool has them, exits 0 regardless.
    let r = run_cb(&case(&[(62, CHILD)]), CbMut::Clean).expect("run");
    assert!(r.passed && r.records[0].held == 2 && r.records[0].exit_code == 0, "{r:?}");
    let r = run_cb(&case(&[(8, CHILD)]), CbMut::Clean).expect("run");
    assert!(r.passed && r.records[0].held == 0 && r.records[0].exit_code == 0, "{r:?}");
    let r = run_cb(&case(&[(49, CHILD)]), CbMut::Clean).expect("run");
    assert!(r.passed && r.records[0].held == 0, "1-bank pool cannot hold 2: {r:?}");
    // The transcription is anchored in the real A2-1254 sources.
    let tree = cb_tree().expect("A2-1254 tree");
    assert!(cb_source_pin(&tree), "markers missing in {tree:?}");
}

#[test]
fn cb_mutation_negative_controls() {
    let expect = |c: &CbCase, m: CbMut, sig: &str| {
        let r = run_cb(c, m).expect("run");
        assert!(!r.passed, "{m:?} must fail: {r:?}");
        assert_eq!(r.failure_signature.as_deref(), Some(sig), "{m:?}: {r:?}");
    };
    // Reserve off by one either way (Reserve50 is the 64 -> 14 misreading).
    expect(&case(&[(48, BARE)]), CbMut::Reserve47, "cbpool:geom");
    expect(&case(&[(64, BARE)]), CbMut::Reserve50, "cbpool:geom");
    expect(&case(&[(62, BARE)]), CbMut::Reserve50, "cbpool:geom");
    // The pre-A2-1254 bug: bare cbank assumed a zero pool.
    expect(&case(&[(62, BARE)]), CbMut::BareAssumesZero, "cbpool:bare_adapt");
    expect(&case(&[(64, BARE)]), CbMut::BareAssumesZero, "cbpool:bare_adapt");
    pass(&case(&[(8, BARE)])); // invisible on a zero pool, as on silicon
    // Accounting constants.
    expect(&case(&[(62, BARE)]), CbMut::Pages189, "cbpool:pages");
    expect(&case(&[(62, BARE)]), CbMut::BankBytes64K, "cbpool:kib");
    // The u8 atoi wrap and the explicit-zero stat check.
    expect(&case(&[(8, 12)]), CbMut::NoU8Trunc, "cbpool:atoi");
    expect(&case(&[(62, 1)]), CbMut::ExplicitZeroSkipsStat, "cbpool:explicit_exact");
    // The child helper must not require a pool.
    expect(&case(&[(8, CHILD)]), CbMut::ChildNeedsPool, "cbpool:child_hold");
    // At least four distinct mutations kill, with distinct signatures.
    let kills: Vec<(CbMut, CbCase)> = vec![
        (CbMut::Reserve47, case(&[(48, BARE)])),
        (CbMut::Reserve50, case(&[(64, BARE)])),
        (CbMut::BareAssumesZero, case(&[(62, BARE)])),
        (CbMut::Pages189, case(&[(62, BARE)])),
        (CbMut::BankBytes64K, case(&[(62, BARE)])),
        (CbMut::NoU8Trunc, case(&[(8, 12)])),
        (CbMut::ExplicitZeroSkipsStat, case(&[(62, 1)])),
        (CbMut::ChildNeedsPool, case(&[(8, CHILD)])),
    ];
    let mut sigs = BTreeSet::new();
    for (m, c) in &kills {
        let r = run_cb(c, *m).expect("run");
        assert!(!r.passed, "{m:?} survived");
        sigs.insert(r.failure_signature.clone().unwrap());
        // Every witness passes clean.
        pass(c);
    }
    assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
    // Clean replay is byte-identical for a multi-input case.
    let multi = case(&[(62, BARE), (8, 1), (64, 5), (62, CHILD), (49, 2)]);
    let r = run_cb(&multi, CbMut::Clean).expect("run");
    assert!(r.passed && r.replay_identical, "{r:?}");
    assert_eq!(r.records.len(), 5);
}

#[test]
fn cb_shrink_candidates_are_bounded_and_smaller() {
    let c = case(&[
        (62, 0), (8, 12), (64, 5), (49, 18),
        (128, 10), (255, 14), (48, 1), (50, 2),
    ]);
    let cands = ephyra::Gen::shrink_candidates(&cb_gen(), &c);
    assert!(!cands.is_empty() && cands.len() <= 16, "candidates {}", cands.len());
    for cand in &cands {
        assert!(cand.size() < c.size(), "candidate not smaller");
        assert!(cand.in_support(), "candidate out of support");
    }
}

#[test]
fn cb_shrinker_and_mutator_verified() {
    let config = Config::default()
        .seed(0xA2_1265)
        .tests(60)
        .budget(Duration::from_secs(120))
        .no_regressions();
    let shrunk = check_shrinker(
        &config.clone().name("cb_shrink"),
        cb_gen(),
        |c: &CbCase| c.in_support(),
        |c: &CbCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &config.clone().name("cb_mutate"),
        cb_gen(),
        |c: &CbCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn cb_property() {
    let config = Config::default()
        .name("cb_cases")
        .seed(0xA2_1266)
        .tests(60)
        .budget(Duration::from_secs(600))
        .timeout(Duration::from_secs(900))
        .no_regressions();
    // Every generated case: the clean transcription agrees with the
    // reference verdict on every input (an explicit wrong N agrees
    // on FAILURE, recorded in the probe output; the slice passes).
    let report = check(&config, cb_gen(), |c: CbCase| {
        pass(&c);
    });
    assert!(report.passed(), "cb_pool_geom property failed:\n{report}");
}

#[test]
fn cb_mutation_search_finds_the_witness() {
    let config = Config::default()
        .name("cb_mutation")
        .seed(0xA2_1267)
        .tests(40)
        .budget(Duration::from_secs(600))
        .timeout(Duration::from_secs(900))
        .failures(2)
        .no_regressions();
    let report = check(&config, cb_gen(), |case: CbCase| {
        let res = run_cb_clean(&case, true).expect("run");
        if !res.passed {
            let sig = res
                .failure_signature
                .clone()
                .unwrap_or_else(|| "cbpool:unknown".into());
            ephyra::signature(sig.clone());
            panic!("mutation killed: {sig} ({res:?})");
        }
    });
    assert!(!report.passed(), "the mutation search must fail");
    let signatures: Vec<&str> = report.failures.iter().map(|f| f.signature.as_str()).collect();
    assert!(
        signatures.iter().any(|s| s.starts_with("cbpool:")),
        "expected a cbpool signature in {signatures:?}"
    );
}

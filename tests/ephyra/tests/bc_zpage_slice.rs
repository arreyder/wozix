//! A2-1208: ROCK-P2 Slice 25 `bc_zpage` — the A2-1200 `BC_ZPAGE`
//! stride-32 `stz abs,x` 256-byte fill under `a2emu65`: randomized pages
//! and dirty patterns, 16-byte guard sentinels on both sides, the ABI's
//! preserved registers/flags, the matched <= 1,900-cycle budget, and the
//! fixture-vs-listing provenance check. Three mutations (skipped lane,
//! guard overrun, leaked `sei`) must be killed and shrink.

use a2_ephyra_adapter::bc_zpage::{
    BCZ_CYCLE_BUDGET, BczMut, bcz_artifacts, bcz_symbols, listing_fill, run_bcz, run_bcz_clean,
};
use a2_ephyra_adapter::case::{BczCase, bcz_gen};
use ephyra::{Config, Gen as _, check, check_mutator, check_shrinker};
use std::time::Duration;

fn case(len: u16, seed: u8, y: u8) -> BczCase {
    BczCase { len, seed, y }
}

fn assert_pass(c: &BczCase, mode: BczMut) {
    match run_bcz(c, mode) {
        Ok(r) => assert!(r.passed, "case must pass under {mode:?}: {c:?}\n{r:?}"),
        Err(e) => panic!("bc_zpage harness error: {e}"),
    }
}

#[test]
fn bcz_artifacts_resolve() {
    let arts = bcz_artifacts().expect("a2-1200 build artifacts");
    let syms = bcz_symbols(&arts.listing).expect("kernel symbols");
    let k_bc_zpage = syms.get("K_BC_ZPAGE").copied().expect("K_BC_ZPAGE symbol");
    assert!(
        (0x2000..=0x5FFF).contains(&k_bc_zpage),
        "K_BC_ZPAGE address {k_bc_zpage:#06X} outside flat kernel range"
    );
    let fill = listing_fill(&arts.listing).expect("listing fill");
    assert_eq!(fill.len(), 8 * 3 + 1 + 2 + 2, "eight stz lanes + inx + cpx + bne");
    assert_eq!(&fill[fill.len() - 4..], &[0xE0, 0x20, 0xD0, 0xE3]);
}

#[test]
fn bcz_valid_pins() {
    // Page-contained and page-crossing destinations, several dirty
    // patterns and Y sentinels.
    for (len, seed, y) in [
        (16u16, 0x00u8, 0x60u8),
        (165, 0x5A, 0x00),
        (240, 0xFF, 0xA5),
        (255, 0x37, 0x81),
        (256, 0x11, 0x7F),
        (496, 0xC3, 0x01),
    ] {
        assert_pass(&case(len, seed, y), BczMut::Clean);
    }
    let r = run_bcz(&case(165, 0x5A, 0x60), BczMut::Clean).expect("run");
    assert!(r.page_sha256.len() == 64);
    assert!(r.routine_cycles > 0 && r.routine_cycles <= BCZ_CYCLE_BUDGET);
}

#[test]
fn bcz_cycle_budget_is_matched() {
    // The A2-1200 stride-32 routine measures 1,863 cycles; the slice pins
    // the budget at 1,900 so a regression that doubles a lane fails.
    let r = run_bcz(&case(165, 0x5A, 0x60), BczMut::Clean).expect("run");
    assert!(
        (1800..=BCZ_CYCLE_BUDGET).contains(&r.routine_cycles),
        "routine cycles {} outside the matched budget",
        r.routine_cycles
    );
    assert!(r.checks.cycles && r.run_cycles > r.routine_cycles);
}

#[test]
fn bcz_abi_preserves_y_and_flags() {
    // Y (the caller's register) must come back unchanged; the fill's
    // php/sei/plp bracket must restore I and keep D clear; the documented
    // post-state is A == K_BC_SAVE80 and X == 32.
    let r = run_bcz(&case(0xA5, 0x5A, 0x69), BczMut::Clean).expect("run");
    assert!(r.passed, "{r:?}");
    assert!(r.checks.regs, "{r:?}");
}

#[test]
fn bcz_mutation_negative_controls() {
    let base = case(0xA5, 0x5A, 0x60);
    assert_pass(&base, BczMut::Clean);

    // The x=31 lane is skipped: eight page bytes stay dirty.
    let m = run_bcz(&base, BczMut::StrideTail).expect("run");
    assert!(!m.passed, "stride-tail mutation must fail: {m:?}");
    assert_eq!(m.failure_signature.as_deref(), Some("bcz:page"), "{m:?}");
    let m1 = run_bcz(&base, BczMut::StrideTail).expect("replay 1");
    let m2 = run_bcz(&base, BczMut::StrideTail).expect("replay 2");
    assert_eq!(m1.failure_signature, m2.failure_signature);
    assert_eq!(m1.page_sha256, m2.page_sha256);

    // The last base starts one byte late: the final store lands on the
    // first after-guard byte.
    let m = run_bcz(&base, BczMut::GuardOverrun).expect("run");
    assert!(!m.passed, "guard-overrun mutation must fail: {m:?}");
    assert_eq!(m.failure_signature.as_deref(), Some("bcz:guard"), "{m:?}");

    // The fill's plp becomes nop: the sei leaks (I set on return).
    let m = run_bcz(&base, BczMut::FlagsLeak).expect("run");
    assert!(!m.passed, "flags-leak mutation must fail: {m:?}");
    assert_eq!(m.failure_signature.as_deref(), Some("bcz:regs"), "{m:?}");
}

#[test]
fn bcz_shrink_candidates_are_bounded_and_smaller() {
    let c = case(0x1F0, 0x5A, 0x60);
    let cands = bcz_gen().shrink_candidates(&c);
    assert!(!cands.is_empty() && cands.len() <= 16, "candidate count {} must be bounded", cands.len());
    for cand in &cands {
        assert!(cand.size() < c.size(), "candidate not smaller");
        assert!(cand.in_support(), "candidate out of support");
    }
}

#[test]
fn bcz_shrinker_and_mutator_verified() {
    let config = Config::default()
        .seed(0xA2_1208)
        .tests(80)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let shrunk = check_shrinker(
        &config.clone().name("bcz_shrink"),
        bcz_gen(),
        |c: &BczCase| c.in_support(),
        |c: &BczCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &config.clone().name("bcz_mutate"),
        bcz_gen(),
        |c: &BczCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn bcz_property() {
    let config = Config::default()
        .name("bcz_cases")
        .seed(0xA2_1209)
        .tests(60)
        .budget(Duration::from_secs(1800))
        .timeout(Duration::from_secs(2400))
        .no_regressions();
    let report = check(&config, bcz_gen(), |case: BczCase| {
        assert_pass(&case, BczMut::Clean);
    });
    assert!(report.passed(), "bc_zpage property failed:\n{report}");
}

#[test]
fn bcz_mutation_search_finds_the_witness() {
    // The primary mutation search must fail through the generator and
    // shrink under the slice's own signature family.
    let config = Config::default()
        .name("bcz_mutation")
        .seed(0xA2_120A)
        .tests(40)
        .budget(Duration::from_secs(1200))
        .timeout(Duration::from_secs(1800))
        .failures(2)
        .no_regressions();
    let report = check(&config, bcz_gen(), |case: BczCase| {
        let res = run_bcz_clean(&case, true).expect("driver run");
        if !res.passed {
            ephyra::signature(
                res.failure_signature
                    .clone()
                    .unwrap_or_else(|| "bcz:unknown".into()),
            );
            assert_pass(&case, BczMut::StrideTail);
        }
    });
    assert!(!report.passed(), "the mutation search must fail");
    let signatures: Vec<&str> = report.failures.iter().map(|f| f.signature.as_str()).collect();
    assert!(
        signatures.iter().any(|s| s.starts_with("bcz:")),
        "expected a bcz signature in {signatures:?}"
    );
}

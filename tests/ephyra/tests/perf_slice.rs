//! A2-1098: ROCK-P2e `#7` adversarial guest-cycle Pareto guardrails —
//! exact a2emu65 cycles for COPYIN under adversarial lengths/offsets/
//! card/bank, asserted against `BASE + PER_BYTE*len + PER_CHUNK*chunks`.
//! A2-1137 mutation control: a realistic per-chunk NOP slowdown in the
//! guest stub (bound unchanged); equal-budget guided-vs-uniform search.

use a2_ephyra_adapter::case::{CardState, CopyCase, Direction, PerfCase, perf_gen};
use a2_ephyra_adapter::driver::artifacts;
use a2_ephyra_adapter::oracle::assert_perf_case;
use a2_ephyra_adapter::perf::{PERF_SLOW_NOPS, cycle_bound, run_perf, search_comparison};
use ephyra::{Config, Gen as _, check, check_mutator, check_shrinker};
use std::time::Duration;

fn fixed_case() -> PerfCase {
    PerfCase {
        case: CopyCase {
            direction: Direction::CopyIn,
            length: 600,
            src_offset: 0,
            dst_offset: 0,
            card_state: CardState::Ram1,
            bank: 3,
            irq_at_cycle: None,
            data_seed: 7,
        },
    }
}

#[test]
fn perf_artifacts_resolve() {
    artifacts().expect("copy artifacts must resolve");
}

#[test]
fn perf_shrink_candidates_are_bounded_and_smaller() {
    let mut c = fixed_case();
    c.case.src_offset = 0;
    let case = PerfCase { case: CopyCase { length: 600, src_offset: 0, dst_offset: 0, ..c.case } };
    let cands = perf_gen().shrink_candidates(&case);
    assert!(!cands.is_empty() && cands.len() <= 12, "candidate count {} must be bounded", cands.len());
    for cand in &cands {
        assert!(cand.size() < case.size(), "candidate not smaller");
        assert!(cand.in_support(), "candidate out of support");
        assert!(cand.case.irq_at_cycle.is_none());
    }
}

#[test]
fn perf_shrinker_and_mutator_verified() {
    let config = Config::default()
        .seed(0xA210A1)
        .tests(200)
        .budget(Duration::from_secs(120))
        .no_regressions();
    let shrunk = check_shrinker(
        &config.clone().name("perf_shrink"),
        perf_gen(),
        |c: &PerfCase| c.in_support(),
        |c: &PerfCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &config.clone().name("perf_mutate"),
        perf_gen(),
        |c: &PerfCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn perf_property() {
    let config = Config::default()
        .name("copyin_cycle_guardrail")
        .seed(0xA210A2)
        .tests(30)
        .budget(Duration::from_secs(600))
        .timeout(Duration::from_secs(900))
        .no_regressions();
    let report = check(&config, perf_gen(), |case: PerfCase| {
        assert_perf_case(&case, false);
    });
    assert!(report.passed(), "cycle guardrail property failed:\n{report}");
}

#[test]
fn perf_pareto_frontier_sweep() {
    // Pareto sweep: cycles must be non-decreasing in len (fixed offsets)
    // and every point under the bound; worst ratio recorded at large len.
    let lens = [0u16, 1, 2, 3, 31, 32, 33, 100, 254, 255, 256, 257, 511, 512, 600];
    let mut prev: Option<u64> = None;
    let mut worst_ratio = 0f64;
    for &len in &lens {
        for (src, dst) in [(0u16, 0u16), (256u16.saturating_sub(len.min(256)), 200u16)] {
            if src + len > 600 {
                continue;
            }
            let case = PerfCase {
                case: CopyCase {
                    direction: Direction::CopyIn,
                    length: len,
                    src_offset: src as u8,
                    dst_offset: dst as u8,
                    card_state: CardState::Ram1,
                    bank: 3,
                    irq_at_cycle: None,
                    data_seed: 7,
                },
            };
            if !case.in_support() {
                continue;
            }
            let r = run_perf(&case, false).expect("pareto sweep run");
            assert!(r.passed, "len {len} src {src} dst {dst} must pass: {r:?}");
            assert!(r.cycles <= cycle_bound(len, false));
            if src == 0 && dst == 0 {
                // Monotonicity holds within the LC long-loop regime
                // (len>=32); len 31 (template short loop, 593 cy) is
                // dominated by len 32 (589 cy) at the switchover.
                if len >= 32 {
                    if let Some(p) = prev {
                        assert!(r.cycles >= p, "cycles must be non-decreasing in len at {len}: {r:?} after {p}");
                    }
                    prev = Some(r.cycles);
                }
                if len >= 255 {
                    // asymptotic long-loop regime (small lens are base-dominated)
                    worst_ratio = worst_ratio.max(r.cycles as f64 / len as f64);
                }
            }
        }
    }
    assert!(worst_ratio > 12.0 && worst_ratio <= 14.0, "worst cycles/byte {worst_ratio} outside fitted band");
}

/// Mandatory negative control: the guest really runs `PERF_SLOW_NOPS`
/// extra cycles per 255-byte chunk (the bound is unchanged) and must
/// fail `perf:cycle_bound`, reproduce 2x byte-identically, shrink to a
/// small length, and pass unmutated at the same case.
#[test]
fn perf_mutation_negative_control() {
    let case = fixed_case();

    let clean = run_perf(&case, false).expect("clean perf run");
    assert!(clean.passed, "unmutated case must pass: {clean:?}");
    assert_eq!(clean.cycles, 8303, "measured frontier anchor (len 600, ram1)");

    let mutated = run_perf(&case, true).expect("mutated perf run");
    assert!(!mutated.passed, "mutated case must fail");
    assert_eq!(
        mutated.failure_signature.as_deref(),
        Some("perf:cycle_bound"),
        "mutated signature: {mutated:?}"
    );
    assert!(
        mutated.cycles > clean.cycles,
        "slowdown control must raise guest cycles ({} vs {})",
        mutated.cycles,
        clean.cycles
    );
    assert_eq!(mutated.bound, clean.bound, "guardrail bound is unchanged");
    assert!(mutated.checks.copy_ok && mutated.checks.deterministic_ok);

    let replay1 = run_perf(&case, true).expect("replay 1");
    let replay2 = run_perf(&case, true).expect("replay 2");
    assert_eq!(replay1.failure_signature, mutated.failure_signature);
    assert_eq!(replay1.failure_signature, replay2.failure_signature);
    assert_eq!(replay1.cycles, replay2.cycles);
    assert_eq!(replay1.cycles, mutated.cycles);
    assert!(PERF_SLOW_NOPS > 0);

    let config = Config::default()
        .name("perf_mutation_control")
        .seed(0xA210A3)
        .tests(25)
        .budget(Duration::from_secs(600))
        .timeout(Duration::from_secs(900))
        .failures(2)
        .no_regressions();
    let report = check(&config, perf_gen(), |c: PerfCase| {
        let res = run_perf(&c, true).expect("driver run");
        if !res.passed {
            assert_perf_case(&c, true);
        }
    });
    assert!(!report.passed(), "mutated search must fail");
    let failure = report.failure.as_ref().expect("search must report a failure");
    let debug = failure.counterexample().debug.clone();
    // Shrunk length must be small (violation onset), extracted from debug.
    let len: u16 = debug
        .split("length: ")
        .nth(1)
        .and_then(|s| s.split(',').next())
        .and_then(|s| s.trim().parse().ok())
        .expect("counterexample debug carries length");
    assert!(len <= 64, "shrunk counterexample len must be <= 64, got {len}: {debug}");
    let signatures: Vec<&str> = report.failures.iter().map(|f| f.signature.as_str()).collect();
    assert!(
        signatures.contains(&"perf:cycle_bound"),
        "expected perf:cycle_bound signature, got {signatures:?} (report: {report})"
    );
}

/// A2-1137 #7: at an equal evaluation budget, a cycle-feedback hill
/// climb must find a strictly higher-cycle worst case than uniform
/// sampling, and it must reach the ROM/600 corner the guardrail covers.
#[test]
fn perf_guided_search_beats_uniform() {
    let cmp = search_comparison(16).expect("search comparison runs");
    assert_eq!(cmp.uniform.len(), 16);
    assert_eq!(cmp.guided.len(), 16);
    assert!(
        cmp.guided_max > cmp.uniform_max,
        "guided max {} must exceed uniform max {}",
        cmp.guided_max,
        cmp.uniform_max
    );
    assert!(
        cmp.guided.iter().any(|e| e.card == "rom" && e.length == 600),
        "guided search must reach the ROM/600 corner: {:?}",
        cmp.guided.last()
    );
    // Deterministic at fixed budget.
    let again = search_comparison(16).expect("second run");
    assert_eq!(cmp.guided_max, again.guided_max);
    assert_eq!(cmp.uniform_max, again.uniform_max);
}

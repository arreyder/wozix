//! A2-1098: ROCK-P2e `#7` adversarial guest-cycle Pareto guardrails —
//! exact a2emu65 cycles for COPYIN under adversarial lengths/offsets/
//! card/bank, asserted against `BASE + PER_BYTE*len + PER_CHUNK*chunks`.
//! A2-1145 mutation control: a realistic per-chunk 65C02 copy/branch
//! loop in the guest stub (bound unchanged); equal-budget guided-vs-
//! uniform search with a (cycles, length) Pareto frontier.

use a2_ephyra_adapter::case::{CardState, CopyCase, Direction, PerfCase, perf_gen};
use a2_ephyra_adapter::driver::artifacts;
use a2_ephyra_adapter::oracle::assert_perf_case;
use a2_ephyra_adapter::perf::{
    PERF_CONTRACTS_JSON, PERF_SLOW_COPY, PERF_SLOW_NOPS, baseline_freshness_warnings,
    contract_ceiling, cycle_bound, cycle_bound_for, parse_perf_contracts,
    parse_utc_days, perf_contract_for_case, perf_contracts,
    perf_max_baseline_age_days, ratchet_perf_contract,
    ratchet_perf_contract_stamped, run_perf, search_comparison,
    stamp_contract_provenance,
};
use a2_ephyra_adapter::driver::{run_copyin_slow, run_copyin_slow_copy};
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

/// A2-2179: each ROCK perf workload tracks three distinct values
/// (aspirational objective, qualified baseline, enforced ceiling with bounded
/// tolerance), the live guardrail matches the contract ceiling at the worst
/// length-600 anchors, and the ratchet helper only moves down after a
/// qualified improvement with the explicit apply flag.
#[test]
fn perf_contracts_three_values_and_ratchet() {
    let contracts = perf_contracts().expect("perf contracts must parse and validate");
    assert!(contracts.len() >= 2, "expected RAM + ROM ROCK perf contracts");
    for c in &contracts {
        assert!(c.qualified && !c.qualified_by.is_empty() && !c.source.is_empty());
        assert!(
            c.objective > 0.0 && c.objective < c.baseline && c.baseline < c.ceiling,
            "{} must track distinct ordered objective < baseline < ceiling: {:?}",
            c.name,
            c
        );
        assert!(
            0.0 < c.tolerance_pct && c.tolerance_pct <= 25.0,
            "{} tolerance {} not bounded",
            c.name,
            c.tolerance_pct
        );
        let want = contract_ceiling(&c.unit, c.baseline, c.tolerance_pct)
            .expect("known-good ceiling formula");
        assert!((want - c.ceiling).abs() < 1e-9, "{} ceiling mismatch", c.name);
    }
    let base = fixed_case();
    let ram = perf_contract_for_case(&base.case)
        .expect("ram contract")
        .expect("ram anchor len=600");
    assert_eq!(ram.name, "rock:perf-copyin-ram-600");
    // A2-2195: the fitted formula anchors remain fixed while the shared
    // contract ceiling may only ratchet downward; never loosen it.
    assert!(ram.ceiling > ram.baseline && ram.ceiling <= 8984.0);
    assert!(ram.ceiling <= cycle_bound_for(&base.case, false) as f64);
    assert_eq!(cycle_bound_for(&base.case, false), 8984);
    let rom_case = a2_ephyra_adapter::case::CopyCase {
        card_state: CardState::Rom,
        ..base.case.clone()
    };
    let rom = perf_contract_for_case(&rom_case)
        .expect("rom contract")
        .expect("rom anchor len=600");
    assert_eq!(rom.name, "rock:perf-copyin-rom-600");
    assert!(rom.ceiling > rom.baseline && rom.ceiling <= 12200.0);
    assert!(rom.ceiling <= cycle_bound_for(&rom_case, false) as f64);
    assert_eq!(cycle_bound_for(&rom_case, false), 12200);

    // A2-2343: RAM measured frontier lengths beyond 600 carry three-value
    // contracts whose ceilings never loosen the fitted guardrail; ROM
    // non-600 lengths have no measured anchor and stay fitted-only.
    for (len, baseline) in [(0u16, 93.0), (1, 130.0), (25, 500.0),
                             (100, 1422.0), (255, 3347.0), (256, 3452.0)] {
        let case = a2_ephyra_adapter::case::CopyCase {
            length: len,
            ..base.case.clone()
        };
        let c = perf_contract_for_case(&case)
            .expect("frontier contract")
            .unwrap_or_else(|| panic!("len {len} must have a contract"));
        assert_eq!(c.name, format!("rock:perf-copyin-ram-{len}"));
        // A2-2400: the measured frontier is a downward-only ceiling; a
        // qualified ratchet may lower the baseline, never raise it.  Pin
        // only the upper bound so future qualified ratchets keep this test
        // meaningful instead of failing on an exact stale baseline.
        assert!(c.baseline <= baseline,
                "len {len} baseline {} must not exceed measured frontier {}",
                c.baseline, baseline);
        assert!(c.objective < c.baseline && c.baseline < c.ceiling);
        assert!(c.tolerance_pct <= 10.0,
                "len {len} respects the shipped 10% max tolerance cap (A2-2339)");
        assert_eq!(c.ceiling as u64,
                   contract_ceiling("cycles", c.baseline, c.tolerance_pct)
                       .expect("contract ceiling") as u64,
                   "len {len} ceiling equals baseline + tolerance");
        assert!(
            c.ceiling <= cycle_bound_for(&case, false) as f64,
            "len {len} ceiling {} must not loosen fitted bound {}",
            c.ceiling, cycle_bound_for(&case, false));
    }
    for len in [100u16, 255, 256] {
        let case = a2_ephyra_adapter::case::CopyCase { length: len, ..base.case.clone() };
        let c = perf_contract_for_case(&case).unwrap().unwrap();
        assert_eq!(c.tolerance_pct, 10.0,
                   "len {len} uses the shipped 10% max tolerance cap (A2-2339)");
        assert!(c.ceiling < cycle_bound_for(&case, false) as f64,
                "len {len} ceiling {} stays below fitted guardrail {} under the 10% cap",
                c.ceiling, cycle_bound_for(&case, false));
    }
    let rom_100 = a2_ephyra_adapter::case::CopyCase {
        card_state: CardState::Rom, length: 100, ..base.case.clone()
    };
    assert!(perf_contract_for_case(&rom_100).expect("rom lookup").is_none(),
            "ROM non-600 stays on the fitted guardrail (no fabricated baseline)");
    let ram_42 = a2_ephyra_adapter::case::CopyCase { length: 42, ..base.case.clone() };
    assert!(perf_contract_for_case(&ram_42).expect("ram lookup").is_none(),
            "unanchored RAM lengths stay on the fitted guardrail");

    // A2-2343 freshness: strict UTC parsing, stale/sha-drift/missing
    // warnings, provenance stamping, and malformed-value rejection.
    assert_eq!(
        parse_utc_days("2026-12-20T00:00:00Z").unwrap()
            - parse_utc_days("2026-12-01T00:00:00Z").unwrap(), 19);
    assert!(parse_utc_days("2026-02-30T00:00:00Z").is_none());
    assert!(parse_utc_days("2026-13-01T00:00:00Z").is_none());
    assert!(parse_utc_days("2026-12-01").is_none());
    // A2-2468: strict ASCII digits/year/seconds parity with Python.
    assert!(parse_utc_days("+026-01-01T00:00:00Z").is_none());
    assert!(parse_utc_days("2026-+1-01T00:00:00Z").is_none());
    assert!(parse_utc_days("0000-01-01T00:00:00Z").is_none());
    assert!(parse_utc_days("2026-01-01T00:00:60Z").is_none());
    assert!(parse_utc_days("2026-é-01T00:00:00Z").is_none());
    assert_eq!(perf_max_baseline_age_days().expect("age bound"), 180.0);
    let stamped = stamp_contract_provenance(
        &ram, "2026-12-01T00:00:00Z", &"a".repeat(40)).expect("stamp");
    assert!(baseline_freshness_warnings(
        std::slice::from_ref(&stamped), 180.0, "2026-12-20T00:00:00Z",
        Some(&"a".repeat(40))).is_empty());
    assert!(baseline_freshness_warnings(
        std::slice::from_ref(&stamped), 180.0, "2028-01-01T00:00:00Z", None)
        .iter().any(|w| w.contains("is stale")));
    assert!(baseline_freshness_warnings(
        std::slice::from_ref(&stamped), 180.0, "2026-12-20T00:00:00Z",
        Some(&"b".repeat(40))).iter().any(|w| w.contains("!= head sha")));
    // A2-2400: shipped contracts are stamped since A2-2376, so strip the
    // provenance from a copy to exercise the missing-provenance warning
    // instead of assuming the live anchor is unstamped (that stale
    // assumption made this test fail once provenance landed).
    let mut unstamped = ram.clone();
    unstamped.recorded_utc = None;
    unstamped.recorded_sha = None;
    assert!(baseline_freshness_warnings(
        std::slice::from_ref(&unstamped), 180.0, "2026-12-20T00:00:00Z", None)
        .iter().any(|w| w.contains("no recorded_utc/recorded_sha")));
    assert!(stamp_contract_provenance(&ram, "2026-13-01T00:00:00Z", &"a".repeat(40)).is_err());
    assert!(stamp_contract_provenance(&ram, "2026-12-01T00:00:00Z", "deadbeef").is_err());
    assert!(parse_perf_contracts(&mutate_contracts_json(|v| {
        v["contracts"][0]["recorded_utc"] = serde_json::json!("2026-02-30T00:00:00Z");
    })).is_err());
    assert!(parse_perf_contracts(&mutate_contracts_json(|v| {
        v["contracts"][0]["recorded_sha"] = serde_json::json!("Z".repeat(40));
    })).is_err());
    assert!(parse_perf_contracts(&mutate_contracts_json(|v| {
        v["contracts"].as_array_mut().unwrap()[0]
            .as_object_mut().unwrap().remove("recorded_sha");
    })).is_err());
    assert!(parse_perf_contracts(&mutate_contracts_json(|v| {
        v["contracts"].as_array_mut().unwrap()[0]
            .as_object_mut().unwrap().remove("recorded_utc");
    })).is_err());
    assert!(parse_perf_contracts(&mutate_contracts_json(|v| {
        v["max_baseline_age_days"] = serde_json::json!(0);
    })).is_err());
    // A2-2468: blank XFAIL issue and non-ASCII-digit/strict timestamps
    // are rejected just like the Python validator.
    assert!(parse_perf_contracts(&mutate_contracts_json(|v| {
        let w3 = v["contracts"].as_array_mut().unwrap().iter_mut()
            .find(|c| c["name"] == "dogfood:ls -al /").unwrap();
        w3["xfail_issue"] = serde_json::json!("   ");
    })).is_err());
    assert!(parse_perf_contracts(&mutate_contracts_json(|v| {
        v["contracts"][0]["recorded_utc"] =
            serde_json::json!("2026-+1-01T00:00:00Z");
    })).is_err());
    assert!(parse_perf_contracts(&mutate_contracts_json(|v| {
        v["contracts"][0]["recorded_utc"] =
            serde_json::json!("2026-01-01T00:00:60Z");
    })).is_err());

    // Explicit apply flag: proposal only, then qualified improvement moves down.
    // Derive the candidate from the live baseline so a previously applied
    // automatic ratchet keeps this test meaningful.
    let before = ram.clone();
    let cand = ((before.objective + before.baseline) / 2.0).floor();
    assert!(cand > before.objective && cand < before.baseline);
    assert!(ratchet_perf_contract(&before, cand, true, false)
        .expect("proposal")
        .is_none());
    let applied = ratchet_perf_contract(&before, cand, true, true)
        .expect("qualified ratchet")
        .expect("applied contract");
    assert_eq!(applied.baseline, cand);
    let want_ceiling = contract_ceiling("cycles", cand, before.tolerance_pct)
        .expect("ratcheted ceiling formula");
    assert!((applied.ceiling - want_ceiling).abs() < 1e-9);
    assert!(applied.ceiling < before.ceiling);
    assert_eq!(applied.objective, before.objective);
    // A2-2431: a bare applied ratchet clears stale provenance; the stamped
    // helper attaches a fresh pair that satisfies the freshness check.
    assert!(applied.recorded_utc.is_none());
    assert!(applied.recorded_sha.is_none());
    let stamp_utc = "2026-12-20T00:00:00Z";
    let stamp_sha = "a".repeat(40);
    let stamped_applied = ratchet_perf_contract_stamped(
        &before, cand, true, true, stamp_utc, &stamp_sha)
        .expect("qualified stamped ratchet")
        .expect("applied stamped contract");
    assert_eq!(stamped_applied.baseline, cand);
    assert_eq!(stamped_applied.ceiling, applied.ceiling);
    assert_eq!(stamped_applied.objective, before.objective);
    assert_eq!(stamped_applied.recorded_utc.as_deref(), Some(stamp_utc));
    assert_eq!(stamped_applied.recorded_sha.as_deref(), Some(stamp_sha.as_str()));
    assert!(baseline_freshness_warnings(
        std::slice::from_ref(&stamped_applied), 180.0, stamp_utc,
        Some(&stamp_sha)).is_empty());
    assert!(ratchet_perf_contract_stamped(
        &before, cand, true, false, stamp_utc, &stamp_sha)
        .expect("stamped proposal").is_none());
    assert!(ratchet_perf_contract_stamped(
        &before, cand, true, true, "2026-13-01T00:00:00Z", &stamp_sha).is_err());
    assert!(ratchet_perf_contract_stamped(
        &before, cand, true, true, stamp_utc, "deadbeef").is_err());
    // Known-bad controls: unqualified, no improvement, regression, objective
    // reached, second ratchet.
    assert!(ratchet_perf_contract(&before, cand, false, true).is_err());
    assert!(ratchet_perf_contract(&before, before.baseline, true, true).is_err());
    assert!(ratchet_perf_contract(&before, before.baseline + 1.0, true, true).is_err());
    assert!(ratchet_perf_contract(&before, before.objective, true, true).is_err());
    assert!(ratchet_perf_contract(&applied, applied.baseline, true, true).is_err());
    let du_before = contracts.iter()
        .find(|c| c.name == "dogfood:du /bin").unwrap().clone();
    // A2-2468: seconds ratchet mirrors Python's <=2 decimal precision.
    assert!(ratchet_perf_contract(&du_before, 100.005, true, false).is_err());
    assert!(ratchet_perf_contract(&du_before, 100.005, true, true).is_err());
    assert!(contract_ceiling("cycles", 8000.0, 30.0).is_err());
    // Sub-epsilon valid values must round up like Python Decimal, never to 0.
    assert_eq!(contract_ceiling("cycles", 1e-12, 10.0).expect("tiny cycles"), 1.0);
    assert_eq!(contract_ceiling("s", 1e-8, 10.0).expect("tiny seconds"), 0.01);

    // A2-2195: malformed shared-table mutations are rejected by the Rust
    // parser just like the Python validator (kind/unit/prefix/xfail gaps).
    let good = parse_perf_contracts(PERF_CONTRACTS_JSON).expect("known-good JSON");
    assert_eq!(good.len(), contracts.len());
    assert!(parse_perf_contracts(&mutate_contracts_json(|v| {
        v["contracts"][0]["kind"] = serde_json::json!("bogus-kind");
    })).is_err());
    assert!(parse_perf_contracts(&mutate_contracts_json(|v| {
        v["contracts"][0]["unit"] = serde_json::json!("cycles");
    })).is_err());
    assert!(parse_perf_contracts(&mutate_contracts_json(|v| {
        let rock = v["contracts"].as_array_mut().unwrap().iter_mut()
            .find(|c| c["name"] == "rock:perf-copyin-ram-600").unwrap();
        rock["unit"] = serde_json::json!("s");
    })).is_err());
    assert!(parse_perf_contracts(&mutate_contracts_json(|v| {
        v["contracts"][0]["name"] = serde_json::json!("rock:uptime");
    })).is_err());
    assert!(parse_perf_contracts(&mutate_contracts_json(|v| {
        let w3 = v["contracts"].as_array_mut().unwrap().iter_mut()
            .find(|c| c["name"] == "dogfood:ls -al /").unwrap();
        w3["recorded_real_s"] = serde_json::json!(-1.0);
    })).is_err());
    // A2-2254: recorded EMU evidence above the qualified baseline is
    // rejected, and an XFAIL ratchet moves it with the baseline.
    assert!(parse_perf_contracts(&mutate_contracts_json(|v| {
        let w3 = v["contracts"].as_array_mut().unwrap().iter_mut()
            .find(|c| c["name"] == "dogfood:ls -al /").unwrap();
        let base = w3["baseline"].as_f64().unwrap();
        w3["recorded_emu_s"] = serde_json::json!(base + 0.01);
    })).is_err());
    assert!(parse_perf_contracts(&mutate_contracts_json(|v| {
        let w3 = v["contracts"].as_array_mut().unwrap().iter_mut()
            .find(|c| c["name"] == "dogfood:ls -al /").unwrap();
        let base = w3["baseline"].as_f64().unwrap();
        w3["recorded_emu_s"] = serde_json::json!(base - 0.01);
    })).is_err());
    let w3_before = contracts.iter()
        .find(|c| c.name == "dogfood:ls -al /").unwrap().clone();
    let w3_cand = ((w3_before.objective + w3_before.baseline) / 2.0).floor();
    let w3_applied = ratchet_perf_contract(&w3_before, w3_cand, true, true)
        .expect("xfail ratchet").expect("applied xfail contract");
    assert_eq!(w3_applied.baseline, w3_cand);
    assert_eq!(w3_applied.recorded_emu_s, Some(w3_cand));
    assert_eq!(w3_applied.recorded_real_s, w3_before.recorded_real_s);
    assert!(parse_perf_contracts(&mutate_contracts_json(|v| {
        let du = v["contracts"].as_array_mut().unwrap().iter_mut()
            .find(|c| c["name"] == "dogfood:du /bin").unwrap();
        du["recorded_emu_s"] = serde_json::json!(110.5);
    })).is_err());
    // A2-2494: a raised du baseline with a consistent 130 s ceiling is
    // rejected by the Rust validator too (mirrors Python), even though
    // 130.0 == 118.18 * 1.10 is a consistent baseline + tolerance.
    assert!(parse_perf_contracts(&mutate_contracts_json(|v| {
        let du = v["contracts"].as_array_mut().unwrap().iter_mut()
            .find(|c| c["name"] == "dogfood:du /bin").unwrap();
        du["baseline"] = serde_json::json!(118.18);
        du["ceiling"] = serde_json::json!(130.0);
    })).is_err());
    assert!(parse_perf_contracts(&mutate_contracts_json(|v| {
        let rock = v["contracts"].as_array_mut().unwrap().iter_mut()
            .find(|c| c["name"] == "rock:perf-copyin-ram-600").unwrap();
        rock["xfail_issue"] = serde_json::json!("A2-0000");
        rock["recorded_real_s"] = serde_json::json!(1.0);
        rock["recorded_emu_s"] = serde_json::json!(1.0);
    })).is_err());
    assert!(parse_perf_contracts(&mutate_contracts_json(|v| {
        v["contracts"] = serde_json::json!([]);
    })).is_err());
}

fn mutate_contracts_json(
    mutate: impl FnOnce(&mut serde_json::Value),
) -> String {
    let mut v: serde_json::Value =
        serde_json::from_str(PERF_CONTRACTS_JSON).expect("embedded JSON");
    mutate(&mut v);
    serde_json::to_string(&v).expect("serialize mutated JSON")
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
    let lens = [0u16, 1, 2, 3, 25, 31, 32, 33, 100, 254, 255, 256, 257, 511, 512, 600];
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

/// Mandatory negative control: the guest really runs the A2-1145 copy
/// loop per 255-byte chunk (the bound is unchanged) and must fail
/// `perf:cycle_bound`, reproduce 2x byte-identically, shrink to a small
/// length, and pass unmutated at the same case.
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
    assert!(PERF_SLOW_COPY > 0);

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

/// A2-1145 #7: both realistic slowdown controls are real guest work —
/// they raise cycles over the clean fixture, stay deterministic across
/// replays, and keep the copy oracle green.
#[test]
fn perf_slowdown_controls_are_real_guest_work() {
    let case = fixed_case();
    let clean = run_perf(&case, false).expect("clean");
    let delay = run_copyin_slow(&case.case, PERF_SLOW_NOPS).expect("delay run");
    let copy = run_copyin_slow_copy(&case.case, PERF_SLOW_COPY).expect("copy run");
    let copy2 = run_copyin_slow_copy(&case.case, PERF_SLOW_COPY).expect("copy replay");
    assert!(delay.passed && copy.passed, "slowdown controls must still copy correctly");
    assert!(delay.cycles > clean.cycles, "delay loop must add guest cycles");
    assert!(copy.cycles > clean.cycles, "copy loop must add guest cycles");
    assert_eq!(copy.cycles, copy2.cycles, "copy loop is deterministic");
    assert!(PERF_SLOW_NOPS > 0 && PERF_SLOW_COPY > 0);
}

/// A2-1145 #7: `PerfCase::in_support` accepts only the adversarial
/// COPYIN axis (no IRQ, in-range length/bank) — an explicit audit of the
/// preconditions the guardrail relies on.
#[test]
fn perf_in_support_preconditions() {
    let base = fixed_case();
    assert!(base.in_support(), "baseline case must be in support");
    let out = PerfCase { case: CopyCase { direction: Direction::CopyOut, ..base.case.clone() } };
    assert!(!out.in_support(), "COPYOUT is not the perf axis");
    let irq = PerfCase { case: CopyCase { irq_at_cycle: Some(10), ..base.case.clone() } };
    assert!(!irq.in_support(), "IRQ windows are not the perf axis");
    let long = PerfCase { case: CopyCase { length: 601, ..base.case.clone() } };
    assert!(!long.in_support(), "length 601 exceeds the 600-byte cap");
    let bank = PerfCase { case: CopyCase { bank: 8, ..base.case.clone() } };
    assert!(!bank.in_support(), "bank 8 exceeds the RamWorks bank table");
}

/// A2-1137 #7 (extended by A2-1145): at an equal evaluation budget, a
/// cycle-feedback hill climb must find a strictly higher-cycle worst
/// case than uniform sampling, reach the ROM/600 corner the guardrail
/// covers, and dominate every uniform Pareto point (higher cycles and
/// longer length).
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
    assert!(!cmp.guided_frontier.is_empty() && !cmp.uniform_frontier.is_empty());
    for u in &cmp.uniform_frontier {
        assert!(
            cmp.guided_frontier
                .iter()
                .any(|g| g.cycles >= u.cycles && g.length >= u.length),
            "uniform frontier point {u:?} not dominated by {:?}",
            cmp.guided_frontier
        );
    }
    // Deterministic at fixed budget.
    let again = search_comparison(16).expect("second run");
    assert_eq!(cmp.guided_max, again.guided_max);
    assert_eq!(cmp.uniform_max, again.uniform_max);
    assert_eq!(
        serde_json::to_value(&cmp.guided_frontier).ok(),
        serde_json::to_value(&again.guided_frontier).ok()
    );
}

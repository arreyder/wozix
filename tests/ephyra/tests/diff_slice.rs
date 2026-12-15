//! A2-1093: ROCK-P2a `#6` differential compiler/SDK slice — host Rust
//! reference oracles vs production 65C02 CRC implementations compiled
//! with LLVM-MOS (C fold and asm forms, mos-sim) and cc65 (sim65).
//! Guest binaries are built once per process into a temp dir from the
//! repo's real sources (read-only); cases arrive on guest stdin.

use a2_ephyra_adapter::case::{DiffCase, diff_gen};
use a2_ephyra_adapter::diff::{ccitt_false, diff_artifact_map, fcs_reflected, run_diff};
use a2_ephyra_adapter::oracle::assert_diff_case;
use ephyra::{Config, Gen as _, check, check_mutator, check_shrinker};
use std::time::Duration;

fn fixed_case() -> DiffCase {
    DiffCase { data: b"123456789".to_vec() }
}

#[test]
fn host_reference_known_vectors() {
    // Independent known answers guard the oracle itself.
    assert_eq!(ccitt_false(b"123456789"), 0x29B1); // CRC-16/CCITT-FALSE check
    assert_eq!(ccitt_false(b""), 0xFFFF);
    assert_eq!(fcs_reflected(b"123456789", 0xFFFF), 0x6F91); // PPP FCS check value (pre-inverse)
}

#[test]
fn diff_artifacts_resolve() {
    let m = diff_artifact_map();
    assert!(!m.is_empty(), "guest builds must resolve (LLVM-MOS + cc65 toolchains, mos-sim, sim65)");
}

#[test]
fn diff_shrink_candidates_are_bounded_and_smaller() {
    // Regression (A2-1089 OOM): one-step candidates only.
    let case = DiffCase { data: vec![0xA5; 576] };
    let cands = diff_gen().shrink_candidates(&case);
    assert!(!cands.is_empty() && cands.len() <= 8, "candidate count {} must be bounded", cands.len());
    for c in &cands {
        assert!(c.size() < case.size(), "candidate len {} not smaller", c.size());
        assert!(c.in_support());
    }
}

#[test]
fn diff_shrinker_and_mutator_verified() {
    let config = Config::default()
        .seed(0xA21095)
        .tests(150)
        .budget(Duration::from_secs(120))
        .no_regressions();
    let shrunk = check_shrinker(
        &config.clone().name("diff_shrink"),
        diff_gen(),
        |c: &DiffCase| c.in_support(),
        |c: &DiffCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &config.clone().name("diff_mutate"),
        diff_gen(),
        |c: &DiffCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn diff_property() {
    let config = Config::default()
        .name("diff_crc16")
        .seed(0xA21096)
        .tests(30)
        .budget(Duration::from_secs(600))
        .timeout(Duration::from_secs(900))
        .no_regressions();
    let report = check(&config, diff_gen(), |case: DiffCase| {
        assert_diff_case(&case, false);
    });
    assert!(report.passed(), "differential CRC property failed:\n{report}");
}

fn debug_data_len(debug: &str) -> usize {
    // Counterexample Debug renders `DiffCase { data: [1, 2, ...] }`.
    let Some(start) = debug.find("data: [") else { return usize::MAX };
    let rest = &debug[start + "data: [".len()..];
    let inner = rest.split(']').next().unwrap_or("");
    if inner.trim().is_empty() { 0 } else { inner.matches(',').count() + 1 }
}

/// Mandatory negative control: mutated byte-fold (shift 5 → 4 in a temp
/// copy of `slip_crc.c`) must fail `diff:slip_crc16_llvm_c`, reproduce
/// identically 2x, shrink to ≤2 bytes, and pass unmutated same-seed.
#[test]
fn diff_mutation_negative_control() {
    let case = fixed_case();

    let clean = run_diff(&case, false).expect("clean diff run");
    assert!(clean.passed, "unmutated case must pass: {clean:?}");
    assert_eq!(clean.slip_host, 0x29B1);

    let mutated = run_diff(&case, true).expect("mutated diff run");
    assert!(!mutated.passed, "mutated case must fail");
    assert_eq!(
        mutated.failure_signature.as_deref(),
        Some("diff:slip_crc16_llvm_c"),
        "mutated signature: {mutated:?}"
    );
    assert_eq!(mutated.slip_llvm_c == mutated.slip_host, false);
    assert!(mutated.checks.llvm_asm && mutated.checks.cc65 && mutated.checks.ppp_asm,
        "only the mutated variant may fail: {mutated:?}");

    let replay1 = run_diff(&case, true).expect("replay 1");
    let replay2 = run_diff(&case, true).expect("replay 2");
    assert_eq!(replay1.failure_signature, mutated.failure_signature);
    assert_eq!(replay1.failure_signature, replay2.failure_signature);
    assert_eq!(
        (replay1.slip_host, replay1.slip_llvm_c, replay1.slip_llvm_asm, replay1.slip_cc65, replay1.ppp_asm),
        (replay2.slip_host, replay2.slip_llvm_c, replay2.slip_llvm_asm, replay2.slip_cc65, replay2.ppp_asm),
        "replays must be byte-identical in every reported CRC"
    );

    let config = Config::default()
        .name("diff_mutation_control")
        .seed(0xA21097)
        .tests(25)
        .budget(Duration::from_secs(600))
        .timeout(Duration::from_secs(900))
        .failures(2)
        .no_regressions();
    let report = check(&config, diff_gen(), |c: DiffCase| {
        let res = run_diff(&c, true).expect("driver run");
        if !res.passed {
            assert_diff_case(&c, true);
        }
    });
    assert!(!report.passed(), "mutated search must fail");
    let failure = report.failure.as_ref().expect("search must report a failure");
    let debug = failure.counterexample().debug.clone();
    let len = debug_data_len(&debug);
    assert!(len <= 2, "shrunk counterexample len must be <= 2, got {len} from {debug}");
    let signatures: Vec<&str> = report.failures.iter().map(|f| f.signature.as_str()).collect();
    assert!(
        signatures.contains(&"diff:slip_crc16_llvm_c"),
        "expected diff:slip_crc16_llvm_c signature, got {signatures:?} (report: {report})"
    );
}

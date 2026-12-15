//! A2-1093: ROCK-P2a `#6` differential compiler/SDK slice — host Rust
//! reference oracles vs production 65C02 CRC implementations compiled
//! with LLVM-MOS (C fold and asm forms, mos-sim) and cc65 (sim65).
//! Guest binaries are built once per process into a temp dir from the
//! repo's real sources (read-only); cases arrive on guest stdin.

use a2_ephyra_adapter::case::{DiffCase, TinyCase, diff_gen, tiny_gen};
use a2_ephyra_adapter::diff::{ccitt_false, diff_artifact_map, fcs_reflected, run_diff, run_tiny, tiny_artifact_map, tiny_expected};
use a2_ephyra_adapter::oracle::{assert_diff_case, assert_tiny_case};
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

// ---------------------------------------------------------------------------
// tinyfmt expansion (A2-1100, `#6`): host reference vs production
// `sdk/maux/include/tinyfmt.h` built LLVM-MOS (mos-sim) and cc65
// (sim65). Mutation: `% 10UL` -> `% 9UL` in a temp header copy.

#[test]
fn tiny_host_reference_known_vectors() {
    assert_eq!(tiny_expected(&TinyCase { v: 0, h: 0 }), "0|0000|00");
    assert_eq!(tiny_expected(&TinyCase { v: 12345, h: 0xABCD }), "12345|abcd|CD");
    assert_eq!(tiny_expected(&TinyCase { v: -1, h: 0xFF }), "-1|00ff|FF");
    assert_eq!(tiny_expected(&TinyCase { v: i32::MIN, h: 0x8000 }), "-2147483648|8000|00");
    assert_eq!(tiny_expected(&TinyCase { v: i32::MAX, h: 0xFFFF }), "2147483647|ffff|FF");
}

#[test]
fn tiny_artifacts_resolve() {
    let m = tiny_artifact_map();
    assert!(!m.is_empty(), "tinyfmt guest builds must resolve");
}

#[test]
fn tiny_shrink_candidates_are_bounded_and_smaller() {
    let case = TinyCase { v: -123_456, h: 0xBEEF };
    let cands = tiny_gen().shrink_candidates(&case);
    assert!(!cands.is_empty() && cands.len() <= 10, "candidate count {} must be bounded", cands.len());
    for c in &cands {
        assert!(c.size() < case.size(), "candidate not smaller");
        assert!(c.in_support());
    }
}

#[test]
fn tiny_shrinker_and_mutator_verified() {
    let config = Config::default()
        .seed(0xA21102)
        .tests(150)
        .budget(Duration::from_secs(120))
        .no_regressions();
    let shrunk = check_shrinker(
        &config.clone().name("tiny_shrink"),
        tiny_gen(),
        |c: &TinyCase| c.in_support(),
        |c: &TinyCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &config.clone().name("tiny_mutate"),
        tiny_gen(),
        |c: &TinyCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn tiny_property() {
    let config = Config::default()
        .name("tinyfmt_integer")
        .seed(0xA21103)
        .tests(30)
        .budget(Duration::from_secs(600))
        .timeout(Duration::from_secs(900))
        .no_regressions();
    let report = check(&config, tiny_gen(), |case: TinyCase| {
        assert_tiny_case(&case, false);
    });
    assert!(report.passed(), "tinyfmt differential property failed:\n{report}");
}

fn debug_tiny_v(debug: &str) -> i64 {
    // Counterexample Debug renders `TinyCase { v: -9, h: 0 }`.
    let Some(start) = debug.find("v: ") else { return i64::MAX };
    let rest = &debug[start + 3..];
    let tok = rest.split(|c: char| !c.is_ascii_digit() && c != '-').next().unwrap_or("");
    tok.parse().unwrap_or(i64::MAX)
}

/// Mandatory negative control: mutated `% 9UL` header must fail
/// `tiny:tinyfmt_llvm_c` only, reproduce identically 2x, shrink to
/// |v| <= 10, and pass unmutated at the same case.
#[test]
fn tiny_mutation_negative_control() {
    let case = TinyCase { v: 12345, h: 0xABCD };

    let clean = run_tiny(&case, false).expect("clean tiny run");
    assert!(clean.passed, "unmutated case must pass: {clean:?}");
    assert_eq!(clean.expected, "12345|abcd|CD");

    let mutated = run_tiny(&case, true).expect("mutated tiny run");
    assert!(!mutated.passed, "mutated case must fail");
    assert_eq!(
        mutated.failure_signature.as_deref(),
        Some("tiny:tinyfmt_llvm_c"),
        "mutated signature: {mutated:?}"
    );
    assert!(mutated.checks.cc65, "only the mutated variant may fail: {mutated:?}");

    let replay1 = run_tiny(&case, true).expect("replay 1");
    let replay2 = run_tiny(&case, true).expect("replay 2");
    assert_eq!(replay1.failure_signature, mutated.failure_signature);
    assert_eq!(replay1.failure_signature, replay2.failure_signature);
    assert_eq!(
        (replay1.out_llvm.clone(), replay1.out_cc65.clone(), replay1.expected.clone()),
        (replay2.out_llvm.clone(), replay2.out_cc65.clone(), replay2.expected.clone()),
        "replays must be identical in every reported output"
    );

    let config = Config::default()
        .name("tiny_mutation_control")
        .seed(0xA21104)
        .tests(25)
        .budget(Duration::from_secs(600))
        .timeout(Duration::from_secs(900))
        .failures(2)
        .no_regressions();
    let report = check(&config, tiny_gen(), |c: TinyCase| {
        let res = run_tiny(&c, true).expect("driver run");
        if !res.passed {
            assert_tiny_case(&c, true);
        }
    });
    assert!(!report.passed(), "mutated search must fail");
    let failure = report.failure.as_ref().expect("search must report a failure");
    let debug = failure.counterexample().debug.clone();
    let v = debug_tiny_v(&debug);
    assert!(v.abs() <= 10, "shrunk counterexample |v| must be <= 10, got {v} from {debug}");
    let signatures: Vec<&str> = report.failures.iter().map(|f| f.signature.as_str()).collect();
    assert!(
        signatures.contains(&"tiny:tinyfmt_llvm_c"),
        "expected tiny:tinyfmt_llvm_c signature, got {signatures:?} (report: {report})"
    );
}

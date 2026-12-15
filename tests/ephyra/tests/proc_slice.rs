//! A2-1094: ROCK-P2b `#10` scheduler/process/FD slice — generated
//! FD-table op sequences against the production Bank-1 island routines
//! (`PRC_FDSTAT`/`PRC_DUP2`/`PRC_DUP2_SET` via `B1_CALL`) in the built
//! a2-1085 kernel under a2emu65, checked against a Rust reference model
//! of the Aux-Bank-0 FD columns. Mutation control: temp kernel copy with
//! `B1_CALL`'s bank-2 restore clobbered (`lda $C083` → `lda $C08B`).

use a2_ephyra_adapter::bank1::bank1_artifacts;
use a2_ephyra_adapter::case::{Op, OpKind, ProcCase, proc_gen};
use a2_ephyra_adapter::oracle::assert_proc_case;
use a2_ephyra_adapter::proc::run_proc;
use ephyra::{Config, Gen as _, check, check_mutator, check_shrinker};
use std::time::Duration;

fn fixed_case() -> ProcCase {
    ProcCase {
        initial_cols: [0, 2, 5, 0, 0x80, 0, 0, 0],
        oft_types: [0, 0, 3, 0, 0, 7, 0, 0],
        ops: vec![
            Op { kind: OpKind::Dup2, a: 1, b: 5, bank2: false },
            Op { kind: OpKind::Fdstat, a: 5, b: 0, bank2: true },
            Op { kind: OpKind::Fdstat, a: 3, b: 0, bank2: false },
            Op { kind: OpKind::Dup2, a: 3, b: 6, bank2: false },
            Op { kind: OpKind::Fdstat, a: 4, b: 0, bank2: true },
            Op { kind: OpKind::Dup2, a: 4, b: 6, bank2: true },
            Op { kind: OpKind::Fdstat, a: 6, b: 0, bank2: false },
        ],
    }
}

#[test]
fn proc_artifacts_resolve() {
    bank1_artifacts().expect("bank1 artifacts must resolve for the proc slice");
}

#[test]
fn proc_shrink_candidates_are_bounded_and_smaller() {
    // Regression (A2-1089 OOM): one-step candidates only, count bounded
    // by op removals + field simplifications (<= ~3 per op + removals).
    let case = ProcCase {
        initial_cols: [2; 8],
        oft_types: [3; 8],
        ops: (0..24)
            .map(|i| Op { kind: OpKind::Dup2, a: 1 + (i % 7) as u8, b: 5, bank2: true })
            .collect(),
    };
    let cands = proc_gen().shrink_candidates(&case);
    assert!(!cands.is_empty() && cands.len() <= 100, "candidate count {} must be bounded", cands.len());
    for c in &cands {
        assert!(c.size() < case.size(), "candidate not smaller");
        assert!(c.in_support(), "candidate out of support");
    }
}

#[test]
fn proc_shrinker_and_mutator_verified() {
    let config = Config::default()
        .seed(0xA21098)
        .tests(150)
        .budget(Duration::from_secs(120))
        .no_regressions();
    let shrunk = check_shrinker(
        &config.clone().name("proc_shrink"),
        proc_gen(),
        |c: &ProcCase| c.in_support(),
        |c: &ProcCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &config.clone().name("proc_mutate"),
        proc_gen(),
        |c: &ProcCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn proc_property() {
    let config = Config::default()
        .name("fd_table_sequences")
        .seed(0xA21099)
        .tests(30)
        .budget(Duration::from_secs(600))
        .timeout(Duration::from_secs(900))
        .no_regressions();
    let report = check(&config, proc_gen(), |case: ProcCase| {
        assert_proc_case(&case, false);
    });
    assert!(report.passed(), "FD sequence property failed:\n{report}");
}

#[test]
fn proc_fixed_sequence_matches_model() {
    let case = fixed_case();
    let r = run_proc(&case, false).expect("fixed proc run");
    assert!(r.passed, "fixed sequence must pass: {r:?}");
    assert_eq!(r.final_cols, [0, 2, 5, 0, 0x80, 2, 0x80, 0]);
    assert_eq!(r.op_results[0], [5, 0, 0x00]);
    assert_eq!(r.op_results[1], [3, 0, 0x80]);
    assert_eq!(r.op_results[2], [0xE1, 1, 0x00]);
    assert_eq!(r.op_results[4], [0x80, 0, 0x80]);
}

/// Mandatory negative control: mutated bank-2 restore must fail
/// `proc:bank_restore`, reproduce identically 2x, shrink to one op,
/// and pass unmutated at the same case.
#[test]
fn proc_mutation_negative_control() {
    let case = fixed_case();

    let clean = run_proc(&case, false).expect("clean proc run");
    assert!(clean.passed, "unmutated case must pass: {clean:?}");

    let mutated = run_proc(&case, true).expect("mutated proc run");
    assert!(!mutated.passed, "mutated case must fail");
    assert_eq!(
        mutated.failure_signature.as_deref(),
        Some("proc:bank_restore"),
        "mutated signature: {mutated:?}"
    );

    let replay1 = run_proc(&case, true).expect("replay 1");
    let replay2 = run_proc(&case, true).expect("replay 2");
    assert_eq!(replay1.failure_signature, mutated.failure_signature);
    assert_eq!(replay1.failure_signature, replay2.failure_signature);
    assert_eq!(replay1.cycles, replay2.cycles);
    assert_eq!(replay1.op_results, replay2.op_results);
    assert_eq!(replay1.final_cols, replay2.final_cols);

    let config = Config::default()
        .name("proc_mutation_control")
        .seed(0xA2109A)
        .tests(25)
        .budget(Duration::from_secs(600))
        .timeout(Duration::from_secs(900))
        .failures(2)
        .no_regressions();
    let report = check(&config, proc_gen(), |c: ProcCase| {
        let res = run_proc(&c, true).expect("driver run");
        if !res.passed {
            assert_proc_case(&c, true);
        }
    });
    assert!(!report.passed(), "mutated search must fail");
    let failure = report.failure.as_ref().expect("search must report a failure");
    let debug = failure.counterexample().debug.clone();
    // Shrunk to a single bank2-entry op.
    assert_eq!(
        debug.matches("bank2: true").count(),
        1,
        "shrunk counterexample must be one bank2 op: {debug}"
    );
    assert!(
        debug.matches("{").count() <= 3 && debug.contains("ops: [Op"),
        "shrunk counterexample must have ops list shape: {debug}"
    );
    let signatures: Vec<&str> = report.failures.iter().map(|f| f.signature.as_str()).collect();
    assert!(
        signatures.contains(&"proc:bank_restore"),
        "expected proc:bank_restore signature, got {signatures:?} (report: {report})"
    );
}

/// A2-1102 regression: the A2-1100 campaign finding. The driver did
/// not plant OFT_REFCNT, so dup2(2->1) incref'd slot 7 (0->1) and
/// dup2(3->1) decref'd it back to 0, freeing OFT_TYPE[7] before
/// fdstat(2) could read it (result 0 instead of oft_types[7]=22).
/// With consistent refcounts planted this passes cleanly, twice.
#[test]
fn proc_fdstat_after_dup2_refcnt_regression() {
    let case = ProcCase {
        initial_cols: [129, 128, 7, 255, 128, 2, 128, 3],
        oft_types: [115, 106, 36, 32, 162, 241, 90, 22],
        ops: vec![
            Op { kind: OpKind::Dup2, a: 2, b: 1, bank2: false },
            Op { kind: OpKind::Dup2, a: 3, b: 1, bank2: false },
            Op { kind: OpKind::Fdstat, a: 2, b: 0, bank2: false },
        ],
    };
    let r1 = run_proc(&case, false).expect("regression run 1");
    assert!(r1.passed, "clean regression case must pass: {r1:?}");
    assert_eq!(r1.op_results[2], [22, 0, 0], "fdstat(2) must return OFT_TYPE[7]");
    assert_eq!(r1.final_cols, [129, 255, 7, 255, 128, 2, 128, 3]);
    let r2 = run_proc(&case, false).expect("regression run 2");
    assert_eq!(
        (r2.passed, r2.op_results.clone(), r2.final_cols, r2.cycles),
        (r1.passed, r1.op_results.clone(), r1.final_cols, r1.cycles),
        "replays must be identical"
    );
    assert_proc_case(&case, false);
}

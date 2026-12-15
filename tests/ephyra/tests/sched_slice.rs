//! A2-1137 #10: spawn/wait/pipe/EAGAIN state machine — property over
//! generated op sequences, invariant oracle, deliberate model-bug
//! mutation with shrunk 2x replay, and shrinker/mutator verification.

use a2_ephyra_adapter::case::{SchedCase, SchedOp, sched_gen};
use a2_ephyra_adapter::sched::run_sched;
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn config(name: &str) -> Config {
    Config::default()
        .name(name.to_string())
        .seed(0xA21137)
        .tests(120)
        .budget(Duration::from_secs(120))
        .no_regressions()
}

#[test]
fn sched_property() {
    let report = check(&config("sched_props"), sched_gen(), |case: SchedCase| {
        let r = run_sched(&case, false).expect("sched run");
        assert!(r.passed, "case failed: {case:?} -> {r:?}");
    });
    assert!(report.passed(), "sched property failed:\n{report}");
}

#[test]
fn sched_mutation_negative_control() {
    // Fill a pipe, close the writer, then read past EOF; the mutated
    // model reports EAGAIN instead of EOF and wait returns code+1.
    let case = SchedCase {
        ops: vec![
            SchedOp::Pipe { cap: 2 },
            SchedOp::Write { fd: 4, byte: 7, nb: false },
            SchedOp::Write { fd: 4, byte: 9, nb: false },
            SchedOp::Write { fd: 4, byte: 11, nb: true },
            SchedOp::Close { fd: 4 },
            SchedOp::Read { fd: 3, nb: false },
            SchedOp::Read { fd: 3, nb: false },
            SchedOp::Read { fd: 3, nb: true },
        ],
    };
    let clean = run_sched(&case, false).expect("clean");
    assert!(clean.passed, "clean case must pass: {clean:?}");
    let mutated = run_sched(&case, true).expect("mutated");
    assert!(!mutated.passed, "mutated case must fail");
    assert!(
        mutated.failure_signature.as_deref() == Some("sched:eof")
            || mutated.failure_signature.as_deref() == Some("sched:eagain"),
        "mutated signature: {:?}",
        mutated.failure_signature
    );
    let r1 = run_sched(&case, true).expect("replay1");
    let r2 = run_sched(&case, true).expect("replay2");
    assert_eq!(serde_json::to_value(&r1).ok(), serde_json::to_value(&r2).ok());
    assert_eq!(r1.failure_signature, mutated.failure_signature);
}

#[test]
fn sched_shrinker_and_mutator_verified() {
    let shrunk = check_shrinker(
        &config("sched_shrink"),
        sched_gen(),
        |c: &SchedCase| c.in_support(),
        |c: &SchedCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&config("sched_mutate"), sched_gen(), |c: &SchedCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn sched_minimal_eagain_and_exit_codes() {
    // Non-blocking full write -> EAGAIN; draining -> EOF; wait twice ->
    // ECHILD; closed fd -> EBADF.
    let case = SchedCase {
        ops: vec![
            SchedOp::Spawn { child: 1, code: 5 },
            SchedOp::Wait { child: 1 },
            SchedOp::Wait { child: 1 },
            SchedOp::Pipe { cap: 1 },
            SchedOp::Write { fd: 4, byte: 1, nb: false },
            SchedOp::Write { fd: 4, byte: 2, nb: true },
            SchedOp::Close { fd: 4 },
            SchedOp::Write { fd: 4, byte: 3, nb: false },
            SchedOp::Read { fd: 3, nb: false },
            SchedOp::Read { fd: 3, nb: true },
            SchedOp::Read { fd: 5, nb: false },
        ],
    };
    let r = run_sched(&case, false).expect("run");
    assert!(r.passed, "minimal semantic case: {r:?}");
    assert_eq!(r.outcomes[1].value, 5, "wait returns the exit code");
    assert_eq!(r.outcomes[2].err, 10, "second wait ECHILD");
    assert_eq!(r.outcomes[5].err, 11, "full nonblock write EAGAIN");
    assert_eq!(r.outcomes[7].err, 9, "write on closed fd EBADF");
    assert_eq!(r.outcomes[8].value, 1);
    assert!(r.outcomes[9].eof, "drained pipe after writer close is EOF");
    assert_eq!(r.outcomes[10].err, 9);
}

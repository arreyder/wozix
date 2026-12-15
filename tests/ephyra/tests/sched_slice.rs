//! A2-1137 #10 (deepened by A2-1143): spawn/wait/wait-any/pipe/dup/
//! EAGAIN/EOF/EPIPE state machine — property over generated op
//! sequences, refcounted fd invariants, invariant oracle, deliberate
//! model-bug mutations with shrunk 2x replay, and shrinker/mutator
//! verification.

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
fn sched_epipe_after_last_reader_closes() {
    // dup the read end: closing one duplicate must not EPIPE the writer;
    // closing the last reader must, for blocking and non-blocking writes.
    let case = SchedCase {
        ops: vec![
            SchedOp::Pipe { cap: 1 },
            SchedOp::Dup { fd: 3 },
            SchedOp::Close { fd: 3 },
            SchedOp::Write { fd: 4, byte: 1, nb: false },
            SchedOp::Close { fd: 5 },
            SchedOp::Write { fd: 4, byte: 2, nb: false },
            SchedOp::Write { fd: 4, byte: 3, nb: true },
            SchedOp::Read { fd: 3, nb: false },
        ],
    };
    let r = run_sched(&case, false).expect("run");
    assert!(r.passed, "clean case: {r:?}");
    assert_eq!(r.outcomes[1].value, 5, "dup returns the lowest free fd");
    assert_eq!(r.outcomes[3].value, 1);
    assert_eq!(r.outcomes[5].err, 32, "write after the last reader closes is EPIPE");
    assert_eq!(r.outcomes[6].err, 32, "non-blocking EPIPE too");
    assert_eq!(r.outcomes[7].err, 9, "closed read fd is EBADF");
}

#[test]
fn sched_waitany_reaps_in_slot_order() {
    let case = SchedCase {
        ops: vec![
            SchedOp::Spawn { child: 0, code: 3 },
            SchedOp::Spawn { child: 2, code: 9 },
            SchedOp::WaitAny,
            SchedOp::WaitAny,
            SchedOp::WaitAny,
            SchedOp::Wait { child: 0 },
        ],
    };
    let r = run_sched(&case, false).expect("run");
    assert!(r.passed, "clean case: {r:?}");
    assert_eq!(r.outcomes[2].value, 3, "wait-any reaps the lowest slot first");
    assert_eq!(r.outcomes[3].value, 9);
    assert_eq!(r.outcomes[4].err, 10, "no children left: ECHILD");
    assert_eq!(r.outcomes[5].err, 10, "already reaped: ECHILD");
}

#[test]
fn sched_mutation_epipe_and_missing_eagain() {
    // Bug D: a write with no readers is buffered instead of EPIPE.
    let epipe = SchedCase {
        ops: vec![
            SchedOp::Pipe { cap: 1 },
            SchedOp::Close { fd: 3 },
            SchedOp::Write { fd: 4, byte: 1, nb: false },
        ],
    };
    assert!(run_sched(&epipe, false).expect("clean").passed);
    let mutated = run_sched(&epipe, true).expect("mutated");
    assert!(!mutated.passed, "mutated case must fail");
    assert_eq!(mutated.failure_signature.as_deref(), Some("sched:epipe"));
    // Bug E: an empty O_NONBLOCK read blocks instead of EAGAIN.
    let nb = SchedCase {
        ops: vec![
            SchedOp::Pipe { cap: 1 },
            SchedOp::Read { fd: 3, nb: true },
        ],
    };
    assert!(run_sched(&nb, false).expect("clean").passed);
    let mutated_nb = run_sched(&nb, true).expect("mutated");
    assert!(!mutated_nb.passed, "mutated case must fail");
    assert_eq!(mutated_nb.failure_signature.as_deref(), Some("sched:eagain"));
    let r1 = run_sched(&epipe, true).expect("replay1");
    let r2 = run_sched(&epipe, true).expect("replay2");
    assert_eq!(serde_json::to_value(&r1).ok(), serde_json::to_value(&r2).ok());
}

#[test]
fn sched_mutation_exit_code_is_checked() {
    // Bug C (wait returns code + 1) is only observable if wait values are
    // part of the contract, not just their ok/err classification.
    let case = SchedCase {
        ops: vec![SchedOp::Spawn { child: 1, code: 5 }, SchedOp::Wait { child: 1 }],
    };
    assert!(run_sched(&case, false).expect("clean").passed);
    let mutated = run_sched(&case, true).expect("mutated");
    assert!(!mutated.passed, "mutated case must fail");
    assert_eq!(mutated.failure_signature.as_deref(), Some("sched:exit_code"));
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

// ---- A2-1195: dup2 refcounts, poll readiness, refcount invariant ----

use a2_ephyra_adapter::sched::{EBADF, EAGAIN, EPIPE, POLLERR, POLLHUP, POLLIN, POLLOUT};

#[test]
fn sched_dup2_aliases_refcount_the_endpoints() {
    // Two aliases of each end; closing one alias must not change the
    // pipe's observable state while the other is open.
    let case = SchedCase {
        ops: vec![
            SchedOp::Pipe { cap: 2 },            // 3=r 4=w
            SchedOp::Dup2 { from: 3, to: 5 },    // 5=r
            SchedOp::Dup2 { from: 4, to: 6 },    // 6=w
            SchedOp::Write { fd: 4, byte: 1, nb: false },
            SchedOp::Read { fd: 5, nb: false },  // 1 via the alias
            SchedOp::Read { fd: 3, nb: true },   // EAGAIN (writers live)
            SchedOp::Close { fd: 3 },            // r-- (5 still open)
            SchedOp::Write { fd: 6, byte: 2, nb: false },
            SchedOp::Close { fd: 4 },            // w-- (6 still open)
            SchedOp::Read { fd: 5, nb: true },   // 2
            SchedOp::Read { fd: 5, nb: true },   // EAGAIN (6 still open)
            SchedOp::Close { fd: 6 },            // last writer
            SchedOp::Read { fd: 5, nb: true },   // EOF
            SchedOp::Dup2 { from: 5, to: 5 },    // self: ok, no change
            SchedOp::Dup2 { from: 1, to: 7 },    // EBADF: from closed
            SchedOp::Poll { fd: 5 },             // POLLHUP, drained
        ],
    };
    let r = run_sched(&case, false).expect("run");
    assert!(r.passed, "clean case: {r:?}");
    assert_eq!(r.outcomes[1].value, 5, "dup2 returns the target fd");
    assert_eq!(r.outcomes[2].value, 6);
    assert_eq!(r.outcomes[4].value, 1);
    assert_eq!(r.outcomes[5].err, EAGAIN, "empty nb read with a live writer");
    assert_eq!(r.outcomes[9].value, 2);
    assert_eq!(r.outcomes[10].err, EAGAIN, "the second writer alias is still open");
    assert!(r.outcomes[12].eof, "last writer closed: EOF");
    assert_eq!(r.outcomes[13].value, 5, "dup2(fd, fd) is a no-op");
    assert_eq!(r.outcomes[14].err, EBADF, "closed source is EBADF");
    assert_eq!(r.outcomes[15].mask, POLLHUP, "drained, no writers");
    assert!(r.checks.refcount_ok, "counters equal the open aliases");
}

#[test]
fn sched_dup2_overwrite_drops_the_old_target() {
    // Overwriting pipe 1's read end with pipe 0's read end drops pipe
    // 1's only reader, so its writer must EPIPE.
    let case = SchedCase {
        ops: vec![
            SchedOp::Pipe { cap: 1 },            // pipe0: 3=r 4=w
            SchedOp::Pipe { cap: 1 },            // pipe1: 5=r 6=w
            SchedOp::Dup2 { from: 3, to: 5 },    // 5 now aliases pipe0 r
            SchedOp::Write { fd: 6, byte: 7, nb: false }, // EPIPE
            SchedOp::Read { fd: 3, nb: true },  // EAGAIN
            SchedOp::Write { fd: 4, byte: 9, nb: false },
            SchedOp::Read { fd: 5, nb: false },  // 9 via the alias
            SchedOp::Poll { fd: 6 },             // POLLERR | POLLOUT
        ],
    };
    let r = run_sched(&case, false).expect("run");
    assert!(r.passed, "clean case: {r:?}");
    assert_eq!(r.outcomes[3].err, EPIPE, "old target's reader ref was dropped");
    assert_eq!(r.outcomes[4].err, EAGAIN);
    assert_eq!(r.outcomes[6].value, 9);
    assert_eq!(r.outcomes[7].mask, POLLOUT | POLLERR, "no readers: POLLERR");
}

#[test]
fn sched_poll_readiness_bits() {
    let case = SchedCase {
        ops: vec![
            SchedOp::Pipe { cap: 1 },
            SchedOp::Poll { fd: 3 },             // 0: empty, writer live
            SchedOp::Poll { fd: 4 },             // POLLOUT
            SchedOp::Write { fd: 4, byte: 5, nb: false },
            SchedOp::Poll { fd: 3 },             // POLLIN
            SchedOp::Poll { fd: 4 },             // 0: full
            SchedOp::Close { fd: 3 },            // no readers
            SchedOp::Poll { fd: 4 },             // POLLERR (full: no POLLOUT)
            SchedOp::Write { fd: 4, byte: 6, nb: false }, // EPIPE
            SchedOp::Read { fd: 4, nb: true },   // EBADF (write end)
            SchedOp::Poll { fd: 3 },             // EBADF (closed)
        ],
    };
    let r = run_sched(&case, false).expect("run");
    assert!(r.passed, "clean case: {r:?}");
    assert_eq!(r.outcomes[1].mask, 0);
    assert_eq!(r.outcomes[2].mask, POLLOUT);
    assert_eq!(r.outcomes[4].mask, POLLIN);
    assert_eq!(r.outcomes[5].mask, 0, "cap 1, full");
    assert_eq!(r.outcomes[7].mask, POLLERR);
    assert_eq!(r.outcomes[8].err, EPIPE);
    assert_eq!(r.outcomes[9].err, EBADF);
    assert_eq!(r.outcomes[10].err, EBADF);
}

#[test]
fn sched_poll_agrees_with_nonblocking_ops() {
    // The readiness mask and the O_NONBLOCK result must tell the same
    // story at every level: empty+live => 0/EAGAIN, closed writer =>
    // POLLHUP/EOF, full => 0/EAGAIN.
    let case = SchedCase {
        ops: vec![
            SchedOp::Pipe { cap: 1 },
            SchedOp::Poll { fd: 3 },
            SchedOp::Read { fd: 3, nb: true },
            SchedOp::Write { fd: 4, byte: 1, nb: false },
            SchedOp::Poll { fd: 3 },
            SchedOp::Read { fd: 3, nb: true },
            SchedOp::Write { fd: 4, byte: 2, nb: true },
            SchedOp::Poll { fd: 4 },
            SchedOp::Write { fd: 4, byte: 3, nb: true },
            SchedOp::Close { fd: 4 },
            SchedOp::Poll { fd: 3 },             // buffered byte: POLLIN|POLLHUP
            SchedOp::Read { fd: 3, nb: true },   // 2
            SchedOp::Poll { fd: 3 },             // POLLHUP
            SchedOp::Read { fd: 3, nb: true },   // EOF
        ],
    };
    let r = run_sched(&case, false).expect("run");
    assert!(r.passed, "clean case: {r:?}");
    assert_eq!((r.outcomes[1].mask, r.outcomes[2].err), (0, EAGAIN));
    assert_eq!((r.outcomes[4].mask, r.outcomes[5].value), (POLLIN, 1));
    assert_eq!(r.outcomes[6].value, 1, "space was free after the drain");
    assert_eq!((r.outcomes[7].mask, r.outcomes[8].err), (0, EAGAIN), "full");
    assert_eq!(
        (r.outcomes[10].mask, r.outcomes[11].value),
        (POLLIN | POLLHUP, 2),
        "the buffered byte outlives the writer"
    );
    assert_eq!((r.outcomes[12].mask, r.outcomes[13].eof), (POLLHUP, true));
}

#[test]
fn sched_mutation_refcount_leaks_name_the_invariant() {
    // Bug G: dup2 leaks the overwritten target's reference; no later op
    // observes it, so only the refcount invariant catches it. The target
    // must be an *open* fd for a reference to leak.
    let dup2 = SchedCase {
        ops: vec![SchedOp::Pipe { cap: 2 }, SchedOp::Dup2 { from: 3, to: 4 }],
    };
    assert!(run_sched(&dup2, false).expect("clean").passed);
    let m = run_sched(&dup2, true).expect("mutated");
    assert!(!m.passed, "dup2 leak must fail");
    assert_eq!(m.failure_signature.as_deref(), Some("sched:refcount"));
    assert!(!m.checks.refcount_ok);

    // Bug J: close leaks the closed fd's reference.
    let close = SchedCase { ops: vec![SchedOp::Pipe { cap: 1 }, SchedOp::Close { fd: 4 }] };
    assert!(run_sched(&close, false).expect("clean").passed);
    let m = run_sched(&close, true).expect("mutated");
    assert_eq!(m.failure_signature.as_deref(), Some("sched:refcount"));

    let r1 = run_sched(&dup2, true).expect("replay1");
    let r2 = run_sched(&dup2, true).expect("replay2");
    assert_eq!(serde_json::to_value(&r1).ok(), serde_json::to_value(&r2).ok());
}

#[test]
fn sched_mutation_poll_mask_is_checked() {
    // Bug H: a full write end still reports POLLOUT.
    let full = SchedCase {
        ops: vec![
            SchedOp::Pipe { cap: 1 },
            SchedOp::Write { fd: 4, byte: 5, nb: false },
            SchedOp::Poll { fd: 4 },
        ],
    };
    assert!(run_sched(&full, false).expect("clean").passed);
    let m = run_sched(&full, true).expect("mutated");
    assert!(!m.passed, "poll mask mutation must fail");
    assert_eq!(m.failure_signature.as_deref(), Some("sched:poll"));

    // Bug H: a read end with no writers still reports POLLIN.
    let hung = SchedCase { ops: vec![SchedOp::Pipe { cap: 1 }, SchedOp::Close { fd: 4 }, SchedOp::Poll { fd: 3 }] };
    assert!(run_sched(&hung, false).expect("clean").passed);
    let m = run_sched(&hung, true).expect("mutated");
    assert_eq!(m.failure_signature.as_deref(), Some("sched:poll"));
}


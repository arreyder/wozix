//! A2-1232: ROCK Slice 30 `fd_bitmap` — the A2-1198 P2.3 per-pid FD
//! bitmap behind `PRC_FND_FR_FD`, over the real built a2-1176 kernel in
//! `a2emu65`, differential against an independent Rust reference model
//! (allocation, close, dup2-style copies, exhaustion, cross-pid and
//! aux-bank isolation, and the P_TMP2/X/Y scratch contract).

use a2_ephyra_adapter::case::{FdCase, FdOp, FD_PIDS};
use a2_ephyra_adapter::fd_bitmap::{FdMut, diff_report, run_fd, run_fd_clean};
use ephyra::{Config, Gen as _, check, check_mutator, check_shrinker};
use std::time::Duration;

fn case(init_map: Vec<u8>, init_cells: Vec<(u8, u8, u8)>, ops: Vec<FdOp>) -> FdCase {
    FdCase { init_map, init_cells, ops }
}

fn empty(ops: Vec<FdOp>) -> FdCase {
    case(vec![0; FD_PIDS], vec![], ops)
}

fn pass(c: &FdCase) {
    match run_fd(c, FdMut::Clean) {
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
fn fd_parity_pins() {
    // Lowest-free selection starts at 3 and climbs.
    pass(&empty(vec![FdOp::Find { pid: 1 }]));
    pass(&empty(vec![
        FdOp::Set { fd: 3, pid: 1, val: 9 },
        FdOp::Find { pid: 1 },
        FdOp::Set { fd: 4, pid: 1, val: 9 },
        FdOp::Find { pid: 1 },
        FdOp::Set { fd: 3, pid: 1, val: 0 },
        FdOp::Find { pid: 1 },
    ]));
    // Exhaustion: bits 3..7 set -> ERR_INVAL (K_RESULT) and P_FD = 8;
    // closing one frees exactly it.
    let mut ops = Vec::new();
    for fd in 3u8..8 {
        ops.push(FdOp::Set { fd, pid: 3, val: 9 });
    }
    ops.push(FdOp::Find { pid: 3 });
    ops.push(FdOp::Set { fd: 6, pid: 3, val: 0 });
    ops.push(FdOp::Find { pid: 3 });
    pass(&empty(ops));
    // Bits 0..2 are never scanned by FND; bits 8..15 never touch the map.
    let mut map = vec![0u8; FD_PIDS];
    map[7] = 0x07;
    pass(&case(
        map,
        vec![],
        vec![
            FdOp::Find { pid: 7 },
            FdOp::Set { fd: 3, pid: 7, val: 9 },
            FdOp::Set { fd: 9, pid: 7, val: 9 },
            FdOp::Find { pid: 7 },
        ],
    ));
    // Cross-pid isolation: the same fd on two pids and one pid's close.
    pass(&empty(vec![
        FdOp::Set { fd: 5, pid: 2, val: 9 },
        FdOp::Set { fd: 5, pid: 3, val: 7 },
        FdOp::Find { pid: 2 },
        FdOp::Find { pid: 3 },
        FdOp::Set { fd: 5, pid: 2, val: 0 },
        FdOp::Find { pid: 2 },
        FdOp::Find { pid: 3 },
    ]));
    // The bitmap is the authority: an occupied FD_COLS cell whose bit was
    // never set reads free, and a set bit with an empty cell reads busy.
    pass(&case(
        vec![0; FD_PIDS],
        vec![(5, 3, 9)],
        vec![FdOp::Find { pid: 5 }],
    ));
    pass(&case(
        {
            let mut m = vec![0u8; FD_PIDS];
            m[5] = 1 << 3;
            m
        },
        vec![],
        vec![FdOp::Find { pid: 5 }],
    ));
    // dup2-style copies: a copy marks the target, a copy from a closed
    // slot clears it, and the source keeps its bit.
    pass(&empty(vec![
        FdOp::Set { fd: 4, pid: 1, val: 9 },
        FdOp::Dup { dfd: 6, dpid: 1, sfd: 4, spid: 1 },
        FdOp::Find { pid: 1 },
        FdOp::Set { fd: 4, pid: 1, val: 0 },
        FdOp::Dup { dfd: 7, dpid: 1, sfd: 4, spid: 1 },
        FdOp::Dup { dfd: 6, dpid: 1, sfd: 4, spid: 1 },
        FdOp::Find { pid: 1 },
    ]));
    pass(&empty(vec![
        FdOp::Set { fd: 5, pid: 8, val: 0x80 },
        FdOp::Dup { dfd: 4, dpid: 9, sfd: 5, spid: 8 },
        FdOp::Find { pid: 9 },
        FdOp::Find { pid: 8 },
    ]));
    // pid 0 and the last pid index.
    pass(&empty(vec![
        FdOp::Set { fd: 7, pid: 0, val: 1 },
        FdOp::Find { pid: 0 },
        FdOp::Set { fd: 3, pid: 48, val: 1 },
        FdOp::Find { pid: 48 },
    ]));
    // fd 8..15: the cell write aliases by the FD_COL_INDEX arithmetic and
    // the bitmap must stay untouched.
    pass(&case(
        vec![0; FD_PIDS],
        vec![],
        vec![
            FdOp::Set { fd: 8, pid: 4, val: 0xFF },
            FdOp::Set { fd: 15, pid: 4, val: 0x11 },
            FdOp::Find { pid: 4 },
        ],
    ));
}

#[test]
fn fd_mutation_negative_controls() {
    // The set path never sets the bit.
    let witness = empty(vec![
        FdOp::Set { fd: 5, pid: 1, val: 9 },
        FdOp::Find { pid: 1 },
    ]);
    pass(&witness);
    let r = run_fd(&witness, FdMut::NoSetBit).expect("run");
    assert!(!r.passed, "NoSetBit must fail: {r:?}");
    assert_eq!(r.failure_signature.as_deref(), Some("fd:map"), "{r:?}");

    // The cell store is dropped: the bitmap agrees, the cell does not.
    let cell = empty(vec![FdOp::Set { fd: 5, pid: 1, val: 9 }]);
    pass(&cell);
    let r = run_fd(&cell, FdMut::NoCellWrite).expect("run");
    assert!(!r.passed, "NoCellWrite must fail: {r:?}");
    assert_eq!(r.failure_signature.as_deref(), Some("fd:cells"), "{r:?}");

    // The scan starts one fd late.
    let find = empty(vec![FdOp::Find { pid: 2 }]);
    pass(&find);
    let r = run_fd(&find, FdMut::FindStart4).expect("run");
    assert!(!r.passed, "FindStart4 must fail: {r:?}");
    assert_eq!(r.failure_signature.as_deref(), Some("fd:find"), "{r:?}");

    // The setter returns 0 instead of the stored value.
    let ret = empty(vec![FdOp::Set { fd: 6, pid: 2, val: 9 }]);
    pass(&ret);
    let r = run_fd(&ret, FdMut::SetZeroRet).expect("run");
    assert!(!r.passed, "SetZeroRet must fail: {r:?}");
    assert_eq!(r.failure_signature.as_deref(), Some("fd:ret"), "{r:?}");

    // The clean replay is byte-identical.
    let multi = empty(vec![
        FdOp::Set { fd: 3, pid: 1, val: 9 },
        FdOp::Dup { dfd: 5, dpid: 2, sfd: 3, spid: 1 },
        FdOp::Find { pid: 2 },
        FdOp::Find { pid: 1 },
    ]);
    let r = run_fd(&multi, FdMut::Clean).expect("run");
    assert!(r.passed && r.checks.replay, "{r:?}");
}

#[test]
fn fd_shrink_candidates_are_bounded_and_smaller() {
    let mut map = vec![0u8; FD_PIDS];
    map[1] = 0x18;
    let c = case(
        map,
        vec![(1, 5, 9), (2, 7, 0)],
        vec![
            FdOp::Find { pid: 1 },
            FdOp::Set { fd: 4, pid: 1, val: 9 },
            FdOp::Dup { dfd: 6, dpid: 2, sfd: 4, spid: 1 },
        ],
    );
    let cands = ephyra::Gen::shrink_candidates(&a2_ephyra_adapter::case::fd_gen(), &c);
    assert!(!cands.is_empty() && cands.len() <= 16, "candidates {}", cands.len());
    for cand in &cands {
        assert!(cand.size() < c.size(), "candidate not smaller");
        assert!(cand.in_support(), "candidate out of support");
    }
}

#[test]
fn fd_shrinker_and_mutator_verified() {
    use a2_ephyra_adapter::case::fd_gen;
    let config = Config::default()
        .seed(0xA2_1232)
        .tests(60)
        .budget(Duration::from_secs(120))
        .no_regressions();
    let shrunk = check_shrinker(
        &config.clone().name("fd_shrink"),
        fd_gen(),
        |c: &FdCase| c.in_support(),
        |c: &FdCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &config.clone().name("fd_mutate"),
        fd_gen(),
        |c: &FdCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn fd_property() {
    use a2_ephyra_adapter::case::fd_gen;
    let config = Config::default()
        .name("fd_cases")
        .seed(0xA2_1233)
        .tests(80)
        .budget(Duration::from_secs(600))
        .timeout(Duration::from_secs(900))
        .no_regressions();
    let report = check(&config, fd_gen(), |case: FdCase| {
        pass(&case);
    });
    assert!(report.passed(), "fd_bitmap property failed:\n{report}");
}

#[test]
fn fd_mutation_search_finds_the_witness() {
    use a2_ephyra_adapter::case::fd_gen;
    let config = Config::default()
        .name("fd_mutation")
        .seed(0xA2_1234)
        .tests(40)
        .budget(Duration::from_secs(600))
        .timeout(Duration::from_secs(900))
        .failures(2)
        .no_regressions();
    let report = check(&config, fd_gen(), |case: FdCase| {
        let res = run_fd_clean(&case, true).expect("driver run");
        if !res.passed {
            let sig = res
                .failure_signature
                .clone()
                .unwrap_or_else(|| "fd:unknown".into());
            ephyra::signature(sig.clone());
            panic!("mutation killed: {sig} ({res:?})");
        }
    });
    assert!(!report.passed(), "the mutation search must fail");
    let signatures: Vec<&str> = report.failures.iter().map(|f| f.signature.as_str()).collect();
    assert!(
        signatures.iter().any(|s| s.starts_with("fd:")),
        "expected a fd signature in {signatures:?}"
    );
}

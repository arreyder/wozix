//! A2-1169: ROCK-P2 `prodoscp_fatcp` slice — read-only ProDOS 8 and
//! FAT16/FAT32 image parsing against the real `apps/maux/prodoscp.c` /
//! `apps/maux/fatcp.c` (read-only A2-1153 source), over generated valid
//! and corrupted images with a Rust oracle mirroring the tools. Mutations
//! `ProdosNoSteps` (directory-walk guard) and `FatNoBounds` (cluster
//! bounds) must both be caught and minimized.

use a2_ephyra_adapter::case::{DfsCase, DfsFault, DfsFile, DfsKind, DfsOp, prodoscp_fatcp_gen};
use a2_ephyra_adapter::prodoscp_fatcp::{DfsMut, fatcp_path, prodoscp_path, run_prodoscp_fatcp};
use ephyra::{Config, Gen as _, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pf(name: &str, data: &[u8]) -> DfsFile {
    DfsFile { name: name.into(), data: data.to_vec(), dir: false, children: Vec::new(), holes: Vec::new() }
}

fn pdir(name: &str, children: Vec<DfsFile>) -> DfsFile {
    DfsFile { name: name.into(), data: Vec::new(), dir: true, children, holes: Vec::new() }
}

fn c(kind: DfsKind, op: DfsOp, path: &str, files: Vec<DfsFile>, fault: Option<DfsFault>) -> DfsCase {
    DfsCase { kind, op, path: path.into(), files, fault }
}

fn pat(n: usize) -> Vec<u8> {
    (0..n).map(|i| (i % 251) as u8).collect()
}

fn assert_pass(c: &DfsCase, mode: DfsMut) {
    match run_prodoscp_fatcp(c, mode) {
        Ok(r) => assert!(r.passed, "case must pass under {mode:?}: {c:?}\n{r:?}"),
        Err(e) => panic!("dfs harness error: {e}"),
    }
}

#[test]
fn dfs_artifacts_resolve() {
    assert!(prodoscp_path().is_ok(), "read-only prodoscp.c must resolve (set A2_PRODOSCP_C)");
    assert!(fatcp_path().is_ok(), "read-only fatcp.c must resolve (set A2_FATCP_C)");
}

#[test]
fn dfs_prodos_valid_pins() {
    // Seedling.
    assert_pass(
        &c(DfsKind::Prodos, DfsOp::Cat, "A.TXT", vec![pf("A.TXT", b"hello world")], None),
        DfsMut::Clean,
    );
    // Sapling (one index block, > 1 sector).
    assert_pass(
        &c(DfsKind::Prodos, DfsOp::Cat, "DATA.BIN", vec![pf("DATA.BIN", &pat(1500))], None),
        DfsMut::Clean,
    );
    // Tree (master + sub-index blocks, > 128 KiB).
    assert_pass(
        &c(DfsKind::Prodos, DfsOp::Cat, "BIG", vec![pf("BIG", &pat(128 * 1024 + 700))], None),
        DfsMut::Clean,
    );
    // Sparse sapling: slot 1 is a zero pointer, reads as zeros.
    let mut sp = pf("SP", &pat(1200));
    sp.holes = vec![1];
    assert_pass(&c(DfsKind::Prodos, DfsOp::Cat, "SP", vec![sp], None), DfsMut::Clean);
    // Subdirectory resolve + listing.
    assert_pass(
        &c(
            DfsKind::Prodos,
            DfsOp::Ls,
            "MYDIR",
            vec![pdir("MYDIR", vec![pf("X", b"x"), pf("Y.TXT", &pat(600))])],
            None,
        ),
        DfsMut::Clean,
    );
    assert_pass(
        &c(
            DfsKind::Prodos,
            DfsOp::Ls,
            "",
            vec![pf("A.TXT", b"a"), pdir("MYDIR", vec![pf("X", b"x")])],
            None,
        ),
        DfsMut::Clean,
    );
}

#[test]
fn dfs_fat_valid_pins() {
    for kind in [DfsKind::Fat16, DfsKind::Fat32] {
        // Multi-cluster file (2 clusters).
        assert_pass(&c(kind, DfsOp::Cat, "DATA.BIN", vec![pf("DATA.BIN", &pat(600))], None), DfsMut::Clean);
        // Empty file needs no cluster.
        assert_pass(&c(kind, DfsOp::Cat, "A.TXT", vec![pf("A.TXT", b"")], None), DfsMut::Clean);
        // Root listing.
        assert_pass(
            &c(kind, DfsOp::Ls, "", vec![pf("A.TXT", b"a"), pf("B.BIN", &pat(513))], None),
            DfsMut::Clean,
        );
        // Subdirectory listing and file copy.
        assert_pass(
            &c(kind, DfsOp::Ls, "SUB", vec![pdir("SUB", vec![pf("X", b"x"), pf("Y.BIN", &pat(600))])], None),
            DfsMut::Clean,
        );
        assert_pass(
            &c(kind, DfsOp::Cat, "SUB/Y.BIN", vec![pdir("SUB", vec![pf("Y.BIN", &pat(600))])], None),
            DfsMut::Clean,
        );
    }
}

#[test]
fn dfs_faults_fail_closed() {
    // ProDOS: self-looping volume directory (step guard), broken header,
    // out-of-image index pointer, truncation.
    assert_pass(
        &c(
            DfsKind::Prodos,
            DfsOp::Ls,
            "",
            vec![pf("A.TXT", b"a")],
            Some(DfsFault::ProdosDirLoop { dir: 0 }),
        ),
        DfsMut::Clean,
    );
    assert_pass(
        &c(DfsKind::Prodos, DfsOp::Ls, "", vec![pf("A.TXT", b"a")], Some(DfsFault::ProdosBadHeader)),
        DfsMut::Clean,
    );
    let mut big = pf("DATA.BIN", &pat(1200));
    big.holes.clear();
    assert_pass(
        &c(
            DfsKind::Prodos,
            DfsOp::Cat,
            "DATA.BIN",
            vec![big],
            Some(DfsFault::ProdosIndexOob { index: 0, slot: 0 }),
        ),
        DfsMut::Clean,
    );
    assert_pass(
        &c(
            DfsKind::Prodos,
            DfsOp::Cat,
            "DATA.BIN",
            vec![pf("DATA.BIN", &pat(1200))],
            Some(DfsFault::TruncateSectors { sectors: 4 }),
        ),
        DfsMut::Clean,
    );
    // FAT: chain cycle, early EOC, OOB cluster, bad BPB, truncation.
    for kind in [DfsKind::Fat16, DfsKind::Fat32] {
        let target = if kind == DfsKind::Fat16 { 4113 } else { 67 };
        let fault = |f| c(kind, DfsOp::Cat, "DATA.BIN", vec![pf("DATA.BIN", &pat(600))], Some(f));
        assert_pass(&fault(DfsFault::FatCycle { chain: 0 }), DfsMut::Clean);
        assert_pass(&fault(DfsFault::FatEarlyEoc { chain: 0 }), DfsMut::Clean);
        assert_pass(&fault(DfsFault::FatOob { chain: 0, target }), DfsMut::Clean);
        assert_pass(&fault(DfsFault::BpbByte { off: 13, val: 3 }), DfsMut::Clean);
        assert_pass(&fault(DfsFault::TruncateSectors { sectors: 8 }), DfsMut::Clean);
    }
}

#[test]
fn dfs_shrink_candidates_are_bounded_and_smaller() {
    let case = c(
        DfsKind::Fat16,
        DfsOp::Cat,
        "DATA.BIN",
        vec![pf("DATA.BIN", &pat(600)), pf("A.TXT", &pat(2000))],
        Some(DfsFault::FatOob { chain: 0, target: 4113 }),
    );
    let cands = prodoscp_fatcp_gen().shrink_candidates(&case);
    assert!(!cands.is_empty() && cands.len() <= 60, "candidate count {} must be bounded", cands.len());
    for cand in &cands {
        assert!(cand.size() < case.size(), "candidate not smaller");
        assert!(cand.in_support(), "candidate out of support");
    }
}

#[test]
fn dfs_shrinker_and_mutator_verified() {
    let config = Config::default()
        .seed(0xA21169)
        .tests(60)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let shrunk = check_shrinker(
        &config.clone().name("dfs_shrink"),
        prodoscp_fatcp_gen(),
        |c: &DfsCase| c.in_support(),
        |c: &DfsCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &config.clone().name("dfs_mutate"),
        prodoscp_fatcp_gen(),
        |c: &DfsCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn dfs_property() {
    let config = Config::default()
        .name("dfs_parsing")
        .seed(0xA2116A)
        .tests(40)
        .budget(Duration::from_secs(1800))
        .timeout(Duration::from_secs(2400))
        .no_regressions();
    let report = check(&config, prodoscp_fatcp_gen(), |case: DfsCase| {
        assert_pass(&case, DfsMut::Clean);
    });
    assert!(report.passed(), "prodoscp_fatcp property failed:\n{report}");
}

#[test]
fn dfs_mutation_negative_controls() {
    // ProDOS: a self-looping directory must be rejected; without the step
    // guard the walk never returns.
    let ploop = c(
        DfsKind::Prodos,
        DfsOp::Ls,
        "",
        vec![pf("A.TXT", b"a")],
        Some(DfsFault::ProdosDirLoop { dir: 0 }),
    );
    assert_pass(&ploop, DfsMut::Clean);
    let mutated = run_prodoscp_fatcp(&ploop, DfsMut::ProdosNoSteps).expect("run");
    assert!(!mutated.passed, "nosteps mutation must fail: {mutated:?}");
    assert_eq!(mutated.failure_signature.as_deref(), Some("prodoscp_fatcp:timeout"), "{mutated:?}");
    let r1 = run_prodoscp_fatcp(&ploop, DfsMut::ProdosNoSteps).expect("replay 1");
    let r2 = run_prodoscp_fatcp(&ploop, DfsMut::ProdosNoSteps).expect("replay 2");
    assert_eq!(r1.failure_signature, r2.failure_signature);

    // FAT: an out-of-range chain entry must be rejected; without the
    // bounds check it is followed and emits extra data.
    let foob = c(
        DfsKind::Fat16,
        DfsOp::Cat,
        "DATA.BIN",
        vec![pf("DATA.BIN", &pat(600))],
        Some(DfsFault::FatOob { chain: 0, target: 4113 }),
    );
    assert_pass(&foob, DfsMut::Clean);
    let mutated2 = run_prodoscp_fatcp(&foob, DfsMut::FatNoBounds).expect("run");
    assert!(!mutated2.passed, "nobounds mutation must fail: {mutated2:?}");
    assert_eq!(mutated2.failure_signature.as_deref(), Some("prodoscp_fatcp:stdout"), "{mutated2:?}");
    let s1 = run_prodoscp_fatcp(&foob, DfsMut::FatNoBounds).expect("replay 1");
    let s2 = run_prodoscp_fatcp(&foob, DfsMut::FatNoBounds).expect("replay 2");
    assert_eq!(s1.failure_signature, s2.failure_signature);
    assert_eq!(s1.stdout_len, s2.stdout_len);

    // Both mutations must shrink to a minimal counterexample.
    for mode in [DfsMut::ProdosNoSteps, DfsMut::FatNoBounds] {
        let config = Config::default()
            .name(format!("dfs_mutation_{mode:?}"))
            .seed(0xA2116B)
            .tests(80)
            .budget(Duration::from_secs(1200))
            .timeout(Duration::from_secs(1800))
            .failures(2)
            .no_regressions();
        let report = check(&config, prodoscp_fatcp_gen(), |case: DfsCase| {
            let res = run_prodoscp_fatcp(&case, mode).expect("driver run");
            if !res.passed {
                ephyra::signature(
                    res.failure_signature.clone().unwrap_or_else(|| "prodoscp_fatcp:unknown".into()),
                );
                assert_pass(&case, mode);
            }
        });
        assert!(!report.passed(), "{mode:?} search must fail");
        let _failure = report.failure.as_ref().expect("search must report a failure");
        let signatures: Vec<&str> = report.failures.iter().map(|f| f.signature.as_str()).collect();
        let expected = match mode {
            DfsMut::ProdosNoSteps => "prodoscp_fatcp:timeout",
            DfsMut::FatNoBounds => "prodoscp_fatcp:stdout",
            DfsMut::Clean => "",
        };
        assert!(
            signatures.contains(&expected),
            "expected {expected} in {signatures:?} ({mode:?})"
        );
    }
}

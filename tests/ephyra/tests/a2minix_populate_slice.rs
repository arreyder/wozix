//! A2-1202: ROCK-P2 Slice 24 `a2minix_populate` — deterministic Minix v2
//! staging of a host tree by the settled A2-1191 `a2minix populate`,
//! differential against an independent Rust Minix v2 reader (tree, modes,
//! aux/uid/mtime, allocation order, 2x image SHA-256, fsck), with
//! `SortDropped`/`ModeDropped` mutation negative controls.

use a2_ephyra_adapter::a2minix_populate::{
    AmnMut, a2minix_bin, a2minix_src, run_amn, run_amn_clean, run_amn_raw,
};
use a2_ephyra_adapter::case::{AmnCase, AmnKind, AmnNode, a2minix_populate_gen};
use ephyra::{Config, Gen as _, check, check_mutator, check_shrinker};
use std::time::Duration;

fn dir(path: &str, mode: u16) -> AmnNode {
    AmnNode { path: path.into(), kind: AmnKind::Dir, data: Vec::new(), mode, link: String::new() }
}

fn file(path: &str, data: &[u8], mode: u16) -> AmnNode {
    AmnNode { path: path.into(), kind: AmnKind::File, data: data.to_vec(), mode, link: String::new() }
}

fn symlink(path: &str, target: &str) -> AmnNode {
    AmnNode { path: path.into(), kind: AmnKind::Symlink, data: Vec::new(), mode: 0o777, link: target.into() }
}

fn case(nodes: Vec<AmnNode>) -> AmnCase {
    AmnCase {
        nodes,
        dest: String::new(),
        mode_override: None,
        exec_aux: Some(0x2000),
        aux: Some(0),
        uid: 0,
        mtime: 0,
    }
}

fn assert_pass(c: &AmnCase, mode: AmnMut) {
    match run_amn(c, mode) {
        Ok(r) => assert!(r.passed, "case must pass under {mode:?}: {c:?}\n{r:?}"),
        Err(e) => panic!("a2minix_populate harness error: {e}"),
    }
}

fn pat(n: usize) -> Vec<u8> {
    (0..n).map(|i| (i % 251) as u8).collect()
}

#[test]
fn amn_artifacts_resolve() {
    assert!(a2minix_bin().is_ok(), "the settled a2minix binary must resolve");
    assert!(a2minix_src().is_ok(), "the a2minix source tree must resolve");
}

#[test]
fn amn_valid_pins() {
    // Nested directories, files across the size edges, a symlink, host
    // modes and the exec-aux mapping.
    assert_pass(
        &case(vec![
            dir("bin", 0o700),
            file("bin/tool", b"T", 0o755),
            file("bin/su", b"S", 0o4755),
            dir("etc", 0o755),
            file("etc/rc", b"rc\n", 0o644),
            symlink("lnk", "../etc/rc"),
        ]),
        AmnMut::Clean,
    );
    for n in [0usize, 1, 511, 512, 1023, 1024, 1025, 4096] {
        assert_pass(&case(vec![file("a", &pat(n), 0o644)]), AmnMut::Clean);
    }
    // --mode overrides every file (and clears the x-bit requirement).
    let mut c = case(vec![dir("d", 0o755), file("d/x", b"x", 0o755)]);
    c.mode_override = Some(0o644);
    c.exec_aux = None;
    c.aux = None;
    assert_pass(&c, AmnMut::Clean);
    // Fixed meta and a destination chain.
    let mut c = case(vec![dir("d", 0o755), file("d/x", &pat(300), 0o644)]);
    c.dest = "/opt/app".into();
    c.uid = 3;
    c.mtime = 77;
    assert_pass(&c, AmnMut::Clean);
}

#[test]
fn amn_order_shape_pins_allocation() {
    // `d` sorts before `d!` before `d/x` by image path, but a depth-first
    // host walk visits `d/x` before `d!`: only the explicit sort gives
    // the A2-1191 allocation order. The oracle checks the inode numbers.
    let c = case(vec![
        dir("d", 0o755),
        file("d/x", b"x", 0o644),
        file("d!", b"!", 0o644),
    ]);
    let r = run_amn(&c, AmnMut::Clean).expect("run");
    assert!(r.passed, "order shape: {r:?}");
    assert!(r.checks.order_ok, "{r:?}");
    assert_eq!(r.nodes, 3);
    // The primary mutation drops the sort, so the walk order leaks in.
    let m = run_amn(&c, AmnMut::SortDropped).expect("run");
    assert!(!m.passed, "sort mutation must fail: {m:?}");
    assert_eq!(m.failure_signature.as_deref(), Some("amn:order"), "{m:?}");
}

#[test]
fn amn_refusals_fail_closed() {
    // An executable without an explicit aux (A2-593), before any write.
    let mut c = case(vec![file("tool", b"T", 0o755)]);
    c.exec_aux = None;
    c.aux = None;
    let r = run_amn_raw(&c, AmnMut::Clean).expect("run");
    assert_eq!(r.rc, 1, "{r:?}");
    assert!(r.stderr.contains("x-bit but no aux"), "stderr: {}", r.stderr);
    assert_eq!(r.sha_before, r.sha_after, "a refused populate must not touch the image");

    // A 31-character name exceeds the 30-character Minix v2 limit.
    let long = "x".repeat(31);
    let c = case(vec![file(&long, b"L", 0o644)]);
    let r = run_amn_raw(&c, AmnMut::Clean).expect("run");
    assert_eq!(r.rc, 1);
    assert!(r.stderr.contains("not valid"), "stderr: {}", r.stderr);
    assert_eq!(r.sha_before, r.sha_after);

    // A relative --dest is refused.
    let mut c = case(vec![file("a", b"a", 0o644)]);
    c.dest = "relative".into();
    let r = run_amn_raw(&c, AmnMut::Clean).expect("run");
    assert_eq!(r.rc, 1);
    assert!(r.stderr.contains("must be absolute"), "stderr: {}", r.stderr);
    assert_eq!(r.sha_before, r.sha_after);
}

#[test]
fn amn_shrink_candidates_are_bounded_and_smaller() {
    let c = case(vec![
        dir("d", 0o1777),
        file("d/x", &pat(1024), 0o4755),
        file("d!", &pat(10), 0o644),
        symlink("lnk", "../d"),
    ]);
    let cands = a2minix_populate_gen().shrink_candidates(&c);
    assert!(!cands.is_empty() && cands.len() <= 40, "candidate count {} must be bounded", cands.len());
    for cand in &cands {
        assert!(cand.size() < c.size(), "candidate not smaller");
        assert!(cand.in_support(), "candidate out of support");
    }
}

#[test]
fn amn_shrinker_and_mutator_verified() {
    let config = Config::default()
        .seed(0xA2_1202)
        .tests(60)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let shrunk = check_shrinker(
        &config.clone().name("amn_shrink"),
        a2minix_populate_gen(),
        |c: &AmnCase| c.in_support(),
        |c: &AmnCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &config.clone().name("amn_mutate"),
        a2minix_populate_gen(),
        |c: &AmnCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn amn_property() {
    let config = Config::default()
        .name("amn_cases")
        .seed(0xA2_1203)
        .tests(40)
        .budget(Duration::from_secs(1800))
        .timeout(Duration::from_secs(2400))
        .no_regressions();
    let report = check(&config, a2minix_populate_gen(), |case: AmnCase| {
        assert_pass(&case, AmnMut::Clean);
    });
    assert!(report.passed(), "a2minix_populate property failed:\n{report}");
}

#[test]
fn amn_mutation_negative_controls() {
    // SortDropped: the walk order leaks into allocation (amn:order).
    let ordered = case(vec![
        dir("d", 0o755),
        file("d/x", b"x", 0o644),
        file("d!", b"!", 0o644),
    ]);
    assert_pass(&ordered, AmnMut::Clean);
    let m = run_amn(&ordered, AmnMut::SortDropped).expect("run");
    assert!(!m.passed, "sort mutation must fail: {m:?}");
    assert_eq!(m.failure_signature.as_deref(), Some("amn:order"));
    let m1 = run_amn(&ordered, AmnMut::SortDropped).expect("replay 1");
    let m2 = run_amn(&ordered, AmnMut::SortDropped).expect("replay 2");
    assert_eq!(m1.failure_signature, m2.failure_signature);
    assert_eq!(m1.image_sha256, m2.image_sha256);

    // ModeDropped: setuid/setgid/sticky are masked off (amn:meta).
    let setuid = case(vec![file("su", b"S", 0o4755)]);
    assert_pass(&setuid, AmnMut::Clean);
    let m = run_amn(&setuid, AmnMut::ModeDropped).expect("run");
    assert!(!m.passed, "mode mutation must fail: {m:?}");
    assert_eq!(m.failure_signature.as_deref(), Some("amn:meta"));

    // FileDropped: a regular file is skipped (the A2-1212 mutation); the
    // populate oracle names it as a tree divergence.
    let two = case(vec![file("a", b"aaaa", 0o644), file("b", b"bb", 0o644)]);
    assert_pass(&two, AmnMut::Clean);
    let m = run_amn(&two, AmnMut::FileDropped).expect("run");
    assert!(!m.passed, "dropped-file mutation must fail: {m:?}");
    assert_eq!(m.failure_signature.as_deref(), Some("amn:tree"), "{m:?}");

    // The unpatched source build is comparable to the settled binary.
    assert_pass(&setuid, AmnMut::FreshClean);

    // The mutation search must find failures through the generator.
    let config = Config::default()
        .name("amn_mutation")
        .seed(0xA2_1204)
        .tests(40)
        .budget(Duration::from_secs(1200))
        .timeout(Duration::from_secs(1800))
        .failures(2)
        .no_regressions();
    let report = check(&config, a2minix_populate_gen(), |case: AmnCase| {
        let res = run_amn_clean(&case, true).expect("driver run");
        if !res.passed {
            ephyra::signature(
                res.failure_signature
                    .clone()
                    .unwrap_or_else(|| "amn:unknown".into()),
            );
            assert_pass(&case, AmnMut::SortDropped);
        }
    });
    assert!(!report.passed(), "the mutation search must fail");
    let signatures: Vec<&str> = report.failures.iter().map(|f| f.signature.as_str()).collect();
    assert!(
        signatures.iter().any(|s| s.starts_with("amn:")),
        "expected an amn signature in {signatures:?}"
    );
}

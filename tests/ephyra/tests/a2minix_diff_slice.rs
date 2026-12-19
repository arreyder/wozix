//! A2-1212: ROCK-P2 Slice 26 `a2minix_diff` — differential parity between
//! the settled single-pass `a2minix populate` and per-file staging
//! (`mkdir`/`put`/`ln`), both read back with the independent Minix v2
//! reader and `a2minix diff`, with 2x determinism and mutation kills.

use a2_ephyra_adapter::a2minix_populate::{
    AmnMut, a2minix_bin, a2minix_src, run_amn_diff, run_amn_diff_clean,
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
    match run_amn_diff(c, mode) {
        Ok(r) => assert!(r.passed, "case must pass under {mode:?}: {c:?}\n{r:?}"),
        Err(e) => panic!("a2minix_diff harness error: {e}"),
    }
}

fn pat(n: usize) -> Vec<u8> {
    (0..n).map(|i| (i % 251) as u8).collect()
}

#[test]
fn amd_artifacts_resolve() {
    assert!(a2minix_bin().is_ok(), "the settled a2minix binary must resolve");
    assert!(a2minix_src().is_ok(), "the a2minix source tree must resolve");
}

#[test]
fn amd_valid_pins() {
    // Nested dirs, multi-block files, a symlink, host modes and exec-aux.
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
    // --mode overrides every file, uid/gid are matched per file.
    let mut c = case(vec![dir("d", 0o755), file("d/x", &pat(600), 0o755), file("d!", b"!", 0o644)]);
    c.mode_override = Some(0o644);
    c.exec_aux = None;
    c.aux = None;
    c.uid = 3;
    assert_pass(&c, AmnMut::Clean);
    // A destination chain.
    let mut c = case(vec![dir("d", 0o755), file("d/x", b"x", 0o644)]);
    c.dest = "/opt/app".into();
    assert_pass(&c, AmnMut::Clean);
}

#[test]
fn amd_parity_is_byte_deterministic() {
    let c = case(vec![
        dir("d", 0o755),
        file("d/x", &pat(1200), 0o644),
        file("d!", &pat(10), 0o755),
    ]);
    let a = run_amn_diff(&c, AmnMut::Clean).expect("run");
    let b = run_amn_diff(&c, AmnMut::Clean).expect("run");
    assert!(a.passed && b.passed, "{a:?} {b:?}");
    assert_eq!(a.batch_sha256, b.batch_sha256, "batch image not deterministic");
    assert_eq!(a.incremental_sha256, b.incremental_sha256);
    assert!(a.replay_ok && b.replay_ok);
    assert!(a.checks.diff_ok, "a2minix diff must report no difference: {a:?}");
}

#[test]
fn amd_mutation_negative_controls() {
    let base = case(vec![dir("d", 0o755), file("d/x", b"x", 0o644), file("a", b"a", 0o644)]);
    assert_pass(&base, AmnMut::Clean);

    // FileDropped: the batch image misses the `a` file the per-file image
    // has, so the path sets diverge.
    let m = run_amn_diff(&base, AmnMut::FileDropped).expect("run");
    assert!(!m.passed, "dropped-file mutation must fail: {m:?}");
    assert_eq!(m.failure_signature.as_deref(), Some("adm:paths"), "{m:?}");
    let m1 = run_amn_diff(&base, AmnMut::FileDropped).expect("replay 1");
    let m2 = run_amn_diff(&base, AmnMut::FileDropped).expect("replay 2");
    assert_eq!(m1.failure_signature, m2.failure_signature);
    assert_eq!(m1.batch_sha256, m2.batch_sha256);

    // ModeDropped: setuid/setgid/sticky bits vanish from the batch image.
    let su = case(vec![file("su", b"S", 0o4755)]);
    assert_pass(&su, AmnMut::Clean);
    let m = run_amn_diff(&su, AmnMut::ModeDropped).expect("run");
    assert!(!m.passed, "mode mutation must fail: {m:?}");
    assert_eq!(m.failure_signature.as_deref(), Some("adm:meta"), "{m:?}");
}

#[test]
fn amd_shrink_candidates_are_bounded_and_smaller() {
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
fn amd_shrinker_and_mutator_verified() {
    let config = Config::default()
        .seed(0xA2_1212)
        .tests(60)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let shrunk = check_shrinker(
        &config.clone().name("amd_shrink"),
        a2minix_populate_gen(),
        |c: &AmnCase| c.in_support(),
        |c: &AmnCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &config.clone().name("amd_mutate"),
        a2minix_populate_gen(),
        |c: &AmnCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn amd_property() {
    let config = Config::default()
        .name("amd_cases")
        .seed(0xA2_1213)
        .tests(40)
        .budget(Duration::from_secs(1800))
        .timeout(Duration::from_secs(2400))
        .no_regressions();
    let report = check(&config, a2minix_populate_gen(), |case: AmnCase| {
        assert_pass(&case, AmnMut::Clean);
    });
    assert!(report.passed(), "a2minix_diff property failed:\n{report}");
}

#[test]
fn amd_mutation_search_finds_the_witness() {
    let config = Config::default()
        .name("amd_mutation")
        .seed(0xA2_1214)
        .tests(40)
        .budget(Duration::from_secs(1200))
        .timeout(Duration::from_secs(1800))
        .failures(2)
        .no_regressions();
    let report = check(&config, a2minix_populate_gen(), |case: AmnCase| {
        let res = run_amn_diff_clean(&case, true).expect("driver run");
        if !res.passed {
            ephyra::signature(
                res.failure_signature
                    .clone()
                    .unwrap_or_else(|| "adm:unknown".into()),
            );
            assert_pass(&case, AmnMut::FileDropped);
        }
    });
    assert!(!report.passed(), "the mutation search must fail");
    let signatures: Vec<&str> = report.failures.iter().map(|f| f.signature.as_str()).collect();
    assert!(
        signatures.iter().any(|s| s.starts_with("adm:")),
        "expected an adm signature in {signatures:?}"
    );
}

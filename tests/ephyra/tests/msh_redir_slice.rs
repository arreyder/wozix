//! A2-1163: ROCK-P2 `msh_redir` slice — arbitrary `<`, `>`, `>>`, `N>`,
//! `N>&M`, `N<&M`, `N>&-` sequences and pipeline `out_fd` against the real
//! `apps/maux/msh.c` (`parse_scmd` + `build_fdacts`, read-only A2-1160
//! source) and an ordered POSIX fd-action model. Mutation `NoCmap` drops
//! the `fd_cmap` lookup (the A2-1158/A2-1160 `>> file 2>&1` bug) and must
//! fail and shrink to the minimal dup shape.

use a2_ephyra_adapter::case::{MshCase, MshRedir, msh_redir_gen};
use a2_ephyra_adapter::msh_redir::{
    FDACT_CLOSE, FDACT_DUP, MshAct, MshMut, harness_fdacts, msh_c_path, plan, render_command,
    run_msh_redir,
};
use ephyra::{Config, Gen as _, check, check_mutator, check_shrinker};
use std::time::Duration;

fn case(redirs: Vec<MshRedir>) -> MshCase {
    MshCase { redirs, out_fd: -1 }
}

fn acts(v: &[(u8, u8, u8)]) -> Vec<MshAct> {
    v.iter().map(|&(op, dst, src)| MshAct { op, dst, src }).collect()
}

fn assert_pass(c: &MshCase, mode: MshMut) {
    match run_msh_redir(c, mode) {
        Ok(r) => assert!(r.passed, "case must pass under {mode:?}: {c:?}\n{r:?}"),
        Err(e) => panic!("msh harness error: {e}"),
    }
}

#[test]
fn msh_redir_artifacts_resolve() {
    assert!(msh_c_path().is_ok(), "read-only msh.c must resolve (set A2_MSH_C)");
}

#[test]
fn msh_redir_render_pins() {
    assert_eq!(
        render_command(&case(vec![MshRedir::Out { file: 0, append: false }, MshRedir::Dup { fd: 2, src: 1 }])),
        "true > f0 2>&1"
    );
    assert_eq!(
        render_command(&case(vec![
            MshRedir::In { file: 1 },
            MshRedir::FdOut { fd: 2, file: 3, append: true },
            MshRedir::Close { fd: 2 },
        ])),
        "true < f1 2>> f3 2>&-"
    );
}

#[test]
fn msh_redir_plan_pins() {
    // `> f 2>&1`: stderr must follow stdout to the open file fd 3.
    let (a, sizes, _) = plan(&case(vec![MshRedir::Out { file: 0, append: false }, MshRedir::Dup { fd: 2, src: 1 }]));
    assert_eq!(a, acts(&[(FDACT_DUP, 1, 3), (FDACT_CLOSE, 3, 0), (FDACT_DUP, 2, 3)]));
    assert_eq!(sizes[0], 0, "> truncates the seed");

    // `>> f 2>&1` keeps the seed bytes but resolves the same parent fd.
    let (a, sizes, _) = plan(&case(vec![MshRedir::Out { file: 0, append: true }, MshRedir::Dup { fd: 2, src: 1 }]));
    assert_eq!(a, acts(&[(FDACT_DUP, 1, 3), (FDACT_CLOSE, 3, 0), (FDACT_DUP, 2, 3)]));
    assert_eq!(sizes[0], 4);

    // Ordering is the feature: `2>&1` before `> f` keeps stderr on the console.
    let (a, _, _) = plan(&case(vec![MshRedir::Dup { fd: 2, src: 1 }, MshRedir::Out { file: 0, append: false }]));
    assert_eq!(a, acts(&[(FDACT_DUP, 2, 1), (FDACT_DUP, 1, 3), (FDACT_CLOSE, 3, 0)]));

    // Classic fd swap: the map is walked left to right.
    let (a, _, _) = plan(&case(vec![
        MshRedir::Dup { fd: 3, src: 1 },
        MshRedir::Dup { fd: 1, src: 2 },
        MshRedir::Dup { fd: 2, src: 3 },
    ]));
    assert_eq!(a, acts(&[(FDACT_DUP, 3, 1), (FDACT_DUP, 1, 2), (FDACT_DUP, 2, 1)]));

    // A dup of a closed child fd names 0xff (the kernel rejects the spawn).
    let (a, _, _) = plan(&case(vec![MshRedir::Close { fd: 3 }, MshRedir::Dup { fd: 4, src: 3 }]));
    assert_eq!(a, acts(&[(FDACT_CLOSE, 3, 0), (FDACT_DUP, 4, 0xff)]));
}

#[test]
fn msh_redir_clean_vectors() {
    let vectors = vec![
        case(vec![MshRedir::Out { file: 0, append: false }, MshRedir::Dup { fd: 2, src: 1 }]),
        case(vec![MshRedir::Out { file: 0, append: true }, MshRedir::Dup { fd: 2, src: 1 }]),
        case(vec![MshRedir::Dup { fd: 2, src: 1 }, MshRedir::Out { file: 0, append: false }]),
        case(vec![
            MshRedir::Dup { fd: 3, src: 1 },
            MshRedir::Dup { fd: 1, src: 2 },
            MshRedir::Dup { fd: 2, src: 3 },
        ]),
        case(vec![MshRedir::Close { fd: 3 }, MshRedir::Dup { fd: 4, src: 3 }]),
        case(vec![MshRedir::In { file: 1 }, MshRedir::FdOut { fd: 2, file: 2, append: true }]),
        MshCase { redirs: vec![MshRedir::Out { file: 0, append: false }, MshRedir::Dup { fd: 2, src: 1 }], out_fd: 4 },
        case(vec![MshRedir::Dup { fd: 2, src: 1 }, MshRedir::Close { fd: 1 }, MshRedir::Dup { fd: 3, src: 1 }]),
    ];
    for c in &vectors {
        assert_pass(c, MshMut::Clean);
    }
}

#[test]
fn msh_redir_shrink_candidates_are_bounded_and_smaller() {
    let c = case(vec![
        MshRedir::In { file: 1 },
        MshRedir::Out { file: 0, append: true },
        MshRedir::FdOut { fd: 2, file: 2, append: true },
        MshRedir::Dup { fd: 2, src: 1 },
    ]);
    let cands = msh_redir_gen().shrink_candidates(&c);
    assert!(!cands.is_empty() && cands.len() <= 60, "candidate count {} must be bounded", cands.len());
    for cand in &cands {
        assert!(cand.size() < c.size(), "candidate not smaller");
        assert!(cand.in_support(), "candidate out of support");
    }
}

#[test]
fn msh_redir_shrinker_and_mutator_verified() {
    let config = Config::default()
        .seed(0xA21166)
        .tests(60)
        .budget(Duration::from_secs(120))
        .no_regressions();
    let shrunk = check_shrinker(
        &config.clone().name("msh_redir_shrink"),
        msh_redir_gen(),
        |c: &MshCase| c.in_support(),
        |c: &MshCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &config.clone().name("msh_redir_mutate"),
        msh_redir_gen(),
        |c: &MshCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn msh_redir_gt4_policy_pin() {
    // Observed policy outside the slice's supported arity: with more than
    // MAX_REDIR (4) redirections msh reuses slot 3, so the 4th redirection
    // is silently replaced by the last one. A2-1163 reports this as a
    // latent lossy-input issue; if msh starts rejecting >4 redirections
    // (or keeps them all), update this pin.
    let (got, sizes) = harness_fdacts("true > f0 > f1 > f2 > f3 > f4", -1).expect("harness");
    assert_eq!(
        got,
        acts(&[
            (FDACT_DUP, 1, 3),
            (FDACT_CLOSE, 3, 0),
            (FDACT_DUP, 1, 4),
            (FDACT_CLOSE, 4, 0),
            (FDACT_DUP, 1, 5),
            (FDACT_CLOSE, 5, 0),
            (FDACT_DUP, 1, 6),
            (FDACT_CLOSE, 6, 0),
        ])
    );
    assert_eq!(sizes[3], 4, "4th redirection is dropped: f3 must keep its seed");
    assert_eq!(sizes[4], 0, "5th redirection overwrites slot 3: f4 is truncated");
}

#[test]
fn msh_redir_property() {
    let config = Config::default()
        .name("msh_redir_ordering")
        .seed(0xA21167)
        .tests(40)
        .budget(Duration::from_secs(900))
        .timeout(Duration::from_secs(1200))
        .no_regressions();
    let report = check(&config, msh_redir_gen(), |c: MshCase| {
        assert_pass(&c, MshMut::Clean);
    });
    assert!(report.passed(), "msh_redir property failed:\n{report}");
}

#[test]
fn msh_redir_mutation_negative_control() {
    // The A2-1158/A2-1160 shape: without fd_cmap tracking the dup names the
    // shell's stdout (fd 1) instead of the file.
    let c = case(vec![MshRedir::Out { file: 0, append: false }, MshRedir::Dup { fd: 2, src: 1 }]);
    assert_pass(&c, MshMut::Clean);
    let mutated = run_msh_redir(&c, MshMut::NoCmap).expect("run");
    assert!(!mutated.passed, "nocmap mutation must fail: {mutated:?}");
    assert_eq!(mutated.failure_signature.as_deref(), Some("msh_redir:fdacts"), "{mutated:?}");
    let r1 = run_msh_redir(&c, MshMut::NoCmap).expect("replay 1");
    let r2 = run_msh_redir(&c, MshMut::NoCmap).expect("replay 2");
    assert_eq!(r1.failure_signature, r2.failure_signature);
    assert_eq!(r1.acts, r2.acts);

    // The append form must fail the same way (the bug was in `>> file 2>&1`).
    let c2 = case(vec![MshRedir::Out { file: 0, append: true }, MshRedir::Dup { fd: 2, src: 1 }]);
    assert_pass(&c2, MshMut::Clean);
    assert!(!run_msh_redir(&c2, MshMut::NoCmap).expect("run").passed);

    // Shrunk counterexample: a minimal dup that names the parent map.
    let config = Config::default()
        .name("msh_redir_mutation_control")
        .seed(0xA21168)
        .tests(30)
        .budget(Duration::from_secs(600))
        .timeout(Duration::from_secs(900))
        .failures(2)
        .no_regressions();
    let report = check(&config, msh_redir_gen(), |case: MshCase| {
        let res = run_msh_redir(&case, MshMut::NoCmap).expect("driver run");
        if !res.passed {
            assert_pass(&case, MshMut::NoCmap);
        }
    });
    assert!(!report.passed(), "nocmap search must fail");
    let failure = report.failure.as_ref().expect("search must report a failure");
    let debug = failure.counterexample().debug.clone();
    assert!(debug.contains("Dup"), "shrunk counterexample must contain a dup: {debug}");
    assert!(
        debug.matches("Redir").count() <= 2 || debug.matches("Out").count() <= 1,
        "shrunk counterexample must be minimal: {debug}"
    );
}

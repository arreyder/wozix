//! A2-1459: ROCK Slice 83 `vfs_mount_fallback` -- the A2-1412
//! (`4bb8cdbf`) Bank-59 VFS mount routing and fixed-point fallback. The
//! pinned `mount_core.h` plus the `path_enter()` body extracted
//! brace-verbatim from the pinned `pdos.c` are compiled and driven over
//! the selector table, and every `(route slot, rc, exact point, final
//! path)` is compared against the independent Rust model: component
//! boundaries (`/mntx`, `/mnt2`, `/homes`, `/homemade`), the relative
//! refusal, mounted-prefix stripping, and the A2-1412 unmounted-point
//! fallback to the root with the full path kept. Eight mutations, all
//! killed.

use a2_ephyra_adapter::case::{VfCase, VfInput, vf_gen};
use a2_ephyra_adapter::vfs_mount_fallback::{
    VF_MUTATIONS, VfMut, vf_pins, vf_tree, vf_witness_case, run_vf,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &VfCase) {
    match run_vf(c, VfMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

fn mk(p0: u32, p1: u32, p2: u32, p3: u32) -> VfInput {
    VfInput { p0, p1, p2, p3 }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = vf_tree().expect("pinned tree resolves");
    for (name, ok) in vf_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = vf_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_vf(&case, VfMut::Clean).unwrap();
    let b = run_vf(&case, VfMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_kill() {
    let case = vf_witness_case();
    let mut sigs = std::collections::BTreeSet::new();
    for m in VF_MUTATIONS {
        let r = run_vf(&case, m).expect("run mutant");
        assert!(!r.passed, "mutation {m:?} survived");
        sigs.insert(r.failure_signature.expect("signature"));
    }
    assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default()
        .name("vf_cases")
        .seed(0xA2_1459)
        .tests(24)
        .budget(Duration::from_secs(240))
        .no_regressions();
    let report = check(&cfg, vf_gen(), |case: VfCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "vfs_mount_fallback property failed:\n{report}");
    let base = Config::default()
        .seed(0xA2_1459)
        .tests(60)
        .budget(Duration::from_secs(240))
        .no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("vf_shrink"),
        vf_gen(),
        |c: &VfCase| c.in_support(),
        |c: &VfCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("vf_mutate"),
        vf_gen(),
        |c: &VfCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn routing_corners_cover_every_family() {
    let cases = [
        // Mounted: prefix strip (and the point itself becomes "/").
        mk(2, 5, 2, 1),
        mk(2, 5, 3, 1),
        mk(2, 5, 4, 1),
        mk(2, 5, 7, 1),
        mk(2, 5, 9, 1),
        // Unmounted: fall back to the root and keep the full path.
        mk(0, 5, 4, 1),
        mk(2, 0, 9, 1),
        mk(0, 0, 2, 1),
        mk(0, 0, 7, 1),
        // Boundaries and lookalikes stay root paths.
        mk(2, 5, 5, 1),
        mk(2, 5, 6, 1),
        mk(2, 5, 10, 1),
        mk(2, 5, 11, 1),
        mk(2, 5, 13, 1),
        // Relative refusal keeps the bytes and reports E_NOTFOUND.
        mk(2, 5, 12, 1),
        // Nested paths strip to the first component.
        mk(2, 5, 14, 1),
        mk(0, 0, 15, 1),
    ];
    for c in cases {
        let case = VfCase { inputs: vec![c] };
        assert!(case.in_support(), "unsupported single op: {case:?}");
        pass(&case);
    }
}

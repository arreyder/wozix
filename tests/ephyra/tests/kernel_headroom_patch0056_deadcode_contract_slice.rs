//! A2-1801: ROCK slice `kernel_headroom_patch0056_deadcode_contract` --
//! see src/kernel_headroom.rs.

use a2_ephyra_adapter::case::{Kd6Case, Kd6Input, kd6_gen};
use a2_ephyra_adapter::kernel_headroom::{
    KD6_DEAD, KD6_FLAT_AFTER, KD6_FLAT_BAR, KD6_FLAT_BEFORE, KD6_MUTATIONS, Kd6Mut,
    Kd6MutantAudit, kd6_audit_line, kd6_clean_shape, kd6_mutation_audit, kd6_pins, kd6_tree,
    kd6_witness_case, run_kd6, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &Kd6Case) {
    match run_kd6(c, Kd6Mut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> Kd6Input { Kd6Input { kind, p0, p1: 0, p2: 0, p3: 0 } }

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = kd6_tree().expect("pinned tree resolves");
    for (name, ok) in kd6_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

/// A2-1747 branch-polarity truth table: the A2-1786 shape read from the
/// pinned `daa69234` statements -- the five dead flat routines gone (with
/// VR_INS keeping its 0 B `equ VR_TOOLONG` alias), `procfile4.s` moved
/// out of the flat block into LSEG, the multi-segment dead-code model
/// (CSEG unstaged + banded, kbind roots, unstaged-edge filter, emptied
/// allowlist), the coverage facts, the scheduler alias audit, and the
/// measured 542 -> 882 B flat free against the 850 B bar.
#[test]
fn clean_shape_truth_table() {
    let shape = kd6_clean_shape().expect("clean shape");
    assert_eq!(
        shape,
        "dead[VR_INS=true,LZ_DROPALL=true,BYE_TTYRES=true,SCH_RESUME=true,SCH_YIELD=true] \
         procfile[out=true in=true lseg=true] deadcode[unstaged=true band=true kbind=true \
         edges=true allow=empty] coverage[k=true vrins0=true gate0=true] sched[any=true] \
         flat[free=882 bar=850]",
        "patch 0056 / dead-code shape drifted from the pinned statements"
    );
    assert_eq!((KD6_FLAT_BEFORE, KD6_FLAT_AFTER, KD6_FLAT_BAR), (542, 882, 850));
    let tree = kd6_tree().expect("tree");
    let patch = std::fs::read_to_string(
        tree.join("os/maux/direct/kernel/0056-A2-1786-flat-reserve-dead-code-procfile4-lseg.patch"),
    ).expect("patch 0056");
    for (name, bytes) in KD6_DEAD {
        let removed = patch.lines().any(|l| {
            l.strip_prefix('-').map(|r| !r.starts_with("--") && r.trim_start().starts_with(name)).unwrap_or(false)
        });
        assert!(removed, "{name} ({bytes} B) is not removed by the patch");
    }
    assert!(patch.contains("+VR_INS      equ   VR_TOOLONG"), "VR_INS 0 B alias missing");
    assert!(patch.contains("-            put   ../kernel/procfile4.s"), "procfile4 flat put not removed");
    let dc = std::fs::read_to_string(tree.join("scripts/check-dead-code.py")).expect("check-dead-code.py");
    assert!(dc.contains("UNSTAGED = {'CSEG'}"), "CSEG not unstaged");
    assert!(dc.contains("if 0xE000 <= addr < 0xFF00:"), "CSEG band missing");
    assert!(dc.contains("K_([A-Za-z_][A-Za-z0-9_]*)"), "kbind regex missing");
    assert!(!dc.contains("    'VR_INS':"), "VR_INS allowlist entry still present");
    assert!(!dc.contains("    'LZ_DROPALL':"), "LZ_DROPALL allowlist entry still present");
}

/// The patch is a diff-of-a-diff: the anchors are the inner label lines
/// with exactly one leading `-` stripped (never recursive), and the added
/// `put` closes on `LSEG_END`.
#[test]
fn patch_windowing_truth_table() {
    let tree = kd6_tree().expect("tree");
    let patch = std::fs::read_to_string(
        tree.join("os/maux/direct/kernel/0056-A2-1786-flat-reserve-dead-code-procfile4-lseg.patch"),
    ).expect("patch 0056");
    assert!(patch.contains("diff --git a/src/kernel/lazyfree.s"), "inner diff header missing");
    let case = Kd6Case { inputs: vec![inp(0, 0), inp(0, 4), inp(1, 0), inp(1, 1)] };
    pass(&case);
    for (p0, mut_) in [(0u32, Kd6Mut::VrIns), (1, Kd6Mut::LzDropall), (2, Kd6Mut::ByeTtyres),
                       (3, Kd6Mut::SchResume), (4, Kd6Mut::SchYield)] {
        let r = run_kd6(&Kd6Case { inputs: vec![inp(0, p0)] }, mut_).unwrap();
        assert!(!r.passed, "dead label {p0} survived {}", mut_.tag());
    }
    let r = run_kd6(&Kd6Case { inputs: vec![inp(1, 0)] }, Kd6Mut::ProcfileFlat).unwrap();
    assert!(!r.passed, "procfile-flat survived");
}

#[test]
fn clean_witness_and_replay() {
    pass(&kd6_witness_case());
    let case = kd6_witness_case();
    assert!(case.in_support());
    let a = run_kd6(&case, Kd6Mut::Clean).unwrap();
    let b = run_kd6(&case, Kd6Mut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&kd6_witness_case());
    let audit = kd6_mutation_audit();
    assert_eq!(audit.len(), KD6_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", kd6_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("kd6:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-kd6-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<Kd6MutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("kd6_cases").seed(0xA2_1801).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, kd6_gen(), |case: Kd6Case| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "kernel_headroom_patch0056_deadcode_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1801).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("kd6_shrink"), kd6_gen(), |c: &Kd6Case| c.in_support(), |c: &Kd6Case| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("kd6_mutate"), kd6_gen(), |c: &Kd6Case| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        Kd6Case { inputs: vec![inp(0, 0)] },
        Kd6Case { inputs: vec![inp(0, 4)] },
        Kd6Case { inputs: vec![inp(1, 0)] },
        Kd6Case { inputs: vec![inp(1, 1)] },
        Kd6Case { inputs: vec![inp(2, 0)] },
        Kd6Case { inputs: vec![inp(2, 1)] },
        Kd6Case { inputs: vec![inp(2, 2)] },
        Kd6Case { inputs: vec![inp(3, 0)] },
        Kd6Case { inputs: vec![inp(3, 2)] },
        Kd6Case { inputs: vec![inp(4, 0)] },
        Kd6Case { inputs: vec![inp(4, 1)] },
    ];
    for case in cases {
        assert!(case.in_support(), "unsupported corner: {case:?}");
        pass(&case);
    }
}

//! A2-1793: ROCK slice `maux_fd3_text_decode_contract` -- see
//! src/maux_fd3_decode.rs.

use a2_ephyra_adapter::case::{Fd3Case, Fd3Input, fd3_gen};
use a2_ephyra_adapter::maux_fd3_decode::{
    FD3_MUTATIONS, Fd3Mut, Fd3MutantAudit, fd3_audit_line, fd3_clean_shape, fd3_mutation_audit,
    fd3_pins, fd3_tree, fd3_witness_case, run_fd3, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &Fd3Case) {
    match run_fd3(c, Fd3Mut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> Fd3Input { Fd3Input { kind, p0, p1: 0, p2: 0, p3: 0 } }

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = fd3_tree().expect("pinned tree resolves");
    for (name, ok) in fd3_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

/// A2-1747 branch-polarity truth table: the A2-1782 shape read from the
/// pinned `bd65c42e` statements -- every one of the six tools decodes
/// (`& 0x7F` + CR -> LF store), and both drivers keep
/// `mkdir(exist_ok=True)` with the 8 KiB chunk bound.
#[test]
fn clean_shape_truth_table() {
    let shape = fd3_clean_shape().expect("clean shape");
    assert_eq!(
        shape,
        "cmp[decode=true mask=true cr=true] strings[decode=true mask=true cr=true] \
         comm[decode=true mask=true cr=true] nl[decode=true mask=true cr=true] \
         expand[decode=true mask=true cr=true] unexpand[decode=true mask=true cr=true] \
         drivers[59 mkdir=true limit=8192][64 mkdir=true limit=8192]",
        "fd3 decode shape drifted from the pinned statements"
    );
    let tree = fd3_tree().expect("tree");
    for (rel, mask, store) in [
        ("apps/maux/cmp.c", "(ib[side][i] & 0x7F)", "ib[side][i] ="),
        ("apps/maux/strings.c", "(ib[di] & 0x7F)", "ib[di] ="),
        ("apps/maux/comm.c", "(r->buf[i] & 0x7F)", "r->buf[i] ="),
        ("apps/maux/nl.c", "(ib[i] & 0x7F)", "ib[i] ="),
        ("apps/maux/expand.c", "(ib[i] & 0x7F)", "ib[i] ="),
        ("apps/maux/unexpand.c", "(ib[i] & 0x7F)", "ib[i] ="),
    ] {
        let src = std::fs::read_to_string(tree.join(rel)).expect(rel);
        assert!(src.contains(mask), "{rel}: mask {mask} missing");
        assert!(src.contains(store), "{rel}: decode store missing");
        assert!(src.contains("(c == '\\r' ? '\\n' : c)"), "{rel}: CR map missing");
    }
    for rel in ["scripts/test-a21759-stream-tools.py", "scripts/test-a21764-text-tools.py"] {
        let src = std::fs::read_to_string(tree.join(rel)).expect(rel);
        assert!(src.contains("d.mkdir(exist_ok=True)"), "{rel}: exist_ok missing");
        assert!(src.contains("if cur and cur_sum + sz > 8192:"), "{rel}: 8 KiB chunk bound missing");
    }
}

/// The decoded observables, verified against real host runs of the pinned
/// sources: a staged file equals a shell copy of the same text (`cmp`),
/// printable runs come out decoded (`strings`), and `comm`/`nl`/`expand`/
/// `unexpand` see decoded lines, tabs and blanks.
#[test]
fn decoded_observables_truth_table() {
    let tree = fd3_tree().expect("tree");
    let cmp = std::fs::read_to_string(tree.join("apps/maux/cmp.c")).expect("cmp.c");
    assert!(cmp.contains("differ: byte"), "cmp differ text missing");
    let case = Fd3Case { inputs: vec![inp(0, 0), inp(1, 0), inp(2, 0), inp(3, 0), inp(4, 0), inp(5, 0)] };
    pass(&case);
    // every tool's decode mutant dies on its own model line
    for (kind, mut_) in [
        (0u8, Fd3Mut::CmpDecode), (1, Fd3Mut::StringsDecode), (2, Fd3Mut::CommDecode),
        (3, Fd3Mut::NlDecode), (4, Fd3Mut::ExpandDecode), (5, Fd3Mut::UnexpandDecode),
    ] {
        let r = run_fd3(&Fd3Case { inputs: vec![inp(kind, 0)] }, mut_).unwrap();
        assert!(!r.passed, "kind {kind} survived {}", mut_.tag());
    }
}

#[test]
fn clean_witness_and_replay() {
    pass(&fd3_witness_case());
    let case = fd3_witness_case();
    assert!(case.in_support());
    let a = run_fd3(&case, Fd3Mut::Clean).unwrap();
    let b = run_fd3(&case, Fd3Mut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&fd3_witness_case());
    let audit = fd3_mutation_audit();
    assert_eq!(audit.len(), FD3_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", fd3_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("fd3:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-fd3-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<Fd3MutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("fd3_cases").seed(0xA2_1793).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, fd3_gen(), |case: Fd3Case| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "maux_fd3_text_decode_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1793).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("fd3_shrink"), fd3_gen(), |c: &Fd3Case| c.in_support(), |c: &Fd3Case| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("fd3_mutate"), fd3_gen(), |c: &Fd3Case| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        Fd3Case { inputs: vec![inp(0, 0)] },
        Fd3Case { inputs: vec![inp(0, 1)] },
        Fd3Case { inputs: vec![inp(1, 0)] },
        Fd3Case { inputs: vec![inp(1, 1)] },
        Fd3Case { inputs: vec![inp(1, 2)] },
        Fd3Case { inputs: vec![inp(2, 0)] },
        Fd3Case { inputs: vec![inp(3, 1)] },
        Fd3Case { inputs: vec![inp(4, 0)] },
        Fd3Case { inputs: vec![inp(5, 0)] },
        Fd3Case { inputs: vec![inp(6, 0)] },
        Fd3Case { inputs: vec![inp(6, 1)] },
        Fd3Case { inputs: vec![inp(7, 0)] },
        Fd3Case { inputs: vec![inp(7, 1)] },
    ];
    for case in cases {
        assert!(case.in_support(), "unsupported corner: {case:?}");
        pass(&case);
    }
}

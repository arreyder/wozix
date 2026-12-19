//! A2-1801: ROCK slice `awk_stack_guard_and_text_decode_contract` -- see
//! src/awk_stack_guard.rs.

use a2_ephyra_adapter::awk_stack_guard::{
    AWG_MUTATIONS, AwgMut, AwgMutantAudit, awg_audit_line, awg_clean_shape, awg_mutation_audit,
    awg_pins, awg_tree, awg_witness_case, run_awg, write_audit_json,
};
use a2_ephyra_adapter::case::{AwgCase, AwgInput, awg_gen};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &AwgCase) {
    match run_awg(c, AwgMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> AwgInput { AwgInput { kind, p0, p1: 0, p2: 0, p3: 0 } }

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = awg_tree().expect("pinned tree resolves");
    for (name, ok) in awg_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

/// A2-1747 branch-polarity truth table: the A2-1789 shape read from the
/// pinned `f131b8bb` statements -- `stk_pad[STK + 2]` with
/// `#define stk (stk_pad + 2)` and the `&stk[sp - 1], *b = a - 1` site
/// (so `sp == 0` and the VM's top slot both stay inside the array), the
/// decode blocks in awk (input + program file), tac and less, and the
/// harness codec, sanitizer flags and numbered case.
#[test]
fn clean_shape_truth_table() {
    let shape = awg_clean_shape().expect("clean shape");
    assert_eq!(
        shape,
        "guard[pad=42 offset=2 def=true] decode[awk=true prog=true tac=true less=true] \
         harness[mask=true lf=true cr=true san=true norecover=true leaks0=true numbered=true] run=true",
        "awk guard / text-decode shape drifted from the pinned statements"
    );
    let tree = awg_tree().expect("tree");
    let awk = std::fs::read_to_string(tree.join("apps/maux/awk.c")).expect("awk.c");
    assert!(awk.contains("static Val stk_pad[STK + 2];"), "guard slots missing");
    assert!(awk.contains("#define stk (stk_pad + 2)"), "stk macro missing");
    assert!(awk.contains("Val *a = &stk[sp - 1], *b = a - 1, v;"), "run() anchor missing");
    assert!(awk.contains("#define STK    40"), "STK changed");
    for (rel, what) in [("apps/maux/tac.c", "tac"), ("apps/maux/less.c", "less")] {
        let src = std::fs::read_to_string(tree.join(rel)).expect(rel);
        assert!(src.contains("& 0x7F") && src.contains("c == '\\r'"), "{what} decode missing");
    }
    let test = std::fs::read_to_string(tree.join("scripts/test-a21789-text-decode.py")).expect("harness");
    assert!(test.contains("-fsanitize=address,undefined"), "sanitizer build missing");
    assert!(test.contains("-fno-sanitize-recover=all"), "no-recover flag missing");
    assert!(test.contains("detect_leaks=0"), "leak suppression missing");
}

/// The guard arithmetic: with the pad and offset the two slots below the
/// VM stack are real objects and the top slot is inside the array; either
/// half of the shape alone leaves one end out of bounds.
#[test]
fn stack_guard_truth_table() {
    let case = AwgCase { inputs: vec![inp(0, 0), inp(0, 1)] };
    pass(&case);
    for mut_ in [AwgMut::PadSize, AwgMut::PadOffset, AwgMut::StkDef] {
        let r = run_awg(&AwgCase { inputs: vec![inp(0, 0)] }, mut_).unwrap();
        assert!(!r.passed, "guard mutant {} survived", mut_.tag());
    }
}

/// Every tool's decode mutant dies on its own model line, and the harness
/// codec mutants die on the codec lines.
#[test]
fn decode_and_codec_truth_table() {
    for (kind, p0, mut_) in [(1u8, 0u32, AwgMut::AwkDec), (1, 1, AwgMut::AwkProg),
                             (2, 0, AwgMut::TacDec), (3, 0, AwgMut::LessDec),
                             (4, 0, AwgMut::MxdecMask), (4, 0, AwgMut::MxencLf),
                             (4, 1, AwgMut::EncCr)] {
        let r = run_awg(&AwgCase { inputs: vec![inp(kind, p0)] }, mut_).unwrap();
        assert!(!r.passed, "kind {kind}/{p0} survived {}", mut_.tag());
    }
}

#[test]
fn clean_witness_and_replay() {
    pass(&awg_witness_case());
    let case = awg_witness_case();
    assert!(case.in_support());
    let a = run_awg(&case, AwgMut::Clean).unwrap();
    let b = run_awg(&case, AwgMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&awg_witness_case());
    let audit = awg_mutation_audit();
    assert_eq!(audit.len(), AWG_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", awg_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("awg:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-awg-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<AwgMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("awg_cases").seed(0xA2_1801).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, awg_gen(), |case: AwgCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "awk_stack_guard_and_text_decode_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1801).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("awg_shrink"), awg_gen(), |c: &AwgCase| c.in_support(), |c: &AwgCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("awg_mutate"), awg_gen(), |c: &AwgCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        AwgCase { inputs: vec![inp(0, 0)] },
        AwgCase { inputs: vec![inp(0, 1)] },
        AwgCase { inputs: vec![inp(1, 0)] },
        AwgCase { inputs: vec![inp(1, 1)] },
        AwgCase { inputs: vec![inp(1, 2)] },
        AwgCase { inputs: vec![inp(2, 0)] },
        AwgCase { inputs: vec![inp(2, 1)] },
        AwgCase { inputs: vec![inp(3, 0)] },
        AwgCase { inputs: vec![inp(3, 1)] },
        AwgCase { inputs: vec![inp(4, 0)] },
        AwgCase { inputs: vec![inp(5, 0)] },
        AwgCase { inputs: vec![inp(5, 1)] },
        AwgCase { inputs: vec![inp(6, 0)] },
        AwgCase { inputs: vec![inp(6, 1)] },
    ];
    for case in cases {
        assert!(case.in_support(), "unsupported corner: {case:?}");
        pass(&case);
    }
}

//! A2-1793: ROCK slice `jq_raw_io_no_stdio_contract` -- see
//! src/jq_raw_io.rs.

use a2_ephyra_adapter::case::{JqrCase, JqrInput, jqr_gen};
use a2_ephyra_adapter::jq_raw_io::{
    JQR_MUTATIONS, JqrMut, JqrMutantAudit, jqr_audit_line, jqr_clean_shape, jqr_mutation_audit,
    jqr_pins, jqr_tree, jqr_witness_case, run_jqr, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &JqrCase) {
    match run_jqr(c, JqrMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> JqrInput { JqrInput { kind, p0, p1: 0, p2: 0, p3: 0 } }

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = jqr_tree().expect("pinned tree resolves");
    for (name, ok) in jqr_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

/// A2-1747 branch-polarity truth table: the A2-1785 shape read from the
/// pinned `1f055cd4` statements -- no stdio in `jq.c`'s code (its own
/// comment names fopen/fread/fprintf, so the scan strips comments), the
/// `<= JQ_IN_MAX` probe with its `+ 1u` request and `>` verdict, the
/// `+1` probe buffer, `open(path, O_RDONLY)`, A2-1770's 512-byte buffer
/// with the document-end flush, the emptied `KNOWN_ALLOC_WRAP`, and the
/// harness provenance.
#[test]
fn clean_shape_truth_table() {
    let shape = jqr_clean_shape().expect("clean shape");
    assert_eq!(
        shape,
        "stdio[free=true tinyfmt=true] read[in_max=4096 g_in=plus1 probe=<= req=+1 \
         verdict=gt] out[buf=512 flush=true] wrap[clean=true] harness[eq=true iquote=true smoke=true]",
        "jq raw-I/O shape drifted from the pinned statements"
    );
    let tree = jqr_tree().expect("tree");
    let jq = std::fs::read_to_string(tree.join("apps/maux/jq.c")).expect("jq.c");
    assert!(jq.contains("#include \"tinyfmt.h\""), "tinyfmt include missing");
    assert!(jq.contains("while (len <= JQ_IN_MAX) {"), "probe loop missing");
    assert!(jq.contains("JQ_IN_MAX + 1u - len"), "probe request missing");
    assert!(jq.contains("return len > JQ_IN_MAX ? -1 : 0;"), "verdict missing");
    assert!(jq.contains("static unsigned char jbuf[512];"), "512-byte buffer missing");
    assert!(!jq.contains("fopen(") || jq.contains("/* A2-1785: raw I/O."), "note");
    let stack = std::fs::read_to_string(tree.join("scripts/check-tool-stack.py")).expect("stack");
    assert!(stack.contains("KNOWN_ALLOC_WRAP = {}"), "wrap list not emptied");
    assert!(stack.contains("(A2-1785 deleted"), "deletion note missing");
    let core = std::fs::read_to_string(tree.join("apps/maux/jq_core.h")).expect("jq_core.h");
    assert!(core.contains("#define JQ_IN_MAX 4096u"), "JQ_IN_MAX not 4096");
}

/// The pinned boundary truth table: 4096 accepted, 4097 rejected, and a
/// chunked 4097-byte source still rejected (the probe-one-past read).
#[test]
fn boundary_truth_table() {
    let tree = jqr_tree().expect("tree");
    let jq = std::fs::read_to_string(tree.join("apps/maux/jq.c")).expect("jq.c");
    assert!(jq.contains("/* +1: read_all probes one past the limit */"), "probe comment");
    let case = JqrCase { inputs: vec![inp(0, 0), inp(0, 1), inp(0, 2), inp(0, 3)] };
    pass(&case);
    // 4096 whole-file accepted, 4097 rejected, 4097 in 2048-byte chunks
    // rejected (with `while (len < JQ_IN_MAX)` the chunked case is accepted).
    let r = run_jqr(&case, JqrMut::Clean).unwrap();
    assert!(r.passed);
    let probe = run_jqr(&JqrCase { inputs: vec![inp(0, 3)] }, JqrMut::ProbeLt).unwrap();
    assert!(!probe.passed, "chunked 4097 must die on the probe mutant");
}

#[test]
fn clean_witness_and_replay() {
    pass(&jqr_witness_case());
    let case = jqr_witness_case();
    assert!(case.in_support());
    let a = run_jqr(&case, JqrMut::Clean).unwrap();
    let b = run_jqr(&case, JqrMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&jqr_witness_case());
    let audit = jqr_mutation_audit();
    assert_eq!(audit.len(), JQR_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", jqr_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("jqr:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-jqr-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<JqrMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("jqr_cases").seed(0xA2_1793).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, jqr_gen(), |case: JqrCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "jq_raw_io_no_stdio_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1793).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("jqr_shrink"), jqr_gen(), |c: &JqrCase| c.in_support(), |c: &JqrCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("jqr_mutate"), jqr_gen(), |c: &JqrCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        JqrCase { inputs: vec![inp(0, 0)] },
        JqrCase { inputs: vec![inp(0, 3)] },
        JqrCase { inputs: vec![inp(0, 5)] },
        JqrCase { inputs: vec![inp(1, 0)] },
        JqrCase { inputs: vec![inp(1, 1)] },
        JqrCase { inputs: vec![inp(2, 2)] },
        JqrCase { inputs: vec![inp(2, 4)] },
        JqrCase { inputs: vec![inp(3, 0)] },
        JqrCase { inputs: vec![inp(3, 1)] },
        JqrCase { inputs: vec![inp(4, 0)] },
        JqrCase { inputs: vec![inp(4, 1)] },
        JqrCase { inputs: vec![inp(4, 2)] },
    ];
    for case in cases {
        assert!(case.in_support(), "unsupported corner: {case:?}");
        pass(&case);
    }
}

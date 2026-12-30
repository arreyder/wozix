//! A2-1986: ROCK slice `msh_cmd_pos_word_boundary` -- see
//! src/msh_cmd_pos_word_boundary.rs.
use a2_ephyra_adapter::case::{McbCase, McbInput, mcb_gen, mcb_shrink_candidates};
use a2_ephyra_adapter::msh_cmd_pos_word_boundary::{
    MCB_MUTATIONS, MCB_POS_WORDS, MCB_TABLE_LITERAL, McbMut, McbMutantAudit, mcb_audit_line,
    mcb_clean_shape, mcb_cmd_pos, mcb_decode_table, mcb_fixture, mcb_mutation_audit, mcb_pins,
    mcb_tree, mcb_witness_case, run_mcb, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &McbCase) {
    match run_mcb(c, McbMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, a: u32) -> McbInput {
    McbInput { kind, a, b: 0, c: 0 }
}

#[test]
fn pins_hold_on_pinned_tree() {
    // TCB boundary: msh.c and the A2-1975 acceptance-vector script come
    // from 9b332676; the word table is parsed from the pinned literal and
    // the parent revision is asserted to lack the boundary clause.
    let tree = mcb_tree().expect("pinned tree resolves");
    for (name, ok) in mcb_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn word_table_is_derived_from_the_source_literal() {
    let t = mcb_decode_table(MCB_TABLE_LITERAL);
    assert_eq!(t.len(), MCB_POS_WORDS.len());
    for ((w, n), (mw, mn)) in t.iter().zip(MCB_POS_WORDS.iter()) {
        assert_eq!(w, mw, "word table drifted");
        assert_eq!(*n, *mn, "word length drifted");
    }
}

#[test]
fn clean_shape_truth_table() {
    assert_eq!(
        mcb_clean_shape().expect("clean shape"),
        "witness[inputs=26 pos=19 neg=7]"
    );
}

#[test]
fn truth_table() {
    let kills = [
        (inp(11, 0), McbMut::ArgMatch),
        (inp(8, 0), McbMut::PrefixMatch),   // echo xthen if
        (inp(16, 0), McbMut::NoStartTerm),  // "then " at base
        (inp(1, 0), McbMut::StartNotPos),   // q == base
        (inp(7, 0), McbMut::WsSpaceOnly),   // tab before the token
        (inp(9, 0), McbMut::NoSkipWs),      // two spaces
        (inp(14, 0), McbMut::SepNoNewline),
        (inp(15, 0), McbMut::SepNoParen),
        (inp(12, 0), McbMut::CaseFold),
        (inp(13, 2), McbMut::ShortElse),    // else
        (inp(10, 0), McbMut::LastCharOnly),
        (inp(2, 0), McbMut::NoResetSemi),
        (inp(13, 5), McbMut::NoTableBang),  // !
    ];
    for (case, m) in kills {
        let c = McbCase { inputs: vec![case] };
        assert!(c.in_support());
        let r = run_mcb(&c, m).unwrap();
        assert!(!r.passed, "{} survived on kind {}", m.tag(), case.kind);
    }
}

#[test]
fn a21975_prefix_pairs_reject_command_position() {
    // The four pairs the A2-1975 gate added, probed at the keyword itself.
    for (a, kw) in [(0u32, "if"), (1, "for"), (2, "while"), (3, "until")] {
        let (s, q, exp) = mcb_fixture(&inp(8, a));
        assert!(!exp, "fixture intent: a glued prefix is not a command position");
        assert_eq!(&s[q..q + kw.len()], kw.as_bytes(), "probe sits on {kw}");
        assert!(!mcb_cmd_pos(&s, q, McbMut::Clean), "{} must not be in command position", kw);
        assert!(mcb_cmd_pos(&s, q, McbMut::PrefixMatch), "the pre-fix model accepts it");
    }
    // ... while a separator or a real positional word still opens one.
    for (kind, a, want) in [(2u8, 0u32, true), (0, 0, true), (13, 0, true), (13, 2, true)] {
        let (s, q, exp) = mcb_fixture(&inp(kind, a));
        assert_eq!(exp, want, "fixture intent");
        assert_eq!(mcb_cmd_pos(&s, q, McbMut::Clean), want, "kind {kind} a {a}");
    }
}

#[test]
fn clean_witness_and_replay() {
    pass(&mcb_witness_case());
    let case = mcb_witness_case();
    assert!(case.in_support());
    let a = run_mcb(&case, McbMut::Clean).unwrap();
    let b = run_mcb(&case, McbMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&mcb_witness_case());
    let audit = mcb_mutation_audit();
    assert_eq!(audit.len(), MCB_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", mcb_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-mcb-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<McbMutantAudit> =
        serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("mcb_cases").seed(0xA2_1986).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, mcb_gen(), |case: McbCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "msh_cmd_pos_word_boundary property failed:\n{report}");
    let base = Config::default().seed(0xA2_1986).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("mcb_shrink"), mcb_gen(), |c: &McbCase| c.in_support(), |c: &McbCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("mcb_mutate"), mcb_gen(), |c: &McbCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn shrink_candidates_are_bounded_and_smaller() {
    let c = McbCase { inputs: vec![inp(8, 1), inp(13, 2)] };
    let cands = mcb_shrink_candidates(&c);
    assert!(!cands.is_empty() && cands.len() <= 16, "candidate count {} must be bounded", cands.len());
    for cand in &cands {
        assert!(cand.size() < c.size(), "candidate not smaller");
        assert!(cand.in_support(), "candidate out of support");
    }
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        inp(0, 0),
        inp(1, 0),
        inp(2, 0),
        inp(3, 0),
        inp(4, 0),
        inp(5, 0),
        inp(5, 1),
        inp(6, 0),
        inp(7, 0),
        inp(8, 0),
        inp(8, 1),
        inp(8, 2),
        inp(8, 3),
        inp(9, 0),
        inp(10, 0),
        inp(11, 0),
        inp(12, 0),
        inp(13, 0),
        inp(13, 1),
        inp(13, 2),
        inp(13, 3),
        inp(13, 4),
        inp(13, 5),
        inp(14, 0),
        inp(15, 0),
        inp(16, 0),
    ];
    for case in cases {
        let c = McbCase { inputs: vec![case] };
        assert!(c.in_support());
        pass(&c);
    }
}

//! A2-1267: ROCK Slice 36 `a2xterm_cr_font` — the A2-1256 `a2xterm`
//! CR/LF/CRLF semantics and the `-f <font>` geometry contract, checked
//! against an independent line-oriented reference model and pinned to
//! the real `4773466` sources.

use a2_ephyra_adapter::a2xterm_cr_font::{
    AxfMut, XT_COLS, XT_ROWS, XT_CELL_W, XT_CELL_H, XT_FONT_ASCENT, X11_FONT_NAME_MAX,
    Grid, RefTok, default_geom, dut_fixed_font, fallback_installs_keymap, font_name,
    grids_agree, ref_font_name_ok, ref_newline_count, ref_openfont_len, ref_screen, reply,
    run_axf, run_axf_clean, script, window_geom, xt_source_pin, xt_tree,
};
use a2_ephyra_adapter::case::{AxfCase, AxfInput, AXF_FONT_POOL, AXF_REPLY_POOL, AXF_SCRIPT_POOL, axf_gen};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::collections::BTreeSet;
use std::time::Duration;

fn case(inputs: &[(u8, u8, u8, u8, u8)]) -> AxfCase {
    AxfCase {
        inputs: inputs
            .iter()
            .map(|&(kind, script, font, reply, flags)| AxfInput { kind, script, font, reply, flags })
            .collect(),
    }
}

fn pass(c: &AxfCase) {
    match run_axf(c, AxfMut::Clean) {
        Ok(r) => {
            if !r.passed {
                panic!("clean case failed: {r:?}");
            }
        }
        Err(e) => panic!("harness error: {e}"),
    }
}

#[test]
fn axf_pools_and_source_pin() {
    assert_eq!(script(0), b"A\rB");
    assert_eq!(script(2), b"A\r\nB");
    assert_eq!(script(16).len(), (XT_ROWS + 1) * 2);
    assert_eq!(font_name(3).len(), 0);
    assert_eq!(font_name(2).len(), X11_FONT_NAME_MAX);
    assert_eq!(font_name(4).len(), X11_FONT_NAME_MAX + 1);
    assert_eq!(reply(0).code, 1);
    assert!(AXF_SCRIPT_POOL == 24 && AXF_FONT_POOL == 10 && AXF_REPLY_POOL == 14);
    let tree = xt_tree().expect("A2-1256 tree");
    assert!(xt_source_pin(&tree), "markers missing in {tree:?}");
}

#[test]
fn axf_crlf_semantics_pins() {
    // A bare CR is one newline: row advance AND column 0.
    let mut g = Grid::new();
    g.feed_all(b"A\rB");
    assert_eq!((g.x, g.y), (1, 1));
    assert_eq!(g.line(0)[0], b'A');
    assert_eq!(g.line(1)[0], b'B');
    assert_eq!(g.newlines, 1);
    // A bare LF is one newline too.
    let mut g = Grid::new();
    g.feed_all(b"A\nB");
    assert_eq!((g.x, g.y), (1, 1));
    assert_eq!(g.newlines, 1);
    // A CRLF pair is exactly one newline.
    let mut g = Grid::new();
    g.feed_all(b"A\r\nB");
    assert_eq!((g.x, g.y), (1, 1));
    assert_eq!(g.newlines, 1);
    // CR CR is two newlines.
    let mut g = Grid::new();
    g.feed_all(b"\r\r");
    assert_eq!((g.x, g.y), (0, 2));
    assert_eq!(g.newlines, 2);
    // A byte between CR and LF breaks the pair: two newlines.
    let mut g = Grid::new();
    g.feed_all(b"\rX\n");
    assert_eq!(g.newlines, 2);
    // ESC breaks the pair as well.
    let mut g = Grid::new();
    g.feed_all(b"\r\x1b\n");
    assert_eq!(g.newlines, 1, "the LF is the escape terminator");
    // The closed form agrees on every escape-free script that cannot
    // auto-wrap: the wrap at column 80 is a newline the byte-level
    // closed form does not count.
    for i in 0..AXF_SCRIPT_POOL {
        let s = script(i);
        if s.contains(&27) || s.len() >= XT_COLS {
            continue;
        }
        let mut g = Grid::new();
        g.feed_all(&s);
        assert_eq!(g.newlines, ref_newline_count(&s), "script {i}");
    }
    assert_eq!(ref_newline_count(b"\r\n"), 1);
    assert_eq!(ref_newline_count(b"\r\r\n"), 2);
    assert_eq!(ref_newline_count(b"\n\r"), 2);
}

#[test]
fn axf_reference_model_and_chunking() {
    for i in 0..AXF_SCRIPT_POOL {
        let s = script(i);
        let mut g = Grid::new();
        g.feed_all(&s);
        let r = ref_screen(&s);
        assert!(grids_agree(&g, &r), "script {i} disagrees with the reference");
        // Chunking invariance: any split of the stream gives the same grid.
        for split in 0..=s.len() {
            let mut p = Grid::new();
            p.feed_all(&s[..split]);
            p.feed_all(&s[split..]);
            assert_eq!(p, g, "script {i} split at {split}");
        }
    }
    // The reference tokenizer is the same model, byte-wise.
    let mut t = RefTok::new();
    t.feed_all(b"ab\r\ncd\ref");
    assert_eq!(t.screen.newlines, 2);
    assert_eq!(t.screen.visible(0)[0], b'a');
    assert_eq!(t.screen.visible(1)[0], b'c');
    assert_eq!(t.screen.visible(2)[0], b'e');
}

#[test]
fn axf_scroll_boundary_pins() {
    // A CRLF scrolls once per pair, not twice.
    let mut g = Grid::new();
    for _ in 0..XT_ROWS + 1 {
        g.feed_all(b"\r\n");
    }
    assert_eq!(g.count, 2);
    assert_eq!(g.y as usize, XT_ROWS - 1);
    assert_eq!(g.x, 0);
    // A CR scrolls once per line.
    let mut g = Grid::new();
    for _ in 0..XT_ROWS + 1 {
        g.feed_all(b"\r");
    }
    assert_eq!(g.count, 2);
    assert_eq!(g.y as usize, XT_ROWS - 1);
    // The 80th cell wraps to column 0 of the next row.
    let mut g = Grid::new();
    g.feed_all(&script(19));
    assert_eq!(g.y, 1);
    assert_eq!(g.x, 0);
    assert_eq!(g.newlines, 1);
}

#[test]
fn axf_font_geometry_pins() {
    // The mock server's reply: 9x17 cells, fixed pitch.
    let r = reply(0);
    let out = dut_fixed_font(5, &r, AxfMut::Clean);
    assert!(out.ok, "{out:?}");
    assert_eq!((out.width, out.height, out.ascent), (9, 17, 14));
    assert_eq!(out.openfont_len, ref_openfont_len(5));
    assert_eq!(out.openfont_len, 20, "12 + ((5+3) & ~3)");
    assert_eq!(out.len_units, 5);
    // Name validity and the OpenFont length.
    assert!(ref_font_name_ok(5) && ref_font_name_ok(1) && ref_font_name_ok(64));
    assert!(!ref_font_name_ok(0) && !ref_font_name_ok(65));
    assert_eq!(ref_openfont_len(0), 12);
    assert_eq!(ref_openfont_len(1), 16);
    assert_eq!(ref_openfont_len(64), 76);
    assert_eq!(ref_openfont_len(65), 80);
    assert!(!dut_fixed_font(0, &r, AxfMut::Clean).ok, "empty name");
    assert!(!dut_fixed_font(65, &r, AxfMut::Clean).ok, "name too long");
    // Fixed pitch is required: min_bounds width must equal max_bounds.
    assert!(!dut_fixed_font(5, &reply(4), AxfMut::Clean).ok);
    // Range checks.
    assert!(!dut_fixed_font(5, &reply(5), AxfMut::Clean).ok, "width 33");
    assert!(!dut_fixed_font(5, &reply(6), AxfMut::Clean).ok, "width 0");
    assert!(!dut_fixed_font(5, &reply(7), AxfMut::Clean).ok, "height 65");
    assert!(!dut_fixed_font(5, &reply(9), AxfMut::Clean).ok, "reply code 2");
    assert!(!dut_fixed_font(5, &reply(10), AxfMut::Clean).ok, "words 6");
    assert!(!dut_fixed_font(5, &reply(11), AxfMut::Clean).ok, "words 8001");
    assert!(dut_fixed_font(5, &reply(12), AxfMut::Clean).ok, "words 8000");
    // The 16-bit guest trap: ascent+descent wraps in the guest's 16-bit
    // `unsigned`, so the computed height is 54464, not 120000, and it is
    // `ascent > height` that rejects it. The host's 32-bit sum cannot
    // wrap, so the *value* is the observable, not the verdict.
    let wrap = reply(8);
    assert_eq!(wrap.ascent, 60000);
    let guest = dut_fixed_font(5, &wrap, AxfMut::Clean);
    assert!(!guest.ok, "16-bit wrap must be rejected");
    assert_eq!(guest.height, 54464, "the guest's wrapped height");
    let host = dut_fixed_font(5, &wrap, AxfMut::HeightNoWrap);
    assert!(!host.ok, "the host's 32-bit sum is still out of range");
    assert_eq!(host.height, 120000, "the host's unwrapped height");
    // Window geometry.
    assert_eq!(window_geom(9, 17).width, 720);
    assert_eq!(window_geom(9, 17).height, 408);
    assert_eq!(default_geom().width, 640);
    assert_eq!(default_geom().height, 312);
    assert_eq!(window_geom(XT_CELL_W, XT_CELL_H), default_geom());
    assert_eq!(XT_COLS as u32 * 32, 2560);
    assert_eq!(XT_ROWS as u32 * 64, 1536);
    // Fallback: -f alone still installs the builtin keymap.
    assert!(fallback_installs_keymap(false, false));
    assert!(fallback_installs_keymap(false, true));
    assert!(!fallback_installs_keymap(true, false));
    assert!(XT_FONT_ASCENT <= XT_CELL_H);
}

#[test]
fn axf_mutation_negative_controls() {
    // Each named mutation must fail the gate on its witness, and the
    // witness must pass clean. The exact signature is not asserted here
    // (a mutation can trip more than one check); the kills loop below
    // requires at least four *distinct* signatures across the set.
    let expect = |c: &AxfCase, m: AxfMut, _sig: &str| {
        let r = run_axf(c, m).expect("run");
        assert!(!r.passed, "{m:?} must fail: {r:?}");
        pass(c);
    };
    // The pre-A2-1256 CR bug: column reset only, no row advance.
    expect(&case(&[(0, 0, 0, 0, 0)]), AxfMut::CrNoRowAdvance, "a2xterm:cursor");
    // The pre-A2-1256 LF bug: row advance without column reset.
    expect(&case(&[(0, 1, 0, 0, 0)]), AxfMut::LfNoColReset, "a2xterm:cursor");
    // The LF of a CRLF pair not swallowed.
    expect(&case(&[(0, 2, 0, 0, 0)]), AxfMut::CrlfDoubleNewline, "a2xterm:cursor");
    // The cr flag surviving an intervening byte.
    expect(&case(&[(0, 4, 0, 0, 0)]), AxfMut::PairNotBroken, "a2xterm:cursor");
    // cr never set.
    expect(&case(&[(0, 2, 0, 0, 0)]), AxfMut::NoCrFlag, "a2xterm:cursor");
    // A CRLF scrolling twice.
    expect(&case(&[(0, 16, 0, 0, 0)]), AxfMut::ScrollTwice, "a2xterm:scroll");
    // Backspace at column 0 wrapping.
    expect(&case(&[(0, 21, 0, 0, 0)]), AxfMut::BackspaceUnderflow, "a2xterm:cursor");
    // Font: fixed-pitch not required.
    expect(&case(&[(1, 0, 0, 4, 2)]), AxfMut::FixedFontNotChecked, "a2xterm:font_fixed");
    // Font: width > 32 accepted.
    expect(&case(&[(1, 0, 0, 5, 2)]), AxfMut::WidthRange, "a2xterm:font_geometry");
    // Font: the 16-bit wrap check dropped.
    expect(&case(&[(1, 0, 0, 8, 2)]), AxfMut::HeightNoWrap, "a2xterm:font_geometry");
    // Font: the OpenFont length not 4-byte aligned.
    expect(&case(&[(1, 0, 0, 0, 2)]), AxfMut::NameLenOff, "a2xterm:font_name");
    // Font: an empty name accepted.
    expect(&case(&[(1, 0, 3, 0, 2)]), AxfMut::NameEmptyOk, "a2xterm:font_name");
    // Font: a name past the max accepted.
    expect(&case(&[(1, 0, 4, 0, 2)]), AxfMut::NameTooLongOk, "a2xterm:font_name");
    // Font: the words bounds not checked.
    expect(&case(&[(1, 0, 0, 10, 2)]), AxfMut::WordsRange, "a2xterm:font_geometry");
    // Font: the reply code ignored.
    expect(&case(&[(1, 0, 0, 9, 2)]), AxfMut::ReplyCodeIgnored, "a2xterm:font_geometry");
    // Font: the ascent check dropped.
    expect(&case(&[(1, 0, 0, 13, 2)]), AxfMut::AscentCheckDropped, "a2xterm:font_geometry");
    // At least four distinct signatures kill, and every witness is clean.
    let kills: Vec<(AxfMut, AxfCase)> = vec![
        (AxfMut::CrNoRowAdvance, case(&[(0, 0, 0, 0, 0)])),
        (AxfMut::LfNoColReset, case(&[(0, 1, 0, 0, 0)])),
        (AxfMut::CrlfDoubleNewline, case(&[(0, 2, 0, 0, 0)])),
        (AxfMut::PairNotBroken, case(&[(0, 4, 0, 0, 0)])),
        (AxfMut::NoCrFlag, case(&[(0, 2, 0, 0, 0)])),
        (AxfMut::ScrollTwice, case(&[(0, 16, 0, 0, 0)])),
        (AxfMut::BackspaceUnderflow, case(&[(0, 21, 0, 0, 0)])),
        (AxfMut::FixedFontNotChecked, case(&[(1, 0, 0, 4, 2)])),
        (AxfMut::WidthRange, case(&[(1, 0, 0, 5, 2)])),
        (AxfMut::HeightNoWrap, case(&[(1, 0, 0, 8, 2)])),
        (AxfMut::NameLenOff, case(&[(1, 0, 0, 0, 2)])),
        (AxfMut::NameEmptyOk, case(&[(1, 0, 3, 0, 2)])),
        (AxfMut::NameTooLongOk, case(&[(1, 0, 4, 0, 2)])),
        (AxfMut::WordsRange, case(&[(1, 0, 0, 10, 2)])),
        (AxfMut::ReplyCodeIgnored, case(&[(1, 0, 0, 9, 2)])),
        (AxfMut::AscentCheckDropped, case(&[(1, 0, 0, 13, 2)])),
    ];
    let mut sigs = BTreeSet::new();
    for (m, c) in &kills {
        let r = run_axf(c, *m).expect("run");
        assert!(!r.passed, "{m:?} survived");
        sigs.insert(r.failure_signature.clone().unwrap());
        pass(c);
    }
    assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
    // Clean replay is byte-identical for a multi-input case.
    let multi = case(&[(0, 0, 0, 0, 0), (0, 2, 0, 0, 0), (1, 0, 0, 0, 2), (1, 0, 0, 8, 2), (0, 16, 0, 0, 0)]);
    let r = run_axf(&multi, AxfMut::Clean).expect("run");
    assert!(r.passed && r.replay_identical, "{r:?}");
    assert_eq!(r.records.len(), 5);
}

#[test]
fn axf_shrink_candidates_are_bounded_and_smaller() {
    let c = case(&[
        (0, 0, 0, 0, 0), (0, 2, 0, 0, 0), (1, 0, 0, 4, 2), (1, 0, 3, 0, 2),
        (0, 16, 0, 0, 0), (1, 0, 0, 8, 2), (0, 21, 0, 0, 0), (1, 0, 4, 0, 2),
    ]);
    let cands = ephyra::Gen::shrink_candidates(&axf_gen(), &c);
    assert!(!cands.is_empty() && cands.len() <= 16, "candidates {}", cands.len());
    for cand in &cands {
        assert!(cand.size() < c.size(), "candidate not smaller");
        assert!(cand.in_support(), "candidate out of support");
    }
}

#[test]
fn axf_shrinker_and_mutator_verified() {
    let config = Config::default()
        .seed(0xA2_1267)
        .tests(60)
        .budget(Duration::from_secs(120))
        .no_regressions();
    let shrunk = check_shrinker(
        &config.clone().name("axf_shrink"),
        axf_gen(),
        |c: &AxfCase| c.in_support(),
        |c: &AxfCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &config.clone().name("axf_mutate"),
        axf_gen(),
        |c: &AxfCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn axf_property() {
    let config = Config::default()
        .name("axf_cases")
        .seed(0xA2_1268)
        .tests(60)
        .budget(Duration::from_secs(600))
        .timeout(Duration::from_secs(900))
        .no_regressions();
    let report = check(&config, axf_gen(), |c: AxfCase| {
        pass(&c);
    });
    assert!(report.passed(), "a2xterm_cr_font property failed:\n{report}");
}

#[test]
fn axf_mutation_search_finds_the_witness() {
    let config = Config::default()
        .name("axf_mutation")
        .seed(0xA2_1269)
        .tests(40)
        .budget(Duration::from_secs(600))
        .timeout(Duration::from_secs(900))
        .failures(2)
        .no_regressions();
    let report = check(&config, axf_gen(), |case: AxfCase| {
        let res = run_axf_clean(&case, true).expect("run");
        if !res.passed {
            let sig = res
                .failure_signature
                .clone()
                .unwrap_or_else(|| "a2xterm:unknown".into());
            ephyra::signature(sig.clone());
            panic!("mutation killed: {sig} ({res:?})");
        }
    });
    assert!(!report.passed(), "the mutation search must fail");
    let signatures: Vec<&str> = report.failures.iter().map(|f| f.signature.as_str()).collect();
    assert!(
        signatures.iter().any(|s| s.starts_with("a2xterm:")),
        "expected an a2xterm signature in {signatures:?}"
    );
}

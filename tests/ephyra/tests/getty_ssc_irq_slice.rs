//! A2-1271: ROCK Slice 40 `getty_ssc_irq` — the A2-1252 SSC ownership and
//! 6551 interrupt-mode contracts (the verbatim `ssc_net_holder()` scan, the
//! `getty.c`/`stty.c` main-line `-F` gates and the `SSC_CMD_IRQ_ON` ($09)
//! programming) against the pinned guest code and an independent Rust
//! reference model.

use a2_ephyra_adapter::case::{
    GIR_CMD_POOL, GIR_GETTY_POOL, GIR_PARSE_POOL, GirCase, GirInput, gir_gen,
};
use a2_ephyra_adapter::getty_ssc_irq::{
    GIR_IRQ_ON, GIR_SELF_PID, GirMut, cmd_pool, getty_pool, gir_header, gir_pins, gir_tree,
    ref_getty_rec, ref_holder_rec, ref_parse_rec, ref_stty_rec, run_gir, run_gir_clean, stty_pool,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn parse(a: u8) -> GirInput {
    GirInput { kind: 0, a, b: 0, c: 0, d: 0 }
}

fn getty(shape: u8, holder: u8, presence: u8) -> GirInput {
    GirInput { kind: 1, a: shape | (holder << 5), b: 0, c: presence, d: 0 }
}

fn stty(shape: u8, holder: u8, cmd: u8, ctl: u8, presence: u8) -> GirInput {
    GirInput { kind: 2, a: shape | (holder << 5), b: cmd, c: ctl, d: presence }
}

fn holder(rows: [u8; 4]) -> GirInput {
    GirInput { kind: 3, a: rows[0], b: rows[1], c: rows[2], d: rows[3] }
}

fn case(inputs: Vec<GirInput>) -> GirCase {
    GirCase { inputs }
}

fn pass(c: &GirCase) {
    match run_gir(c, GirMut::Clean) {
        Ok(r) => {
            if !r.passed {
                panic!(
                    "clean case failed: {r:?}\n{}",
                    a2_ephyra_adapter::getty_ssc_irq::diff_report(c).unwrap_or_default()
                );
            }
        }
        Err(e) => panic!("harness error: {e}"),
    }
}

#[test]
fn gir_pools_match_the_case_model() {
    let h = gir_header().expect("header");
    assert_eq!(h.k, GIR_IRQ_ON, "the harness constant moved");
    assert_eq!(h.cmd_dump.len(), GIR_CMD_POOL);
    for (i, want) in cmd_pool().iter().enumerate() {
        assert_eq!(h.cmd_dump[i], *want, "cmd_pool[{i}] drift");
    }
    assert_eq!(h.stty_dump.len(), GIR_PARSE_POOL);
    for (i, want) in stty_pool().iter().enumerate() {
        let want: Vec<String> = want.iter().map(|s| s.to_string()).collect();
        assert_eq!(h.stty_dump[i], want, "stty_pool[{i}] drift");
    }
    assert_eq!(h.getty_dump.len(), GIR_GETTY_POOL);
    for (i, want) in getty_pool().iter().enumerate() {
        let want: Vec<String> = want.iter().map(|s| s.to_string()).collect();
        assert_eq!(h.getty_dump[i], want, "getty_pool[{i}] drift");
    }
}

#[test]
fn gir_parity_pins() {
    // Every stty argv shape, against the pinned stty_parse().
    for a in 0..GIR_PARSE_POOL as u8 {
        pass(&case(vec![parse(a)]));
    }
    // Every getty argv shape over the holder and presence corners.
    for shape in 0..GIR_GETTY_POOL as u8 {
        for h in 0..3u8 {
            for p in [0u8, 0x04, 0x24, 0x7E, 0x01, 0x7F] {
                pass(&case(vec![getty(shape, h, p)]));
            }
        }
    }
    // Every stty argv shape over the register, holder and presence corners.
    for shape in 0..GIR_PARSE_POOL as u8 {
        for (h, cmd, ctl, p) in [
            (0u8, 0x00u8, 0x00u8, 0x04u8),
            (1, 0x0B, 0x1E, 0x04),
            (2, 0x03, 0x9E, 0x24),
            (0, 0xFF, 0xFF, 0x7E),
            (1, 0x01, 0x10, 0x00),
        ] {
            pass(&case(vec![stty(shape, h, cmd, ctl, p)]));
        }
    }
    // The holder rows: every command string at every row kind.
    for idx in 0..GIR_CMD_POOL as u8 {
        pass(&case(vec![holder([(2 << 6) | idx, (1 << 6) | 0, (3 << 6) | 4, 0])]));
    }
    pass(&case(vec![holder([(2 << 6) | 1, (2 << 6) | 6, (2 << 6) | 10, (2 << 6) | 12])]));
    pass(&case(vec![holder([(1 << 6) | 0, (0 << 6) | 0, (3 << 6) | 0, (2 << 6) | 2])]));
    pass(&case(vec![holder([0, 0, 0, 0])]));
    // The source pins: the markers, the anchors, the extraction and the
    // A2-1263 hashes.
    let tree = gir_tree().expect("tree");
    for (name, ok) in gir_pins(&tree) {
        assert!(ok, "pin {name} failed in {tree:?}");
    }
}

#[test]
fn gir_contract_pins() {
    // getty: a free RX-IRQ-on line programs $09 at the found slot.
    let r = run_gir(&case(vec![getty(0, 0, 0x04)]), GirMut::Clean).expect("run");
    assert!(r.passed, "{r:?}");
    match &r.dut[0] {
        a2_ephyra_adapter::getty_ssc_irq::GirRec::Getty { rc, slot, decision, prog, wctl, wcmd } => {
            assert_eq!((*rc, *slot, *decision, *prog), (0, 2, 4, 1), "{r:?}");
            assert_eq!(*wctl, 0x1E, "9600 8n1 control: {r:?}");
            assert_eq!(*wcmd & 0x1F, GIR_IRQ_ON, "kernel interrupt mode: {r:?}");
        }
        other => panic!("not a getty record: {other:?}"),
    }
    // getty: a live holder refuses without -F and starts with it; the
    // process itself is not a holder.
    let refused = run_gir(&case(vec![getty(0, 1, 0x04)]), GirMut::Clean).expect("run");
    assert!(refused.passed, "{refused:?}");
    assert_eq!(ref_getty_rec(0, 1, 0x04), refused.dut[0]);
    let forced = run_gir(&case(vec![getty(3, 1, 0x04)]), GirMut::Clean).expect("run");
    assert!(forced.passed, "{forced:?}");
    assert_eq!(ref_getty_rec(3, 1, 0x04), forced.dut[0]);
    let selfp = run_gir(&case(vec![getty(0, 2, 0x04)]), GirMut::Clean).expect("run");
    assert!(selfp.passed, "{selfp:?}");
    assert_eq!(ref_getty_rec(0, 2, 0x04), selfp.dut[0]);
    // getty: an absent -s slot is no card, an absent card is usage for
    // a sub-7-bit line.
    assert_eq!(
        ref_getty_rec(8, 0, 0x04),
        run_gir(&case(vec![getty(8, 0, 0x04)]), GirMut::Clean).expect("run").dut[0]
    );
    assert_eq!(
        ref_getty_rec(14, 0, 0x04),
        run_gir(&case(vec![getty(14, 0, 0x04)]), GirMut::Clean).expect("run").dut[0]
    );
    // stty: the gate mirrors getty; a console-only shape never refuses.
    let sref = run_gir(&case(vec![stty(8, 1, 0x00, 0x00, 0x04)]), GirMut::Clean).expect("run");
    assert!(sref.passed, "{sref:?}");
    assert_eq!(ref_stty_rec(8, 1, 0x00, 0x00, 0x04), sref.dut[0]);
    let sforce = run_gir(&case(vec![stty(14, 1, 0x00, 0x00, 0x04)]), GirMut::Clean).expect("run");
    assert!(sforce.passed, "{sforce:?}");
    assert_eq!(ref_stty_rec(14, 1, 0x00, 0x00, 0x04), sforce.dut[0]);
    let sraw = run_gir(&case(vec![stty(1, 1, 0x00, 0x00, 0x00)]), GirMut::Clean).expect("run");
    assert!(sraw.passed, "{sraw:?}");
    assert_eq!(ref_stty_rec(1, 1, 0x00, 0x00, 0x00), sraw.dut[0]);
    // stty: the polled input command is cleaned (IRD cleared, DTR kept).
    let sc = run_gir(&case(vec![stty(8, 0, 0x0B, 0x1E, 0x04)]), GirMut::Clean).expect("run");
    assert!(sc.passed, "{sc:?}");
    match &sc.dut[0] {
        a2_ephyra_adapter::getty_ssc_irq::GirRec::Stty { wctl, wcmd, .. } => {
            assert_eq!(*wcmd, GIR_IRQ_ON, "{sc:?}");
            assert_eq!(*wctl, 0x1E, "{sc:?}");
        }
        other => panic!("not an stty record: {other:?}"),
    }
    // holder: pppnetd owns, UNUSED/unreadable/self never do.
    assert_eq!(ref_holder_rec(&[(2 << 6) | 1, 0, 0, 0]).clone(), run_gir(&case(vec![holder([(2 << 6) | 1, 0, 0, 0])]), GirMut::Clean).expect("run").dut[0]);
    assert_eq!(ref_holder_rec(&[0, 0, 0, 0]), run_gir(&case(vec![holder([0, 0, 0, 0])]), GirMut::Clean).expect("run").dut[0]);
    assert_eq!(ref_holder_rec(&[(1 << 6) | 0, 0, 0, 0]), run_gir(&case(vec![holder([(1 << 6) | 0, 0, 0, 0])]), GirMut::Clean).expect("run").dut[0]);
    // the reference model's own corners
    assert_eq!(ref_parse_rec(18).clone(), a2_ephyra_adapter::getty_ssc_irq::GirRec::Parse {
        serial: 0, force: 0, slot: 0, set: 0, clr: 0, have_code: 1, code: 3,
        have_frame: 1, bits: 7, parity: b'o', stop: 2, err: String::new() });
    assert_eq!(GIR_SELF_PID, 104);
}

#[test]
fn gir_never_polled_invariant() {
    // No programmed command register, on any getty or stty path, may have
    // the receive-interrupt-disable bit set.
    let mut inputs: Vec<GirInput> = Vec::new();
    for shape in 0..GIR_GETTY_POOL as u8 {
        for p in [0u8, 0x04, 0x24, 0x7E, 0x01, 0x7F] {
            inputs.push(getty(shape, 0, p));
        }
    }
    for shape in 0..GIR_PARSE_POOL as u8 {
        for (cmd, ctl) in [(0x0Bu8, 0x1Eu8), (0x03, 0x9E), (0x09, 0x00), (0xFF, 0xFF), (0x01, 0x10)] {
            inputs.push(stty(shape, 0, cmd, ctl, 0x7E));
        }
    }
    for chunk in inputs.chunks(8) {
        let r = run_gir(&case(chunk.to_vec()), GirMut::Clean).expect("run");
        assert!(r.passed, "{r:?}");
        for rec in &r.dut {
            match rec {
                a2_ephyra_adapter::getty_ssc_irq::GirRec::Getty { prog: 1, wcmd, .. }
                | a2_ephyra_adapter::getty_ssc_irq::GirRec::Stty { prog: 1, wcmd, .. } => {
                    assert_eq!(wcmd & 0x02, 0, "polled command programmed: {rec:?}");
                }
                _ => {}
            }
        }
    }
}

#[test]
fn gir_mutation_negative_controls() {
    pass(&case(vec![getty(0, 0, 0x04)]));
    let expect = |c: &GirCase, m: GirMut, sig: &str| {
        let r = run_gir(c, m).expect("run");
        assert!(!r.passed, "{m:?} must fail: {r:?}");
        assert_eq!(r.failure_signature.as_deref(), Some(sig), "{m:?}: {r:?}");
    };
    // The interrupt-mode constant and the stty low-bit rules
    expect(&case(vec![getty(0, 0, 0x04)]), GirMut::IrqOnPolled, "gir:irq");
    expect(&case(vec![stty(14, 0, 0x0B, 0x1E, 0x04)]), GirMut::SttyKeepsIrd, "gir:irq");
    expect(&case(vec![stty(8, 0, 0x00, 0x00, 0x04)]), GirMut::SttyDefaultZero, "gir:stty");
    // The stty_parse surface
    expect(&case(vec![parse(1)]), GirMut::ParseVerbRaw, "gir:parse");
    expect(&case(vec![parse(12)]), GirMut::ParseSerialRaw, "gir:parse");
    expect(&case(vec![parse(18)]), GirMut::ParseBaud110, "gir:parse");
    expect(&case(vec![parse(29)]), GirMut::ParseFrameCase, "gir:parse");
    // The getty main line
    expect(&case(vec![getty(3, 1, 0x04)]), GirMut::GettyGateNoForce, "gir:getty");
    expect(&case(vec![getty(0, 1, 0x04)]), GirMut::GettyGateIgnoreHolder, "gir:getty");
    expect(&case(vec![getty(0, 2, 0x04)]), GirMut::GettyGateNoSelf, "gir:getty");
    expect(&case(vec![getty(14, 0, 0x04)]), GirMut::GettyBitsGuard, "gir:getty");
    expect(&case(vec![getty(0, 0, 0x04)]), GirMut::GettyBaudDefault, "gir:getty");
    expect(&case(vec![getty(7, 0, 0x04)]), GirMut::GettySlotPresent, "gir:getty");
    // The stty main line
    expect(&case(vec![stty(14, 1, 0x00, 0x00, 0x04)]), GirMut::SttyGateNoForce, "gir:stty");
    expect(&case(vec![stty(8, 1, 0x00, 0x00, 0x04)]), GirMut::SttyGateIgnoreHolder, "gir:stty");
    expect(&case(vec![stty(20, 0, 0x03, 0x9C, 0x04)]), GirMut::SttyWriteSwap, "gir:stty");
    expect(&case(vec![stty(1, 0, 0x00, 0x00, 0x00)]), GirMut::SttyConsoleAlways, "gir:stty");
    // The extracted holder scan
    expect(&case(vec![holder([(2 << 6) | 1, 0, 0, 0])]), GirMut::HolderDropPpp, "gir:holder");
    expect(&case(vec![holder([0, 0, 0, 0])]), GirMut::HolderSelf, "gir:holder");
    expect(&case(vec![holder([(1 << 6) | 0, 0, 0, 0])]), GirMut::HolderUnused, "gir:holder");
    // The clean replay is byte-identical for a mixed multi-input case.
    let multi = case(vec![
        parse(1),
        parse(18),
        getty(0, 1, 0x04),
        getty(3, 1, 0x04),
        getty(0, 2, 0x04),
        stty(8, 1, 0x0B, 0x1E, 0x04),
        stty(1, 0, 0x00, 0x00, 0x00),
        holder([(2 << 6) | 1, (1 << 6) | 0, 0, 0]),
    ]);
    let r = run_gir(&multi, GirMut::Clean).expect("run");
    assert!(r.passed && r.checks.replay, "{r:?}");
    assert_eq!(r.records, 8, "{r:?}");
}

#[test]
fn gir_shrink_candidates_are_bounded_and_smaller() {
    let c = case(vec![
        parse(18),
        getty(0, 1, 0x04),
        stty(8, 0, 0x0B, 0x1E, 0x04),
        holder([(2 << 6) | 1, 0, 0, 0]),
    ]);
    let cands = ephyra::Gen::shrink_candidates(&gir_gen(), &c);
    assert!(!cands.is_empty() && cands.len() <= 64, "candidates {}", cands.len());
    for cand in &cands {
        assert!(cand.size() < c.size(), "candidate not smaller");
        assert!(cand.in_support(), "candidate out of support");
    }
}

#[test]
fn gir_shrinker_and_mutator_verified() {
    let config = Config::default()
        .seed(0xA2_1271)
        .tests(60)
        .budget(Duration::from_secs(120))
        .no_regressions();
    let shrunk = check_shrinker(
        &config.clone().name("gir_shrink"),
        gir_gen(),
        |c: &GirCase| c.in_support(),
        |c: &GirCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &config.clone().name("gir_mutate"),
        gir_gen(),
        |c: &GirCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn gir_property() {
    let config = Config::default()
        .name("gir_cases")
        .seed(0xA2_1272)
        .tests(60)
        .budget(Duration::from_secs(600))
        .timeout(Duration::from_secs(900))
        .no_regressions();
    let report = check(&config, gir_gen(), |case: GirCase| {
        pass(&case);
    });
    assert!(report.passed(), "getty_ssc_irq property failed:\n{report}");
}

#[test]
fn gir_mutation_search_finds_the_witness() {
    let config = Config::default()
        .name("gir_mutation")
        .seed(0xA2_1273)
        .tests(40)
        .budget(Duration::from_secs(600))
        .timeout(Duration::from_secs(900))
        .failures(2)
        .no_regressions();
    let report = check(&config, gir_gen(), |case: GirCase| {
        let res = run_gir_clean(&case, true).expect("driver run");
        if !res.passed {
            let sig = res.failure_signature.clone().unwrap_or_else(|| "gir:unknown".into());
            ephyra::signature(sig.clone());
            panic!("mutation killed: {sig} ({res:?})");
        }
    });
    assert!(!report.passed(), "the mutation search must fail");
    let signatures: Vec<&str> = report.failures.iter().map(|f| f.signature.as_str()).collect();
    assert!(
        signatures.iter().any(|s| s.starts_with("gir:")),
        "witness signatures: {signatures:?}"
    );
}

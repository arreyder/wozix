//! A2-1261: ROCK Slice 34 `getty_service_irq` — the A2-1247/A2-1252 P6.17
//! contracts (`rc_getty_should_boot` tri-state machine gate, the
//! `ssc_net_holder()` process-name scan over the real `pg_name()`, and the
//! `SSC_CMD_IRQ_ON` ($09) interrupt-mode programming) against the real
//! guest-branch code and an independent Rust reference model.

use a2_ephyra_adapter::case::{
    GIA_CMDLINE_POOL, GIA_CMD_POOL, GIA_CONF_POOL, GiaCase, GiaInput, gia_gen,
};
use a2_ephyra_adapter::getty_service_irq::{
    GIA_IRQ_ON, GiaMut, cmd_pool, cmdline_pool, conf_pool, diff_report, gia_pins, gia_tree,
    pg_name_ref, ref_irq, run_gia, run_gia_clean,
};
use ephyra::{Config, Gen as _, check, check_mutator, check_shrinker};
use std::time::Duration;

fn boot(a: u8, b: u8, c: u8, d: u8) -> GiaInput {
    GiaInput { kind: 0, a, b, c, d }
}

fn holder(rows: [u8; 4]) -> GiaInput {
    GiaInput { kind: 1, a: rows[0], b: rows[1], c: rows[2], d: rows[3] }
}

fn irq(a: u8, b: u8, c: u8, d: u8) -> GiaInput {
    GiaInput { kind: 2, a, b, c, d }
}

fn case(inputs: Vec<GiaInput>) -> GiaCase {
    GiaCase { inputs }
}

fn pass(c: &GiaCase) {
    match run_gia(c, GiaMut::Clean) {
        Ok(r) => {
            if !r.passed {
                panic!(
                    "clean case failed: {r:?}\n{}",
                    diff_report(c).unwrap_or_default()
                );
            }
        }
        Err(e) => panic!("harness error: {e}"),
    }
}

#[test]
fn gia_pools_match_the_case_model() {
    assert_eq!(conf_pool().len(), GIA_CONF_POOL);
    assert_eq!(cmdline_pool().len(), GIA_CMDLINE_POOL);
    assert_eq!(cmd_pool().len(), GIA_CMD_POOL);
}

#[test]
fn gia_parity_pins() {
    // The getty machine gate: AUTO needs >= 8 banks and an SSC, netd-on
    // suppresses, YES drops the bank condition, NO never starts.
    for (a, b, c) in [
        (3u8, 8u8, 1u8),
        (3, 7, 1),
        (3, 8, 0),
        (0, 7, 1),
        (4, 4, 1),
        (5, 8, 1),
        (10, 8, 1),
        (11, 7, 1),
    ] {
        pass(&case(vec![boot(a, b, c, 0)]));
    }
    // The argv axis: GETTY_ARGS splitting, the pinned slot 2, the netd
    // marker (-t) and the getty/inetd argv shape in this revision.
    for a in 0..GIA_CONF_POOL as u8 {
        pass(&case(vec![boot(a, 8, 1, 0)]));
    }
    // Holder: every command string in the pool at every row kind.
    for idx in 0..GIA_CMD_POOL as u8 {
        pass(&case(vec![holder([(2 << 6) | idx, (1 << 6) | 0, (3 << 6) | 4, 0])]));
    }
    pass(&case(vec![holder([(2 << 6) | 1, (2 << 6) | 6, (2 << 6) | 10, (2 << 6) | 12])]));
    pass(&case(vec![holder([(1 << 6) | 0, (0 << 6) | 0, (3 << 6) | 0, (2 << 6) | 2])]));
    // IRQ: the constant and a spread of register/line/request bytes.
    for (a, b, c, d) in [
        (0u8, 0u8, 0u8, 0u8),
        (0x0B, 0x1E, 0, 0),
        (0x09, 0x00, 0x15, 0),
        (0xFF, 0xFF, 0xFF, 0xFF),
        (0x03, 0x9E, 0xC0, 0xFF),
    ] {
        pass(&case(vec![irq(a, b, c, d)]));
    }
    // The source pins: the guard, the getty programming site and the
    // A2-1252 removal of the polled constant.
    let tree = gia_tree().expect("tree");
    for (name, ok) in gia_pins(&tree) {
        assert!(ok, "pin {name} failed in {tree:?}");
    }
}

#[test]
fn gia_contract_pins() {
    // AUTO 8 banks + SSC at level 2: should_boot and the getty argv.
    let r = run_gia(&case(vec![boot(3, 8, 1, 0)]), GiaMut::Clean).expect("run");
    assert!(r.passed, "{r:?}");
    assert_eq!(r.dut[0].should_boot, 1, "{r:?}");
    assert_eq!(
        r.dut[0].boot,
        vec![
            vec!["/bin/vidmode", "vidmode", "80"],
            vec!["/bin/dmesg", "dmesg"],
            vec!["/bin/getty", "-s", "2", "9600", "8n1"],
        ],
        "{r:?}"
    );
    let getty = r.dut[0].argv.iter().find(|(n, _)| n == "getty").unwrap().1.clone();
    assert_eq!(getty, vec!["/bin/getty", "-s", "2", "9600", "8n1"], "{r:?}");
    // 7 banks: no getty, and the argv table is still complete
    let r = run_gia(&case(vec![boot(0, 7, 1, 0)]), GiaMut::Clean).expect("run");
    assert!(r.passed, "{r:?}");
    assert_eq!(r.dut[0].should_boot, 0, "{r:?}");
    assert!(!r.dut[0].boot.iter().any(|a| a[0] == "/bin/getty"), "{r:?}");
    // the netd spawn level is the cmdline level, the gate reads the default
    let r = run_gia(&case(vec![boot(1, 8, 1, 1)]), GiaMut::Clean).expect("run");
    assert!(r.passed, "{r:?}");
    assert_eq!(r.dut[0].should_boot, 0, "level-3 default keeps netd resolved: {r:?}");
    assert!(!r.dut[0].boot.iter().any(|a| a[0] == "/bin/netd"), "{r:?}");
    // holder: a tab separated command still matches by name
    let r = run_gia(&case(vec![holder([(2 << 6) | 4, 0, 0, 0])]), GiaMut::Clean).expect("run");
    assert!(r.passed, "{r:?}");
    assert_eq!(r.dut[0].holder, 100, "{r:?}");
    assert_eq!(r.dut[0].names[0], "netd", "{r:?}");
    // holder: a substring name is not a holder
    let r = run_gia(&case(vec![holder([(2 << 6) | 2, 0, 0, 0])]), GiaMut::Clean).expect("run");
    assert!(r.passed, "{r:?}");
    assert_eq!(r.dut[0].holder, 0, "{r:?}");
    // IRQ: the constant, the low bits and the polled input command
    let r = run_gia(&case(vec![irq(0x0B, 0x1E, 0, 0)]), GiaMut::Clean).expect("run");
    assert!(r.passed, "{r:?}");
    assert_eq!(r.dut[0].k, GIA_IRQ_ON, "{r:?}");
    assert_eq!(r.dut[0].i_cmd & 0x1F, GIA_IRQ_ON, "{r:?}");
    assert_eq!(r.dut[0].t_cmd & 0x1F, GIA_IRQ_ON, "IRD cleared: {r:?}");
    assert_eq!(ref_irq(0xFF, 0xFF, 0xFF, 0xFF).0, GIA_IRQ_ON);
    assert_eq!(pg_name_ref("/bin/netd\t-t"), "netd");
    assert_eq!(pg_name_ref("  /bin/netd"), "");
    assert_eq!(pg_name_ref("/bin/dir/netd"), "netd");
}

#[test]
fn gia_mutation_negative_controls() {
    let auto8 = case(vec![boot(3, 8, 1, 0)]);
    pass(&auto8);
    let expect = |c: &GiaCase, m: GiaMut, sig: &str| {
        let r = run_gia(c, m).expect("run");
        assert!(!r.passed, "{m:?} must fail: {r:?}");
        assert_eq!(r.failure_signature.as_deref(), Some(sig), "{m:?}: {r:?}");
    };
    // The getty gate terms
    expect(&case(vec![boot(0, 7, 1, 0)]), GiaMut::GettyMinBanks, "gia:getty");
    expect(&case(vec![boot(1, 8, 1, 0)]), GiaMut::GettyIgnoreNetd, "gia:getty");
    expect(&case(vec![boot(0, 7, 1, 0)]), GiaMut::GettyAutoNoBanks, "gia:getty");
    expect(&case(vec![boot(0, 8, 0, 0)]), GiaMut::GettyNoSsc, "gia:getty");
    expect(&case(vec![boot(0, 8, 0, 0)]), GiaMut::GettyRunlevel, "gia:getty");
    // The argv contract
    expect(&auto8, GiaMut::GettyArgsLump, "gia:argv");
    // The holder scan
    expect(&case(vec![holder([(2 << 6) | 1, 0, 0, 0])]), GiaMut::HolderDropPpp, "gia:holder");
    expect(&case(vec![holder([(1 << 6) | 0, (2 << 6) | 0, 0, 0])]), GiaMut::HolderUnused, "gia:holder");
    expect(&case(vec![holder([(2 << 6) | 7, 0, 0, 0])]), GiaMut::HolderSubstring, "gia:holder");
    expect(&case(vec![holder([(2 << 6) | 4, 0, 0, 0])]), GiaMut::PgTabStop, "gia:holder");
    expect(&case(vec![holder([(2 << 6) | 5, (2 << 6) | 0, 0, 0])]), GiaMut::PgFirstSlash, "gia:holder");
    // The IRQ programming
    expect(&case(vec![irq(0x00, 0x00, 0, 0)]), GiaMut::IrqOnPolled, "gia:irq");
    expect(&case(vec![irq(0x0B, 0x1E, 0, 0)]), GiaMut::SttyKeepsIrd, "gia:irq");
    expect(&case(vec![irq(0x00, 0x00, 0, 0)]), GiaMut::SttyDefaultZero, "gia:irq");
    // The clean replay is byte-identical for a mixed multi-input case
    let multi = case(vec![
        boot(3, 8, 1, 0),
        boot(0, 7, 1, 1),
        boot(5, 8, 1, 0),
        holder([(2 << 6) | 4, (2 << 6) | 1, (1 << 6) | 0, 0]),
        irq(0x0B, 0x1E, 0x44, 0xF0),
        irq(0xFF, 0xFF, 0xFF, 0xFF),
    ]);
    let r = run_gia(&multi, GiaMut::Clean).expect("run");
    assert!(r.passed && r.checks.replay, "{r:?}");
    assert_eq!(r.records, 6, "{r:?}");
}

#[test]
fn gia_shrink_candidates_are_bounded_and_smaller() {
    let c = case(vec![
        boot(3, 8, 1, 0),
        holder([(2 << 6) | 4, 0, 0, 0]),
        irq(0x0B, 0x1E, 0, 0),
        boot(0, 7, 1, 1),
    ]);
    let cands = ephyra::Gen::shrink_candidates(&gia_gen(), &c);
    assert!(!cands.is_empty() && cands.len() <= 64, "candidates {}", cands.len());
    for cand in &cands {
        assert!(cand.size() < c.size(), "candidate not smaller");
        assert!(cand.in_support(), "candidate out of support");
    }
}

#[test]
fn gia_shrinker_and_mutator_verified() {
    let config = Config::default()
        .seed(0xA2_1261)
        .tests(60)
        .budget(Duration::from_secs(120))
        .no_regressions();
    let shrunk = check_shrinker(
        &config.clone().name("gia_shrink"),
        gia_gen(),
        |c: &GiaCase| c.in_support(),
        |c: &GiaCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &config.clone().name("gia_mutate"),
        gia_gen(),
        |c: &GiaCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn gia_property() {
    let config = Config::default()
        .name("gia_cases")
        .seed(0xA2_1262)
        .tests(60)
        .budget(Duration::from_secs(600))
        .timeout(Duration::from_secs(900))
        .no_regressions();
    let report = check(&config, gia_gen(), |case: GiaCase| {
        pass(&case);
    });
    assert!(report.passed(), "getty_service_irq property failed:\n{report}");
}

#[test]
fn gia_mutation_search_finds_the_witness() {
    let config = Config::default()
        .name("gia_mutation")
        .seed(0xA2_1263)
        .tests(40)
        .budget(Duration::from_secs(600))
        .timeout(Duration::from_secs(900))
        .failures(2)
        .no_regressions();
    let report = check(&config, gia_gen(), |case: GiaCase| {
        let res = run_gia_clean(&case, true).expect("driver run");
        if !res.passed {
            let sig = res.failure_signature.clone().unwrap_or_else(|| "gia:unknown".into());
            ephyra::signature(sig.clone());
            panic!("mutation killed: {sig} ({res:?})");
        }
    });
    assert!(!report.passed(), "the mutation search must fail");
    let signatures: Vec<&str> = report.failures.iter().map(|f| f.signature.as_str()).collect();
    assert!(
        signatures.iter().any(|s| s.starts_with("gia:")),
        "expected a gia signature in {signatures:?}"
    );
}

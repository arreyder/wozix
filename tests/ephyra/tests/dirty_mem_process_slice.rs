//! A2-2202: ROCK slice `dirty_mem_process_contract` -- shared host/sim
//! contracts for recycled process banks, repeated execs and cross-process
//! memory isolation under 0x00/0xAA/0x55 dirty-fill poison.
use a2_ephyra_adapter::case::{
    DmpCase, DmpInput, dmp_gen, dmp_shrink_candidates,
};
use a2_ephyra_adapter::dirty_mem_process_contract::{
    DMP_MUTATIONS, DmpMut, DmpMutantAudit, dirty_mem_clean_shape, dirty_mem_contracts,
    dmp_audit_line, dmp_mutation_audit, dmp_witness_case, fill_name_to_byte, parse_hex_byte,
    run_dmp, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &DmpCase) {
    match run_dmp(c, DmpMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}

fn inp(kind: u8, fill: u8, marker: u8, aux: u8) -> DmpInput {
    DmpInput { kind, fill, marker, aux }
}

#[test]
fn contracts_parse_and_pin_sources() {
    let c = dirty_mem_contracts().expect("dirty-mem contracts must parse and validate");
    assert_eq!(c.schema, "a2-dirty-mem-contracts-v1");
    assert_eq!(c.task, "A2-2202");
    assert_eq!(c.base_task, "A2-2120");
    assert_eq!(c.poison_fills, ["0x00", "0xAA", "0x55"]);
    assert_eq!(c.recycled_bank.fixture, "/dp");
    assert_eq!(c.recycled_bank.noinit_bytes, 256);
    assert_eq!(c.recycled_bank.bss_bytes, 512);
    assert_eq!(c.cross_process_isolation.workers, 2);
    assert_eq!(c.cross_process_isolation.validate_loops, 128);
    assert_eq!(c.repeated_exec_green.programs, ["/bin/ls", "/bin/lsx"]);
    assert_eq!(c.repeated_exec_green.repetitions, 4);
    assert!(c.skip_policy.contains("SKIP never counts as PASS"));
    assert_eq!(fill_name_to_byte("0x00").unwrap(), 0x00);
    assert_eq!(fill_name_to_byte("0xAA").unwrap(), 0xAA);
    assert_eq!(fill_name_to_byte("0x55").unwrap(), 0x55);
    assert!(fill_name_to_byte("0xFF").is_err());
    assert_eq!(parse_hex_byte("AA").unwrap(), 0xAA);
    assert_eq!(parse_hex_byte("0x55").unwrap(), 0x55);
    assert!(parse_hex_byte("xyz").is_err());
    assert!(parse_hex_byte("").is_err());
}

#[test]
fn clean_shape_truth_table() {
    let shape = dirty_mem_clean_shape().expect("clean shape");
    assert_eq!(
        shape,
        "contracts[schema=a2-dirty-mem-contracts-v1 fills=0x00,0xAA,0x55 \
recycle(noinit=256 bss=512) iso(workers=2 loops=128) green=2x4] witness[inputs=12]"
    );
}

#[test]
fn truth_table_kills_every_family() {
    let kills = [
        (inp(1, 0xAA, 0x55, 0), DmpMut::ClearNoinitOnRecycle),
        (inp(0, 0xAA, 0x55, 0), DmpMut::ZeroNoinitOnBoot),
        (inp(1, 0xAA, 0x55, 0), DmpMut::SkipBssClear),
        (inp(3, 0x00, 0xAA, 0), DmpMut::ShareConcurrentBank),
        (inp(3, 0x00, 0xAA, 0), DmpMut::ParentAliasedWithChild),
        (inp(4, 0xAA, 0x55, 0), DmpMut::SkipCountsAsPass),
        (inp(1, 0xAA, 0x55, 0), DmpMut::StaleNoinitWrite),
        (inp(1, 0xAA, 0x55, 0), DmpMut::ReplaceMarkerWithFill),
    ];
    assert_eq!(kills.len(), DMP_MUTATIONS.len());
    for (case, m) in kills {
        let c = DmpCase { inputs: vec![case] };
        assert!(c.in_support());
        let r = run_dmp(&c, m).unwrap();
        assert!(!r.passed, "{} survived on kind {}", m.tag(), case.kind);
        assert!(
            r.failure_signature
                .as_deref()
                .unwrap_or("")
                .starts_with("dmp:line0:"),
            "missing model-line signature for {}: {:?}",
            m.tag(),
            r.failure_signature
        );
    }
}

#[test]
fn clean_witness_and_replay() {
    pass(&dmp_witness_case());
    let case = dmp_witness_case();
    assert!(case.in_support());
    let a = run_dmp(&case, DmpMut::Clean).unwrap();
    let b = run_dmp(&case, DmpMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
    // Missing prerequisites cleanly deny (contract holds); present allow.
    let missing = DmpCase { inputs: vec![inp(4, 0xAA, 0x55, 0)] };
    let present = DmpCase { inputs: vec![inp(4, 0xAA, 0x55, 1)] };
    pass(&missing);
    pass(&present);
    let bad = run_dmp(&present, DmpMut::SkipCountsAsPass).unwrap();
    assert!(bad.passed, "SkipCountsAsPass must not affect present prereq");
}

#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&dmp_witness_case());
    let audit = dmp_mutation_audit();
    assert_eq!(audit.len(), DMP_MUTATIONS.len());
    assert!(audit.len() >= 8);
    for a in &audit {
        eprintln!("{}", dmp_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(
            !a.killed_by.starts_with("build-error:"),
            "{}: {}",
            a.mutant,
            a.killed_by
        );
    }
    let path = a2_ephyra_adapter::tmp::track_path(
        std::env::temp_dir().join(format!("a2-dmp-audit-{}.json", std::process::id())),
    );
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<DmpMutantAudit> =
        serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default()
        .name("dmp_cases")
        .seed(0xA2_2202)
        .tests(24)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let report = check(&cfg, dmp_gen(), |case: DmpCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "dirty_mem_process_contract property failed:\n{report}");
    let base = Config::default()
        .seed(0xA2_2202)
        .tests(60)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("dmp_shrink"),
        dmp_gen(),
        |c: &DmpCase| c.in_support(),
        |c: &DmpCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("dmp_mutate"),
        dmp_gen(),
        |c: &DmpCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn shrink_candidates_are_bounded_and_smaller() {
    let c = DmpCase {
        inputs: vec![
            inp(2, 0xAA, 0x55, 3),
            inp(3, 0x55, 0xAA, 2),
            inp(4, 0xAA, 0x55, 1),
        ],
    };
    let cands = dmp_shrink_candidates(&c);
    assert!(
        !cands.is_empty() && cands.len() <= 24,
        "candidate count {} must be bounded",
        cands.len()
    );
    for cand in &cands {
        assert!(cand.size() < c.size(), "candidate not smaller");
        assert!(cand.in_support(), "candidate out of support");
    }
}

#[test]
fn every_scenario_kind_is_green_in_isolation() {
    let cases = [
        inp(0, 0x00, 0xAA, 0),
        inp(0, 0xAA, 0x55, 1),
        inp(0, 0x55, 0xAA, 2),
        inp(1, 0xAA, 0x55, 0),
        inp(1, 0x55, 0xAA, 1),
        inp(2, 0x00, 0x55, 2),
        inp(2, 0xAA, 0x55, 3),
        inp(3, 0x00, 0xAA, 0),
        inp(3, 0xAA, 0xAA, 0),
        inp(3, 0x55, 0x55, 0),
        inp(4, 0xAA, 0x55, 0),
        inp(4, 0xAA, 0x55, 1),
    ];
    for case in cases {
        let c = DmpCase { inputs: vec![case] };
        assert!(c.in_support());
        pass(&c);
    }
}

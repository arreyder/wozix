//! A2-1815: ROCK slice `hostname_woz0_and_uname_contract` -- see
//! src/hostname_woz0.rs.
use a2_ephyra_adapter::case::{HzcCase, HzcInput, hzc_gen};
use a2_ephyra_adapter::hostname_woz0::{
    HZC_MUTATIONS, HzcMut, HzcMutantAudit, hzc_audit_line, hzc_clean_shape, hzc_mutation_audit,
    hzc_pins, hzc_tree, hzc_witness_case, run_hzc, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &HzcCase) {
    match run_hzc(c, HzcMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> HzcInput { HzcInput { kind, p0, p1: 0, p2: 0, p3: 0 } }

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = hzc_tree().expect("pinned tree resolves");
    for (name, ok) in hzc_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}

#[test]
fn clean_shape_truth_table() {
    let shape = hzc_clean_shape().expect("clean shape");
    assert_eq!(shape,
        "core[max=63 lead=true trail=true cr=true fb=true] hosts[max=512 ip=true fqdn=true local=true] patch[len=true hi=true path=true build=true] card[file=true stage=true]");
    let tree = hzc_tree().expect("tree");
    assert_eq!(std::fs::read_to_string(tree.join("etc/hostname")).unwrap(), "a2e0\n");
    let hosts = std::fs::read_to_string(tree.join("etc/hosts")).unwrap();
    assert!(hosts.len() <= 512, "hosts {} > 512", hosts.len());
    assert!(hosts.contains("10.42.0.2   a2e0 a2e0.wozix.org apple2e"));
    let patch = std::fs::read_to_string(tree.join(
        "third_party/patches/maux/0035-A2-1805-uname-nodename-hostname.patch")).unwrap();
    assert!(patch.contains("cmp   #64") && patch.contains("cmp   #$8A"));
}

#[test]
fn uname_and_resolver_truth_table() {
    for (kind, p0, m) in [(0u8, 3u32, HzcMut::PatchLen), (0, 6, HzcMut::PatchHi),
                          (0, 0, HzcMut::PatchPath), (2, 0, HzcMut::HostsMax),
                          (2, 0, HzcMut::HostsIp), (2, 1, HzcMut::HostsFqdn),
                          (2, 3, HzcMut::HostsLocal), (4, 5, HzcMut::TrimCr),
                          (4, 2, HzcMut::Fallback), (1, 3, HzcMut::HnMax),
                          (1, 1, HzcMut::ValidLead), (1, 2, HzcMut::ValidTrail),
                          (6, 0, HzcMut::HostnameFile), (6, 0, HzcMut::ImageStage)] {
        let r = run_hzc(&HzcCase { inputs: vec![inp(kind, p0)] }, m).unwrap();
        assert!(!r.passed, "kind {kind}/{p0} survived {}", m.tag());
    }
}

#[test]
fn clean_witness_and_replay() {
    pass(&hzc_witness_case());
    let case = hzc_witness_case();
    assert!(case.in_support());
    let a = run_hzc(&case, HzcMut::Clean).unwrap();
    let b = run_hzc(&case, HzcMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&hzc_witness_case());
    let audit = hzc_mutation_audit();
    assert_eq!(audit.len(), HZC_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", hzc_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-hzc-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<HzcMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("hzc_cases").seed(0xA2_1815).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, hzc_gen(), |case: HzcCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "hostname_woz0 property failed:\n{report}");
    let base = Config::default().seed(0xA2_1815).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("hzc_shrink"), hzc_gen(), |c: &HzcCase| c.in_support(), |c: &HzcCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("hzc_mutate"), hzc_gen(), |c: &HzcCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        HzcCase { inputs: vec![inp(0, 0)] }, HzcCase { inputs: vec![inp(0, 3)] },
        HzcCase { inputs: vec![inp(0, 6)] }, HzcCase { inputs: vec![inp(1, 1)] },
        HzcCase { inputs: vec![inp(2, 0)] }, HzcCase { inputs: vec![inp(2, 2)] },
        HzcCase { inputs: vec![inp(3, 0)] }, HzcCase { inputs: vec![inp(4, 5)] },
        HzcCase { inputs: vec![inp(4, 2)] }, HzcCase { inputs: vec![inp(5, 0)] },
        HzcCase { inputs: vec![inp(6, 0)] }, HzcCase { inputs: vec![inp(6, 1)] },
    ];
    for case in cases { assert!(case.in_support()); pass(&case); }
}

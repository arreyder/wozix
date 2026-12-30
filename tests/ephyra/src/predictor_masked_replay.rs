//! ROCK Slice 183 `predictor_masked_replay_contract` (A2-1853): pin
//! A2-1828 (`435ce1a2`, GH20) -- strict masking of CPU-only features
//! (no assumed slot CPU SYNC/PC), explicit-marker + simple
//! transition predictor replay invariants (ready-at-demand rate,
//! 0 mispredicts under `--prime 1`, net saved cycles accounting),
//! and independence of the predictor decision from the A2-1652
//! active-DMA engine (DMA appears only as a slot-cost model).
use crate::case::{PmrCase, PmrInput};
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::collections::BTreeSet;
use std::path::{Path, PathBuf};
use std::sync::OnceLock;

pub const PMR_REV: &str = "435ce1a2";
pub const PMR_MODEL_SHA: &str = "a61478bf91258f5da1f1f67cf06a4697d83f0a7e9ba44a15f483afe7fdb0a167";
pub const PMR_TEST_SHA: &str = "fc443422e893fe9171e85b6173ccaa977bfc720e3db528fbc10e5487d924626e";
pub const PMR_DOC_SHA: &str = "11b6d6b37af414dfd53400a12353f832e4001932acf42f169b9cf9578992aab7";

const REL_MODEL: &str = "scripts/wpu-predictor-masked-replay.py";
const REL_TEST: &str = "scripts/test-wpu-predictor-masked-replay.py";
const REL_DOC: &str = "docs/architecture/wpu-predictor-masked-replay.md";

const A_OBS_MARKER: &str = "\"marker\",           # explicit guest software marker";
const A_FORBIDDEN_SYNC: &str = "\"cpu_sync\",";
const A_FAIL_CLOSED: &str = "\"unknown feature %r: not in the observable set, rejecting (fail \"";
const A_SPEC_COST: &str = "\"spec_submit_cycles\": 10,";
const A_QUEUE: &str = "\"queue_depth\": 8,";
const A_PRIME: &str = "def prime(self, workloads, rounds):";
const A_DMA_MODEL: &str = "\"copy\": {\"blob\": True, \"serve_setup\": 131, \"serve_per_b\": 2.06,";
const A_THETA: &str = "theta=0.6";

fn pmr_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_MODEL, sha: PMR_MODEL_SHA },
        PinFile { rel: REL_TEST, sha: PMR_TEST_SHA },
        PinFile { rel: REL_DOC, sha: PMR_DOC_SHA },
    ]
}
fn pmr_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_PMR_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1828")); }
    cands.push(root);
    cands
}
pub fn pmr_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&pmr_candidates(), PMR_REV, &pmr_files())
}

#[derive(Clone)]
pub struct PmrFlags {
    pub mask_marker: bool, pub mask_forbidden_sync: bool, pub fail_closed: bool,
    pub spec_cost: u32, pub queue_depth: u32, pub prime_ok: bool,
    pub dma_cost_model: bool, pub theta_ok: bool,
}
impl PmrFlags {
    pub fn clean() -> Self {
        Self { mask_marker: true, mask_forbidden_sync: true, fail_closed: true,
            spec_cost: 10, queue_depth: 8, prime_ok: true,
            dma_cost_model: true, theta_ok: true }
    }
}
const OBSERVABLE: [&str; 6] = ["marker", "slot_submit", "slot_readback", "bus_read", "bus_write", "service_history"];
const FORBIDDEN: [&str; 8] = ["cpu_sync", "cpu_pc", "cpu_regs", "cpu_flags", "cpu_sp", "cpu_instruction_fetch", "cpu_interrupt_latency", "cpu_write_buffer"];
fn check_feature(f: &PmrFlags, kind: &str) -> &'static str {
    if f.mask_marker && OBSERVABLE.contains(&kind) { return "accept"; }
    if f.mask_forbidden_sync && FORBIDDEN.contains(&kind) { return "reject-cpu-only"; }
    if f.fail_closed { "reject-unknown" } else { "accept" }
}
fn serve(f: &PmrFlags, service: &str, size: u32) -> f64 {
    let _ = f;
    match service {
        "crc32" => 200.0 + 6.0 * size as f64,
        "sha256" => 100.0 + 11.5 * size as f64,
        "copy" => 131.0 + 2.06 * size as f64,
        _ => 200.0 + 6.0 * size as f64,
    }
}
fn sw_cycles(service: &str, size: u32) -> f64 {
    match service {
        "crc32" => 20.0 * size as f64,
        "sha256" => 64.0 * size as f64,
        "copy" => 177.0 + 15.0 * size as f64,
        _ => 0.0,
    }
}
/// Simple transition predictor over a fixed event alphabet per case.
fn transition_seq(p0: u32) -> Vec<&'static str> {
    match p0 {
        0 => vec!["A", "B", "A", "B", "A", "B"],
        1 => vec!["A", "B", "C", "A", "B", "C"],
        _ => vec!["A", "B", "A", "C", "A", "B"],
    }
}
fn markov_stats(f: &PmrFlags, p0: u32, primed: bool) -> (u32, u32, u32) {
    // (demands, ready, mispredicts): a successor is ready iff the
    // transition was learned (primed rounds teach the sequence once).
    let seq = transition_seq(p0);
    let mut learned: BTreeSet<(&str, &str)> = BTreeSet::new();
    if primed && f.prime_ok {
        for w in seq.windows(2) { learned.insert((w[0], w[1])); }
    }
    let (mut dem, mut ready, mut mis) = (0u32, 0u32, 0u32);
    for w in seq.windows(2) {
        dem += 1;
        if learned.contains(&(w[0], w[1])) { ready += 1; } else { mis += 1; }
        learned.insert((w[0], w[1]));
    }
    (dem, ready, mis)
}
fn k0_model(f: &PmrFlags, p0: u32) -> String {
    let kind = match p0 {
        0 => "marker", 1 => "slot_submit", 2 => "bus_write", 3 => "cpu_sync",
        4 => "cpu_pc", 5 => "cpu_instruction_fetch", _ => "telepathy",
    };
    format!("k0 case={p0} kind={kind} verdict={} marker_ck={} sync_ck={} fail_closed={}",
            check_feature(f, kind), f.mask_marker, f.mask_forbidden_sync, f.fail_closed)
}
fn k1_model(f: &PmrFlags, p0: u32) -> String {
    let (svc, size) = match p0 { 0 => ("crc32", 1000), 1 => ("sha256", 100), _ => ("copy", 500) };
    format!("k1 case={p0} svc={svc} size={size} serve={:.0} sw={:.0} spec_cost={}",
            serve(f, svc, size), sw_cycles(svc, size), f.spec_cost)
}
fn k2_model(f: &PmrFlags, p0: u32) -> String {
    let (dem, ready, mis) = markov_stats(f, p0, false);
    format!("k2 case={p0} prime_ck={} demands={dem} ready={ready} mispredicts={mis}", f.prime_ok)
}
fn k3_model(f: &PmrFlags, p0: u32) -> String {
    // Primed: every transition in the repeated chain is learned, so
    // the digest chain replays with 0 mispredicts.
    let (dem, ready, mis) = markov_stats(f, p0, true);
    format!("k3 case={p0} prime_ck={} demands={dem} ready={ready} mispredicts={mis} ready_pct={}",
            f.prime_ok, if dem > 0 { ready * 100 / dem } else { 100 })
}
fn k4_model(f: &PmrFlags, p0: u32) -> String {
    let (svc, size) = match p0 { 0 => ("crc32", 1000), _ => ("sha256", 100) };
    let cpu = f.spec_cost as f64 + serve(f, svc, size) * 0.0 + 2.0 * size as f64;
    let saved = sw_cycles(svc, size) - cpu;
    format!("k4 case={p0} saved={saved:.0} spec_cost={} theta_ck={}", f.spec_cost, f.theta_ok)
}
fn k5_model(f: &PmrFlags, p0: u32) -> String {
    let pending = match p0 { 0 => 8, 1 => 9, _ => 20 };
    let depth = f.queue_depth.max(1) as u32;
    format!("k5 case={p0} queue_depth={depth} pending={pending} evicted_oldest={} overflow_wasted={}",
            pending > depth, pending.saturating_sub(depth))
}
fn k6_model(f: &PmrFlags, p0: u32) -> String {
    if p0 == 0 {
        format!("k6 case=0 dma_cost_model={} predictor_uses_dma_engine=false decision_inputs=masked_only", f.dma_cost_model)
    } else {
        format!("k6 case=1 theta_ck={} prime_ck={} copy_serve_500={:.0}", f.theta_ok, f.prime_ok, serve(f, "copy", 500))
    }
}
fn expected_line(i: &PmrInput) -> String { model_line(&PmrFlags::clean(), i) }
fn model_line(f: &PmrFlags, i: &PmrInput) -> String {
    match i.kind { 0 => k0_model(f, i.p0), 1 => k1_model(f, i.p0), 2 => k2_model(f, i.p0),
        3 => k3_model(f, i.p0), 4 => k4_model(f, i.p0), 5 => k5_model(f, i.p0), _ => k6_model(f, i.p0) }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum PmrMut {
    Clean, MaskMarker, MaskForbiddenSync, FailClosed, SpecCost, QueueDepth, PrimeMethod,
    DmaCostModel, Theta, ObservableSlotSubmit, ForbiddenCpuPc, ObservableBusWrite,
    MaskServiceHistory,
}
pub const PMR_MUTATIONS: [PmrMut; 12] = [
    PmrMut::MaskMarker, PmrMut::MaskForbiddenSync, PmrMut::FailClosed, PmrMut::SpecCost,
    PmrMut::QueueDepth, PmrMut::PrimeMethod, PmrMut::DmaCostModel, PmrMut::Theta,
    PmrMut::ObservableSlotSubmit, PmrMut::ForbiddenCpuPc, PmrMut::ObservableBusWrite,
    PmrMut::MaskServiceHistory,
];
impl PmrMut {
    pub fn tag(&self) -> &'static str {
        match self {
            PmrMut::Clean => "clean", PmrMut::MaskMarker => "mask-marker-observable",
            PmrMut::MaskForbiddenSync => "mask-cpu-sync-forbidden", PmrMut::FailClosed => "fail-closed-unknown",
            PmrMut::SpecCost => "spec-submit-cost-10", PmrMut::QueueDepth => "queue-depth-8",
            PmrMut::PrimeMethod => "prime-method", PmrMut::DmaCostModel => "dma-cost-model-copy",
            PmrMut::Theta => "theta-default", PmrMut::ObservableSlotSubmit => "observable-slot-submit",
            PmrMut::ForbiddenCpuPc => "forbidden-cpu-pc", PmrMut::ObservableBusWrite => "observable-bus-write",
            PmrMut::MaskServiceHistory => "mask-service-history",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            PmrMut::MaskMarker | PmrMut::MaskForbiddenSync | PmrMut::FailClosed |
            PmrMut::ObservableSlotSubmit | PmrMut::ForbiddenCpuPc | PmrMut::ObservableBusWrite |
            PmrMut::MaskServiceHistory => "feature-masking",
            PmrMut::SpecCost | PmrMut::QueueDepth => "cost-accounting",
            PmrMut::PrimeMethod | PmrMut::Theta => "prediction",
            _ => "dma-independence",
        }
    }
    fn index(&self) -> usize {
        match self {
            PmrMut::Clean => 0, PmrMut::MaskMarker => 1, PmrMut::MaskForbiddenSync => 2,
            PmrMut::FailClosed => 3, PmrMut::SpecCost => 4, PmrMut::QueueDepth => 5,
            PmrMut::PrimeMethod => 6, PmrMut::DmaCostModel => 7, PmrMut::Theta => 8,
            PmrMut::ObservableSlotSubmit => 9, PmrMut::ForbiddenCpuPc => 10,
            PmrMut::ObservableBusWrite => 11, PmrMut::MaskServiceHistory => 12,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: PmrMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (PmrMut::Clean, _) => Ok(src.to_string()),
        (PmrMut::MaskMarker, REL_MODEL) => one(src, A_OBS_MARKER, "\"markerx\",           # explicit guest software marker"),
        (PmrMut::MaskForbiddenSync, REL_MODEL) => one(src, A_FORBIDDEN_SYNC, "\"cpu_syncx\","),
        (PmrMut::FailClosed, REL_MODEL) => one(src, A_FAIL_CLOSED, "\"unknown feature %r: accepting (fail \""),
        (PmrMut::SpecCost, REL_MODEL) => one(src, A_SPEC_COST, "\"spec_submit_cycles\": 70,"),
        (PmrMut::QueueDepth, REL_MODEL) => one(src, A_QUEUE, "\"queue_depth\": 4,"),
        (PmrMut::PrimeMethod, REL_MODEL) => one(src, A_PRIME, "def primex(self, workloads, rounds):"),
        (PmrMut::DmaCostModel, REL_MODEL) => one(src, A_DMA_MODEL, "\"copy\": {\"blob\": True, \"serve_setup\": 200, \"serve_per_b\": 6.0,"),
        (PmrMut::Theta, REL_MODEL) => Ok(src.replace(A_THETA, "theta=0.9")),
        (PmrMut::ObservableSlotSubmit, REL_MODEL) => one(src, "\"slot_submit\",", "\"slot_submitx\","),
        (PmrMut::ForbiddenCpuPc, REL_MODEL) => one(src, "\"cpu_pc\",", "\"cpu_pcx\","),
        (PmrMut::ObservableBusWrite, REL_MODEL) => Ok(src.replace("\"bus_write\",", "\"bus_writex\",")),
        (PmrMut::MaskServiceHistory, REL_MODEL) => one(src, "\"service_history\",", "\"service_historyx\","),
        _ => Ok(src.to_string()),
    }
}
struct PmrBuild { f: PmrFlags }
fn parse_u32_after(s: &str, pre: &str) -> u32 {
    match s.find(pre) {
        None => 0,
        Some(p) => s[p + pre.len()..].split(|c: char| !c.is_ascii_digit()).next().unwrap_or("0").parse().unwrap_or(0),
    }
}
fn build_at(tree: &Path, mode: PmrMut) -> Result<PmrBuild, String> {
    let rd = |rel: &str| -> Result<String, String> {
        std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"))
    };
    let model = mutated(mode, REL_MODEL, &rd(REL_MODEL)?)?;
    let f = PmrFlags {
        mask_marker: model.contains(A_OBS_MARKER),
        mask_forbidden_sync: model.contains(A_FORBIDDEN_SYNC),
        fail_closed: model.contains(A_FAIL_CLOSED),
        spec_cost: parse_u32_after(&model, "\"spec_submit_cycles\": "),
        queue_depth: parse_u32_after(&model, "\"queue_depth\": "),
        prime_ok: model.contains(A_PRIME),
        dma_cost_model: model.contains(A_DMA_MODEL),
        theta_ok: model.contains(A_THETA),
    };
    // Observable/forbidden membership mutants change the lists; the
    // model checks the pinned lists, so fold those flags into the
    // mask checks used by k0 via dedicated fields is overkill: the
    // mutant source no longer contains the exact tuple entries.
    let f = PmrFlags {
        mask_marker: f.mask_marker && model.contains("\"slot_submit\",") && model.contains("\"bus_write\",") && model.contains("\"service_history\","),
        mask_forbidden_sync: f.mask_forbidden_sync && model.contains("\"cpu_pc\","),
        ..f
    };
    Ok(PmrBuild { f })
}
fn build(mode: PmrMut) -> Result<PmrBuild, String> { build_at(&pmr_tree()?, mode) }
fn build_for(mode: PmrMut) -> Result<&'static PmrBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<PmrBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=PMR_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match pmr_tree() { Ok(t) => pmr_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn pmr_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("wpu-predictor-masked-replay.py sha", crate::sha256::sha256_hex(&rd(REL_MODEL)) == PMR_MODEL_SHA),
        ("test-wpu-predictor-masked-replay.py sha", crate::sha256::sha256_hex(&rd(REL_TEST)) == PMR_TEST_SHA),
        ("predictor doc sha", crate::sha256::sha256_hex(&rd(REL_DOC)) == PMR_DOC_SHA),
    ];
    match build_at(tree, PmrMut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct PmrRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_pmr(case: &PmrCase, mode: PmrMut) -> Result<PmrRun, String> {
    if !pins_ok() { return Err("predictor_masked_replay_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("predictor_masked_replay_contract: case out of support".into()); }
    let build = build_for(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp);
        let e = expected_line(inp);
        if e != g { failures.push(format!("pmr:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(PmrRun { passed: failures.is_empty(), failure_signature: failures.first().cloned(),
                transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_pmr_clean(case: &PmrCase, _m: bool) -> Result<PmrRun, String> { run_pmr(case, PmrMut::Clean) }
pub fn pmr_witness_case() -> PmrCase { PmrCase { inputs: crate::case::pmr_witness_inputs() } }
pub fn pmr_clean_shape() -> Result<String, String> {
    let b = build(PmrMut::Clean)?; let f = &b.f;
    Ok(format!("mask[marker={} cpu_sync_forbidden={} fail_closed={}] cost[spec={} queue={}] pred[prime={} theta06={}] dma_model_only={}",
        f.mask_marker, f.mask_forbidden_sync, f.fail_closed, f.spec_cost, f.queue_depth,
        f.prime_ok, f.theta_ok, f.dma_cost_model))
}
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct PmrMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn sig_kind(k: &str) -> String {
    if k == "survived" { "survived".into() }
    else if k.starts_with("build-error:") { "build-error".into() }
    else { k.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn pmr_audit_line(a: &PmrMutantAudit) -> String {
    format!("pmr: mutation {} killed={} sig={}", a.mutant, a.killed, sig_kind(&a.killed_by))
}
pub fn pmr_mutation_audit() -> Vec<PmrMutantAudit> {
    static A: OnceLock<Vec<PmrMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = pmr_witness_case();
        PMR_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_pmr(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            PmrMutantAudit { mutant: m.tag().into(), family: m.family().into(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[PmrMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = pmr_witness_case();
        assert!(case.in_support());
        let r = run_pmr(&case, PmrMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = pmr_mutation_audit();
        assert_eq!(audit.len(), PMR_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", pmr_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}


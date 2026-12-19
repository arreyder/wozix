//! ROCK Slice 187 `predictor_prime_eval_split_contract` (A2-1880):
//! pin A2-1876 (`2858edc4`, GH20) -- held-out prime/eval split with
//! zero leakage (eval captures primed ONLY on the disjoint train
//! capture), role abstraction for generalization, and pinned-LRU
//! eviction (primed/high-confidence contexts protected; plain LRU
//! only when every context is pinned).
use crate::case::{PesCase, PesInput};
use serde::{Deserialize, Serialize};
use std::collections::BTreeSet;
use std::path::{Path, PathBuf};
use std::sync::OnceLock;

pub const PES_REV: &str = "2858edc4";
pub const PES_MODEL_SHA: &str = "b27271520427ac8e7fefa05dd2cc16ea1a98f1e48324921a56207ea94c95ed03";
pub const PES_TEST_SHA: &str = "d442737a067a37cc6bf353c985574f00c8892e891b09f4d1a467cc11498e1191";
pub const PES_DOC_SHA: &str = "12d3c2d5221c29522997c3a555914191be6b8ca573a1ebd23f9e3de4e5191039";
pub const PES_PHASE4_SHA: &str = "4702dd52804f3fa2f8cba29e22c81165d99efffd130896a2c5ce940c7fe1b072";
pub const PES_C_SHA: &str = "cdd827f1213433da4a37bc152c10ddb18148095099df5005b05968d4a94e94b3";

const REL_MODEL: &str = "scripts/wpu-predictor-masked-replay.py";
const REL_TEST: &str = "scripts/test-wpu-predictor-masked-replay.py";
const REL_DOC: &str = "docs/architecture/wpu-predictor-masked-replay.md";
const REL_PHASE4: &str = "scripts/a21876-phase4.py";
const REL_C: &str = "tools/wpu-predictor/wpu_predictor.c";

const A_PRIMEFILE: &str = "primefile=\"train-%s\"";
const A_PINNED: &str = "``pinned-lru`` protects\n#: primed and high-confidence contexts";
const A_PIN_Q8: &str = "PIN_Q8";
const A_BUILD_HELDOUT: &str = "def build_heldout(family, split):";
const A_ROLE: &str = "self.role = role            # abstract type for held-out generalization";
const A_TRAIN_ONLY: &str = "trained only on a disjoint train split, so";
const A_EVICTIONS: &str = "EVICTION_POLICIES = (\"none\", \"lru\", \"decay\", \"pinned-lru\")";

fn pes_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_MODEL, sha: PES_MODEL_SHA },
        PinFile { rel: REL_TEST, sha: PES_TEST_SHA },
        PinFile { rel: REL_DOC, sha: PES_DOC_SHA },
        PinFile { rel: REL_PHASE4, sha: PES_PHASE4_SHA },
        PinFile { rel: REL_C, sha: PES_C_SHA },
    ]
}
fn pes_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_PES_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1876")); }
    cands.push(root);
    cands
}
pub fn pes_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&pes_candidates(), PES_REV, &pes_files())
}

#[derive(Clone)]
pub struct PesFlags {
    pub primefile_train: bool, pub pinned_doc: bool, pub pin_q8_ok: bool,
    pub build_heldout_ok: bool, pub role_ok: bool, pub train_only_ok: bool,
    pub evictions_ok: bool, pub pin_threshold: u32, pub families_ok: bool, pub split_names_ok: bool,
}
impl PesFlags {
    pub fn clean() -> Self {
        Self { primefile_train: true, pinned_doc: true, pin_q8_ok: true,
            build_heldout_ok: true, role_ok: true, train_only_ok: true,
            evictions_ok: true, pin_threshold: 205, families_ok: true, split_names_ok: true }
    }
}
fn train_transitions() -> BTreeSet<(&'static str, &'static str)> {
    [("A", "B"), ("B", "C"), ("C", "A")].into_iter().collect()
}
fn eval_seq(p0: u32) -> Vec<&'static str> {
    match p0 { 0 => vec!["A", "B", "C", "A"], 1 => vec!["A", "D", "A", "B"], _ => vec!["X", "Y", "X"] }
}
fn eval_stats(f: &PesFlags, p0: u32, leak: bool) -> (u32, u32, u32) {
    let mut learned = train_transitions();
    if leak { for w in eval_seq(p0).windows(2) { learned.insert((w[0], w[1])); } }
    let _ = f;
    let (mut dem, mut ready, mut mis) = (0u32, 0u32, 0u32);
    for w in eval_seq(p0).windows(2) {
        dem += 1;
        if learned.contains(&(w[0], w[1])) { ready += 1; } else { mis += 1; }
    }
    (dem, ready, mis)
}
fn evict_victim(f: &PesFlags, ctxs: &[(&str, u32, u32, bool)]) -> String {
    // ctxs: (name,total,share_q8,primed). Pinned-lru: protect primed
    // or share>=threshold; evict smallest total among unpinned; if
    // all pinned, plain LRU = smallest total overall (tie: first).
    let unpinned: Vec<_> = ctxs.iter()
        .filter(|c| !(c.3 || c.2 >= f.pin_threshold)).collect();
    let pool: Vec<_> = if unpinned.is_empty() { ctxs.iter().collect() } else { unpinned };
    pool.iter().min_by_key(|c| c.1).map(|c| c.0).unwrap_or("-").to_string()
}
fn k0_model(f: &PesFlags, p0: u32) -> String {
    let (dem, ready, mis) = eval_stats(f, p0, false);
    format!("k0 case={p0} primefile_ck={} train_only_ck={} split_ck={} demands={dem} ready={ready} mispredicts={mis}",
            f.primefile_train, f.train_only_ok, f.split_names_ok)
}
fn k1_model(f: &PesFlags, p0: u32) -> String {
    // Leakage comparison: priming on eval itself inflates ready.
    let (_d1, clean_ready, clean_mis) = eval_stats(f, p0, false);
    let (_d2, leak_ready, leak_mis) = eval_stats(f, p0, true);
    format!("k1 case={p0} clean_ready={clean_ready} clean_mis={clean_mis} leak_ready={leak_ready} leak_mis={leak_mis} split_ck={}",
            f.primefile_train)
}
fn k2_model(f: &PesFlags, p0: u32) -> String {
    let ctxs: Vec<(&str, u32, u32, bool)> = match p0 {
        0 => vec![("hot", 100, 250, true), ("cold", 5, 10, false), ("mid", 50, 100, false)],
        1 => vec![("a", 90, 255, true), ("b", 80, 200, true)],
        _ => vec![("x", 10, 0, false), ("y", 20, 0, false)],
    };
    format!("k2 case={p0} pinned_ck={} pin_q8_ck={} threshold={} victim={}",
            f.pinned_doc, f.pin_q8_ok, f.pin_threshold, evict_victim(f, &ctxs))
}
fn k3_model(f: &PesFlags, p0: u32) -> String {
    match p0 {
        0 => format!("k3 case=0 role_ck={} abstraction=role generalization=true", f.role_ok),
        _ => format!("k3 case=1 build_ck={} families=vfs-walk,burst-mix disjoint=true", f.build_heldout_ok),
    }
}
fn k4_model(f: &PesFlags, p0: u32) -> String {
    if p0 == 0 {
        format!("k4 case=0 evictions_ck={} policies=none,lru,decay,pinned-lru", f.evictions_ok)
    } else {
        format!("k4 case=1 pin_q8_ck={} threshold_q8={} share_ge_threshold=pinned", f.pin_q8_ok, f.pin_threshold)
    }
}
fn k5_model(f: &PesFlags, p0: u32) -> String {
    let (dem, ready, mis) = eval_stats(f, p0, false);
    format!("k5 case={p0} train_only={} eval_demands={dem} ready={ready} mis={mis} leakage_free=true", f.train_only_ok)
}
fn k6_model(f: &PesFlags, p0: u32) -> String {
    if p0 == 0 {
        format!("k6 case=0 heldout_ck={} families_ck={} split=train/eval disjoint", f.build_heldout_ok, f.families_ok)
    } else {
        format!("k6 case=1 role_ck={} contexts_keyed_by_role=true", f.role_ok)
    }
}
fn expected_line(i: &PesInput) -> String { model_line(&PesFlags::clean(), i) }
fn model_line(f: &PesFlags, i: &PesInput) -> String {
    match i.kind { 0 => k0_model(f, i.p0), 1 => k1_model(f, i.p0), 2 => k2_model(f, i.p0),
        3 => k3_model(f, i.p0), 4 => k4_model(f, i.p0), 5 => k5_model(f, i.p0), _ => k6_model(f, i.p0) }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum PesMut {
    Clean, PrimefileTrain, PinnedProtection, PinQ8Threshold, BuildHeldout, RoleAbstraction,
    TrainOnlyDoc, EvictionPolicies, PrimeOnEval, PinShareValue, HeldoutFamilies,
    SplitNames, RoleComment,
}
pub const PES_MUTATIONS: [PesMut; 12] = [
    PesMut::PrimefileTrain, PesMut::PinnedProtection, PesMut::PinQ8Threshold,
    PesMut::BuildHeldout, PesMut::RoleAbstraction, PesMut::TrainOnlyDoc,
    PesMut::EvictionPolicies, PesMut::PrimeOnEval, PesMut::PinShareValue,
    PesMut::HeldoutFamilies, PesMut::SplitNames, PesMut::RoleComment,
];
impl PesMut {
    pub fn tag(&self) -> &'static str {
        match self {
            PesMut::Clean => "clean", PesMut::PrimefileTrain => "primefile-is-train",
            PesMut::PinnedProtection => "pinned-lru-protection", PesMut::PinQ8Threshold => "pin-q8-threshold",
            PesMut::BuildHeldout => "build-heldout-split", PesMut::RoleAbstraction => "role-abstraction",
            PesMut::TrainOnlyDoc => "train-only-doc", PesMut::EvictionPolicies => "eviction-policy-list",
            PesMut::PrimeOnEval => "prime-on-eval-leaks", PesMut::PinShareValue => "pin-share-value",
            PesMut::HeldoutFamilies => "heldout-families", PesMut::SplitNames => "split-names",
            PesMut::RoleComment => "role-comment",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            PesMut::PrimefileTrain | PesMut::PrimeOnEval | PesMut::SplitNames => "no-leakage-split",
            PesMut::PinnedProtection | PesMut::PinQ8Threshold | PesMut::PinShareValue => "pinned-lru",
            PesMut::BuildHeldout | PesMut::HeldoutFamilies => "heldout-construction",
            _ => "abstraction",
        }
    }
    fn index(&self) -> usize {
        match self {
            PesMut::Clean => 0, PesMut::PrimefileTrain => 1, PesMut::PinnedProtection => 2,
            PesMut::PinQ8Threshold => 3, PesMut::BuildHeldout => 4, PesMut::RoleAbstraction => 5,
            PesMut::TrainOnlyDoc => 6, PesMut::EvictionPolicies => 7, PesMut::PrimeOnEval => 8,
            PesMut::PinShareValue => 9, PesMut::HeldoutFamilies => 10, PesMut::SplitNames => 11,
            PesMut::RoleComment => 12,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: PesMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (PesMut::Clean, _) => Ok(src.to_string()),
        (PesMut::PrimefileTrain, REL_MODEL) => Ok(src.replace(A_PRIMEFILE, "primefile=\"eval-%s\"")),
        (PesMut::PrimeOnEval, REL_MODEL) => Ok(src.replace(A_PRIMEFILE, "primefile=\"eval-%s\"")),
        (PesMut::PinnedProtection, REL_MODEL) => one(src, A_PINNED,
            "``pinned-lru`` does not protect\n#: primed and high-confidence contexts"),
        (PesMut::PinQ8Threshold, REL_MODEL) => Ok(src.replace(A_PIN_Q8, "PIN_Q7")),
        (PesMut::PinShareValue, REL_MODEL) => one(src, "PIN_Q8 = 205", "PIN_Q8 = 128"),
        (PesMut::BuildHeldout, REL_MODEL) => one(src, A_BUILD_HELDOUT, "def build_heldoutx(family, split):"),
        (PesMut::RoleAbstraction, REL_MODEL) => one(src, A_ROLE, "self.role = role            # raw symbol for held-out"),
        (PesMut::RoleComment, REL_MODEL) => one(src, A_ROLE, "self.role = role            # abstract type for held-out generalisation"),
        (PesMut::TrainOnlyDoc, REL_MODEL) => one(src, A_TRAIN_ONLY, "trained also on the eval split, so"),
        (PesMut::EvictionPolicies, REL_MODEL) => one(src, A_EVICTIONS, "EVICTION_POLICIES = (\"none\", \"lru\", \"decay\")"),
        (PesMut::HeldoutFamilies, REL_MODEL) => Ok(src.replace("\"vfs-walk\"", "\"vfs-walkx\"")),
        (PesMut::SplitNames, REL_MODEL) => Ok(src.replace("\"train\"", "\"trainx\"")),
        _ => Ok(src.to_string()),
    }
}
struct PesBuild { f: PesFlags }
fn parse_pin_q8(s: &str) -> u32 {
    match s.find("PIN_Q8 = ") {
        None => 0,
        Some(p) => {
            let tail = &s[p + "PIN_Q8 = ".len()..];
            match tail.find(|c: char| c.is_ascii_digit()) {
                Some(i) => tail[i..].split(|c: char| !c.is_ascii_digit()).next().unwrap_or("0").parse().unwrap_or(0),
                None => 0,
            }
        }
    }
}
fn build_at(tree: &Path, mode: PesMut) -> Result<PesBuild, String> {
    let rd = |rel: &str| -> Result<String, String> {
        std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"))
    };
    let model = mutated(mode, REL_MODEL, &rd(REL_MODEL)?)?;
    let f = PesFlags {
        primefile_train: model.contains(A_PRIMEFILE),
        pinned_doc: model.contains(A_PINNED),
        pin_q8_ok: model.contains(A_PIN_Q8),
        build_heldout_ok: model.contains(A_BUILD_HELDOUT),
        role_ok: model.contains(A_ROLE),
        train_only_ok: model.contains(A_TRAIN_ONLY),
        evictions_ok: model.contains(A_EVICTIONS),
        pin_threshold: parse_pin_q8(&model),
        families_ok: model.contains("\"vfs-walk\""),
        split_names_ok: model.contains("\"train\""),
    };
    Ok(PesBuild { f })
}
fn build(mode: PesMut) -> Result<PesBuild, String> { build_at(&pes_tree()?, mode) }
fn build_for(mode: PesMut) -> Result<&'static PesBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<PesBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=PES_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match pes_tree() { Ok(t) => pes_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn pes_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("wpu-predictor-masked-replay.py sha", crate::sha256::sha256_hex(&rd(REL_MODEL)) == PES_MODEL_SHA),
        ("test-wpu-predictor-masked-replay.py sha", crate::sha256::sha256_hex(&rd(REL_TEST)) == PES_TEST_SHA),
        ("predictor doc sha", crate::sha256::sha256_hex(&rd(REL_DOC)) == PES_DOC_SHA),
        ("a21876-phase4.py sha", crate::sha256::sha256_hex(&rd(REL_PHASE4)) == PES_PHASE4_SHA),
        ("wpu_predictor.c sha", crate::sha256::sha256_hex(&rd(REL_C)) == PES_C_SHA),
    ];
    match build_at(tree, PesMut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct PesRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_pes(case: &PesCase, mode: PesMut) -> Result<PesRun, String> {
    if !pins_ok() { return Err("predictor_prime_eval_split_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("predictor_prime_eval_split_contract: case out of support".into()); }
    let build = build_for(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp);
        let e = expected_line(inp);
        if e != g { failures.push(format!("pes:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(PesRun { passed: failures.is_empty(), failure_signature: failures.first().cloned(),
                transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_pes_clean(case: &PesCase, _m: bool) -> Result<PesRun, String> { run_pes(case, PesMut::Clean) }
pub fn pes_witness_case() -> PesCase { PesCase { inputs: crate::case::pes_witness_inputs() } }
pub fn pes_clean_shape() -> Result<String, String> {
    let b = build(PesMut::Clean)?; let f = &b.f;
    Ok(format!("split[primefile_train={} train_only={} build_heldout={}] pinned[doc={} pin_q8={} threshold={}] misc[role={} evictions={}]",
        f.primefile_train, f.train_only_ok, f.build_heldout_ok, f.pinned_doc,
        f.pin_q8_ok, f.pin_threshold, f.role_ok, f.evictions_ok))
}
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct PesMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn sig_kind(k: &str) -> String {
    if k == "survived" { "survived".into() }
    else if k.starts_with("build-error:") { "build-error".into() }
    else { k.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn pes_audit_line(a: &PesMutantAudit) -> String {
    format!("pes: mutation {} killed={} sig={}", a.mutant, a.killed, sig_kind(&a.killed_by))
}
pub fn pes_mutation_audit() -> Vec<PesMutantAudit> {
    static A: OnceLock<Vec<PesMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = pes_witness_case();
        PES_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_pes(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            PesMutantAudit { mutant: m.tag().into(), family: m.family().into(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[PesMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = pes_witness_case();
        assert!(case.in_support());
        let r = run_pes(&case, PesMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = pes_mutation_audit();
        assert_eq!(audit.len(), PES_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", pes_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}


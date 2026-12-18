//! ROCK Slice 179 `cogs_ab_scorer_manifest_contract` (A2-1843):
//! pin A2-1825 (`c9463979`, GH14) -- `bench-cogs-offload-ab.py`
//! required-case/mode manifest completeness tied to CLI options,
//! `@@AB-BEGIN`/`@@AB-END` block-marker validation, duplicate /
//! truncated / missing record rejection, independent known-SHA-256
//! digest checks, refusal rc+reason verification, and backend
//! provenance (card vs 65C02 fallback masquerade).
use crate::case::{AbmCase, AbmInput};
use serde::{Deserialize, Serialize};
use std::collections::BTreeSet;
use std::path::{Path, PathBuf};
use std::sync::OnceLock;

pub const ABM_REV: &str = "ae85af9e";
pub const ABM_BENCH_SHA: &str = "341765edfe74ecd9ff67fcf564fa183ee26a4b31afdc8d026b4526ee9ca72875";
pub const ABM_TEST_SHA: &str = "05f6ab94f78e0024bfc7fe04284e38b2e26ba1ee3625260f061ad2fe2147b2d3";
pub const ABM_GUEST_SHA: &str = "d25971b9ab3e91c287e3fd18ad083ffc135fb0d1e91c870634e0cd537b2dcd28";

const REL_BENCH: &str = "scripts/bench-cogs-offload-ab.py";
const REL_TEST: &str = "scripts/test-bench-cogs-offload-ab.py";
const REL_GUEST: &str = "scripts/cogs-ab-bench.msh";

const A_BASE: &str = "BASE_CASES = ('sha-motd', 'sha-big', 'rand')";
const A_REFUSE_ONLY: &str = "'cogsfetch-refuse': {'modes': ('off',),";
const A_DUP: &str = "'duplicate record %s %s (repeat %d)'";
const A_BEGIN: &str = "BEGIN = '@@AB-BEGIN'";
const A_END: &str = "END = '@@AB-END'";
const A_DIGEST_PATH: &str = "if m and m.group(2) == path:";
const A_DIGEST_CMP: &str = "elif m.verify_digest:";
const A_REFUSE_RC: &str = "if rec['rc'] != 1:";
const A_REFUSE_RE: &str = "r'WOZIX_NO_OFFLOAD'";
const A_FALLBACK_RE: &str = "r'no A2CoGS (?:card|clock)'";
const A_PROBE: &str = "if probe != 0:";
const A_CARD: &str = "if m.card == 'present' and state != 'present'";
const A_BLOCKS: &str = "if len(p.blocks) != m.repeats:";
const A_KNOWN: &str = "r'^[0-9a-fA-F]{64}$'";

fn abm_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_BENCH, sha: ABM_BENCH_SHA },
        PinFile { rel: REL_TEST, sha: ABM_TEST_SHA },
        PinFile { rel: REL_GUEST, sha: ABM_GUEST_SHA },
    ]
}
fn abm_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_ABM_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1825")); }
    cands.push(root);
    cands
}
pub fn abm_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&abm_candidates(), ABM_REV, &abm_files())
}

#[derive(Clone)]
pub struct AbmFlags {
    pub base_rand: bool, pub refuse_off_only: bool, pub dup_reject: bool,
    pub begin_ok: bool, pub end_ok: bool, pub digest_path_ok: bool,
    pub digest_cmp_ok: bool, pub refuse_rc_ok: bool, pub refuse_re_ok: bool,
    pub fallback_re_ok: bool, pub probe_gate_ok: bool, pub card_gate_ok: bool,
    pub block_count_ok: bool, pub known_hex_ok: bool,
}
impl AbmFlags {
    pub fn clean() -> Self {
        Self { base_rand: true, refuse_off_only: true, dup_reject: true,
            begin_ok: true, end_ok: true, digest_path_ok: true, digest_cmp_ok: true,
            refuse_rc_ok: true, refuse_re_ok: true, fallback_re_ok: true,
            probe_gate_ok: true, card_gate_ok: true, block_count_ok: true, known_hex_ok: true }
    }
}
fn required_list(f: &AbmFlags, p0: u32) -> Vec<String> {
    // p0: 0=default, 1=modes=on, 2=ab_host, 3=skip sha-big
    let mut cases: Vec<&str> = vec!["sha-motd", "sha-big"];
    if f.base_rand { cases.push("rand"); }
    if p0 == 2 { cases.push("host"); }
    if p0 == 3 { cases.retain(|c| *c != "sha-big"); }
    let modes: Vec<&str> = if p0 == 1 { vec!["on"] } else { vec!["on", "off"] };
    let mut out = Vec::new();
    for c in &cases { for m in &modes { out.push(format!("{c}:{m}")); } }
    if modes.contains(&"off") && f.refuse_off_only { out.push("cogsfetch-refuse:off".into()); }
    out
}
fn parse_status(f: &AbmFlags, p0: u32) -> &'static str {
    match p0 {
        0 => if f.dup_reject { "duplicate-rejected" } else { "duplicate-accepted" },
        1 => if f.end_ok { "truncated-rejected" } else { "truncated-accepted" },
        2 => if f.begin_ok { "begin-required" } else { "begin-optional" },
        _ => "missing-rejected",
    }
}
fn k0_model(f: &AbmFlags, p0: u32) -> String {
    let req = required_list(f, p0);
    format!("k0 case={p0} base_rand={} refuse_off_only={} n={} req=[{}]",
            f.base_rand, f.refuse_off_only, req.len(), req.join(","))
}
fn k1_model(f: &AbmFlags, p0: u32) -> String {
    format!("k1 case={p0} dup={} begin={} end={} blocks_ck={} status={}",
            f.dup_reject, f.begin_ok, f.end_ok, f.block_count_ok, parse_status(f, p0.min(3)))
}
fn k2_model(f: &AbmFlags, p0: u32) -> String {
    // digest lines: (path matches expected), (hex matches known), verify on/off
    let (path_ok, hex_ok, verify) = match p0 {
        0 => (true, true, true), 1 => (false, true, true),
        2 => (true, false, true), _ => (true, false, false),
    };
    let found = path_ok && f.digest_path_ok;
    let verdict = if !found { "no-digest-line" }
        else if !verify { "unverified-ok" }
        else if !(hex_ok && f.digest_cmp_ok) { "digest-mismatch" } else { "digest-ok" };
    format!("k2 case={p0} path_ck={} cmp_ck={} verify={verify} verdict={verdict}",
            f.digest_path_ok, f.digest_cmp_ok)
}
fn k3_model(f: &AbmFlags, p0: u32) -> String {
    let (rc, reason) = match p0 { 0 => (1, true), 1 => (0, true), _ => (1, false) };
    let rc_ok = if f.refuse_rc_ok { rc == 1 } else { rc == 1 || rc == 0 };
    let verdict = if !rc_ok { "refuse-rc-fail" }
        else if !reason && f.refuse_re_ok { "refuse-reason-fail" } else { "refuse-ok" };
    format!("k3 case={p0} rc_ck={} re_ck={} rc={rc} verdict={verdict}", f.refuse_rc_ok, f.refuse_re_ok)
}
fn k4_model(f: &AbmFlags, p0: u32) -> String {
    // backend_for(cogs-want): probe!=0 -> soft-fallback; fallback text -> soft-fallback (masquerade when probe==0)
    let (probe0, fb_text) = match p0 { 0 => (false, false), 1 => (true, true), _ => (true, false) };
    let back = if probe0 && fb_text && f.fallback_re_ok { "soft-fallback" }
        else if !probe0 && f.probe_gate_ok { "soft-fallback" } else { "cogs" };
    let masq = back == "soft-fallback" && probe0;
    format!("k4 case={p0} probe_ck={} fb_re_ck={} backend={back} masquerade_fail={masq}",
            f.probe_gate_ok, f.fallback_re_ok)
}
fn k5_model(f: &AbmFlags, p0: u32) -> String {
    let (card_decl, probe_state) = match p0 {
        0 => ("present", "absent"), 1 => ("none", "present"), _ => ("present", "present"),
    };
    let fail = f.card_gate_ok && ((card_decl == "present" && probe_state == "absent")
        || (card_decl == "none" && probe_state == "present"));
    format!("k5 case={p0} card_ck={} declared={card_decl} probe={probe_state} verdict={}",
            f.card_gate_ok, if fail { "fail" } else { "ok" })
}
fn k6_model(f: &AbmFlags, p0: u32) -> String {
    if p0 == 0 {
        format!("k6 case=0 blocks_ck={} repeats_blocks_must_match=true", f.block_count_ok)
    } else {
        format!("k6 case=1 known_hex_ck={} bad64hex=rejected", f.known_hex_ok)
    }
}
fn expected_line(i: &AbmInput) -> String { model_line(&AbmFlags::clean(), i) }
fn model_line(f: &AbmFlags, i: &AbmInput) -> String {
    match i.kind { 0 => k0_model(f, i.p0), 1 => k1_model(f, i.p0), 2 => k2_model(f, i.p0),
        3 => k3_model(f, i.p0), 4 => k4_model(f, i.p0), 5 => k5_model(f, i.p0), _ => k6_model(f, i.p0) }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum AbmMut {
    Clean, BaseRand, RefuseOffOnly, DupReject, BeginMarker, EndMarker, DigestPath,
    DigestCompare, RefuseRc, RefusePattern, FallbackPattern, ProbeGate, CardGate,
    BlockCount, KnownHex,
}
pub const ABM_MUTATIONS: [AbmMut; 14] = [
    AbmMut::BaseRand, AbmMut::RefuseOffOnly, AbmMut::DupReject, AbmMut::BeginMarker,
    AbmMut::DigestPath, AbmMut::DigestCompare, AbmMut::RefuseRc, AbmMut::RefusePattern,
    AbmMut::FallbackPattern, AbmMut::ProbeGate, AbmMut::CardGate, AbmMut::BlockCount,
    AbmMut::KnownHex, AbmMut::EndMarker,
];
impl AbmMut {
    pub fn tag(&self) -> &'static str {
        match self {
            AbmMut::Clean => "clean", AbmMut::BaseRand => "base-cases-rand",
            AbmMut::RefuseOffOnly => "cogsfetch-refuse-off-only", AbmMut::DupReject => "duplicate-reject",
            AbmMut::BeginMarker => "begin-marker", AbmMut::EndMarker => "end-marker",
            AbmMut::DigestPath => "digest-path-match", AbmMut::DigestCompare => "digest-compare",
            AbmMut::RefuseRc => "refuse-rc1", AbmMut::RefusePattern => "refuse-reason-pattern",
            AbmMut::FallbackPattern => "fallback-pattern", AbmMut::ProbeGate => "probe-gate",
            AbmMut::CardGate => "card-declaration-gate", AbmMut::BlockCount => "block-count-repeats",
            AbmMut::KnownHex => "known-sha-hex64",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            AbmMut::BaseRand | AbmMut::RefuseOffOnly => "manifest-completeness",
            AbmMut::DupReject | AbmMut::BeginMarker | AbmMut::EndMarker | AbmMut::BlockCount => "transcript-structure",
            AbmMut::DigestPath | AbmMut::DigestCompare | AbmMut::KnownHex => "digest-verification",
            AbmMut::RefuseRc | AbmMut::RefusePattern => "refusal-verification",
            _ => "provenance",
        }
    }
    fn index(&self) -> usize {
        match self {
            AbmMut::Clean => 0, AbmMut::BaseRand => 1, AbmMut::RefuseOffOnly => 2, AbmMut::DupReject => 3,
            AbmMut::BeginMarker => 4, AbmMut::EndMarker => 5, AbmMut::DigestPath => 6,
            AbmMut::DigestCompare => 7, AbmMut::RefuseRc => 8, AbmMut::RefusePattern => 9,
            AbmMut::FallbackPattern => 10, AbmMut::ProbeGate => 11, AbmMut::CardGate => 12,
            AbmMut::BlockCount => 13, AbmMut::KnownHex => 14,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: AbmMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (AbmMut::Clean, _) => Ok(src.to_string()),
        (AbmMut::BaseRand, REL_BENCH) => one(src, A_BASE, "BASE_CASES = ('sha-motd', 'sha-big')"),
        (AbmMut::RefuseOffOnly, REL_BENCH) => one(src, A_REFUSE_ONLY, "'cogsfetch-refuse': {'modes': ('on', 'off'),"),
        (AbmMut::DupReject, REL_BENCH) => one(src, A_DUP, "'duplicatex record %s %s (repeat %d)'"),
        (AbmMut::BeginMarker, REL_BENCH) => one(src, A_BEGIN, "BEGIN = '@@AB-BEGIX'"),
        (AbmMut::EndMarker, REL_BENCH) => one(src, A_END, "END = '@@AB-ENX'"),
        (AbmMut::DigestPath, REL_BENCH) => one(src, A_DIGEST_PATH, "if m and m.group(2) != path:"),
        (AbmMut::DigestCompare, REL_BENCH) => one(src, A_DIGEST_CMP, "elif False:"),
        (AbmMut::RefuseRc, REL_BENCH) => one(src, A_REFUSE_RC, "if rec['rc'] not in (0, 1):"),
        (AbmMut::RefusePattern, REL_BENCH) => one(src, A_REFUSE_RE, "r'WOZIX_NO_OFFLOAX'"),
        (AbmMut::FallbackPattern, REL_BENCH) => one(src, A_FALLBACK_RE, "r'no A2CoGX (?:card|clock)'"),
        (AbmMut::ProbeGate, REL_BENCH) => one(src, A_PROBE, "if probe == 0:"),
        (AbmMut::CardGate, REL_BENCH) => one(src, A_CARD, "if False and state != 'present'"),
        (AbmMut::BlockCount, REL_BENCH) => one(src, A_BLOCKS, "if False:"),
        (AbmMut::KnownHex, REL_BENCH) => one(src, A_KNOWN, "r'^[0-9a-fA-F]{32}$'"),
        _ => Ok(src.to_string()),
    }
}
struct AbmBuild { f: AbmFlags }
fn build_at(tree: &Path, mode: AbmMut) -> Result<AbmBuild, String> {
    let rd = |rel: &str| -> Result<String, String> {
        std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"))
    };
    let bench = mutated(mode, REL_BENCH, &rd(REL_BENCH)?)?;
    let f = AbmFlags {
        base_rand: bench.contains(A_BASE),
        refuse_off_only: bench.contains(A_REFUSE_ONLY),
        dup_reject: bench.contains(A_DUP),
        begin_ok: bench.contains(A_BEGIN),
        end_ok: bench.contains(A_END),
        digest_path_ok: bench.contains(A_DIGEST_PATH),
        digest_cmp_ok: bench.contains(A_DIGEST_CMP),
        refuse_rc_ok: bench.contains(A_REFUSE_RC),
        refuse_re_ok: bench.contains(A_REFUSE_RE),
        fallback_re_ok: bench.contains(A_FALLBACK_RE),
        probe_gate_ok: bench.contains(A_PROBE),
        card_gate_ok: bench.contains(A_CARD),
        block_count_ok: bench.contains(A_BLOCKS),
        known_hex_ok: bench.contains(A_KNOWN),
    };
    Ok(AbmBuild { f })
}
fn build(mode: AbmMut) -> Result<AbmBuild, String> { build_at(&abm_tree()?, mode) }
fn build_for(mode: AbmMut) -> Result<&'static AbmBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<AbmBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=ABM_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match abm_tree() { Ok(t) => abm_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn abm_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("bench-cogs-offload-ab.py sha", crate::sha256::sha256_hex(&rd(REL_BENCH)) == ABM_BENCH_SHA),
        ("test-bench-cogs-offload-ab.py sha", crate::sha256::sha256_hex(&rd(REL_TEST)) == ABM_TEST_SHA),
        ("cogs-ab-bench.msh sha", crate::sha256::sha256_hex(&rd(REL_GUEST)) == ABM_GUEST_SHA),
    ];
    match build_at(tree, AbmMut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct AbmRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_abm(case: &AbmCase, mode: AbmMut) -> Result<AbmRun, String> {
    if !pins_ok() { return Err("cogs_ab_scorer_manifest_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("cogs_ab_scorer_manifest_contract: case out of support".into()); }
    let build = build_for(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp);
        let e = expected_line(inp);
        if e != g { failures.push(format!("abm:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(AbmRun { passed: failures.is_empty(), failure_signature: failures.first().cloned(),
                transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_abm_clean(case: &AbmCase, _m: bool) -> Result<AbmRun, String> { run_abm(case, AbmMut::Clean) }
pub fn abm_witness_case() -> AbmCase { AbmCase { inputs: crate::case::abm_witness_inputs() } }
pub fn abm_clean_shape() -> Result<String, String> {
    let b = build(AbmMut::Clean)?; let f = &b.f;
    Ok(format!("manifest[base_rand={} refuse_off_only={}] structure[dup={} begin={} end={} blocks={}] digest[path={} cmp={} hex64={}] refusal[rc={} re={}] prov[fb_re={} probe={} card={}]",
        f.base_rand, f.refuse_off_only, f.dup_reject, f.begin_ok, f.end_ok, f.block_count_ok,
        f.digest_path_ok, f.digest_cmp_ok, f.known_hex_ok, f.refuse_rc_ok, f.refuse_re_ok,
        f.fallback_re_ok, f.probe_gate_ok, f.card_gate_ok))
}
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct AbmMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn sig_kind(k: &str) -> String {
    if k == "survived" { "survived".into() }
    else if k.starts_with("build-error:") { "build-error".into() }
    else { k.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn abm_audit_line(a: &AbmMutantAudit) -> String {
    format!("abm: mutation {} killed={} sig={}", a.mutant, a.killed, sig_kind(&a.killed_by))
}
pub fn abm_mutation_audit() -> Vec<AbmMutantAudit> {
    static A: OnceLock<Vec<AbmMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = abm_witness_case();
        ABM_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_abm(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            AbmMutantAudit { mutant: m.tag().into(), family: m.family().into(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[AbmMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = abm_witness_case();
        assert!(case.in_support());
        let r = run_abm(&case, AbmMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = abm_mutation_audit();
        assert_eq!(audit.len(), ABM_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", abm_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}


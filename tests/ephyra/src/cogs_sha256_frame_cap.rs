//! ROCK Slice 181 `cogs_sha256_frame_cap_contract` (A2-1849): pin
//! A2-1832 (`2b6367b1`, GH14) -- the HASH $30 one-shot frame cap
//! (2,045 B = 2,048 payload minus 3-byte algo+len header), the
//! `cogs_aq_submit` FRAME_MAX-3 bound that prevents the 3-byte
//! buffer overflow, zero-copy `cogs_aq_hash_frame`, the
//! `cogs_sha256_offer` reason ladder with clean 65C02 fallback, and
//! `WOZIX_OFFLOAD_TRACE=1` provenance (exact `backend=cogs` /
//! `backend=sw reason=...` lines, silence otherwise).
use crate::case::{CsfCase, CsfInput};
use serde::{Deserialize, Serialize};
use std::collections::BTreeSet;
use std::path::{Path, PathBuf};
use std::sync::OnceLock;

pub const CSF_REV: &str = "2b6367b1";
pub const CSF_SHA_C: &str = "2425c8d8ef8d07d1a9cad719c18c22672b8b29af7fa906eb3c69336ef3a8cf13";
pub const CSF_SHA_H: &str = "ee570a54f26f89795a333d2691385cf000ac4489cd27415b01b0c056759f83b8";
pub const CSF_COGS_H: &str = "b5789fcaab186b41d97dc207af6f2ca3cae02774c9163ca442ce8eea52a45e1f";
pub const CSF_ASYNC_C: &str = "7349762bdb7feddda512bc0990511664c7e2a1ab632fbe4b3b35c5a0887e124e";
pub const CSF_HOST_TEST: &str = "e7cfc14f0db5b53023badffd5045cfafb73eac15c68255b4daa2ea16318b549c";
pub const CSF_PY_TEST: &str = "b1cfc1666e03e32e1840ed92f7722c774f1f8ca8043d640b06f90c71a07e4120";

const REL_SHA_C: &str = "sdk/maux/common/cogs_sha.c";
const REL_SHA_H: &str = "sdk/maux/include/cogs_sha.h";
const REL_COGS_H: &str = "sdk/maux/include/cogs.h";
const REL_ASYNC: &str = "sdk/maux/common/cogs_async.c";
const REL_HOST_TEST: &str = "sdk/maux/common/test/cogs_sha_host_test.c";
const REL_PY_TEST: &str = "scripts/test-cogs-sha.py";

const A_HASH_MAX: &str = "#define COGS_HASH_MAX       2045u";
const A_TX_MAX: &str = "#define COGS_TX_PAYLOAD_MAX 2048u";
const A_AQ_MAX: &str = "#define COGS_HASH_AQ_MAX    (COGS_AQ_FRAME_MAX - 3u)";
const A_SUBMIT_BOUND: &str = "if (len > COGS_AQ_FRAME_MAX - 3u || (len && !payload))";
const A_DISABLED: &str = "if (!maux_offload_enabled())";
const A_TOO_LARGE: &str = "else if (more || len > COGS_HASH_MAX)";
const A_BUSY: &str = "errno == EBUSY ? \"busy\" : \"no_card\"";
const A_TRACE_GATE: &str = "if (!v || v[0] != '1' || v[1] != '\\0')";
const A_TRACE_COGS: &str = "put(\": backend=cogs\\n\");";
const A_TRACE_SW: &str = "put(\": backend=sw reason=\");";
const A_ZERO_COPY: &str = "cogs_aq_submit_frame(aq, COGS_HASH_REPLY, frame, 3u + plen,";
const A_REASON_NULL: &str = "why = NULL;";

fn csf_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_SHA_C, sha: CSF_SHA_C },
        PinFile { rel: REL_SHA_H, sha: CSF_SHA_H },
        PinFile { rel: REL_COGS_H, sha: CSF_COGS_H },
        PinFile { rel: REL_ASYNC, sha: CSF_ASYNC_C },
        PinFile { rel: REL_HOST_TEST, sha: CSF_HOST_TEST },
        PinFile { rel: REL_PY_TEST, sha: CSF_PY_TEST },
    ]
}
fn csf_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_CSF_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1832")); }
    cands.push(root);
    cands
}
pub fn csf_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&csf_candidates(), CSF_REV, &csf_files())
}

#[derive(Clone)]
pub struct CsfFlags {
    pub hash_max: u32, pub tx_max: u32, pub aq_frame_max: u32, pub aq_max_derived: bool,
    pub submit_bound_ok: bool, pub disabled_ok: bool, pub too_large_ok: bool,
    pub busy_ok: bool, pub trace_gate_ok: bool, pub trace_cogs_ok: bool,
    pub trace_sw_ok: bool, pub zero_copy_ok: bool, pub reason_null_ok: bool,
}
impl CsfFlags {
    pub fn clean() -> Self {
        Self { hash_max: 2045, tx_max: 2048, aq_frame_max: 1040, aq_max_derived: true,
            submit_bound_ok: true, disabled_ok: true, too_large_ok: true,
            busy_ok: true, trace_gate_ok: true, trace_cogs_ok: true,
            trace_sw_ok: true, zero_copy_ok: true, reason_null_ok: true }
    }
}
fn aq_max(f: &CsfFlags) -> u32 {
    if f.aq_max_derived { f.aq_frame_max - 3 } else { f.aq_frame_max }
}
fn offer(f: &CsfFlags, len: u32, more: bool, enabled: bool, card: u8) -> &'static str {
    // card: 0 ok, 1 no_card, 2 busy, 3 card_error
    if f.disabled_ok && !enabled { return "offload_disabled"; }
    if !f.disabled_ok && !enabled { return "card_error"; }
    let too_large = if f.too_large_ok { more || len > f.hash_max } else { more && len > f.hash_max };
    if too_large { return "too_large"; }
    match card {
        1 => if f.busy_ok { "no_card" } else { "busy" },
        2 => if f.busy_ok { "busy" } else { "no_card" },
        3 => "card_error",
        _ => if f.reason_null_ok { "ok" } else { "card_error" },
    }
}
fn trace_line(f: &CsfFlags, env: Option<&str>, reason: Option<&str>) -> String {
    let on = f.trace_gate_ok && env == Some("1") || (!f.trace_gate_ok && env == Some("0"));
    if !on { return String::new(); }
    match reason {
        None => if f.trace_cogs_ok { "sha256sum: f: backend=cogs".into() } else { "sha256sum: f: backend=sw".into() },
        Some(r) => if f.trace_sw_ok { format!("sha256sum: f: backend=sw reason={r}") } else { "sha256sum: f: backend=cogs".into() },
    }
}
fn k0_model(f: &CsfFlags, p0: u32) -> String {
    let len = match p0 { 0 => 0, 1 => 1037, 2 => 1038, 3 => 2045, 4 => 2046, _ => 46000 };
    let aq = aq_max(f);
    format!("k0 case={p0} len={len} aq_bound={aq} submit_ok={} hash_frame_ok={}",
            len <= aq, len <= f.hash_max)
}
fn k1_model(f: &CsfFlags, p0: u32) -> String {
    let (len, more, en, card) = match p0 {
        0 => (9999, true, false, 0), 1 => (9999, true, true, 0), 2 => (2046, false, true, 0),
        3 => (100, false, true, 1), 4 => (100, false, true, 2), 5 => (100, false, true, 3),
        _ => (2045, false, true, 0),
    };
    format!("k1 case={p0} disabled_ck={} large_ck={} busy_ck={} reason={}",
            f.disabled_ok, f.too_large_ok, f.busy_ok, offer(f, len, more, en, card))
}
fn k2_model(f: &CsfFlags, p0: u32) -> String {
    let env = match p0 { 0 => None, 1 => Some("1"), 2 => Some("0"), 3 => Some("10"), _ => Some("1x") };
    let line = trace_line(f, env, None);
    format!("k2 case={p0} gate_ck={} env={:?} output_len={}", f.trace_gate_ok, env, line.len())
}
fn k3_model(f: &CsfFlags, p0: u32) -> String {
    let reason = match p0 { 0 => None, 1 => Some("too_large"), _ => Some("no_card") };
    let line = trace_line(f, Some("1"), reason);
    format!("k3 case={p0} cogs_ck={} sw_ck={} line=[{line}]", f.trace_cogs_ok, f.trace_sw_ok)
}
fn k4_model(f: &CsfFlags, p0: u32) -> String {
    let len = match p0 { 0 => 2045, 1 => 2046, _ => 1037 };
    let payload = 3 + len;
    format!("k4 case={p0} len={len} payload={payload} tx_max={} hash_max={} fits={} relation_ok={}",
            f.tx_max, f.hash_max, payload <= f.tx_max, f.hash_max + 3 == f.tx_max)
}
fn k5_model(f: &CsfFlags, p0: u32) -> String {
    if p0 == 0 {
        format!("k5 case=0 zero_copy={} source=caller_buffer copies=0", f.zero_copy_ok)
    } else {
        format!("k5 case=1 submit_bound={} aq_max={} overflow_3b=false", f.submit_bound_ok, aq_max(f))
    }
}
fn k6_model(f: &CsfFlags, p0: u32) -> String {
    if p0 == 0 {
        format!("k6 case=0 aq_derived={} aq_frame_max={} aq_max={}", f.aq_max_derived, f.aq_frame_max, aq_max(f))
    } else {
        format!("k6 case=1 reason_null_ck={} ok_reason=null", f.reason_null_ok)
    }
}
fn expected_line(i: &CsfInput) -> String { model_line(&CsfFlags::clean(), i) }
fn model_line(f: &CsfFlags, i: &CsfInput) -> String {
    match i.kind { 0 => k0_model(f, i.p0), 1 => k1_model(f, i.p0), 2 => k2_model(f, i.p0),
        3 => k3_model(f, i.p0), 4 => k4_model(f, i.p0), 5 => k5_model(f, i.p0), _ => k6_model(f, i.p0) }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum CsfMut {
    Clean, HashMax, TxMax, AqMaxDerived, SubmitBound, OfferDisabled, OfferTooLarge,
    BusySwap, TraceGate, TraceCogsLine, TraceSwLine, ZeroCopy, ReasonNull, FrameMax,
}
pub const CSF_MUTATIONS: [CsfMut; 13] = [
    CsfMut::HashMax, CsfMut::TxMax, CsfMut::AqMaxDerived, CsfMut::SubmitBound,
    CsfMut::OfferDisabled, CsfMut::OfferTooLarge, CsfMut::BusySwap, CsfMut::TraceGate,
    CsfMut::TraceCogsLine, CsfMut::TraceSwLine, CsfMut::ZeroCopy, CsfMut::ReasonNull,
    CsfMut::FrameMax,
];
impl CsfMut {
    pub fn tag(&self) -> &'static str {
        match self {
            CsfMut::Clean => "clean", CsfMut::HashMax => "hash-max-2046",
            CsfMut::TxMax => "tx-payload-max-2047", CsfMut::AqMaxDerived => "aq-max-not-derived",
            CsfMut::SubmitBound => "submit-bound", CsfMut::OfferDisabled => "offer-disabled-first",
            CsfMut::OfferTooLarge => "offer-too-large", CsfMut::BusySwap => "busy-no-card-swap",
            CsfMut::TraceGate => "trace-env-gate", CsfMut::TraceCogsLine => "trace-cogs-line",
            CsfMut::TraceSwLine => "trace-sw-line", CsfMut::ZeroCopy => "zero-copy-frame",
            CsfMut::ReasonNull => "success-reason-null", CsfMut::FrameMax => "aq-frame-max",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            CsfMut::HashMax | CsfMut::TxMax | CsfMut::AqMaxDerived | CsfMut::FrameMax => "frame-cap",
            CsfMut::SubmitBound | CsfMut::ZeroCopy => "submit-framing",
            CsfMut::OfferDisabled | CsfMut::OfferTooLarge | CsfMut::BusySwap | CsfMut::ReasonNull => "offer-ladder",
            _ => "trace-provenance",
        }
    }
    fn index(&self) -> usize {
        match self {
            CsfMut::Clean => 0, CsfMut::HashMax => 1, CsfMut::TxMax => 2, CsfMut::AqMaxDerived => 3,
            CsfMut::SubmitBound => 4, CsfMut::OfferDisabled => 5, CsfMut::OfferTooLarge => 6,
            CsfMut::BusySwap => 7, CsfMut::TraceGate => 8, CsfMut::TraceCogsLine => 9,
            CsfMut::TraceSwLine => 10, CsfMut::ZeroCopy => 11, CsfMut::ReasonNull => 12,
            CsfMut::FrameMax => 13,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: CsfMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (CsfMut::Clean, _) => Ok(src.to_string()),
        (CsfMut::HashMax, REL_COGS_H) => one(src, A_HASH_MAX, "#define COGS_HASH_MAX       2046u"),
        (CsfMut::TxMax, REL_COGS_H) => one(src, A_TX_MAX, "#define COGS_TX_PAYLOAD_MAX 2047u"),
        (CsfMut::AqMaxDerived, REL_COGS_H) => one(src, A_AQ_MAX, "#define COGS_HASH_AQ_MAX    (COGS_AQ_FRAME_MAX)"),
        (CsfMut::FrameMax, REL_COGS_H) => one(src, "#define COGS_AQ_FRAME_MAX 1040", "#define COGS_AQ_FRAME_MAX 1041"),
        (CsfMut::SubmitBound, REL_ASYNC) => one(src, A_SUBMIT_BOUND, "if (len > COGS_AQ_FRAME_MAX || (len && !payload))"),
        (CsfMut::OfferDisabled, REL_SHA_C) => one(src, A_DISABLED, "if (maux_offload_enabled())"),
        (CsfMut::OfferTooLarge, REL_SHA_C) => one(src, A_TOO_LARGE, "else if (more && len > COGS_HASH_MAX)"),
        (CsfMut::BusySwap, REL_SHA_C) => one(src, A_BUSY, "errno == EBUSY ? \"no_card\" : \"busy\""),
        (CsfMut::TraceGate, REL_SHA_C) => one(src, A_TRACE_GATE, "if (!v || v[0] != '0' || v[1] != '\\0')"),
        (CsfMut::TraceCogsLine, REL_SHA_C) => one(src, A_TRACE_COGS, "put(\": backend=sw\\n\");"),
        (CsfMut::TraceSwLine, REL_SHA_C) => one(src, A_TRACE_SW, "put(\": backend=cogs reason=\");"),
        (CsfMut::ZeroCopy, REL_ASYNC) => one(src, A_ZERO_COPY, "cogs_aq_submit_frame(aq, COGS_HASH_REPLY, aq->buf, 3u + plen,"),
        (CsfMut::ReasonNull, REL_SHA_C) => one(src, A_REASON_NULL, "why = \"card_error\";"),
        _ => Ok(src.to_string()),
    }
}
struct CsfBuild { f: CsfFlags }
fn parse_dec(s: &str, pre: &str) -> u32 {
    match s.find(pre) {
        None => 0,
        Some(p) => s[p + pre.len()..].split_whitespace().next().unwrap_or("0").trim_end_matches('u').parse().unwrap_or(0),
    }
}
fn build_at(tree: &Path, mode: CsfMut) -> Result<CsfBuild, String> {
    let rd = |rel: &str| -> Result<String, String> {
        std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"))
    };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let cogsh = src(REL_COGS_H)?; let shac = src(REL_SHA_C)?; let asyncc = src(REL_ASYNC)?;
    let f = CsfFlags {
        hash_max: parse_dec(&cogsh, "#define COGS_HASH_MAX       "),
        tx_max: parse_dec(&cogsh, "#define COGS_TX_PAYLOAD_MAX "),
        aq_frame_max: parse_dec(&cogsh, "#define COGS_AQ_FRAME_MAX "),
        aq_max_derived: cogsh.contains(A_AQ_MAX),
        submit_bound_ok: asyncc.contains(A_SUBMIT_BOUND),
        disabled_ok: shac.contains(A_DISABLED),
        too_large_ok: shac.contains(A_TOO_LARGE),
        busy_ok: shac.contains(A_BUSY),
        trace_gate_ok: shac.contains(A_TRACE_GATE),
        trace_cogs_ok: shac.contains(A_TRACE_COGS),
        trace_sw_ok: shac.contains(A_TRACE_SW),
        zero_copy_ok: asyncc.contains(A_ZERO_COPY),
        reason_null_ok: shac.contains(A_REASON_NULL),
    };
    Ok(CsfBuild { f })
}
fn build(mode: CsfMut) -> Result<CsfBuild, String> { build_at(&csf_tree()?, mode) }
fn build_for(mode: CsfMut) -> Result<&'static CsfBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<CsfBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=CSF_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match csf_tree() { Ok(t) => csf_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn csf_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("cogs_sha.c sha", crate::sha256::sha256_hex(&rd(REL_SHA_C)) == CSF_SHA_C),
        ("cogs_sha.h sha", crate::sha256::sha256_hex(&rd(REL_SHA_H)) == CSF_SHA_H),
        ("cogs.h sha", crate::sha256::sha256_hex(&rd(REL_COGS_H)) == CSF_COGS_H),
        ("cogs_async.c sha", crate::sha256::sha256_hex(&rd(REL_ASYNC)) == CSF_ASYNC_C),
        ("cogs_sha_host_test.c sha", crate::sha256::sha256_hex(&rd(REL_HOST_TEST)) == CSF_HOST_TEST),
        ("test-cogs-sha.py sha", crate::sha256::sha256_hex(&rd(REL_PY_TEST)) == CSF_PY_TEST),
    ];
    match build_at(tree, CsfMut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct CsfRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_csf(case: &CsfCase, mode: CsfMut) -> Result<CsfRun, String> {
    if !pins_ok() { return Err("cogs_sha256_frame_cap_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("cogs_sha256_frame_cap_contract: case out of support".into()); }
    let build = build_for(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp);
        let e = expected_line(inp);
        if e != g { failures.push(format!("csf:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(CsfRun { passed: failures.is_empty(), failure_signature: failures.first().cloned(),
                transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_csf_clean(case: &CsfCase, _m: bool) -> Result<CsfRun, String> { run_csf(case, CsfMut::Clean) }
pub fn csf_witness_case() -> CsfCase { CsfCase { inputs: crate::case::csf_witness_inputs() } }
pub fn csf_clean_shape() -> Result<String, String> {
    let b = build(CsfMut::Clean)?; let f = &b.f;
    Ok(format!("cap[hash_max={} tx_max={} aq_frame={} aq_derived={} submit_bound={}] offer[disabled={} too_large={} busy={} null_ok={}] trace[gate={} cogs={} sw={}] zerocopy={}",
        f.hash_max, f.tx_max, f.aq_frame_max, f.aq_max_derived, f.submit_bound_ok,
        f.disabled_ok, f.too_large_ok, f.busy_ok, f.reason_null_ok,
        f.trace_gate_ok, f.trace_cogs_ok, f.trace_sw_ok, f.zero_copy_ok))
}
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct CsfMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn sig_kind(k: &str) -> String {
    if k == "survived" { "survived".into() }
    else if k.starts_with("build-error:") { "build-error".into() }
    else { k.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn csf_audit_line(a: &CsfMutantAudit) -> String {
    format!("csf: mutation {} killed={} sig={}", a.mutant, a.killed, sig_kind(&a.killed_by))
}
pub fn csf_mutation_audit() -> Vec<CsfMutantAudit> {
    static A: OnceLock<Vec<CsfMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = csf_witness_case();
        CSF_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_csf(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            CsfMutantAudit { mutant: m.tag().into(), family: m.family().into(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[CsfMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = csf_witness_case();
        assert!(case.in_support());
        let r = run_csf(&case, CsfMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = csf_mutation_audit();
        assert_eq!(audit.len(), CSF_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", csf_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}


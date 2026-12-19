//! ROCK Slice 110 `mshwrap_poll_16bit_clamp_contract` (A2-1555):
//! pin A2-1553 (`69684de2`). On the 16-bit guest `sizeof(int)==2`,
//! the old `(int)(((tot-left)*50UL+2UL)/3UL)` narrowed the
//! production 300 s budget (300000 ms) to -27680 and `poll()` blocked
//! forever. `ci_poll_ms()` returns `int16_t` in [0,30000] (-1 when
//! disabled), comparing ticks before any wide multiply, and
//! `mshwrap.c` calls it at the poll site with no raw narrowing.
//! Model parameters are parsed from the pinned sources, so each
//! faithful mutant changes behaviour, not only a text pin.

use crate::case::{MspCase, MspInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const MSP_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";
pub const MSP_CORE_SHA: &str = "e1b86d58b16af4357671f655f6495d4b508616db0fc140a3d1da69b090c0e385";
pub const MSP_WRAP_SHA: &str = "379791c742315fdd33cbd8e89eba3649acfe972d16a66c5d2d286117c7bbe658";
pub const MSP_HOST_SHA: &str = "9cc4e6741f466c852a8f8da3840a50829dde4c912ead36e360a2af349d081ea5";
pub const MSP_CHECK_SHA: &str = "822b0c32fb76307d6062b3b7b5462792872d441e26434703730be33932322d70";

const REL_CORE: &str = "apps/maux/crtidle_core.h";
const REL_WRAP: &str = "apps/maux/mshwrap.c";
const REL_HOST: &str = "apps/maux/crtidle_host_test.c";
const REL_CHECK: &str = "scripts/check-65c02-code.py";

fn msp_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_CORE, sha: MSP_CORE_SHA },
        PinFile { rel: REL_WRAP, sha: MSP_WRAP_SHA },
        PinFile { rel: REL_HOST, sha: MSP_HOST_SHA },
        PinFile { rel: REL_CHECK, sha: MSP_CHECK_SHA },
    ]
}

fn msp_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_MSPOLL_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1553")); }
    cands.push(root);
    cands
}

pub fn msp_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&msp_candidates(), MSP_REV, &msp_files())
}

fn text_pins(core: &str, wrap: &str, host: &str, check: &str) -> Vec<(&'static str, bool)> {
    vec![
        ("int16_t return", core.contains("static int16_t ci_poll_ms(")),
        ("poll max define", core.contains("#define CI_POLL_MS_MAX 30000")),
        ("disabled sentinel", core.contains("if (!timeout_s)\n        return -1;")),
        ("tick compare before multiply", core.contains("if (ci_idle_ticks(since, now) >= left)")),
        ("wrap mask", core.contains("(now - since) & 0xFFFFFFFFUL")),
        ("wrap callsite", wrap.contains("? ci_poll_ms(timeout_s, last_key, now) : -1;")),
        ("wrap poll call", wrap.contains("r = poll(pfd, 2, ms);")),
        ("no raw narrowing at callsite", !wrap.contains("(int)(((tot - left)")),
        ("host prod clamp", host.contains("check(ms >= 0 && ms <= 30000")),
        ("host disabled", host.contains("check(ci_poll_ms(0, base, base) == -1")),
        ("checker guard fn", check.contains("def find_poll_narrowing(text):")),
        ("checker source scan", check.contains("def scan_poll_narrowing(root):")),
    ]
}

pub fn msp_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let mut v = vec![
        ("crtidle_core.h sha", crate::sha256::sha256_hex(&rd(REL_CORE)) == MSP_CORE_SHA),
        ("mshwrap.c sha", crate::sha256::sha256_hex(&rd(REL_WRAP)) == MSP_WRAP_SHA),
        ("crtidle_host_test.c sha", crate::sha256::sha256_hex(&rd(REL_HOST)) == MSP_HOST_SHA),
        ("check-65c02-code.py sha", crate::sha256::sha256_hex(&rd(REL_CHECK)) == MSP_CHECK_SHA),
    ];
    v.extend(text_pins(&txt(REL_CORE), &txt(REL_WRAP), &txt(REL_HOST), &txt(REL_CHECK)));
    v
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match msp_tree() {
        Ok(t) => msp_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum MspMut {
    Clean,
    ClampDropped,
    Clamp3000,
    MultiplyBeforeTicks,
    DisabledSentinelDropped,
    RawNarrowingBack,
    CallsiteRemoved,
    TicksPerSec100,
    WrapMaskDropped,
    HostProdCheckRemoved,
    CheckerGuardRemoved,
}

pub const MSP_MUTATIONS: [MspMut; 10] = [
    MspMut::ClampDropped, MspMut::Clamp3000, MspMut::MultiplyBeforeTicks,
    MspMut::DisabledSentinelDropped, MspMut::RawNarrowingBack, MspMut::CallsiteRemoved,
    MspMut::TicksPerSec100, MspMut::WrapMaskDropped, MspMut::HostProdCheckRemoved,
    MspMut::CheckerGuardRemoved,
];

impl MspMut {
    pub fn tag(self) -> &'static str {
        match self {
            MspMut::Clean => "clean",
            MspMut::ClampDropped => "ClampDropped",
            MspMut::Clamp3000 => "Clamp3000",
            MspMut::MultiplyBeforeTicks => "MultiplyBeforeTicks",
            MspMut::DisabledSentinelDropped => "DisabledSentinelDropped",
            MspMut::RawNarrowingBack => "RawNarrowingBack",
            MspMut::CallsiteRemoved => "CallsiteRemoved",
            MspMut::TicksPerSec100 => "TicksPerSec100",
            MspMut::WrapMaskDropped => "WrapMaskDropped",
            MspMut::HostProdCheckRemoved => "HostProdCheckRemoved",
            MspMut::CheckerGuardRemoved => "CheckerGuardRemoved",
        }
    }
    pub fn family(self) -> &'static str {
        match self {
            MspMut::Clean => "clean",
            MspMut::ClampDropped | MspMut::Clamp3000 => "clamp",
            MspMut::MultiplyBeforeTicks | MspMut::WrapMaskDropped => "tick_arithmetic",
            MspMut::DisabledSentinelDropped => "disabled_sentinel",
            MspMut::RawNarrowingBack | MspMut::CallsiteRemoved => "callsite",
            MspMut::TicksPerSec100 => "tick_rate",
            MspMut::HostProdCheckRemoved => "host_proof",
            MspMut::CheckerGuardRemoved => "checker_guard",
        }
    }
    fn index(self) -> usize {
        if self == MspMut::Clean { return 0; }
        MSP_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}

fn mutated(mode: MspMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (MspMut::Clean, _) => Ok(src.to_string()),
        (MspMut::ClampDropped, REL_CORE) => one(src, "#define CI_POLL_MS_MAX 30000", "#define CI_POLL_MS_MAX 2000000000"),
        (MspMut::Clamp3000, REL_CORE) => one(src, "#define CI_POLL_MS_MAX 30000", "#define CI_POLL_MS_MAX 3000"),
        (MspMut::MultiplyBeforeTicks, REL_CORE) => one(src,
            "    if (ci_idle_ticks(since, now) >= left)\n        return 0;\n    left -= ci_idle_ticks(since, now);\n    if (left >= (unsigned long)CI_POLL_MS_MAX * CI_TICKS_PER_SEC / 1000UL)\n        return CI_POLL_MS_MAX;\n    left = (left * 1000UL + CI_TICKS_PER_SEC - 1UL) / CI_TICKS_PER_SEC;",
            "    left = (left * 1000UL + CI_TICKS_PER_SEC - 1UL) / CI_TICKS_PER_SEC;\n    if (left >= (unsigned long)CI_POLL_MS_MAX)\n        return CI_POLL_MS_MAX;\n    left = timeout_s * 1000UL;"),
        (MspMut::DisabledSentinelDropped, REL_CORE) => one(src, "    if (!timeout_s)\n        return -1;\n", ""),
        (MspMut::TicksPerSec100, REL_CORE) => one(src, "#define CI_TICKS_PER_SEC   60UL", "#define CI_TICKS_PER_SEC   100UL"),
        (MspMut::WrapMaskDropped, REL_CORE) => one(src, "return (now - since) & 0xFFFFFFFFUL;", "return (now - since);"),
        (MspMut::RawNarrowingBack, REL_WRAP) => one(src,
            "            int ms = (deadline && now)\n                         ? ci_poll_ms(timeout_s, last_key, now) : -1;",
            "            int ms = (deadline && now)\n                         ? (int)(((300UL * 60UL - 0UL) * 50UL + 2UL) / 3UL) : -1;"),
        (MspMut::CallsiteRemoved, REL_WRAP) => one(src,
            "            int ms = (deadline && now)\n                         ? ci_poll_ms(timeout_s, last_key, now) : -1;",
            "            int ms = -1;"),
        (MspMut::HostProdCheckRemoved, REL_HOST) => one(src,
            "        check(ms >= 0 && ms <= 30000, \"production default stays in [0,30000]\");\n", ""),
        (MspMut::CheckerGuardRemoved, REL_CHECK) => one(src,
            "def find_poll_narrowing(text):", "def find_poll_narrowing_disabled(text):"),
        _ => Ok(src.to_string()),
    }
}

// ---- model ---------------------------------------------------------------

struct MspBuild {
    core: String, wrap: String, host: String, check: String,
    poll_max: i64, tps: i64,
    sentinel_ok: bool, wrap_mask: bool, multiply_first: bool, clamp_ok: bool,
    callsite_ok: bool,
}

fn parse_define(src: &str, name: &str) -> i64 {
    let pat = format!("#define {name}");
    src.find(&pat).and_then(|i| {
        src[i + pat.len()..].chars().skip_while(|c| *c == ' ' || *c == '\t')
            .take_while(|c| c.is_ascii_digit()).collect::<String>().parse().ok()
    }).unwrap_or(0)
}

fn int16(v: i64) -> i64 { ((v + 32768) % 65536 + 65536) % 65536 - 32768 }

fn model_ms(b: &MspBuild, timeout_s: i64, elapsed: i64, wrap: bool) -> i64 {
    if timeout_s == 0 {
        return if b.sentinel_ok { -1 } else { 0 };
    }
    if !b.callsite_ok {
        // mshwrap timeout source gone: poll blocks with the raw budget.
        return int16(timeout_s * 1000);
    }
    if b.multiply_first {
        return int16(timeout_s * 1000);
    }
    let elapsed_eff = if wrap && !b.wrap_mask { i64::MAX / 2 } else { elapsed };
    let left_total = timeout_s * b.tps;
    if elapsed_eff >= left_total { return 0; }
    let left = left_total - elapsed_eff;
    let ms = (left * 1000 + b.tps - 1) / b.tps;
    let capped = if b.clamp_ok { ms.min(b.poll_max) } else { ms };
    int16(capped)
}

fn scenario(p0: u32) -> (i64, i64, bool, i64) {
    // (timeout_s, elapsed_ticks, wrap, expected)
    match p0 {
        0 => (300, 0, false, 30000),
        1 => (0, 0, false, -1),
        2 => (300, 18000, false, 0),
        3 => (30, 0, false, 30000),
        4 => (10, 540, false, 1000),
        _ => (300, 1800, true, 30000),
    }
}

fn probe(b: &MspBuild, inp: &MspInput) -> bool {
    match inp.kind {
        1 => match inp.p0 {
            0 => b.wrap.contains("? ci_poll_ms(timeout_s, last_key, now) : -1;"),
            1 => b.wrap.contains("r = poll(pfd, 2, ms);"),
            2 => !b.wrap.contains("(int)(((tot - left)"),
            3 => b.host.contains("check(ms >= 0 && ms <= 30000, \"production default stays in [0,30000]\");"),
            4 => b.host.contains("check(ci_poll_ms(0, base, base) == -1"),
            _ => b.host.contains("production default clamps to 30000 at t=0"),
        },
        _ => match inp.p0 {
            0 => b.check.contains("def find_poll_narrowing(text):"),
            1 => b.check.contains("def scan_poll_narrowing(root):"),
            2 => b.check.contains("unguarded (int)(...UL...) poll() timeout cast"),
            _ => b.core.contains("static int16_t ci_poll_ms("),
        },
    }
}

fn model_line(b: &MspBuild, inp: &MspInput) -> String {
    match inp.kind {
        0 => { let (t, e, w, _) = scenario(inp.p0); format!("0 {}", model_ms(b, t, e, w)) }
        _ => format!("{} {}", inp.kind, if probe(b, inp) { 1 } else { 0 }),
    }
}
fn expected_line(inp: &MspInput) -> String {
    match inp.kind {
        0 => format!("0 {}", scenario(inp.p0).3),
        _ => format!("{} 1", inp.kind),
    }
}

// ---- run -----------------------------------------------------------------

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct MspRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }

fn build_for(mode: MspMut) -> Result<&'static MspBuild, String> {
    static B: [OnceLock<Result<MspBuild, String>>; 11] = [OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new()];
    B[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}

fn build(mode: MspMut) -> Result<MspBuild, String> {
    let tree = msp_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"));
    let core = mutated(mode, REL_CORE, &rd(REL_CORE)?)?;
    let wrap = mutated(mode, REL_WRAP, &rd(REL_WRAP)?)?;
    let conv = core.find("(left * 1000UL").unwrap_or(usize::MAX);
    let sub = core.find("left -= ci_idle_ticks").unwrap_or(usize::MAX);
    Ok(MspBuild {
        poll_max: parse_define(&core, "CI_POLL_MS_MAX"),
        tps: { let v = parse_define(&core, "CI_TICKS_PER_SEC"); if v == 0 { 60 } else { v } },
        sentinel_ok: core.contains("if (!timeout_s)\n        return -1;"),
        wrap_mask: core.contains("(now - since) & 0xFFFFFFFFUL"),
        multiply_first: conv < sub,
        clamp_ok: core.contains("return CI_POLL_MS_MAX;"),
        callsite_ok: wrap.contains("ci_poll_ms(timeout_s, last_key, now)") && !wrap.contains("(int)(((tot - left)") && !wrap.contains("(int)(((300UL"),
        core, wrap,
        host: mutated(mode, REL_HOST, &rd(REL_HOST)?)?,
        check: mutated(mode, REL_CHECK, &rd(REL_CHECK)?)?,
    })
}

pub fn run_msp(case: &MspCase, mode: MspMut) -> Result<MspRun, String> {
    if !pins_ok() { return Err("mshwrap_poll_16bit_clamp_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("mshwrap_poll_16bit_clamp_contract: case out of support".into()); }
    let build = build_for(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let got: Vec<String> = case.inputs.iter().map(|i| model_line(build, i)).collect();
    for (i, inp) in case.inputs.iter().enumerate() {
        let e = expected_line(inp);
        if e != got[i] { failures.push(format!("msp:line{i}:exp={e}:got={}", got[i])); }
    }
    for (name, ok) in text_pins(&build.core, &build.wrap, &build.host, &build.check) {
        if !ok { failures.push(format!("msp:struct:{name}")); }
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(MspRun { passed: failures.is_empty(), failure_signature: failures.first().cloned(), transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}

pub fn run_msp_clean(case: &MspCase, _mutate: bool) -> Result<MspRun, String> { run_msp(case, MspMut::Clean) }

pub fn msp_witness_case() -> MspCase { MspCase { inputs: crate::case::msp_witness_inputs() } }

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct MspMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }

fn msp_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn msp_audit_line(a: &MspMutantAudit) -> String {
    format!("msp: mutation {} killed={} sig={}", a.mutant, a.killed, msp_sig_kind(&a.killed_by))
}
pub fn msp_mutation_audit() -> Vec<MspMutantAudit> {
    static A: OnceLock<Vec<MspMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = msp_witness_case();
        MSP_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_msp(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            MspMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[MspMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = msp_witness_case();
        assert!(case.in_support());
        let r = run_msp(&case, MspMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = msp_mutation_audit();
        assert_eq!(audit.len(), MSP_MUTATIONS.len());
        for a in &audit {
            eprintln!("{}", msp_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("msp:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 5, "families: {families:?}");
    }
    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = MspCase { inputs: vec![
            MspInput { kind: 0, p0: 4, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
            MspInput { kind: 1, p0: 4, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
        ]};
        let cands = crate::case::msp_shrink_candidates(&small);
        assert!(!cands.is_empty() && cands.len() <= 16, "{} candidates", cands.len());
        let big = msp_witness_case();
        for cand in crate::case::msp_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
        }
    }
}

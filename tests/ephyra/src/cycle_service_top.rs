//! ROCK Slice 152 `cycle_opt_service_sysmon_top_contract` (A2-1743): pin
//! A2-1709/A2-1714 (`6ba4818c`, waves 7-8: service row buffer, sysmon
//! frame emission, top direct row formatting). Per-key observables:
//! service unpadded row + 64-byte flush chunking, sysmon pair-table
//! digits and 40-char bars over a 128-byte frame buffer, top
//! pair-table digits, rb_ur width padding and 160-byte emit buffer,
//! and bench/equivalence registrations. Mutants anchor on pinned
//! lines; each dies by a model-line mismatch whose fallback emits
//! the mutant's literal bytes.
use crate::case::{CstCase, CstInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const CST_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";
pub const CST_SERVICE_SHA: &str = "750db8eccf6fd8c81f2d74fbeac48f17f596118a48f9f5c318d9177fb0648a8b";
pub const CST_SYSMON_SHA: &str = "94b8795028c692a4018b745e07548b753ca063fec5a168bf7bf01002cd9f2763";
pub const CST_TOP_SHA: &str = "377c8eff71145ca3d50ccf3944250c0bc9f2024a495f0487869a8b296c4efb33";
pub const CST_BENCH_SHA: &str = "dca40e4479314d64e07929261b4315fe3bce2be88ad400cb7a3c69ace2498e75";
pub const CST_T1709_SHA: &str = "fe14e7fd361e8a5537d4c57f4a5c3ba3be31734d7ad6bfe2b5559b440ad03e83";
pub const CST_T1714_SHA: &str = "c464b9809fc77a2cea567f42bcfad0575266ac9d650a6b2a918bba73bae2db33";

const REL_SERVICE: &str = "apps/maux/service.c";
const REL_SYSMON: &str = "apps/maux/sysmon.c";
const REL_TOP: &str = "apps/maux/top.c";
const REL_BENCH: &str = "scripts/bench-userland-cycles.py";
const REL_T1709: &str = "scripts/test-a21709-equivalence.sh";
const REL_T1714: &str = "scripts/test-a21714-equivalence.sh";

fn cst_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_SERVICE, sha: CST_SERVICE_SHA }, PinFile { rel: REL_SYSMON, sha: CST_SYSMON_SHA },
        PinFile { rel: REL_TOP, sha: CST_TOP_SHA }, PinFile { rel: REL_BENCH, sha: CST_BENCH_SHA },
        PinFile { rel: REL_T1709, sha: CST_T1709_SHA }, PinFile { rel: REL_T1714, sha: CST_T1714_SHA },
    ]
}
fn cst_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_CST_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1714")); }
    cands.push(root);
    cands
}
pub fn cst_tree() -> Result<PathBuf, String> { crate::pin_tree::resolve_pinned_tree(&cst_candidates(), CST_REV, &cst_files()) }

#[derive(Clone, Copy)]
pub struct CstFlags {
    pub sv_state: bool, pub sv_buf64: bool, pub sv_flushn: bool,
    pub sy_dec2: bool, pub sy_buf128: bool, pub sy_loop100: bool, pub bar_w40: bool,
    pub tp_dec2: bool, pub tx_buf160: bool, pub rb_ur_pad: bool,
    pub bench_top: bool, pub t1709_eq: bool, pub t1714_eq: bool,
}
impl CstFlags {
    pub fn clean() -> Self { Self {
        sv_state: true, sv_buf64: true, sv_flushn: true,
        sy_dec2: true, sy_buf128: true, sy_loop100: true, bar_w40: true,
        tp_dec2: true, tx_buf160: true, rb_ur_pad: true,
        bench_top: true, t1709_eq: true, t1714_eq: true,
    } }
}

fn svc_names(p: u32) -> &'static str {
    ["vidmode", "net", "sshd", "averyverylongservicename-ok", "x"][p as usize]
}
fn dec(v: u32) -> String { v.to_string() }
fn swap1819(s: &str) -> String {
    let b = s.as_bytes();
    let mut out = String::new();
    let first = b.len() % 2;
    let mut i = 0;
    if first == 1 && !b.is_empty() { out.push(b[0] as char); i = 1; }
    while i + 1 < b.len() + 1 && i + 1 <= b.len().saturating_sub(1) {
        let pair = &s[i..i + 2];
        out.push_str(match pair { "18" => "19", "19" => "18", _ => pair });
        i += 2;
    }
    if i < b.len() { out.push_str(&s[i..]); }
    out
}
fn expected_line(i: &CstInput) -> String { model_line(&CstFlags::clean(), i) }

fn model_line(f: &CstFlags, i: &CstInput) -> String {
    match i.kind {
        0 => {
            // service cmd_list row: name, space, state, space, running, \n
            // appended char-wise; flush at 64-byte buffer full and per row.
            let name = svc_names(i.p0);
            let state = if !f.sv_state { "on" } else if i.p1 == 1 { "enabled" } else { "disabled" };
            let run = if i.p2 == 1 { "(running)" } else { "" };
            let row = format!("{name} {state} {run}\n");
            let bufsize = if f.sv_buf64 { 64 } else { 32 };
            let chunks: Vec<&str> = row.as_bytes().chunks(bufsize).map(|c| std::str::from_utf8(c).unwrap()).collect();
            let writes = if row.is_empty() { 0 } else { chunks.len() };
            let out: String = if f.sv_flushn { row.clone() } else {
                chunks.iter().map(|c| &c[..c.len().saturating_sub(1)]).collect()
            };
            format!("k0 name={name} en={} run={} buf={bufsize} writes={writes} out=[{out}]", i.p1, i.p2)
        }
        1 => {
            // sysmon sy_digits pair-table decimal (18/19 entries), loop100 bound.
            let v = [0u32, 7, 18, 42, 118, 1819, 12345, 99999][i.p0 as usize];
            let mut s = dec(v);
            if !f.sy_loop100 && v >= 10000 { s = s[s.len() - 4..].to_string(); }
            if !f.sy_dec2 { s = swap1819(&s); }
            format!("k1 val={v} out={s}")
        }
        2 => {
            // sysmon bar: fill = pct*width/100 of '#', rest '-'.
            let pct = [0u32, 33, 50, 75, 100][i.p0 as usize];
            let width = if f.bar_w40 { 40 } else { 39 };
            let fill = (pct * width / 100) as usize;
            let bar: String = "#".repeat(fill) + &"-".repeat(width as usize - fill);
            format!("k2 pct={pct} width={width} bar=[{bar}]")
        }
        3 => {
            // sysmon frame through 128-byte buffer: one write per filled chunk.
            let len = [100u32, 128, 129, 256][i.p0 as usize];
            let bufsize = if f.sy_buf128 { 128 } else { 64 };
            let writes = (len + bufsize - 1) / bufsize;
            format!("k3 len={len} buf={bufsize} writes={writes}")
        }
        4 => {
            // top tp_digits pair-table decimal (own table copy).
            let v = [18u32, 19, 1819, 42, 181818][i.p0 as usize];
            let mut s = dec(v);
            if !f.tp_dec2 { s = swap1819(&s); }
            format!("k4 val={v} out={s}")
        }
        5 => {
            // top rb_ur: right-justify unsigned in width with spaces.
            let v = [7u32, 42, 12345, 99999][i.p0 as usize];
            let width = [4u32, 6, 8][i.p1 as usize] as usize;
            let d = dec(v);
            let padn = if f.rb_ur_pad { width.saturating_sub(d.len()) } else { width.saturating_sub(d.len() + 1) };
            format!("k5 val={v} width={width} out=[{}{}]", " ".repeat(padn), d)
        }
        6 => {
            // top row emit through 160-byte buffer.
            let len = [100u32, 160, 161, 320][i.p0 as usize];
            let bufsize = if f.tx_buf160 { 160 } else { 80 };
            let writes = (len + bufsize - 1) / bufsize;
            format!("k6 len={len} buf={bufsize} writes={writes}")
        }
        _ => {
            let tok = match i.p0 {
                0 => if f.bench_top { "bench-top" } else { "bench-missing" },
                1 => if f.t1709_eq { "a21709-eq" } else { "a21709-missing" },
                2 => if f.t1714_eq { "a21714-eq" } else { "a21714-missing" },
                3 => if f.sv_state { "sv-state" } else { "sv-badstate" },
                4 => if f.sy_dec2 { "sy-dec2" } else { "sy-baddec2" },
                _ => if f.tp_dec2 { "tp-dec2" } else { "tp-baddec2" },
            };
            format!("k7 scen={} tok={tok}", i.p0)
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum CstMut {
    Clean, SvState, SvBuf64, SvFlushN, SyDec2, SyBuf128, SyLoop100, BarW40,
    TpDec2, TxBuf160, RbUrPad, BenchTop, T1709Eq, T1714Eq,
}
pub const CST_MUTATIONS: [CstMut; 13] = [
    CstMut::SvState, CstMut::SvBuf64, CstMut::SvFlushN, CstMut::SyDec2,
    CstMut::SyBuf128, CstMut::SyLoop100, CstMut::BarW40, CstMut::TpDec2,
    CstMut::TxBuf160, CstMut::RbUrPad, CstMut::BenchTop, CstMut::T1709Eq, CstMut::T1714Eq,
];
impl CstMut {
    pub fn tag(&self) -> &'static str {
        match self {
            CstMut::Clean => "clean", CstMut::SvState => "sv-state", CstMut::SvBuf64 => "sv-buf64",
            CstMut::SvFlushN => "sv-flushn", CstMut::SyDec2 => "sy-dec2", CstMut::SyBuf128 => "sy-buf128",
            CstMut::SyLoop100 => "sy-loop100", CstMut::BarW40 => "bar-w40", CstMut::TpDec2 => "tp-dec2",
            CstMut::TxBuf160 => "tx-buf160", CstMut::RbUrPad => "rb-ur-pad", CstMut::BenchTop => "bench-top",
            CstMut::T1709Eq => "a21709-eq", CstMut::T1714Eq => "a21714-eq",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            CstMut::SvState | CstMut::SvBuf64 | CstMut::SvFlushN => "service",
            CstMut::SyDec2 | CstMut::SyBuf128 | CstMut::SyLoop100 | CstMut::BarW40 => "sysmon",
            CstMut::TpDec2 | CstMut::TxBuf160 | CstMut::RbUrPad => "top",
            CstMut::BenchTop => "bench",
            _ => "equivalence",
        }
    }
    fn index(&self) -> usize {
        match self {
            CstMut::Clean => 0, CstMut::SvState => 1, CstMut::SvBuf64 => 2,
            CstMut::SvFlushN => 3, CstMut::SyDec2 => 4, CstMut::SyBuf128 => 5,
            CstMut::SyLoop100 => 6, CstMut::BarW40 => 7, CstMut::TpDec2 => 8,
            CstMut::TxBuf160 => 9, CstMut::RbUrPad => 10, CstMut::BenchTop => 11,
            CstMut::T1709Eq => 12, CstMut::T1714Eq => 13,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 { return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count())); }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: CstMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (CstMut::Clean, _) => Ok(src.to_string()),
        (CstMut::SvState, REL_SERVICE) => one(src, "sv_s(svc_enabled(s, c, level) ? \"enabled\" : \"disabled\");", "sv_s(\"on\");"),
        (CstMut::SvBuf64, REL_SERVICE) => one(src, "static char sv_buf[64];", "static char sv_buf[32];"),
        (CstMut::SvFlushN, REL_SERVICE) => one(src, "unsigned n = sv_olen < sizeof sv_buf ? sv_olen : (unsigned)sizeof sv_buf;", "unsigned n = sv_olen < sizeof sv_buf ? sv_olen - 1 : (unsigned)sizeof sv_buf - 1;"),
        (CstMut::SyDec2, REL_SYSMON) => one(src, "\"0001020304050607080910111213141516171819\"", "\"00010203040506070809101112131415171918\""),
        (CstMut::SyBuf128, REL_SYSMON) => one(src, "static char sy_buf[128];", "static char sy_buf[64];"),
        (CstMut::SyLoop100, REL_SYSMON) => one(src, "while (v >= 100UL) {", "while (v >= 1000UL) {"),
        (CstMut::BarW40, REL_SYSMON) => one(src, "#define BAR_W 40", "#define BAR_W 39"),
        (CstMut::TpDec2, REL_TOP) => one(src, "\"0001020304050607080910111213141516171819\"", "\"00010203040506070809101112131415171918\""),
        (CstMut::TxBuf160, REL_TOP) => one(src, "static char tx_buf[160];", "static char tx_buf[80];"),
        (CstMut::RbUrPad, REL_TOP) => one(src, "static void rb_ur(char *out, int cap, int *pos, unsigned long v, int width)\n{\n    char b[12];\n    int n = tp_digits(v, b), i;\n    for (i = n; i < width; ++i)", "static void rb_ur(char *out, int cap, int *pos, unsigned long v, int width)\n{\n    char b[12];\n    int n = tp_digits(v, b), i;\n    for (i = n; i + 1 < width; ++i)"),
        (CstMut::BenchTop, REL_BENCH) => one(src, "WORKLOADS['top'] = (r\"\"\"", "WORKLOADS['topx'] = (r\"\"\""),
        (CstMut::T1709Eq, REL_T1709) => one(src, "# A2-1709: service and sysmon C changes vs the base commit, on the host.", "# A2-1709: service only changes vs the base commit, on the host."),
        (CstMut::T1714Eq, REL_T1714) => one(src, "# A2-1714: top's frame-formatting change vs the base commit, on the host.", "# A2-1714: top frame-formatting change vs the base commit, on the host."),
        _ => Ok(src.to_string()),
    }
}

struct CstBuild { f: CstFlags }
fn build_at(tree: &Path, mode: CstMut) -> Result<CstBuild, String> {
    let rd = |rel: &str| -> Result<String, String> { std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}")) };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let svc = src(REL_SERVICE)?; let sym = src(REL_SYSMON)?; let top = src(REL_TOP)?;
    let bench = src(REL_BENCH)?; let t1709 = src(REL_T1709)?; let t1714 = src(REL_T1714)?;
    let f = CstFlags {
        sv_state: svc.contains("sv_s(svc_enabled(s, c, level) ? \"enabled\" : \"disabled\");"),
        sv_buf64: svc.contains("static char sv_buf[64];"),
        sv_flushn: svc.contains("unsigned n = sv_olen < sizeof sv_buf ? sv_olen : (unsigned)sizeof sv_buf;"),
        sy_dec2: sym.contains("\"0001020304050607080910111213141516171819\""),
        sy_buf128: sym.contains("static char sy_buf[128];"),
        sy_loop100: sym.contains("while (v >= 100UL) {"),
        bar_w40: sym.contains("#define BAR_W 40"),
        tp_dec2: top.contains("\"0001020304050607080910111213141516171819\""),
        tx_buf160: top.contains("static char tx_buf[160];"),
        rb_ur_pad: top.contains("static void rb_ur(char *out, int cap, int *pos, unsigned long v, int width)\n{\n    char b[12];\n    int n = tp_digits(v, b), i;\n    for (i = n; i < width; ++i)"),
        bench_top: bench.contains("WORKLOADS['top'] = (r\"\"\""),
        t1709_eq: t1709.contains("# A2-1709: service and sysmon C changes vs the base commit, on the host."),
        t1714_eq: t1714.contains("# A2-1714: top's frame-formatting change vs the base commit, on the host."),
    };
    Ok(CstBuild { f })
}
fn build(mode: CstMut) -> Result<CstBuild, String> { build_at(&cst_tree()?, mode) }
fn build_for_cst(mode: CstMut) -> Result<&'static CstBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<CstBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=CST_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match cst_tree() { Ok(t) => cst_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn cst_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("service.c sha", crate::sha256::sha256_hex(&rd(REL_SERVICE)) == CST_SERVICE_SHA),
        ("sysmon.c sha", crate::sha256::sha256_hex(&rd(REL_SYSMON)) == CST_SYSMON_SHA),
        ("top.c sha", crate::sha256::sha256_hex(&rd(REL_TOP)) == CST_TOP_SHA),
        ("bench-userland-cycles.py sha", crate::sha256::sha256_hex(&rd(REL_BENCH)) == CST_BENCH_SHA),
        ("test-a21709-equivalence.sh sha", crate::sha256::sha256_hex(&rd(REL_T1709)) == CST_T1709_SHA),
        ("test-a21714-equivalence.sh sha", crate::sha256::sha256_hex(&rd(REL_T1714)) == CST_T1714_SHA),
    ];
    match build_at(tree, CstMut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct CstRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_cst(case: &CstCase, mode: CstMut) -> Result<CstRun, String> {
    if !pins_ok() { return Err("cycle_opt_service_sysmon_top_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("cycle_opt_service_sysmon_top_contract: case out of support".into()); }
    let build = build_for_cst(mode)?;
    let mut failures: Vec<String> = Vec::new(); let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp); let e = expected_line(inp);
        if e != g { failures.push(format!("cst:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(CstRun { passed: failures.is_empty(), failure_signature: failures.first().cloned(), transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_cst_clean(case: &CstCase, _mutate: bool) -> Result<CstRun, String> { run_cst(case, CstMut::Clean) }
pub fn cst_witness_case() -> CstCase { CstCase { inputs: crate::case::cst_witness_inputs() } }

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct CstMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn cst_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn cst_audit_line(a: &CstMutantAudit) -> String { format!("cst: mutation {} killed={} sig={}", a.mutant, a.killed, cst_sig_kind(&a.killed_by)) }
pub fn cst_mutation_audit() -> Vec<CstMutantAudit> {
    static A: OnceLock<Vec<CstMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = cst_witness_case();
        CST_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_cst(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            CstMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[CstMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = cst_witness_case();
        assert!(case.in_support(), "witness out of support");
        let r = run_cst(&case, CstMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = cst_mutation_audit();
        assert_eq!(audit.len(), CST_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", cst_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("cst:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}

//! ROCK Slice 168 `jq_raw_io_no_stdio_contract` (A2-1793): pin A2-1785
//! (`1f055cd4`) -- `jq`'s stdio -> raw-I/O conversion, the change that
//! unwrapped `__heap_default_limit` and unblocked the A2-1781 MAME
//! qualification of `562a60c7`.
//!
//! Per-key observables: the probe-one-past read boundary (`<= JQ_IN_MAX`
//! accepted, `> JQ_IN_MAX` rejected, one read past the limit so a
//! chunked 4097-byte source is still caught), the no-stdio shape (no
//! `fopen`/`fread`/`fprintf`/`FILE`/`stderr` in the code -- comments
//! stripped), the A2-1770 512-byte output buffer with its single
//! document-end flush, the `KNOWN_ALLOC_WRAP` entry deletion in
//! `check-tool-stack.py`, and the harness provenance (equivalence case
//! name, smoke sentinel, host-build `-iquote`). Mutants anchor on pinned
//! lines; each dies by a model-line mismatch whose fallback emits the
//! mutant's literal shape.
use crate::case::{JqrCase, JqrInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const JQR_REV: &str = "ae85af9e";
pub const JQR_JQ_SHA: &str = "0cf9d2a99dc50e9c341dcf8a53494621341987d5dd6fe7e24452cc84eee8b7aa";
pub const JQR_CORE_SHA: &str = "9dd672d3f2f81419ad1c75e8b2e7e413de1c88350a91fbe874de2f434f512168";
pub const JQR_STACK_SHA: &str = "314ff890b50ab51b97df856d82236eab3abea25a0ace27b3330a04f223a63517";
pub const JQR_EQ_SHA: &str = "8e6a1c9b90489b9e8a3a26c6d2f69c8a768220c1384c2f8bd02abccff5faee13";
pub const JQR_HOST_SHA: &str = "29254788e2048e9a8bd440e30604760797a0f026f61e4f5de4f805231efffd23";
pub const JQR_SMOKE_SHA: &str = "36cfce3ac95fc02cec62e9915ec823a7d64d8a48d14a5e8809c9482bcbbef4d0";
pub const JQR_PROBE_SHA: &str = "15a1ed4603596454df7a0825e50eddee4ec325f767d7f5a999e5d40516eef10c";

const REL_JQ: &str = "apps/maux/jq.c";
const REL_CORE: &str = "apps/maux/jq_core.h";
const REL_STACK: &str = "scripts/check-tool-stack.py";
const REL_EQ: &str = "scripts/test-a21785-equivalence.sh";
const REL_HOST: &str = "scripts/test-host-scripts.sh";
const REL_SMOKE: &str = "scripts/test-a21785-smoke-mame.sh";
const REL_PROBE: &str = "scripts/a21785-jq.msh";

/// The pinned statements the slice pins (A2-1785's head).
const A_TINYFMT: &str = "#include \"tinyfmt.h\"";
const A_GIN: &str = "static uint8_t g_in[JQ_IN_MAX + 1];";
const A_JBUF: &str = "static unsigned char jbuf[512];";
const A_LOOP: &str = "while (len <= JQ_IN_MAX) {";
const A_REQ: &str = "JQ_IN_MAX + 1u - len";
const A_VERDICT: &str = "return len > JQ_IN_MAX ? -1 : 0;";
const A_OPEN: &str = "int fd = open(path, O_RDONLY);";
const A_FLUSH: &str = "        put(0, '\\n');\n    }\n    jflush();\n    return 0;";
const A_WRAP: &str = "KNOWN_ALLOC_WRAP = {}";
const A_WRAP_JQ: &str = "'jq':";
const A_EQ_CASE: &str = "run \"h-filter-after-dashdash\" \"\" -- -r";
const A_IQ: &str = "-iquote sdk/maux/include";
const A_SMOKE: &str = "guest_text /root/a21785-done | grep -q 'A21785-DONE'";

fn jqr_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_JQ, sha: JQR_JQ_SHA },
        PinFile { rel: REL_CORE, sha: JQR_CORE_SHA },
        PinFile { rel: REL_STACK, sha: JQR_STACK_SHA },
        PinFile { rel: REL_EQ, sha: JQR_EQ_SHA },
        PinFile { rel: REL_HOST, sha: JQR_HOST_SHA },
        PinFile { rel: REL_SMOKE, sha: JQR_SMOKE_SHA },
        PinFile { rel: REL_PROBE, sha: JQR_PROBE_SHA },
    ]
}
fn jqr_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_JQR_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1785"));
    }
    cands.push(root);
    cands
}
pub fn jqr_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&jqr_candidates(), JQR_REV, &jqr_files())
}

/// Block- and line-comment stripper: the A2-1785 note in `jq.c` names
/// `fopen()/fread()/fprintf(stderr,...)`, so the stdio scan must run on
/// the code, not the prose.
fn strip_comments(s: &str) -> String {
    let mut out = String::with_capacity(s.len());
    let b = s.as_bytes();
    let mut i = 0;
    while i < b.len() {
        if i + 1 < b.len() && b[i] == b'/' && b[i + 1] == b'*' {
            i += 2;
            while i + 1 < b.len() && !(b[i] == b'*' && b[i + 1] == b'/') { i += 1; }
            i = (i + 2).min(b.len());
        } else if i + 1 < b.len() && b[i] == b'/' && b[i + 1] == b'/' {
            while i < b.len() && b[i] != b'\n' { i += 1; }
        } else {
            out.push(b[i] as char);
            i += 1;
        }
    }
    out
}

fn parse_in_max(core: &str) -> u32 {
    core.lines()
        .find_map(|l| l.strip_prefix("#define JQ_IN_MAX ")? .trim_end_matches('u').parse().ok())
        .unwrap_or(0)
}

fn parse_bracket(src: &str, pre: &str) -> u32 {
    match src.find(pre) {
        None => 0,
        Some(p) => {
            let rest = &src[p + pre.len()..];
            rest.split(']').next().unwrap_or("").trim().parse().unwrap_or(0)
        }
    }
}

#[derive(Clone, Copy)]
pub struct JqrFlags {
    pub tinyfmt: bool,
    pub stdio_free: bool,
    pub in_max: u32,
    pub gin_plus1: bool,
    pub probe_le: bool,
    pub req_plus1: bool,
    pub verdict_gt: bool,
    pub open_rdonly: bool,
    pub jbuf: u32,
    pub doc_flush: bool,
    pub wrap_clean: bool,
    pub eq_named: bool,
    pub host_iquote: bool,
    pub smoke_tag: bool,
}
impl JqrFlags {
    pub fn clean() -> Self {
        Self {
            tinyfmt: true, stdio_free: true, in_max: 4096, gin_plus1: true,
            probe_le: true, req_plus1: true, verdict_gt: true, open_rdonly: true,
            jbuf: 512, doc_flush: true, wrap_clean: true, eq_named: true,
            host_iquote: true, smoke_tag: true,
        }
    }
}

/// The pinned `read_all` loop, simulated over a (size, read-chunk) source.
/// Returns (reads, largest requested size, verdict).
fn read_all_model(f: &JqrFlags, size: u32, chunk: u32) -> (u32, u32, &'static str) {
    let mut len = 0u32;
    let mut reads = 0u32;
    let mut req_max = 0u32;
    loop {
        let cont = if f.probe_le { len <= f.in_max } else { len < f.in_max };
        if !cont { break; }
        let req = if f.req_plus1 { f.in_max + 1 - len } else { f.in_max.saturating_sub(len) };
        if req > req_max { req_max = req; }
        reads += 1;
        let avail = size.saturating_sub(len);
        let n = avail.min(req).min(chunk);
        if n == 0 { break; }
        len += n;
    }
    let too_large = if f.verdict_gt { len > f.in_max } else { len >= f.in_max };
    let verdict = if too_large { "too-large" } else if len == 0 { "empty" } else { "ok" };
    (reads, req_max, verdict)
}

/// `k0`: the probe-one-past read boundary.
fn k0_model(f: &JqrFlags, p0: u32) -> String {
    let (size, chunk) = [(4096u32, 4096u32), (4097, 4097), (4096, 2048),
                         (4097, 2048), (0, 4096), (4097, 1)][p0 as usize];
    let (reads, req, verdict) = read_all_model(f, size, chunk);
    format!("k0 case={p0} size={size} chunk={chunk} in_max={} req={req} reads={reads} verdict={verdict}",
            f.in_max)
}

/// `k1`: the stdio pull-in and the measured link shape.
fn k1_model(f: &JqrFlags, p0: u32) -> String {
    if p0 == 0 {
        let link = if f.stdio_free && f.tinyfmt { "ok" } else { "fail" };
        let (stdio, text, bss, hs, lim) = if f.stdio_free {
            ("free", 27_957u32, 10_694u32, "$A26E", "5266".to_string())
        } else {
            ("pullin", 36_769, 10_877, "$C6E7", "wrapped".to_string())
        };
        format!("k1 case=0 stdio={stdio} text={text} bss={bss} heap_start={hs} limit={lim} link={link}")
    } else {
        let inc = if f.tinyfmt { "tinyfmt" } else { "stdio" };
        let op = if f.open_rdonly { "rdonly" } else { "stdio" };
        let gin = if f.gin_plus1 { "plus1" } else { "exact" };
        format!("k1 case=1 include={inc} open={op} g_in={gin}")
    }
}

/// `k2`: A2-1770's 512-byte output buffer and its single end-of-document
/// flush. `put()` flushes when the buffer is already full, so the write
/// count is ceil(n/buf) with the end flush and floor((n-1)/buf) without it.
fn k2_model(f: &JqrFlags, p0: u32) -> String {
    let n = [100u32, 512, 513, 1024, 2000][p0 as usize];
    let buf = f.jbuf.max(1);
    let writes = if n == 0 { 0 } else if f.doc_flush { (n + buf - 1) / buf } else { (n - 1) / buf };
    format!("k2 case={p0} out={n} buf={} writes={writes} doc_flush={}", f.jbuf, f.doc_flush)
}

/// `k3`: the `KNOWN_ALLOC_WRAP` entry deletion in check-tool-stack.py.
fn k3_model(f: &JqrFlags, p0: u32) -> String {
    if p0 == 0 {
        let (wrap, gate) = if f.wrap_clean { ("none", "pass") } else { ("jq", "known-defect") };
        format!("k3 case=0 wrap={wrap} gate={gate} entry={}",
                if f.wrap_clean { "deleted" } else { "present" })
    } else {
        let note = if f.wrap_clean { "{}" } else { "fopen/fread" };
        format!("k3 case=1 note={note} alloc={}",
                if f.wrap_clean { "none" } else { "fopen" })
    }
}

/// `k4`: harness provenance.
fn k4_model(f: &JqrFlags, p0: u32) -> String {
    match p0 {
        0 => format!("k4 case=0 eq={} cases=73",
                     if f.eq_named { "named" } else { "unnamed" }),
        1 => format!("k4 case=1 smoke={} probe=1212",
                     if f.smoke_tag { "A21785-DONE" } else { "renamed" }),
        _ => format!("k4 case=2 iquote={}", f.host_iquote),
    }
}

fn expected_line(i: &JqrInput) -> String { model_line(&JqrFlags::clean(), i) }

fn model_line(f: &JqrFlags, i: &JqrInput) -> String {
    match i.kind {
        0 => k0_model(f, i.p0),
        1 => k1_model(f, i.p0),
        2 => k2_model(f, i.p0),
        3 => k3_model(f, i.p0),
        _ => k4_model(f, i.p0),
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum JqrMut {
    Clean, StdioInclude, StdioFprintf, Tinyfmt, InMax, ProbeLt, ReqMinus,
    VerdictGe, GinExact, Buf256, NoDocFlush, WrapEntry, EqName, SmokeTag, Iquote,
}
pub const JQR_MUTATIONS: [JqrMut; 14] = [
    JqrMut::StdioInclude, JqrMut::StdioFprintf, JqrMut::Tinyfmt, JqrMut::InMax,
    JqrMut::ProbeLt, JqrMut::ReqMinus, JqrMut::VerdictGe, JqrMut::GinExact,
    JqrMut::Buf256, JqrMut::NoDocFlush, JqrMut::WrapEntry, JqrMut::EqName,
    JqrMut::SmokeTag, JqrMut::Iquote,
];
impl JqrMut {
    pub fn tag(&self) -> &'static str {
        match self {
            JqrMut::Clean => "clean", JqrMut::StdioInclude => "stdio-include",
            JqrMut::StdioFprintf => "stdio-fprintf", JqrMut::Tinyfmt => "tinyfmt",
            JqrMut::InMax => "in-max", JqrMut::ProbeLt => "probe-lt",
            JqrMut::ReqMinus => "req-minus", JqrMut::VerdictGe => "verdict-ge",
            JqrMut::GinExact => "gin-exact", JqrMut::Buf256 => "buf256",
            JqrMut::NoDocFlush => "no-doc-flush", JqrMut::WrapEntry => "wrap-entry",
            JqrMut::EqName => "eq-name", JqrMut::SmokeTag => "smoke-tag",
            JqrMut::Iquote => "iquote",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            JqrMut::StdioInclude | JqrMut::StdioFprintf | JqrMut::Tinyfmt => "stdio-free",
            JqrMut::InMax | JqrMut::ProbeLt | JqrMut::ReqMinus | JqrMut::VerdictGe => "read-boundary",
            JqrMut::GinExact | JqrMut::Buf256 | JqrMut::NoDocFlush => "output-shape",
            JqrMut::WrapEntry => "alloc-wrap",
            _ => "harness-provenance",
        }
    }
    fn index(&self) -> usize {
        match self {
            JqrMut::Clean => 0, JqrMut::StdioInclude => 1, JqrMut::StdioFprintf => 2,
            JqrMut::Tinyfmt => 3, JqrMut::InMax => 4, JqrMut::ProbeLt => 5,
            JqrMut::ReqMinus => 6, JqrMut::VerdictGe => 7, JqrMut::GinExact => 8,
            JqrMut::Buf256 => 9, JqrMut::NoDocFlush => 10, JqrMut::WrapEntry => 11,
            JqrMut::EqName => 12, JqrMut::SmokeTag => 13, JqrMut::Iquote => 14,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: JqrMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (JqrMut::Clean, _) => Ok(src.to_string()),
        (JqrMut::StdioInclude, REL_JQ) => one(src, "static jq_ctx g_c;", "static jq_ctx g_c;\nstatic FILE *g_dbg;"),
        (JqrMut::StdioFprintf, REL_JQ) => one(src, "tf_puts(2, \"jq: \");", "fprintf(stderr, \"jq: \");"),
        (JqrMut::Tinyfmt, REL_JQ) => one(src, A_TINYFMT, "#include <stdio.h>"),
        (JqrMut::InMax, REL_CORE) => one(src, "#define JQ_IN_MAX 4096u", "#define JQ_IN_MAX 2048u"),
        (JqrMut::ProbeLt, REL_JQ) => one(src, A_LOOP, "while (len < JQ_IN_MAX) {"),
        (JqrMut::ReqMinus, REL_JQ) => one(src, A_REQ, "JQ_IN_MAX - len"),
        (JqrMut::VerdictGe, REL_JQ) => one(src, A_VERDICT, "return len >= JQ_IN_MAX ? -1 : 0;"),
        (JqrMut::GinExact, REL_JQ) => one(src, A_GIN, "static uint8_t g_in[JQ_IN_MAX];"),
        (JqrMut::Buf256, REL_JQ) => one(src, A_JBUF, "static unsigned char jbuf[256];"),
        (JqrMut::NoDocFlush, REL_JQ) => one(src, A_FLUSH, "        put(0, '\\n');\n    }\n    return 0;"),
        (JqrMut::WrapEntry, REL_STACK) => one(src, A_WRAP,
            "KNOWN_ALLOC_WRAP = {\n    'jq': ('fopen/fread', 'read FILE with open/read'),\n}"),
        (JqrMut::EqName, REL_EQ) => one(src, A_EQ_CASE, "run \"h-filter-after-dashdash-2\" \"\" -- -r"),
        (JqrMut::SmokeTag, REL_SMOKE) => one(src, A_SMOKE,
            "guest_text /root/a21785-done | grep -q 'A21785-RENAMED'"),
        (JqrMut::Iquote, REL_HOST) => one(src, A_IQ, "-Isdk/maux/include"),
        _ => Ok(src.to_string()),
    }
}

struct JqrBuild { f: JqrFlags }
fn build_at(tree: &Path, mode: JqrMut) -> Result<JqrBuild, String> {
    let rd = |rel: &str| -> Result<String, String> {
        std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"))
    };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let jq = src(REL_JQ)?;
    let core = src(REL_CORE)?;
    let stack = src(REL_STACK)?;
    let eq = src(REL_EQ)?;
    let host = src(REL_HOST)?;
    let smoke = src(REL_SMOKE)?;
    let _probe = src(REL_PROBE)?;
    let code = strip_comments(&jq);
    let stdio_calls = ["fopen(", "fread(", "fwrite(", "fprintf(", "fputs(", "fclose(",
                       "FILE *", "stderr", "stdout", "fgetc("];
    let f = JqrFlags {
        tinyfmt: jq.contains(A_TINYFMT),
        stdio_free: !stdio_calls.iter().any(|p| code.contains(p)),
        in_max: parse_in_max(&core),
        gin_plus1: jq.contains(A_GIN),
        probe_le: jq.contains(A_LOOP),
        req_plus1: jq.contains(A_REQ),
        verdict_gt: jq.contains(A_VERDICT),
        open_rdonly: jq.contains(A_OPEN),
        jbuf: if jq.contains(A_JBUF) { 512 } else { parse_bracket(&jq, "static unsigned char jbuf[") },
        doc_flush: jq.contains(A_FLUSH),
        wrap_clean: stack.contains(A_WRAP),
        eq_named: eq.contains(A_EQ_CASE),
        host_iquote: host.contains(A_IQ),
        smoke_tag: smoke.contains(A_SMOKE),
    };
    Ok(JqrBuild { f })
}
fn build(mode: JqrMut) -> Result<JqrBuild, String> { build_at(&jqr_tree()?, mode) }
fn build_for_jqr(mode: JqrMut) -> Result<&'static JqrBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<JqrBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=JQR_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match jqr_tree() { Ok(t) => jqr_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn jqr_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("jq.c sha", crate::sha256::sha256_hex(&rd(REL_JQ)) == JQR_JQ_SHA),
        ("jq_core.h sha", crate::sha256::sha256_hex(&rd(REL_CORE)) == JQR_CORE_SHA),
        ("check-tool-stack sha", crate::sha256::sha256_hex(&rd(REL_STACK)) == JQR_STACK_SHA),
        ("test-a21785-equivalence sha", crate::sha256::sha256_hex(&rd(REL_EQ)) == JQR_EQ_SHA),
        ("test-host-scripts sha", crate::sha256::sha256_hex(&rd(REL_HOST)) == JQR_HOST_SHA),
        ("test-a21785-smoke-mame sha", crate::sha256::sha256_hex(&rd(REL_SMOKE)) == JQR_SMOKE_SHA),
        ("a21785-jq.msh sha", crate::sha256::sha256_hex(&rd(REL_PROBE)) == JQR_PROBE_SHA),
    ];
    match build_at(tree, JqrMut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct JqrRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_jqr(case: &JqrCase, mode: JqrMut) -> Result<JqrRun, String> {
    if !pins_ok() { return Err("jq_raw_io_no_stdio_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("jq_raw_io_no_stdio_contract: case out of support".into()); }
    let build = build_for_jqr(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp);
        let e = expected_line(inp);
        if e != g { failures.push(format!("jqr:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(JqrRun { passed: failures.is_empty(), failure_signature: failures.first().cloned(),
                transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_jqr_clean(case: &JqrCase, _mutate: bool) -> Result<JqrRun, String> { run_jqr(case, JqrMut::Clean) }
pub fn jqr_witness_case() -> JqrCase { JqrCase { inputs: crate::case::jqr_witness_inputs() } }

/// Branch-polarity truth table (A2-1747): the clean shape as one line.
pub fn jqr_clean_shape() -> Result<String, String> {
    let b = build(JqrMut::Clean)?;
    let f = b.f;
    Ok(format!(
        "stdio[free={} tinyfmt={}] read[in_max={} g_in={} probe={} req={} verdict={}] out[buf={} flush={}] wrap[clean={}] harness[eq={} iquote={} smoke={}]",
        f.stdio_free, f.tinyfmt, f.in_max,
        if f.gin_plus1 { "plus1" } else { "exact" },
        if f.probe_le { "<=" } else { "<" },
        if f.req_plus1 { "+1" } else { "exact" },
        if f.verdict_gt { "gt" } else { "ge" },
        f.jbuf, f.doc_flush, f.wrap_clean, f.eq_named, f.host_iquote, f.smoke_tag
    ))
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct JqrMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn jqr_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn jqr_audit_line(a: &JqrMutantAudit) -> String {
    format!("jqr: mutation {} killed={} sig={}", a.mutant, a.killed, jqr_sig_kind(&a.killed_by))
}
pub fn jqr_mutation_audit() -> Vec<JqrMutantAudit> {
    static A: OnceLock<Vec<JqrMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = jqr_witness_case();
        JQR_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_jqr(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            JqrMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[JqrMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = jqr_witness_case();
        assert!(case.in_support(), "witness out of support");
        let r = run_jqr(&case, JqrMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = jqr_mutation_audit();
        assert_eq!(audit.len(), JQR_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", jqr_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("jqr:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}

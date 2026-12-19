//! ROCK Slice 182 `ls_multicol_fast_stat_contract` (A2-1853): pin
//! A2-1841 (`5bba68de`) -- `lsx` POSIX multi-column layout when
//! `isatty(1)` and neither `-l` nor `-1` is set (`$COLUMNS`, 80
//! default, `-C` forces columns, visible width ignoring ANSI SGR),
//! the `d_type`/`d_ptype` zero-`lstat` fast path on plain `ls`, and
//! directory-batched `lx_buf` flushing.
use crate::case::{LmcCase, LmcInput};
use serde::{Deserialize, Serialize};
use std::collections::BTreeSet;
use std::path::{Path, PathBuf};
use std::sync::OnceLock;

pub const LMC_REV: &str = "ae85af9e";
pub const LMC_CORE_SHA: &str = "3d209d5c68a6afd7f0d6f404c001d1ac87506e245a030c8a5091bc43417d0909";
pub const LMC_LSX_SHA: &str = "40c457e4be23db84eaa1bfccb841f22cbec178441957c93bf9e047571734723e";
pub const LMC_HOST_TEST_SHA: &str = "500fec096d89aa754b15b2d2e2b9b024e4bc53bd30a2f53de4f0eaadf6ceae38";
pub const LMC_PY_SHA: &str = "af311e5a474d1cd54e11fc289977d617af8da2266f6965c529cc7269f227d1ba";
pub const LMC_MAME_SHA: &str = "59974c30cad302cac4baf3f6c65b92b66875be48f15d523a920b299c9b72bb15";
pub const LMC_MSH_SHA: &str = "793a311337b1d36a3296d6a0d471ebf8cc12e447a8d9a550fcceb53419d21fe2";

const REL_CORE: &str = "apps/maux/lsx_core.h";
const REL_LSX: &str = "apps/maux/lsx.c";
const REL_HOST_TEST: &str = "apps/maux/lsx_host_test.c";
const REL_PY: &str = "scripts/test-a21841-lsx.py";
const REL_MAME: &str = "scripts/test-a21841-lsx-mame.sh";
const REL_MSH: &str = "scripts/a21841-lsx.msh";

const A_MULTI: &str = "lx_multi = !opts.long_fmt &&\n               (opts.multi_col || (isatty(1) && !opts.one_per_line));";
const A_WIDTH_CALL: &str = "lx_width = lsx_parse_width(getenv(\"COLUMNS\"), 80);";
const A_WIDTH_FALLBACK: &str = "if (!s || !*s)\n        return fallback;";
const A_WIDTH_CLAMP: &str = "#define LSX_MAX_WIDTH   255";
const A_WIDTH_ABSURD: &str = "if (v > 100000UL)";
const A_COLS_CAP: &str = "#define LSX_MAX_COLS    64";
const A_PADDING: &str = "if (c + 1 < cols)\n                    total += 2;";
const A_DIR_KIND: &str = "if (de->d_type == DT_DIR)";
const A_PTYPE: &str = "if (de->d_ptype == 0x06 || de->d_ptype == 0xFF)";
const A_BUF_FLUSH_AT_FILL: &str = "if (lx_len == sizeof lx_buf)";
const A_BUF_SIZE: &str = "static char lx_buf[512];";

fn lmc_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_CORE, sha: LMC_CORE_SHA },
        PinFile { rel: REL_LSX, sha: LMC_LSX_SHA },
        PinFile { rel: REL_HOST_TEST, sha: LMC_HOST_TEST_SHA },
        PinFile { rel: REL_PY, sha: LMC_PY_SHA },
        PinFile { rel: REL_MAME, sha: LMC_MAME_SHA },
        PinFile { rel: REL_MSH, sha: LMC_MSH_SHA },
    ]
}
fn lmc_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_LMC_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1841")); }
    cands.push(root);
    cands
}
pub fn lmc_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&lmc_candidates(), LMC_REV, &lmc_files())
}

#[derive(Clone)]
pub struct LmcFlags {
    pub multi_ok: bool, pub width_call_ok: bool, pub width_fallback_ok: bool,
    pub width_clamp: u32, pub width_absurd_ok: bool, pub max_cols: u32,
    pub padding2: bool, pub dir_kind_ok: bool, pub ptype_exec_ok: bool,
    pub flush_at_fill: bool, pub buf_size: u32,
}
impl LmcFlags {
    pub fn clean() -> Self {
        Self { multi_ok: true, width_call_ok: true, width_fallback_ok: true,
            width_clamp: 255, width_absurd_ok: true, max_cols: 64,
            padding2: true, dir_kind_ok: true, ptype_exec_ok: true,
            flush_at_fill: true, buf_size: 512 }
    }
}
fn multi_col(f: &LmcFlags, tty: bool, long_fmt: bool, one: bool, multi: bool) -> bool {
    if !f.multi_ok { return multi; }
    !long_fmt && (multi || (tty && !one))
}
fn parse_width(f: &LmcFlags, s: Option<&str>) -> u32 {
    let fallback = 80u32;
    let Some(s) = s else { return fallback };
    if s.is_empty() { return if f.width_fallback_ok { fallback } else { 0 }; }
    let mut v: u64 = 0;
    for c in s.bytes() {
        if !c.is_ascii_digit() { return fallback; }
        v = v * 10 + (c - b'0') as u64;
        if f.width_absurd_ok && v > 100000 { return fallback; }
    }
    if v == 0 { return fallback; }
    (v.min(f.width_clamp as u64)) as u32
}
fn lsx_cols(f: &LmcFlags, widths: &[u32], width: u32) -> u32 {
    let n = widths.len() as u32;
    if n == 0 { return 1; }
    let width = width.clamp(1, f.width_clamp.max(1));
    let cap = (f.max_cols).min(n);
    let mut cols = cap;
    while cols >= 2 {
        let rows = n.div_ceil(cols);
        let mut total = 0u32; let mut ok = true;
        for c in 0..cols {
            let lo = (c * rows) as usize;
            let hi = ((lo as u32 + rows).min(n)) as usize;
            let w = widths[lo..hi].iter().max().copied().unwrap_or(0);
            total += w;
            if c + 1 < cols { total += if f.padding2 { 2 } else { 1 }; }
            if total > width { ok = false; break; }
        }
        if ok { return cols; }
        cols -= 1;
    }
    1
}
fn visible_width(s: &[u8]) -> u32 {
    let mut w = 0u32; let mut i = 0;
    while i < s.len() {
        if s[i] == 0x1B && i + 1 < s.len() && s[i + 1] == b'[' {
            i += 2;
            while i < s.len() && !(0x40..=0x7E).contains(&s[i]) { i += 1; }
            if i < s.len() { i += 1; }
        } else { w += 1; i += 1; }
    }
    w
}
fn k0_model(f: &LmcFlags, p0: u32) -> String {
    let (tty, long, one, multi) = match p0 {
        0 => (true, false, false, false), 1 => (false, false, false, true),
        2 => (true, true, false, true), 3 => (true, false, true, false),
        _ => (false, false, false, false),
    };
    format!("k0 case={p0} multi_ck={} multi={} width_call={}",
            f.multi_ok, multi_col(f, tty, long, one, multi), f.width_call_ok)
}
fn k1_model(f: &LmcFlags, p0: u32) -> String {
    let s: Option<&str> = match p0 {
        0 => None, 1 => Some("100"), 2 => Some("0"), 3 => Some("abc"),
        4 => Some("9999"), 5 => Some("100001"), 6 => Some(""), _ => Some(" 80"),
    };
    format!("k1 case={p0} fallback_ck={} clamp={} absurd_ck={} width={}",
            f.width_fallback_ok, f.width_clamp, f.width_absurd_ok, parse_width(f, s))
}
fn k2_model(f: &LmcFlags, p0: u32) -> String {
    let (widths, width): (Vec<u32>, u32) = match p0 {
        0 => (vec![4; 6], 80), 1 => (vec![30; 6], 80),
        2 => (vec![10, 20, 10, 20, 10, 20], 40), _ => (vec![8], 80),
    };
    format!("k2 case={p0} max_cols={} pad2={} n={} cols={}",
            f.max_cols, f.padding2, widths.len(), lsx_cols(f, &widths, width))
}
fn k3_model(f: &LmcFlags, p0: u32) -> String {
    let (name, inode_prefix): (&[u8], u32) = match p0 {
        0 => (b"\x1b[1;34mfoo\x1b[0m", 0), 1 => (b"plain-name", 0),
        _ => (b"\x1b[36mlink\x1b[0m", 6),
    };
    format!("k3 case={p0} visible={} cell_w={}",
            visible_width(name), visible_width(name) + inode_prefix)
}
fn k4_model(f: &LmcFlags, p0: u32) -> String {
    // (long, inode, recursive, kind_known) -> lstat needed per entry
    let need = match p0 {
        0 => false, 1 => true, 2 => true, 3 => true, _ => false,
    };
    let (long, ino, rec, known) = match p0 { 0 => (false, false, false, true), 1 => (true, false, false, true), 2 => (false, true, false, true), 3 => (false, false, true, false), _ => (false, false, false, false) };
    let _ = (long, ino, rec);
    let calls = if need || !known && rec { 1 } else { 0 };
    format!("k4 case={p0} need_lstat={need} known={known} lstat_calls_1entry={calls}")
}
fn flush_count(f: &LmcFlags, total_bytes: u32) -> u32 {
    // lx_putc: flush when buffer full before append; final lx_flush at dir end.
    let cap = f.buf_size.max(1) as usize;
    let (mut len, mut writes) = (0usize, 0u32);
    for _ in 0..total_bytes {
        if f.flush_at_fill && len == cap { writes += 1; len = 0; }
        len += 1;
        if !f.flush_at_fill && len == cap { writes += 1; len = 0; }
    }
    if len > 0 { writes += 1; }
    writes
}
fn k5_model(f: &LmcFlags, p0: u32) -> String {
    let total = match p0 { 0 => 100, 1 => 512, 2 => 513, _ => 2000 };
    format!("k5 case={p0} buf={} flush_at_fill={} bytes={total} writes={}",
            f.buf_size, f.flush_at_fill, flush_count(f, total))
}
fn k6_model(f: &LmcFlags, p0: u32) -> String {
    // (d_type, d_ptype) -> kind: DIR=1 REG+ptype06/FF=3 REG=0 LNK=2 UNKNOWN=4
    let (dt, pt) = match p0 { 0 => ("DIR", 0), 1 => ("REG", 0x06), 2 => ("REG", 0x01), 3 => ("LNK", 0), _ => ("UNKNOWN", 0) };
    let kind = match dt {
        "DIR" if f.dir_kind_ok => 1,
        "REG" => if f.ptype_exec_ok && (pt == 0x06 || pt == 0xFF) { 3 } else { 0 },
        "LNK" => 2,
        _ => 4,
    };
    format!("k6 case={p0} dir_ck={} ptype_ck={} kind={kind}", f.dir_kind_ok, f.ptype_exec_ok)
}
fn expected_line(i: &LmcInput) -> String { model_line(&LmcFlags::clean(), i) }
fn model_line(f: &LmcFlags, i: &LmcInput) -> String {
    match i.kind { 0 => k0_model(f, i.p0), 1 => k1_model(f, i.p0), 2 => k2_model(f, i.p0),
        3 => k3_model(f, i.p0), 4 => k4_model(f, i.p0), 5 => k5_model(f, i.p0), _ => k6_model(f, i.p0) }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum LmcMut {
    Clean, MultiGate, WidthCall, WidthFallback, WidthClamp, WidthAbsurd, MaxCols,
    Padding2, DirKind, PtypeExec, FlushAtFill, BufSize, LongGate,
}
pub const LMC_MUTATIONS: [LmcMut; 12] = [
    LmcMut::MultiGate, LmcMut::WidthCall, LmcMut::WidthFallback, LmcMut::WidthClamp,
    LmcMut::WidthAbsurd, LmcMut::MaxCols, LmcMut::Padding2, LmcMut::DirKind,
    LmcMut::PtypeExec, LmcMut::FlushAtFill, LmcMut::BufSize, LmcMut::LongGate,
];
impl LmcMut {
    pub fn tag(&self) -> &'static str {
        match self {
            LmcMut::Clean => "clean", LmcMut::MultiGate => "multi-col-gate",
            LmcMut::WidthCall => "columns-width-call", LmcMut::WidthFallback => "width-fallback-empty",
            LmcMut::WidthClamp => "width-clamp-255", LmcMut::WidthAbsurd => "width-absurd-guard",
            LmcMut::MaxCols => "max-cols-64", LmcMut::Padding2 => "column-padding-2",
            LmcMut::DirKind => "dirent-dir-kind", LmcMut::PtypeExec => "ptype-exec-kind",
            LmcMut::FlushAtFill => "lx-buf-flush-at-fill", LmcMut::BufSize => "lx-buf-512",
            LmcMut::LongGate => "long-fmt-suppresses-multicol",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            LmcMut::MultiGate | LmcMut::LongGate => "mode-selection",
            LmcMut::WidthCall | LmcMut::WidthFallback | LmcMut::WidthClamp | LmcMut::WidthAbsurd => "width-parsing",
            LmcMut::MaxCols | LmcMut::Padding2 => "column-layout",
            LmcMut::DirKind | LmcMut::PtypeExec => "fast-stat-kind",
            _ => "buffered-output",
        }
    }
    fn index(&self) -> usize {
        match self {
            LmcMut::Clean => 0, LmcMut::MultiGate => 1, LmcMut::WidthCall => 2,
            LmcMut::WidthFallback => 3, LmcMut::WidthClamp => 4, LmcMut::WidthAbsurd => 5,
            LmcMut::MaxCols => 6, LmcMut::Padding2 => 7, LmcMut::DirKind => 8,
            LmcMut::PtypeExec => 9, LmcMut::FlushAtFill => 10, LmcMut::BufSize => 11,
            LmcMut::LongGate => 12,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: LmcMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (LmcMut::Clean, _) => Ok(src.to_string()),
        (LmcMut::MultiGate, REL_LSX) => one(src, A_MULTI,
            "lx_multi = !opts.long_fmt &&\n               (isatty(1) && !opts.one_per_line);"),
        (LmcMut::LongGate, REL_LSX) => one(src, A_MULTI,
            "lx_multi = (opts.multi_col || (isatty(1) && !opts.one_per_line));"),
        (LmcMut::WidthCall, REL_LSX) => one(src, A_WIDTH_CALL, "lx_width = 80;"),
        (LmcMut::WidthFallback, REL_CORE) => one(src, A_WIDTH_FALLBACK, "if (!s || !*s)\n        return 0;"),
        (LmcMut::WidthClamp, REL_CORE) => one(src, A_WIDTH_CLAMP, "#define LSX_MAX_WIDTH   80"),
        (LmcMut::WidthAbsurd, REL_CORE) => one(src, A_WIDTH_ABSURD, "if (0 && v > 100000UL)"),
        (LmcMut::MaxCols, REL_CORE) => one(src, A_COLS_CAP, "#define LSX_MAX_COLS    8"),
        (LmcMut::Padding2, REL_CORE) => one(src, A_PADDING, "if (c + 1 < cols)\n                    total += 1;"),
        (LmcMut::DirKind, REL_LSX) => one(src, A_DIR_KIND, "if (0 && de->d_type == DT_DIR)"),
        (LmcMut::PtypeExec, REL_LSX) => one(src, A_PTYPE, "if (de->d_ptype == 0x07 || de->d_ptype == 0xFF)"),
        (LmcMut::FlushAtFill, REL_LSX) => one(src, A_BUF_FLUSH_AT_FILL, "if (0 && lx_len == sizeof lx_buf)"),
        (LmcMut::BufSize, REL_LSX) => one(src, A_BUF_SIZE, "static char lx_buf[256];"),
        _ => Ok(src.to_string()),
    }
}
struct LmcBuild { f: LmcFlags }
fn parse_dec(s: &str, pre: &str) -> u32 {
    match s.find(pre) {
        None => 0,
        Some(p) => s[p + pre.len()..].split_whitespace().next().unwrap_or("0").trim_end_matches(|c: char| c == 'u' || c == ';' || c == ']').parse().unwrap_or(0),
    }
}
fn build_at(tree: &Path, mode: LmcMut) -> Result<LmcBuild, String> {
    let rd = |rel: &str| -> Result<String, String> {
        std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"))
    };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let core = src(REL_CORE)?; let lsx = src(REL_LSX)?;
    let f = LmcFlags {
        multi_ok: lsx.contains(A_MULTI),
        width_call_ok: lsx.contains(A_WIDTH_CALL),
        width_fallback_ok: core.contains(A_WIDTH_FALLBACK),
        width_clamp: parse_dec(&core, "#define LSX_MAX_WIDTH   "),
        width_absurd_ok: core.contains(A_WIDTH_ABSURD),
        max_cols: parse_dec(&core, "#define LSX_MAX_COLS    "),
        padding2: core.contains(A_PADDING),
        dir_kind_ok: lsx.contains(A_DIR_KIND),
        ptype_exec_ok: lsx.contains(A_PTYPE),
        flush_at_fill: lsx.contains(A_BUF_FLUSH_AT_FILL),
        buf_size: parse_dec(&lsx, "static char lx_buf["),
    };
    Ok(LmcBuild { f })
}
fn build(mode: LmcMut) -> Result<LmcBuild, String> { build_at(&lmc_tree()?, mode) }
fn build_for(mode: LmcMut) -> Result<&'static LmcBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<LmcBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=LMC_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match lmc_tree() { Ok(t) => lmc_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn lmc_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("lsx_core.h sha", crate::sha256::sha256_hex(&rd(REL_CORE)) == LMC_CORE_SHA),
        ("lsx.c sha", crate::sha256::sha256_hex(&rd(REL_LSX)) == LMC_LSX_SHA),
        ("lsx_host_test.c sha", crate::sha256::sha256_hex(&rd(REL_HOST_TEST)) == LMC_HOST_TEST_SHA),
        ("test-a21841-lsx.py sha", crate::sha256::sha256_hex(&rd(REL_PY)) == LMC_PY_SHA),
        ("test-a21841-lsx-mame.sh sha", crate::sha256::sha256_hex(&rd(REL_MAME)) == LMC_MAME_SHA),
        ("a21841-lsx.msh sha", crate::sha256::sha256_hex(&rd(REL_MSH)) == LMC_MSH_SHA),
    ];
    match build_at(tree, LmcMut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct LmcRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_lmc(case: &LmcCase, mode: LmcMut) -> Result<LmcRun, String> {
    if !pins_ok() { return Err("ls_multicol_fast_stat_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("ls_multicol_fast_stat_contract: case out of support".into()); }
    let build = build_for(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp);
        let e = expected_line(inp);
        if e != g { failures.push(format!("lmc:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(LmcRun { passed: failures.is_empty(), failure_signature: failures.first().cloned(),
                transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_lmc_clean(case: &LmcCase, _m: bool) -> Result<LmcRun, String> { run_lmc(case, LmcMut::Clean) }
pub fn lmc_witness_case() -> LmcCase { LmcCase { inputs: crate::case::lmc_witness_inputs() } }
pub fn lmc_clean_shape() -> Result<String, String> {
    let b = build(LmcMut::Clean)?; let f = &b.f;
    Ok(format!("mode[multi={} width_call={}] width[fallback={} clamp={} absurd={}] layout[max_cols={} pad2={}] faststat[dir={} ptype={}] buf[size={} flush_fill={}]",
        f.multi_ok, f.width_call_ok, f.width_fallback_ok, f.width_clamp, f.width_absurd_ok,
        f.max_cols, f.padding2, f.dir_kind_ok, f.ptype_exec_ok, f.buf_size, f.flush_at_fill))
}
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct LmcMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn sig_kind(k: &str) -> String {
    if k == "survived" { "survived".into() }
    else if k.starts_with("build-error:") { "build-error".into() }
    else { k.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn lmc_audit_line(a: &LmcMutantAudit) -> String {
    format!("lmc: mutation {} killed={} sig={}", a.mutant, a.killed, sig_kind(&a.killed_by))
}
pub fn lmc_mutation_audit() -> Vec<LmcMutantAudit> {
    static A: OnceLock<Vec<LmcMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = lmc_witness_case();
        LMC_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_lmc(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            LmcMutantAudit { mutant: m.tag().into(), family: m.family().into(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[LmcMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = lmc_witness_case();
        assert!(case.in_support());
        let r = run_lmc(&case, LmcMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = lmc_mutation_audit();
        assert_eq!(audit.len(), LMC_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", lmc_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}


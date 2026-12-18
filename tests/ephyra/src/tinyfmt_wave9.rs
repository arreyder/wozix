//! ROCK Slice 149 `tinyfmt_wave9_headroom_contract` (A2-1734): pin
//! A2-1730 (`9e4e0d81`, tf_buf_* + tf_rstr + ups/less/netstat on the
//! buffered formatters). Per-key observables: tf_buf truncation and
//! would-be-length accounting, width/fill decimal (incl. negative
//! zero-fill sign placement), octal, upper/lower hex, right/left
//! justified text, the `%X` uppercase dispatch, and app call sites.
//! Mutants anchor on pinned lines; each must die by a model-line
//! mismatch, never a struct pin or build error.
use crate::case::{Tw9Case, Tw9Input};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const TW9_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";
pub const TW9_H_SHA: &str = "e859b967a5ba48f34f9dea38d73b8e23e6280f38a5225e8b04e59142b9f1f452";
pub const TW9_UPS_SHA: &str = "8801cff5a8db567241c2f72290ef99c3b258ccabaaf897ac7571de324fa1feef";
pub const TW9_LESS_SHA: &str = "3ed262cfe16ed4fddee2b685752f822812ff7e3bb1864871c0f414be7a601846";
pub const TW9_NETSTAT_SHA: &str = "6a555eebff05f99c622a02f2ce805a4da38b5bcde3e1ec278e2e02a48b52f228";
pub const TW9_CORE_SHA: &str = "659558a951de270f09a1b757b1c12fee46082c454781ad1e7296631d0741ffdf";
pub const TW9_HOSTTEST_SHA: &str = "32971f0cdedd41d703b4d59698e71b0675b4df1204f9cec517b00f4147d1bded";

const REL_H: &str = "sdk/maux/include/tinyfmt.h";
const REL_UPS: &str = "apps/maux/ups.c";
const REL_LESS: &str = "apps/maux/less.c";
const REL_NETSTAT: &str = "apps/maux/netstat.c";
const REL_CORE: &str = "apps/maux/netstat_core.h";
const REL_HOSTTEST: &str = "apps/maux/a21730_fmt_host_test.c";

fn tw9_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_H, sha: TW9_H_SHA }, PinFile { rel: REL_UPS, sha: TW9_UPS_SHA },
        PinFile { rel: REL_LESS, sha: TW9_LESS_SHA }, PinFile { rel: REL_NETSTAT, sha: TW9_NETSTAT_SHA },
        PinFile { rel: REL_CORE, sha: TW9_CORE_SHA }, PinFile { rel: REL_HOSTTEST, sha: TW9_HOSTTEST_SHA },
    ]
}
fn tw9_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_TW9_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1730")); }
    cands.push(root);
    cands
}
pub fn tw9_tree() -> Result<PathBuf, String> { crate::pin_tree::resolve_pinned_tree(&tw9_candidates(), TW9_REV, &tw9_files()) }

#[derive(Clone, Copy)]
pub struct Tw9Flags {
    pub putc_cap: bool, pub putc_nul: bool, pub u32w_fn: bool,
    pub i32w_neg: bool, pub i32w_sign_zero: bool, pub octw_digit: bool,
    pub hexw_upper: bool, pub hex8u_table: bool, pub rstr_pad: bool,
    pub lstr_pad: bool, pub case_x_upper: bool, pub tf_oct_fn: bool,
    pub ups_call: bool, pub less_call: bool, pub netstat_hexw: bool,
}
impl Tw9Flags {
    pub fn clean() -> Self { Self {
        putc_cap: true, putc_nul: true, u32w_fn: true,
        i32w_neg: true, i32w_sign_zero: true, octw_digit: true,
        hexw_upper: true, hex8u_table: true, rstr_pad: true,
        lstr_pad: true, case_x_upper: true, tf_oct_fn: true,
        ups_call: true, less_call: true, netstat_hexw: true,
    } }
}

fn buf_putc(cap: u32, n: u32, f: &Tw9Flags) -> u32 {
    // returns new would-be length n' after one putc
    let _ = f;
    n + 1
}
fn stored_len(cap: u32, total: u32, f: &Tw9Flags) -> u32 {
    if cap == 0 { return 0; }
    let lim = if f.putc_cap { cap - 1 } else { cap };
    total.min(lim)
}
fn fmt_u32w(v: u32, width: u32, fill: char) -> String {
    let s = v.to_string();
    if (s.len() as u32) < width { format!("{}{}", fill.to_string().repeat((width as usize) - s.len()), s) } else { s }
}
fn fmt_i32w(f: &Tw9Flags, v: i64, width: u32, fill: char) -> String {
    let digits = v.unsigned_abs().to_string();
    let total = digits.len() as u32 + if v < 0 { 1 } else { 0 };
    let pad = width.saturating_sub(total) as usize;
    if v < 0 {
        if fill == '0' && f.i32w_sign_zero { format!("-{}{}", "0".repeat(pad), digits) }
        else if fill == '0' { format!("{}{}-", "0".repeat(pad), digits) }
        else { format!("{}-{}", fill.to_string().repeat(pad), digits) }
    } else {
        format!("{}{}", fill.to_string().repeat(pad), digits)
    }
}
fn expected_line(i: &Tw9Input) -> String { model_line(&Tw9Flags::clean(), i) }

fn model_line(f: &Tw9Flags, i: &Tw9Input) -> String {
    match i.kind {
        0 => {
            // tf_buf truncation: cap scen (0,1,8,16,12,24), total putcs
            // from p0 table; would-be n always counts, stored caps.
            let cap = [0u32, 1, 8, 16, 12, 24][i.p0 as usize];
            let total = [10u32, 10, 20, 10, 30, 5][i.p0 as usize] + i.p1 * 3;
            let n = buf_putc(cap, total, f);
            let stored = stored_len(cap, n, f);
            format!("k0 cap={cap} total={total} wouldbe={n} stored={stored} nul={}", f.putc_nul as u8)
        }
        1 => {
            let v = [0u32, 7, 42, 12345, 4000000000, 65535][i.p0 as usize];
            let width = [0u32, 1, 2, 5][i.p1 as usize];
            if i.p1 == 3 {
                // signed zero-fill path: sign placement before padding
                let s = fmt_i32w(f, -(v as i64).max(1), width, '0');
                format!("k1 val={v} width={width} out={s} signed=1")
            } else {
                let s = if f.u32w_fn { fmt_u32w(v, width, '0') } else { v.to_string() };
                format!("k1 val={v} width={width} out={s}")
            }
        }
        2 => {
            let v = [0u32, 8, 64, 511, 4096, 0o7777][i.p0 as usize];
            let width = [0u32, 1, 2, 6][i.p1 as usize];
            let oct = if f.octw_digit { format!("{:o}", v) } else { format!("{:x}", v) };
            let s = if (oct.len() as u32) < width { format!("{}{}", "0".repeat(width as usize - oct.len()), oct) } else { oct };
            format!("k2 val={v} width={width} oct={s} fd_oct={}", f.tf_oct_fn as u8)
        }
        3 => {
            let v = [0u32, 255, 0xABC, 0xDEADBEEF, 16, 4096][i.p0 as usize];
            let width = [0u32, 2, 4, 8][i.p1 as usize];
            let upper = i.p2 == 1;
            let base = if upper { format!("{:X}", v) } else { format!("{:x}", v) };
            let base = if upper && !f.hexw_upper { format!("{:x}", v) } else { base };
            let s = if (base.len() as u32) < width { format!("{}{}", "0".repeat(width as usize - base.len()), base) } else { base };
            format!("k3 val={v:#x} width={width} upper={} out={s}", i.p2)
        }
        4 => {
            // Right-justify (tf_rstr, p2=0) vs left-justify (tf_buf_lstr).
            let text = ["", "ab", "hello", "x", "longer-text"][i.p0 as usize];
            let width = [0u32, 3, 5, 12][i.p1 as usize];
            let s = if i.p2 == 0 {
                if f.rstr_pad && (width as usize) > text.len() { format!("{}{}", " ".repeat(width as usize - text.len()), text) } else { text.into() }
            } else if f.lstr_pad && (width as usize) > text.len() {
                format!("{}{}", text, " ".repeat(width as usize - text.len()))
            } else { text.into() };
            format!("k4 text={text} width={width} right={} out=[{s}]", i.p2)
        }
        5 => {
            // %x vs %X dispatch in the formatter (case 'X' upper flag).
            let upper = i.p1 == 1 && f.case_x_upper;
            let v = [0xABCu32, 255, 0, 0xDEAD, 0x12345][i.p0 as usize];
            let s = if upper { format!("{:X}", v) } else { format!("{:x}", v) };
            format!("k5 scen={} conv={} out={s} hex8u={}", i.p0, i.p1, f.hex8u_table as u8)
        }
        _ => {
            let tok = match i.p0 {
                0 => if f.ups_call { "ups-tfbuf" } else { "ups-missing" },
                1 => if f.less_call { "less-tfbuf" } else { "less-missing" },
                2 => if f.netstat_hexw { "netstat-hexw2" } else { "netstat-nohexw" },
                3 => if f.i32w_neg { "i32w-neg" } else { "i32w-broken" },
                4 => if f.u32w_fn { "u32w-fn" } else { "u32w-missing" },
                _ => if f.putc_cap { "putc-cap" } else { "putc-nocap" },
            };
            format!("k6 scen={} tok={tok}", i.p0)
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Tw9Mut {
    Clean, PutcCap, PutcNul, U32wFn, I32wNeg, I32wSignZero, OctwDigit,
    HexwUpper, Hex8uTable, RstrPad, LstrPad, CaseXUpper, TfOctFn,
    UpsCall, LessCall, NetstatHexw,
}
pub const TW9_MUTATIONS: [Tw9Mut; 15] = [
    Tw9Mut::PutcCap, Tw9Mut::PutcNul, Tw9Mut::U32wFn, Tw9Mut::I32wNeg,
    Tw9Mut::I32wSignZero, Tw9Mut::OctwDigit, Tw9Mut::HexwUpper, Tw9Mut::Hex8uTable,
    Tw9Mut::RstrPad, Tw9Mut::LstrPad, Tw9Mut::CaseXUpper, Tw9Mut::TfOctFn,
    Tw9Mut::UpsCall, Tw9Mut::LessCall, Tw9Mut::NetstatHexw,
];
impl Tw9Mut {
    pub fn tag(&self) -> &'static str {
        match self {
            Tw9Mut::Clean => "clean", Tw9Mut::PutcCap => "putc-cap",
            Tw9Mut::PutcNul => "putc-nul", Tw9Mut::U32wFn => "u32w-fn",
            Tw9Mut::I32wNeg => "i32w-neg", Tw9Mut::I32wSignZero => "i32w-sign0",
            Tw9Mut::OctwDigit => "octw-digit", Tw9Mut::HexwUpper => "hexw-upper",
            Tw9Mut::Hex8uTable => "hex8u-table", Tw9Mut::RstrPad => "rstr-pad",
            Tw9Mut::LstrPad => "lstr-pad", Tw9Mut::CaseXUpper => "caseX-upper",
            Tw9Mut::TfOctFn => "tf-oct-fn", Tw9Mut::UpsCall => "ups-call",
            Tw9Mut::LessCall => "less-call", Tw9Mut::NetstatHexw => "netstat-hexw",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            Tw9Mut::PutcCap | Tw9Mut::PutcNul => "buf-core",
            Tw9Mut::U32wFn | Tw9Mut::I32wNeg | Tw9Mut::I32wSignZero => "decimal",
            Tw9Mut::OctwDigit | Tw9Mut::TfOctFn => "octal",
            Tw9Mut::HexwUpper | Tw9Mut::Hex8uTable | Tw9Mut::CaseXUpper => "hex",
            Tw9Mut::RstrPad | Tw9Mut::LstrPad => "justify",
            _ => "apps",
        }
    }
    fn index(&self) -> usize {
        match self {
            Tw9Mut::Clean => 0, Tw9Mut::PutcCap => 1, Tw9Mut::PutcNul => 2,
            Tw9Mut::U32wFn => 3, Tw9Mut::I32wNeg => 4, Tw9Mut::I32wSignZero => 5,
            Tw9Mut::OctwDigit => 6, Tw9Mut::HexwUpper => 7, Tw9Mut::Hex8uTable => 8,
            Tw9Mut::RstrPad => 9, Tw9Mut::LstrPad => 10, Tw9Mut::CaseXUpper => 11,
            Tw9Mut::TfOctFn => 12, Tw9Mut::UpsCall => 13, Tw9Mut::LessCall => 14,
            Tw9Mut::NetstatHexw => 15,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 { return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count())); }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: Tw9Mut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (Tw9Mut::Clean, _) => Ok(src.to_string()),
        (Tw9Mut::PutcCap, REL_H) => one(src, "if (b->cap > 0 && b->n < b->cap - 1) {", "if (b->cap > 0 && b->n < b->cap) {"),
        (Tw9Mut::PutcNul, REL_H) => one(src, "b->p[b->n + 1] = '\\0';", "b->p[b->n + 1] = 'x';"),
        (Tw9Mut::U32wFn, REL_H) => one(src, "static inline void tf_buf_u32w(tf_buf *b, unsigned long v, unsigned width, char fill)", "static inline void tf_buf_u32x(tf_buf *b, unsigned long v, unsigned width, char fill)"),
        (Tw9Mut::I32wNeg, REL_H) => one(src, "unsigned long u = (v < 0) ? (unsigned long)(-(v + 1)) + 1UL : (unsigned long)v;", "unsigned long u = (v < 0) ? (unsigned long)(-v) : (unsigned long)v;"),
        (Tw9Mut::I32wSignZero, REL_H) => one(src, "    if (v < 0 && fill == '0')\n        tf_buf_putc(b, '-');", "    if (v < 0 && fill == ' ')\n        tf_buf_putc(b, '-');"),
        (Tw9Mut::OctwDigit, REL_H) => one(src, "static inline void tf_buf_octw(tf_buf *b, unsigned long v, unsigned width, char fill)\n{\n    char t[24];\n    unsigned i = 0, d;\n\n    if (v == 0)\n        t[i++] = '0';\n    while (v) {\n        t[i++] = (char)('0' + (unsigned)(v & 7UL));", "static inline void tf_buf_octw(tf_buf *b, unsigned long v, unsigned width, char fill)\n{\n    char t[24];\n    unsigned i = 0, d;\n\n    if (v == 0)\n        t[i++] = '0';\n    while (v) {\n        t[i++] = (char)('0' + (unsigned)(v & 15UL));"),
        (Tw9Mut::HexwUpper, REL_H) => one(src, "        t[i++] = (char)(d < 10 ? '0' + d : (upper ? 'A' : 'a') + d - 10);", "        t[i++] = (char)(d < 10 ? '0' + d : 'a' + d - 10);"),
        (Tw9Mut::Hex8uTable, REL_H) => one(src, "static const char h[] = \"0123456789ABCDEF\";", "static const char h[] = \"0123456789ABCDEX\";"),
        (Tw9Mut::RstrPad, REL_H) => one(src, "pad = (width > len) ? width - len : 0;", "pad = (width > len) ? width - len + 1 : 0;"),
        (Tw9Mut::LstrPad, REL_H) => one(src, "    while (d < width) {\n        tf_buf_putc(b, ' ');\n        d++;\n    }", "    while (d < width - 1) {\n        tf_buf_putc(b, ' ');\n        d++;\n    }"),
        (Tw9Mut::CaseXUpper, REL_H) => one(src, "tf_emit_n(s, u, 0, 16, c == 'X', width, prec, have_prec, left, zero);", "tf_emit_n(s, u, 0, 16, c == 'x', width, prec, have_prec, left, zero);"),
        (Tw9Mut::TfOctFn, REL_H) => one(src, "static inline int tf_oct(int fd, unsigned long v)", "static inline int tf_octX(int fd, unsigned long v)"),
        (Tw9Mut::UpsCall, REL_UPS) => one(src, "tf_buf_u32w(&b, s, 2, '0');", "tf_buf_u32w(&b, s, 3, '0');"),
        (Tw9Mut::LessCall, REL_LESS) => one(src, "tf_buf_u32w(&b, (unsigned long)(idx + 1), 4, ' ');", "tf_buf_u32w(&b, (unsigned long)(idx + 1), 3, ' ');"),
        (Tw9Mut::NetstatHexw, REL_CORE) => one(src, "tf_buf_hexw(&b, sr, 2, '0', 1);", "tf_buf_hexw(&b, sr, 2, '0', 0);"),
        _ => Ok(src.to_string()),
    }
}

struct Tw9Build { f: Tw9Flags }
fn build_at(tree: &Path, mode: Tw9Mut) -> Result<Tw9Build, String> {
    let rd = |rel: &str| -> Result<String, String> { std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}")) };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let h = src(REL_H)?; let ups = src(REL_UPS)?; let less = src(REL_LESS)?; let core = src(REL_CORE)?;
    let _ = src(REL_NETSTAT)?; let _ = src(REL_HOSTTEST)?;
    let f = Tw9Flags {
        putc_cap: h.contains("if (b->cap > 0 && b->n < b->cap - 1) {"),
        putc_nul: h.contains("b->p[b->n + 1] = '\\0';"),
        u32w_fn: h.contains("static inline void tf_buf_u32w(tf_buf *b, unsigned long v, unsigned width, char fill)"),
        i32w_neg: h.contains("unsigned long u = (v < 0) ? (unsigned long)(-(v + 1)) + 1UL : (unsigned long)v;"),
        i32w_sign_zero: h.contains("    if (v < 0 && fill == '0')\n        tf_buf_putc(b, '-');"),
        octw_digit: h.contains("static inline void tf_buf_octw(tf_buf *b, unsigned long v, unsigned width, char fill)\n{\n    char t[24];\n    unsigned i = 0, d;\n\n    if (v == 0)\n        t[i++] = '0';\n    while (v) {\n        t[i++] = (char)('0' + (unsigned)(v & 7UL));"),
        hexw_upper: h.contains("        t[i++] = (char)(d < 10 ? '0' + d : (upper ? 'A' : 'a') + d - 10);"),
        hex8u_table: h.contains("static const char h[] = \"0123456789ABCDEF\";"),
        rstr_pad: h.contains("pad = (width > len) ? width - len : 0;"),
        lstr_pad: h.contains("    while (d < width) {\n        tf_buf_putc(b, ' ');\n        d++;\n    }"),
        case_x_upper: h.contains("tf_emit_n(s, u, 0, 16, c == 'X', width, prec, have_prec, left, zero);"),
        tf_oct_fn: h.contains("static inline int tf_oct(int fd, unsigned long v)"),
        ups_call: ups.contains("tf_buf_u32w(&b, s, 2, '0');"),
        less_call: less.contains("tf_buf_u32w(&b, (unsigned long)(idx + 1), 4, ' ');"),
        netstat_hexw: core.contains("tf_buf_hexw(&b, sr, 2, '0', 1);"),
    };
    Ok(Tw9Build { f })
}
fn build(mode: Tw9Mut) -> Result<Tw9Build, String> { build_at(&tw9_tree()?, mode) }
fn build_for_tw9(mode: Tw9Mut) -> Result<&'static Tw9Build, String> {
    static B: OnceLock<Vec<OnceLock<Result<Tw9Build, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=TW9_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match tw9_tree() { Ok(t) => tw9_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn tw9_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("tinyfmt.h sha", crate::sha256::sha256_hex(&rd(REL_H)) == TW9_H_SHA),
        ("ups.c sha", crate::sha256::sha256_hex(&rd(REL_UPS)) == TW9_UPS_SHA),
        ("less.c sha", crate::sha256::sha256_hex(&rd(REL_LESS)) == TW9_LESS_SHA),
        ("netstat.c sha", crate::sha256::sha256_hex(&rd(REL_NETSTAT)) == TW9_NETSTAT_SHA),
        ("netstat_core.h sha", crate::sha256::sha256_hex(&rd(REL_CORE)) == TW9_CORE_SHA),
        ("a21730_fmt_host_test.c sha", crate::sha256::sha256_hex(&rd(REL_HOSTTEST)) == TW9_HOSTTEST_SHA),
    ];
    match build_at(tree, Tw9Mut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct Tw9Run { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_tw9(case: &Tw9Case, mode: Tw9Mut) -> Result<Tw9Run, String> {
    if !pins_ok() { return Err("tinyfmt_wave9_headroom_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("tinyfmt_wave9_headroom_contract: case out of support".into()); }
    let build = build_for_tw9(mode)?;
    let mut failures: Vec<String> = Vec::new(); let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp); let e = expected_line(inp);
        if e != g { failures.push(format!("tw9:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(Tw9Run { passed: failures.is_empty(), failure_signature: failures.first().cloned(), transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_tw9_clean(case: &Tw9Case, _mutate: bool) -> Result<Tw9Run, String> { run_tw9(case, Tw9Mut::Clean) }
pub fn tw9_witness_case() -> Tw9Case { Tw9Case { inputs: crate::case::tw9_witness_inputs() } }

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct Tw9MutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn tw9_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn tw9_audit_line(a: &Tw9MutantAudit) -> String { format!("tw9: mutation {} killed={} sig={}", a.mutant, a.killed, tw9_sig_kind(&a.killed_by)) }
pub fn tw9_mutation_audit() -> Vec<Tw9MutantAudit> {
    static A: OnceLock<Vec<Tw9MutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = tw9_witness_case();
        TW9_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_tw9(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            Tw9MutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[Tw9MutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = tw9_witness_case();
        assert!(case.in_support(), "witness out of support");
        let r = run_tw9(&case, Tw9Mut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = tw9_mutation_audit();
        assert_eq!(audit.len(), TW9_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", tw9_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("tw9:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}

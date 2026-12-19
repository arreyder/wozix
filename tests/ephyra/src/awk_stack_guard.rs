//! ROCK Slice 171 `awk_stack_guard_and_text_decode_contract` (A2-1801):
//! pin A2-1789 (`f131b8bb`) -- awk's VM stack guard slots and the
//! awk/tac/less `fd >= 3` maux text-decode conformance locked in by
//! `scripts/test-a21789-text-decode.py`.
//!
//! Per-key observables: the VM stack shape (`stk_pad[STK + 2]` with
//! `#define stk (stk_pad + 2)`, so `run()`'s `&stk[sp - 1]` and `a - 1`
//! for `sp == 0` land on real objects *and* the VM's top slot stays inside
//! the padded array), one model line per tool computing its output over
//! the decoded maux text (`awk`'s record reader and program-file reader,
//! `tac`'s reversal, `less`'s piped render with `-N`), the harness codec
//! (`mxenc`/`mxdec`/`enc_cr`), the harness build matrix
//! (plain vs ASan+UBSan with `-fno-sanitize-recover=all` and
//! `detect_leaks=0`), and the tool set. Mutants anchor on pinned lines;
//! each dies by a model-line mismatch whose fallback emits the mutant's
//! literal bytes.
use crate::case::{AwgCase, AwgInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const AWG_REV: &str = "ae85af9e";
pub const AWG_AWK_SHA: &str = "f133c21c074c419a2d630aaf10aaa45db0486fece579a008c1a6298069dba90a";
pub const AWG_TAC_SHA: &str = "61b304afac452f36282ee9ded7361111c31c91b4b31bbb06492dcf96faa6ad11";
pub const AWG_LESS_SHA: &str = "2251d14a7974bbd2eba3989056e6c1e303de7b984935973e28e331e642916f7f";
pub const AWG_TEST_SHA: &str = "66c235cf8f7459325d9d9a9ae9bd22820987894a6edf97e8be1ba01b3cf287e8";

const REL_AWK: &str = "apps/maux/awk.c";
const REL_TAC: &str = "apps/maux/tac.c";
const REL_LESS: &str = "apps/maux/less.c";
const REL_TEST: &str = "scripts/test-a21789-text-decode.py";

const A_PAD: &str = "static Val stk_pad[STK + 2];";
const A_STK_DEF: &str = "#define stk (stk_pad + 2)";
const A_RUN: &str = "Val *a = &stk[sp - 1], *b = a - 1, v;";
const A_AWK_DEC: &str = "                c = in[i] & 0x7F;\n                if (c == '\\r')\n                    c = '\\n';";
const A_AWK_PROG: &str = "            char c = in[i] & 0x7F;\n            sbputn(c == '\\r' ? \"\\n\" : &c, 1);";
const A_TAC_DEC: &str = "            char c = tmp[i] & 0x7F;\n            if (c == '\\r')\n                c = '\\n';";
const A_LESS_DEC: &str = "            char c = tmp[i] & 0x7F;\n            if (c == '\\r')\n                c = '\\n';";
const A_MXDEC: &str = "    return bytes(0x0A if (c & 0x7F) == 0x0D else (c & 0x7F) for c in data)";
const A_MXENC: &str = "(0x0D if c == 0x0A else c) | 0x80";
const A_ENC_CR: &str = "return data.replace(b'\\n', b'\\r')";
const A_SAN: &str = "-fsanitize=address,undefined";
const A_NORECOVER: &str = "-fno-sanitize-recover=all";
const A_LEAKS: &str = "detect_leaks=0";
const A_NUMBERED: &str = "('numbered', b'a\\nb\\nc\\nd\\n', ['less', '-N', '{f}'], ['less', '-N'],";

fn awg_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_AWK, sha: AWG_AWK_SHA },
        PinFile { rel: REL_TAC, sha: AWG_TAC_SHA },
        PinFile { rel: REL_LESS, sha: AWG_LESS_SHA },
        PinFile { rel: REL_TEST, sha: AWG_TEST_SHA },
    ]
}
fn awg_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_AWG_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1789"));
    }
    cands.push(root);
    cands
}
pub fn awg_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&awg_candidates(), AWG_REV, &awg_files())
}

/// The harness's `mxenc`: every byte `| 0x80`, LF stored as `0x0D | 0x80`.
fn mxenc(data: &[u8], lf_cr: bool) -> Vec<u8> {
    data.iter().map(|&c| {
        let base = if lf_cr && c == 0x0A { 0x0D } else { c };
        base | 0x80
    }).collect()
}
/// The harness's `mxdec`: mask bit 7, CR (0x0D/0x8D) -> LF.
fn mxdec(data: &[u8], mask: bool) -> Vec<u8> {
    data.iter().map(|&c| {
        let v = if mask { c & 0x7F } else { c };
        if v == 0x0D { 0x0A } else { v }
    }).collect()
}
/// The tools' own decode (`c = raw & 0x7F; if (c == '\r') c = '\n';`).
fn tool_decode(raw: &[u8], on: bool, cr: bool) -> Vec<u8> {
    if !on { return raw.to_vec(); }
    raw.iter().map(|&c| {
        let v = c & 0x7F;
        if cr && v == 0x0D { 0x0A } else { v }
    }).collect()
}
/// awk's record reader: records end at LF; EOF flushes a partial record.
fn awk_records(text: &[u8]) -> Vec<Vec<u8>> {
    let mut recs: Vec<Vec<u8>> = Vec::new();
    let mut cur: Vec<u8> = Vec::new();
    for &c in text {
        if c == b'\n' { recs.push(cur.clone()); cur.clear(); } else { cur.push(c); }
    }
    if !cur.is_empty() { recs.push(cur); }
    recs
}
/// Byte-exact escape: `from_utf8_lossy` folds every invalid byte (all the
/// high-bit maux bytes) into U+FFFD, which hides the very difference the
/// codec mutants make.
fn esc(b: &[u8]) -> String {
    b.iter().map(|&c| match c {
        b'\\' => "\\\\".to_string(),
        b'\n' => "\\n".to_string(),
        b'\r' => "\\r".to_string(),
        b'\t' => "\\t".to_string(),
        0x20..=0x7E => (c as char).to_string(),
        _ => format!("\\x{c:02x}"),
    }).collect()
}

#[derive(Clone, Copy)]
pub struct AwgFlags {
    pub pad_size: u32,
    pub pad_offset: u32,
    pub stk_def: bool,
    pub run_anchor: bool,
    pub awk_dec: bool,
    pub awk_cr: bool,
    pub awk_prog: bool,
    pub tac_dec: bool,
    pub tac_cr: bool,
    pub less_dec: bool,
    pub less_cr: bool,
    pub mxdec_mask: bool,
    pub mxenc_lf: bool,
    pub enc_cr: bool,
    pub san: bool,
    pub norecover: bool,
    pub leaks0: bool,
    pub numbered: bool,
}
impl AwgFlags {
    pub fn clean() -> Self {
        Self {
            pad_size: 42, pad_offset: 2, stk_def: true, run_anchor: true,
            awk_dec: true, awk_cr: true, awk_prog: true,
            tac_dec: true, tac_cr: true, less_dec: true, less_cr: true,
            mxdec_mask: true, mxenc_lf: true, enc_cr: true,
            san: true, norecover: true, leaks0: true, numbered: true,
        }
    }
}

/// `k0`: the VM stack guard -- `&stk[-1]`/`a - 1` for `sp == 0` and the
/// VM's top slot both stay inside `stk_pad`.
fn k0_model(f: &AwgFlags, p0: u32) -> String {
    let off = f.pad_offset as i64;
    let (a, b) = (-1 + off, -2 + off);
    let top = 40 - 1 + off; // STK = 40; the VM's highest slot
    let bottom_ok = f.stk_def && a >= 0 && b >= 0;
    let top_ok = f.stk_def && top < f.pad_size as i64;
    if p0 == 0 {
        format!("k0 case=0 pad={} offset={} slots=2 a={a} b={b} top={top} bottom_ok={bottom_ok} top_ok={top_ok} guard={}",
                f.pad_size, f.pad_offset,
                if bottom_ok && top_ok { "pass" } else { "fail" })
    } else {
        format!("k0 case=1 stk_def={} run_anchor={} stk={}",
                f.stk_def, f.run_anchor,
                if f.stk_def { "padded" } else { "bare" })
    }
}

/// `k1`: awk -- the input reader's decode and the program-file reader.
fn k1_model(f: &AwgFlags, p0: u32) -> String {
    match p0 {
        0 => {
            let raw = mxenc(b"alpha\nbeta\n", true);
            let text = tool_decode(&raw, f.awk_dec, f.awk_cr);
            let out: Vec<u8> = awk_records(&text).iter().flat_map(|r| {
                let mut v = r.clone(); v.push(b'\n'); v
            }).collect();
            format!("k1 case=0 decode={} cr={} recs={} out=[{}]",
                    f.awk_dec, f.awk_cr, awk_records(&text).len(), esc(&out))
        }
        1 => {
            let raw = mxenc(b"{ print }\n", true);
            let text = tool_decode(&raw, f.awk_prog, f.awk_cr);
            format!("k1 case=1 prog_decode={} prog=[{}]", f.awk_prog, esc(&text))
        }
        _ => {
            let raw = mxenc(b"a\n\nb\n", true);
            let text = tool_decode(&raw, f.awk_dec, f.awk_cr);
            let out: Vec<u8> = awk_records(&text).iter().enumerate()
                .map(|(i, r)| format!("{} {}\n", i + 1, String::from_utf8_lossy(r)).into_bytes())
                .flatten().collect();
            format!("k1 case=2 nr=true out=[{}]", esc(&out))
        }
    }
}

/// `k2`: tac -- reverse the decoded lines, keeping each terminator.
fn k2_model(f: &AwgFlags, p0: u32) -> String {
    let raw = match p0 {
        0 => mxenc(b"a\nb\nc\n", true),
        _ => mxenc(b"one\ntwo", true),
    };
    let text = tool_decode(&raw, f.tac_dec, f.tac_cr);
    let out: Vec<u8> = {
        let mut lines: Vec<Vec<u8>> = Vec::new();
        let mut cur: Vec<u8> = Vec::new();
        for &c in &text {
            cur.push(c);
            if c == b'\n' { lines.push(cur.clone()); cur.clear(); }
        }
        if !cur.is_empty() { lines.push(cur); }
        lines.reverse();
        lines.concat()
    };
    format!("k2 case={p0} decode={} cr={} out=[{}]", f.tac_dec, f.tac_cr, esc(&out))
}

/// `k3`: less -- the piped render, `-N` numbers with `%4d `.
fn k3_model(f: &AwgFlags, p0: u32) -> String {
    let (raw, nums) = match p0 {
        0 => (mxenc(b"l1\nl2\nl3\n", true), false),
        _ => (mxenc(b"a\nb\nc\nd\n", true), f.numbered),
    };
    let text = tool_decode(&raw, f.less_dec, f.less_cr);
    let mut out: Vec<u8> = Vec::new();
    let mut lines: Vec<Vec<u8>> = Vec::new();
    let mut cur: Vec<u8> = Vec::new();
    for &c in &text {
        if c == b'\n' { lines.push(cur.clone()); cur.clear(); } else { cur.push(c); }
    }
    if !cur.is_empty() { lines.push(cur); }
    for (i, l) in lines.iter().enumerate() {
        if nums { out.extend_from_slice(format!("{:>4} ", i + 1).as_bytes()); }
        out.extend_from_slice(l);
        out.push(b'\n');
    }
    format!("k3 case={p0} decode={} cr={} nums={} out=[{}]",
            f.less_dec, f.less_cr, nums, esc(&out))
}

/// `k4`: the harness codec.
fn k4_model(f: &AwgFlags, p0: u32) -> String {
    let plain = b"a\nb\n".to_vec();
    let enc = mxenc(&plain, f.mxenc_lf);
    let dec = mxdec(&enc, f.mxdec_mask);
    if p0 == 0 {
        format!("k4 case=0 enc=[{}] dec=[{}] roundtrip={}",
                esc(&enc), esc(&dec), dec == plain)
    } else {
        let cr = if f.enc_cr { plain.iter().map(|&c| if c == b'\n' { b'\r' } else { c }).collect::<Vec<u8>>() }
                 else { plain.clone() };
        format!("k4 case=1 enc_cr=[{}] cr_ends={}", esc(&cr), cr.contains(&b'\r'))
    }
}

/// `k5`: the harness build matrix.
fn k5_model(f: &AwgFlags, p0: u32) -> String {
    if p0 == 0 {
        format!("k5 case=0 san={} norecover={} leaks0={} builds=2",
                f.san, f.norecover, f.leaks0)
    } else {
        format!("k5 case=1 encodings=3 legs=2 tools=3 cases=17 numbered={}", f.numbered)
    }
}

/// `k6`: provenance.
fn k6_model(f: &AwgFlags, p0: u32) -> String {
    if p0 == 0 {
        format!("k6 case=0 harness=test-a21789-text-decode tools=awk,tac,less numbered={}", f.numbered)
    } else {
        format!("k6 case=1 exit=0 refs=3 decode={}",
                if f.awk_dec && f.tac_dec && f.less_dec { "canonical" } else { "partial" })
    }
}

fn expected_line(i: &AwgInput) -> String { model_line(&AwgFlags::clean(), i) }

fn model_line(f: &AwgFlags, i: &AwgInput) -> String {
    match i.kind {
        0 => k0_model(f, i.p0),
        1 => k1_model(f, i.p0),
        2 => k2_model(f, i.p0),
        3 => k3_model(f, i.p0),
        4 => k4_model(f, i.p0),
        5 => k5_model(f, i.p0),
        _ => k6_model(f, i.p0),
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum AwgMut {
    Clean, PadSize, PadOffset, StkDef, AwkDec, AwkProg, TacDec, LessDec,
    MxdecMask, MxencLf, EncCr, SanFlags, SanNorecover, AsanLeaks, Numbered,
}
pub const AWG_MUTATIONS: [AwgMut; 14] = [
    AwgMut::PadSize, AwgMut::PadOffset, AwgMut::StkDef, AwgMut::AwkDec,
    AwgMut::AwkProg, AwgMut::TacDec, AwgMut::LessDec, AwgMut::MxdecMask,
    AwgMut::MxencLf, AwgMut::EncCr, AwgMut::SanFlags, AwgMut::SanNorecover,
    AwgMut::AsanLeaks, AwgMut::Numbered,
];
impl AwgMut {
    pub fn tag(&self) -> &'static str {
        match self {
            AwgMut::Clean => "clean", AwgMut::PadSize => "pad-size",
            AwgMut::PadOffset => "pad-offset", AwgMut::StkDef => "stk-def",
            AwgMut::AwkDec => "awk-decode", AwgMut::AwkProg => "awk-prog-decode",
            AwgMut::TacDec => "tac-decode", AwgMut::LessDec => "less-decode",
            AwgMut::MxdecMask => "mxdec-mask", AwgMut::MxencLf => "mxenc-lf",
            AwgMut::EncCr => "enc-cr", AwgMut::SanFlags => "san-flags",
            AwgMut::SanNorecover => "san-norecover", AwgMut::AsanLeaks => "asan-leaks",
            AwgMut::Numbered => "numbered-case",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            AwgMut::PadSize | AwgMut::PadOffset | AwgMut::StkDef => "stack-guard",
            AwgMut::AwkDec | AwgMut::AwkProg => "awk-decode",
            AwgMut::TacDec => "tac-decode",
            AwgMut::LessDec => "less-decode",
            AwgMut::MxdecMask | AwgMut::MxencLf | AwgMut::EncCr => "harness-codec",
            AwgMut::SanFlags | AwgMut::SanNorecover | AwgMut::AsanLeaks => "harness-san",
            _ => "harness-cases",
        }
    }
    fn index(&self) -> usize {
        match self {
            AwgMut::Clean => 0, AwgMut::PadSize => 1, AwgMut::PadOffset => 2,
            AwgMut::StkDef => 3, AwgMut::AwkDec => 4, AwgMut::AwkProg => 5,
            AwgMut::TacDec => 6, AwgMut::LessDec => 7, AwgMut::MxdecMask => 8,
            AwgMut::MxencLf => 9, AwgMut::EncCr => 10, AwgMut::SanFlags => 11,
            AwgMut::SanNorecover => 12, AwgMut::AsanLeaks => 13, AwgMut::Numbered => 14,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: AwgMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (AwgMut::Clean, _) => Ok(src.to_string()),
        (AwgMut::PadSize, REL_AWK) => one(src, A_PAD, "static Val stk_pad[STK];"),
        (AwgMut::PadOffset, REL_AWK) => one(src, A_STK_DEF, "#define stk (stk_pad)"),
        (AwgMut::StkDef, REL_AWK) => one(src, A_STK_DEF, "#define stk stk_pad"),
        (AwgMut::AwkDec, REL_AWK) => one(src, A_AWK_DEC, "                c = in[i];"),
        (AwgMut::AwkProg, REL_AWK) => one(src, A_AWK_PROG, "            char c = in[i];\n            sbputn(c == '\\r' ? \"\\n\" : &c, 1);"),
        (AwgMut::TacDec, REL_TAC) => one(src, A_TAC_DEC, "            char c = tmp[i];"),
        (AwgMut::LessDec, REL_LESS) => one(src, A_LESS_DEC, "            char c = tmp[i];"),
        (AwgMut::MxdecMask, REL_TEST) => one(src, A_MXDEC,
            "    return bytes(0x0A if (c & 0xFF) == 0x0D else (c & 0xFF) for c in data)"),
        (AwgMut::MxencLf, REL_TEST) => one(src, A_MXENC, "c | 0x80"),
        (AwgMut::EncCr, REL_TEST) => one(src, A_ENC_CR, "return data"),
        (AwgMut::SanFlags, REL_TEST) => one(src, A_SAN, "-std=c99"),
        (AwgMut::SanNorecover, REL_TEST) => one(src, A_NORECOVER, "-w"),
        (AwgMut::AsanLeaks, REL_TEST) => one(src, A_LEAKS, "detect_leaks=1"),
        (AwgMut::Numbered, REL_TEST) => one(src, A_NUMBERED,
            "('numbered', b'a\\nb\\nc\\nd\\n', ['less', '{f}'], ['less'],"),
        _ => Ok(src.to_string()),
    }
}

struct AwgBuild { f: AwgFlags }
fn build_at(tree: &Path, mode: AwgMut) -> Result<AwgBuild, String> {
    let rd = |rel: &str| -> Result<String, String> {
        std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"))
    };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let awk = src(REL_AWK)?;
    let tac = src(REL_TAC)?;
    let less = src(REL_LESS)?;
    let test = src(REL_TEST)?;
    let parse_pad = |s: &str, pre: &str| -> u32 {
        match s.find(pre) {
            None => 0,
            Some(p) => s[p + pre.len()..].split(']').next().unwrap_or("").trim().parse().unwrap_or(0),
        }
    };
    let pad_size = if awk.contains(A_PAD) { 42 } else { parse_pad(&awk, "static Val stk_pad[STK + ") };
    let f = AwgFlags {
        pad_size,
        pad_offset: if awk.contains(A_STK_DEF) { 2 } else { 0 },
        stk_def: awk.contains(A_STK_DEF),
        run_anchor: awk.contains(A_RUN),
        awk_dec: awk.contains(A_AWK_DEC),
        awk_cr: awk.contains(A_AWK_DEC),
        awk_prog: awk.contains(A_AWK_PROG),
        tac_dec: tac.contains(A_TAC_DEC),
        tac_cr: tac.contains(A_TAC_DEC),
        less_dec: less.contains(A_LESS_DEC),
        less_cr: less.contains(A_LESS_DEC),
        mxdec_mask: test.contains(A_MXDEC),
        mxenc_lf: test.contains(A_MXENC),
        enc_cr: test.contains(A_ENC_CR),
        san: test.contains(A_SAN),
        norecover: test.contains(A_NORECOVER),
        leaks0: test.contains(A_LEAKS),
        numbered: test.contains(A_NUMBERED),
    };
    Ok(AwgBuild { f })
}
fn build(mode: AwgMut) -> Result<AwgBuild, String> { build_at(&awg_tree()?, mode) }
fn build_for_awg(mode: AwgMut) -> Result<&'static AwgBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<AwgBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=AWG_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match awg_tree() { Ok(t) => awg_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn awg_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("awk.c sha", crate::sha256::sha256_hex(&rd(REL_AWK)) == AWG_AWK_SHA),
        ("tac.c sha", crate::sha256::sha256_hex(&rd(REL_TAC)) == AWG_TAC_SHA),
        ("less.c sha", crate::sha256::sha256_hex(&rd(REL_LESS)) == AWG_LESS_SHA),
        ("test-a21789-text-decode sha", crate::sha256::sha256_hex(&rd(REL_TEST)) == AWG_TEST_SHA),
    ];
    match build_at(tree, AwgMut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct AwgRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_awg(case: &AwgCase, mode: AwgMut) -> Result<AwgRun, String> {
    if !pins_ok() { return Err("awk_stack_guard_and_text_decode_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("awk_stack_guard_and_text_decode_contract: case out of support".into()); }
    let build = build_for_awg(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp);
        let e = expected_line(inp);
        if e != g { failures.push(format!("awg:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(AwgRun { passed: failures.is_empty(), failure_signature: failures.first().cloned(),
                transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_awg_clean(case: &AwgCase, _mutate: bool) -> Result<AwgRun, String> { run_awg(case, AwgMut::Clean) }
pub fn awg_witness_case() -> AwgCase { AwgCase { inputs: crate::case::awg_witness_inputs() } }

/// Branch-polarity truth table (A2-1747): the clean shape as one line.
pub fn awg_clean_shape() -> Result<String, String> {
    let b = build(AwgMut::Clean)?;
    let f = b.f;
    Ok(format!(
        "guard[pad={} offset={} def={}] decode[awk={} prog={} tac={} less={}] harness[mask={} lf={} cr={} san={} norecover={} leaks0={} numbered={}] run={}",
        f.pad_size, f.pad_offset, f.stk_def, f.awk_dec, f.awk_prog, f.tac_dec, f.less_dec,
        f.mxdec_mask, f.mxenc_lf, f.enc_cr, f.san, f.norecover, f.leaks0, f.numbered, f.run_anchor
    ))
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct AwgMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn awg_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn awg_audit_line(a: &AwgMutantAudit) -> String {
    format!("awg: mutation {} killed={} sig={}", a.mutant, a.killed, awg_sig_kind(&a.killed_by))
}
pub fn awg_mutation_audit() -> Vec<AwgMutantAudit> {
    static A: OnceLock<Vec<AwgMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = awg_witness_case();
        AWG_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_awg(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            AwgMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[AwgMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = awg_witness_case();
        assert!(case.in_support(), "witness out of support");
        let r = run_awg(&case, AwgMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = awg_mutation_audit();
        assert_eq!(audit.len(), AWG_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", awg_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("awg:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}

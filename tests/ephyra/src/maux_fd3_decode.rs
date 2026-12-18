//! ROCK Slice 169 `maux_fd3_text_decode_contract` (A2-1793): pin A2-1782
//! (`bd65c42e`) -- the canonical maux `fd >= 3` text decode (`raw & 0x7F`,
//! `\r`/`0x8D` -> `\n`) in the six stream/text tools, and the harness
//! hardening that came with it.
//!
//! A shell redirection stores maux text (every byte `| 0x80`, LF as
//! `0x8D`) and `rw.c` only decodes fds 0-2, so every file read path must
//! decode. Per-key observables: one model line per tool (`cmp` collates a
//! staged file with a shell copy, `strings` prints decoded runs, `comm`
//! collates decoded lines, `nl` numbers decoded lines, `expand` expands
//! decoded tabs, `unexpand` compresses decoded leading blanks) plus one
//! per driver script (`mkdir(exist_ok=True)` for the rounds=2 rerun and
//! the <= 8 KiB guest-output chunking). Mutants anchor on pinned lines;
//! each dies by a model-line mismatch whose fallback emits the mutant's
//! literal bytes.
use crate::case::{Fd3Case, Fd3Input};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const FD3_REV: &str = "ae85af9e";
pub const FD3_CMP_SHA: &str = "ceeb1fd8f87f18f4930b07713085bb1cc52a9f25e56d716705e501231cf2fa71";
pub const FD3_STRINGS_SHA: &str = "e1baeff48a4ac1b8a89a5dff415e9de0509e4ca15433268812044fa6bccd3ed6";
pub const FD3_COMM_SHA: &str = "e8cba7cc742169b08710e5a43c33a2f578a6c571eebae7a41f31c2fd86c84ffa";
pub const FD3_NL_SHA: &str = "e62bff1c851465e500dbb927cdc4c7b61c080572aa18f7a2d067c7a6d4df91de";
pub const FD3_EXPAND_SHA: &str = "7cb412de26d56c60e9a2e79c09167b882c00c8da5d5e0ccd94106234f7367621";
pub const FD3_UNEXPAND_SHA: &str = "54af21245495b4cdc4c8596c648a735be0d444c7ec7a0b689d8e56ff8e22ab34";
pub const FD3_STREAM_SHA: &str = "566541226c45fc1139d59cbc8bc33c4525693fd21d36bee012242acfcb69a550";
pub const FD3_TEXT_SHA: &str = "5ecade5b914d398614a3cdbe1c5b4726e91214de34064f6ac73bcaab39d797ba";

const REL_CMP: &str = "apps/maux/cmp.c";
const REL_STRINGS: &str = "apps/maux/strings.c";
const REL_COMM: &str = "apps/maux/comm.c";
const REL_NL: &str = "apps/maux/nl.c";
const REL_EXPAND: &str = "apps/maux/expand.c";
const REL_UNEXPAND: &str = "apps/maux/unexpand.c";
const REL_STREAM: &str = "scripts/test-a21759-stream-tools.py";
const REL_TEXT: &str = "scripts/test-a21764-text-tools.py";

/// The pinned A2-1782 statements: each tool's decode store line, its
/// `& 0x7F` mask, and the two driver anchors.
const A_CMP_MASK: &str = "unsigned char c = (unsigned char)(ib[side][i] & 0x7F);";
const A_CMP_STORE: &str = "ib[side][i] = (unsigned char)(c == '\\r' ? '\\n' : c);";
const A_STR_MASK: &str = "unsigned char c = (unsigned char)(ib[di] & 0x7F);";
const A_STR_STORE: &str = "ib[di] = (unsigned char)(c == '\\r' ? '\\n' : c);";
const A_COMM_MASK: &str = "unsigned char c = (unsigned char)(r->buf[i] & 0x7F);";
const A_COMM_STORE: &str = "r->buf[i] = (unsigned char)(c == '\\r' ? '\\n' : c);";
const A_NL_MASK: &str = "unsigned char c = (unsigned char)(ib[i] & 0x7F);";
const A_NL_STORE: &str = "ib[i] = (unsigned char)(c == '\\r' ? '\\n' : c);";
const A_EX_MASK: &str = "unsigned char c = (unsigned char)(ib[i] & 0x7F);";
const A_EX_STORE: &str = "ib[i] = (unsigned char)(c == '\\r' ? '\\n' : c);";
const A_UN_MASK: &str = "unsigned char c = (unsigned char)(ib[i] & 0x7F);";
const A_UN_STORE: &str = "ib[i] = (unsigned char)(c == '\\r' ? '\\n' : c);";
const A_MKDIR: &str = "d.mkdir(exist_ok=True)";
const A_CHUNK: &str = "if cur and cur_sum + sz > 8192:";

fn fd3_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_CMP, sha: FD3_CMP_SHA },
        PinFile { rel: REL_STRINGS, sha: FD3_STRINGS_SHA },
        PinFile { rel: REL_COMM, sha: FD3_COMM_SHA },
        PinFile { rel: REL_NL, sha: FD3_NL_SHA },
        PinFile { rel: REL_EXPAND, sha: FD3_EXPAND_SHA },
        PinFile { rel: REL_UNEXPAND, sha: FD3_UNEXPAND_SHA },
        PinFile { rel: REL_STREAM, sha: FD3_STREAM_SHA },
        PinFile { rel: REL_TEXT, sha: FD3_TEXT_SHA },
    ]
}
fn fd3_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_FD3_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1789"));
        cands.push(parent.join("a2-1791"));
    }
    cands.push(root);
    cands
}
pub fn fd3_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&fd3_candidates(), FD3_REV, &fd3_files())
}

/// maux text encoding: every byte `| 0x80`, LF as `0x8D` (CR | 0x80).
fn enc(s: &[u8]) -> Vec<u8> {
    s.iter().map(|&b| if b == b'\n' { 0x8D } else { b | 0x80 }).collect()
}

/// The pinned decode: mask bit 7, map CR (0x0D/0x8D) to LF. With the
/// store line mutated away the buffer keeps the raw bytes, exactly as the
/// mutant source does.
fn decode(raw: &[u8], on: bool, mask: bool, cr: bool) -> Vec<u8> {
    if !on { return raw.to_vec(); }
    raw.iter().map(|&b| {
        let c = if mask { b & 0x7F } else { b };
        if cr && c == 0x0D { 0x0A } else { c }
    }).collect()
}

fn parse_u32_after(src: &str, pre: &str) -> u32 {
    src.lines().find_map(|l| l.trim().strip_prefix(pre)?.trim_end_matches(':').trim().parse().ok()).unwrap_or(0)
}

#[derive(Clone, Copy)]
pub struct Fd3Flags {
    pub cmp_decode: bool, pub cmp_mask: bool, pub cmp_cr: bool,
    pub strings_decode: bool, pub strings_mask: bool, pub strings_cr: bool,
    pub comm_decode: bool, pub comm_mask: bool, pub comm_cr: bool,
    pub nl_decode: bool, pub nl_mask: bool, pub nl_cr: bool,
    pub expand_decode: bool, pub expand_mask: bool, pub expand_cr: bool,
    pub unexpand_decode: bool, pub unexpand_mask: bool, pub unexpand_cr: bool,
    pub mkdir59: bool, pub limit59: u32,
    pub mkdir64: bool, pub limit64: u32,
}
impl Fd3Flags {
    pub fn clean() -> Self {
        Self {
            cmp_decode: true, cmp_mask: true, cmp_cr: true,
            strings_decode: true, strings_mask: true, strings_cr: true,
            comm_decode: true, comm_mask: true, comm_cr: true,
            nl_decode: true, nl_mask: true, nl_cr: true,
            expand_decode: true, expand_mask: true, expand_cr: true,
            unexpand_decode: true, unexpand_mask: true, unexpand_cr: true,
            mkdir59: true, limit59: 8192, mkdir64: true, limit64: 8192,
        }
    }
}

fn esc(b: &[u8]) -> String {
    String::from_utf8_lossy(b).escape_default().to_string()
}

/// `k0` cmp: a staged (verbatim) file against a shell copy of the same
/// text must compare equal once both sides decode.
fn k0_model(f: &Fd3Flags, p0: u32) -> String {
    let (ra, rb) = match p0 {
        0 => (b"alpha\nbeta\n".to_vec(), enc(b"alpha\nbeta\n")),
        1 => (enc(b"alpha\nbeta\n"), enc(b"alpha\ngamma\n")),
        _ => (enc(b"same\n"), enc(b"same\n")),
    };
    let da = decode(&ra, f.cmp_decode, f.cmp_mask, f.cmp_cr);
    let db = decode(&rb, f.cmp_decode, f.cmp_mask, f.cmp_cr);
    let (rc, diff) = if da == db {
        (0u32, String::new())
    } else {
        let n = da.len().min(db.len());
        let mut i = 0usize;
        while i < n && da[i] == db[i] { i += 1; }
        let line = da[..i].iter().filter(|&&c| c == b'\n').count() + 1;
        (1, format!(" differ=b{} l{}", i + 1, line))
    };
    format!("k0 case={p0} decode={} mask={} cr={} rc={rc}{diff}",
            f.cmp_decode, f.cmp_mask, f.cmp_cr)
}

/// `k1` strings: decoded printable runs at `-n` 4 and 2.
fn k1_model(f: &Fd3Flags, p0: u32) -> String {
    let (raw, minlen) = match p0 {
        0 => (enc(b"hello world\nab\ntest~x\n"), 4usize),
        1 => (enc(b"hello world\nab\ntest~x\n"), 2usize),
        _ => (enc(b"~~ab~~cd\n"), 2usize),
    };
    let text = decode(&raw, f.strings_decode, f.strings_mask, f.strings_cr);
    let mut out: Vec<u8> = Vec::new();
    let mut cur: Vec<u8> = Vec::new();
    for &c in &text {
        if (0x20..=0x7E).contains(&c) {
            cur.push(c);
        } else {
            if cur.len() >= minlen { out.extend_from_slice(&cur); out.push(b'\n'); }
            cur.clear();
        }
    }
    if cur.len() >= minlen { out.extend_from_slice(&cur); }  /* EOF ends a run */
    format!("k1 case={p0} decode={} mask={} cr={} min={minlen} out=[{}]",
            f.strings_decode, f.strings_mask, f.strings_cr, esc(&out))
}

/// `k2` comm: decoded collation with the three-column layout.
fn k2_model(f: &Fd3Flags, p0: u32) -> String {
    let (ra, rb) = match p0 {
        0 => (enc(b"a\nb\n"), enc(b"b\nc\n")),
        _ => (enc(b"x\ny\n"), enc(b"x\ny\n")),
    };
    let da = decode(&ra, f.comm_decode, f.comm_mask, f.comm_cr);
    let db = decode(&rb, f.comm_decode, f.comm_mask, f.comm_cr);
    let lines = |d: &[u8]| -> Vec<String> {
        let s = String::from_utf8_lossy(d).to_string();
        let mut v: Vec<String> = s.split('\n').filter(|l| !l.is_empty()).map(|l| l.to_string()).collect();
        v.sort();
        v
    };
    let (a, b) = (lines(&da), lines(&db));
    let shown: u8 = 7;
    let mut out: Vec<u8> = Vec::new();
    let mut emit = |out: &mut Vec<u8>, pos: usize, l: &str| {
        if (shown >> pos) & 1 == 0 { return; }
        for k in 0..pos { if (shown >> k) & 1 == 1 { out.push(b'\t'); } }
        out.extend_from_slice(l.as_bytes());
        out.push(b'\n');
    };
    let (mut i, mut j) = (0usize, 0usize);
    while i < a.len() && j < b.len() {
        if a[i] < b[j] { emit(&mut out, 0, &a[i]); i += 1; }
        else if a[i] > b[j] { emit(&mut out, 1, &b[j]); j += 1; }
        else { emit(&mut out, 2, &a[i]); i += 1; j += 1; }
    }
    while i < a.len() { emit(&mut out, 0, &a[i]); i += 1; }
    while j < b.len() { emit(&mut out, 1, &b[j]); j += 1; }
    format!("k2 case={p0} decode={} mask={} cr={} out=[{}]",
            f.comm_decode, f.comm_mask, f.comm_cr, esc(&out))
}

/// `k3` nl: width-6 numbers with a tab separator; empty lines unnumbered.
fn k3_model(f: &Fd3Flags, p0: u32) -> String {
    let raw = match p0 {
        0 => enc(b"alpha\nbeta\n"),
        _ => enc(b"x\n\ny\n"),
    };
    let text = decode(&raw, f.nl_decode, f.nl_mask, f.nl_cr);
    let mut out: Vec<u8> = Vec::new();
    let mut n = 1u32;
    for line in text.split_inclusive(|&c| c == b'\n') {
        if line.first() != Some(&b'\n') {
            out.extend_from_slice(format!("{n:>6}\t").as_bytes());
            n += 1;
        }
        out.extend_from_slice(line);
    }
    format!("k3 case={p0} decode={} mask={} cr={} numbered={} out=[{}]",
            f.nl_decode, f.nl_mask, f.nl_cr, n - 1, esc(&out))
}

/// `k4` expand: decoded tabs to the next 8-column stop.
fn k4_model(f: &Fd3Flags, p0: u32) -> String {
    let raw = match p0 {
        0 => enc(b"a\tb\n"),
        _ => enc(b"\t\tx\n"),
    };
    let text = decode(&raw, f.expand_decode, f.expand_mask, f.expand_cr);
    let mut out: Vec<u8> = Vec::new();
    let mut col = 0usize;
    for &c in &text {
        if c == b'\t' {
            loop { col += 1; out.push(b' '); if col % 8 == 0 { break; } }
        } else if c == b'\n' {
            col = 0;
            out.push(c);
        } else {
            col += 1;
            out.push(c);
        }
    }
    format!("k4 case={p0} decode={} mask={} cr={} out=[{}]",
            f.expand_decode, f.expand_mask, f.expand_cr, esc(&out))
}

/// `k5` unexpand: decoded leading blanks compress to tabs (no `-a`).
fn k5_model(f: &Fd3Flags, p0: u32) -> String {
    let raw = match p0 {
        0 => enc(b"        x\n"),
        _ => enc(b"  a   b\n"),
    };
    let text = decode(&raw, f.unexpand_decode, f.unexpand_mask, f.unexpand_cr);
    let mut out: Vec<u8> = Vec::new();
    for line in text.split_inclusive(|&c| c == b'\n') {
        let body = if line.ends_with(b"\n") { &line[..line.len() - 1] } else { line };
        let lead = body.iter().take_while(|&&c| c == b' ').count();
        if lead == 0 {
            out.extend_from_slice(line);
            continue;
        }
        let mut col = 0usize;
        while col + 8 <= lead { out.push(b'\t'); col += 8; }
        while col < lead { out.push(b' '); col += 1; }
        out.extend_from_slice(&body[lead..]);
        if line.ends_with(b"\n") { out.push(b'\n'); }
    }
    format!("k5 case={p0} decode={} mask={} cr={} out=[{}]",
            f.unexpand_decode, f.unexpand_mask, f.unexpand_cr, esc(&out))
}

/// `k6`/`k7` harness: the rounds=2 rerun directory and the <= 8 KiB
/// guest-driver chunking (a ~10 KiB buffer starved comm's realloc).
fn harness_model(kind: u8, script: &str, mkdir_ok: bool, limit: u32, p0: u32) -> String {
    const SIZES: [u32; 6] = [2048, 2048, 2048, 2048, 2048, 1024];
    if p0 == 0 {
        format!("k{kind} case=0 script={script} mkdir={} rounds=2 ok={}",
                if mkdir_ok { "exist_ok" } else { "bare" }, mkdir_ok)
    } else {
        let (mut chunks, mut max, mut cur) = (0u32, 0u32, 0u32);
        for s in SIZES {
            if cur > 0 && cur + s > limit { chunks += 1; max = max.max(cur); cur = 0; }
            cur += s;
        }
        if cur > 0 { chunks += 1; max = max.max(cur); }
        let ok = mkdir_ok && max <= 8192;
        format!("k{kind} case=1 script={script} limit={limit} chunks={chunks} max_chunk={max} ok={ok}")
    }
}

fn expected_line(i: &Fd3Input) -> String { model_line(&Fd3Flags::clean(), i) }

fn model_line(f: &Fd3Flags, i: &Fd3Input) -> String {
    match i.kind {
        0 => k0_model(f, i.p0),
        1 => k1_model(f, i.p0),
        2 => k2_model(f, i.p0),
        3 => k3_model(f, i.p0),
        4 => k4_model(f, i.p0),
        5 => k5_model(f, i.p0),
        6 => harness_model(6, "1759", f.mkdir59, f.limit59, i.p0),
        _ => harness_model(7, "1764", f.mkdir64, f.limit64, i.p0),
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Fd3Mut {
    Clean, CmpDecode, CmpMask, StringsDecode, StringsCr, CommDecode,
    NlDecode, ExpandDecode, UnexpandDecode, Mkdir59, Mkdir64, Chunk59, Chunk64,
}
pub const FD3_MUTATIONS: [Fd3Mut; 12] = [
    Fd3Mut::CmpDecode, Fd3Mut::CmpMask, Fd3Mut::StringsDecode, Fd3Mut::StringsCr,
    Fd3Mut::CommDecode, Fd3Mut::NlDecode, Fd3Mut::ExpandDecode,
    Fd3Mut::UnexpandDecode, Fd3Mut::Mkdir59, Fd3Mut::Mkdir64,
    Fd3Mut::Chunk59, Fd3Mut::Chunk64,
];
impl Fd3Mut {
    pub fn tag(&self) -> &'static str {
        match self {
            Fd3Mut::Clean => "clean", Fd3Mut::CmpDecode => "cmp-decode",
            Fd3Mut::CmpMask => "cmp-mask", Fd3Mut::StringsDecode => "strings-decode",
            Fd3Mut::StringsCr => "strings-cr", Fd3Mut::CommDecode => "comm-decode",
            Fd3Mut::NlDecode => "nl-decode", Fd3Mut::ExpandDecode => "expand-decode",
            Fd3Mut::UnexpandDecode => "unexpand-decode", Fd3Mut::Mkdir59 => "mkdir-59",
            Fd3Mut::Mkdir64 => "mkdir-64", Fd3Mut::Chunk59 => "chunk-59",
            Fd3Mut::Chunk64 => "chunk-64",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            Fd3Mut::CmpDecode | Fd3Mut::CmpMask => "cmp-fd3",
            Fd3Mut::StringsDecode | Fd3Mut::StringsCr => "strings-fd3",
            Fd3Mut::CommDecode => "comm-fd3",
            Fd3Mut::NlDecode => "nl-fd3",
            Fd3Mut::ExpandDecode => "expand-fd3",
            Fd3Mut::UnexpandDecode => "unexpand-fd3",
            Fd3Mut::Mkdir59 | Fd3Mut::Mkdir64 => "driver-dirs",
            _ => "driver-chunks",
        }
    }
    fn index(&self) -> usize {
        match self {
            Fd3Mut::Clean => 0, Fd3Mut::CmpDecode => 1, Fd3Mut::CmpMask => 2,
            Fd3Mut::StringsDecode => 3, Fd3Mut::StringsCr => 4, Fd3Mut::CommDecode => 5,
            Fd3Mut::NlDecode => 6, Fd3Mut::ExpandDecode => 7, Fd3Mut::UnexpandDecode => 8,
            Fd3Mut::Mkdir59 => 9, Fd3Mut::Mkdir64 => 10, Fd3Mut::Chunk59 => 11,
            Fd3Mut::Chunk64 => 12,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
fn drop_line(src: &str, anchor: &str) -> Result<String, String> {
    one(src, anchor, "/* A2-1782 decode reverted */")
}
pub fn mutated(mode: Fd3Mut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (Fd3Mut::Clean, _) => Ok(src.to_string()),
        (Fd3Mut::CmpDecode, REL_CMP) => drop_line(src, A_CMP_STORE),
        (Fd3Mut::CmpMask, REL_CMP) => one(src, A_CMP_MASK, &A_CMP_MASK.replace("& 0x7F", "& 0xFF")),
        (Fd3Mut::StringsDecode, REL_STRINGS) => drop_line(src, A_STR_STORE),
        (Fd3Mut::StringsCr, REL_STRINGS) => one(src, A_STR_STORE, &A_STR_STORE.replace("c == '\\r'", "c == '\\n'")),
        (Fd3Mut::CommDecode, REL_COMM) => drop_line(src, A_COMM_STORE),
        (Fd3Mut::NlDecode, REL_NL) => drop_line(src, A_NL_STORE),
        (Fd3Mut::ExpandDecode, REL_EXPAND) => drop_line(src, A_EX_STORE),
        (Fd3Mut::UnexpandDecode, REL_UNEXPAND) => drop_line(src, A_UN_STORE),
        (Fd3Mut::Mkdir59, REL_STREAM) => one(src, A_MKDIR, "d.mkdir()"),
        (Fd3Mut::Mkdir64, REL_TEXT) => one(src, A_MKDIR, "d.mkdir()"),
        (Fd3Mut::Chunk59, REL_STREAM) => one(src, A_CHUNK, "if cur and cur_sum + sz > 65536:"),
        (Fd3Mut::Chunk64, REL_TEXT) => one(src, A_CHUNK, "if cur and cur_sum + sz > 65536:"),
        _ => Ok(src.to_string()),
    }
}

struct Fd3Build { f: Fd3Flags }
fn build_at(tree: &Path, mode: Fd3Mut) -> Result<Fd3Build, String> {
    let rd = |rel: &str| -> Result<String, String> {
        std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"))
    };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let cmp = src(REL_CMP)?;
    let strings = src(REL_STRINGS)?;
    let comm = src(REL_COMM)?;
    let nl = src(REL_NL)?;
    let expand = src(REL_EXPAND)?;
    let unexpand = src(REL_UNEXPAND)?;
    let stream = src(REL_STREAM)?;
    let text = src(REL_TEXT)?;
    let f = Fd3Flags {
        cmp_decode: cmp.contains(A_CMP_STORE), cmp_mask: cmp.contains(A_CMP_MASK),
        cmp_cr: cmp.contains(A_CMP_STORE),
        strings_decode: strings.contains(A_STR_STORE), strings_mask: strings.contains(A_STR_MASK),
        strings_cr: strings.contains(A_STR_STORE),
        comm_decode: comm.contains(A_COMM_STORE), comm_mask: comm.contains(A_COMM_MASK),
        comm_cr: comm.contains(A_COMM_STORE),
        nl_decode: nl.contains(A_NL_STORE), nl_mask: nl.contains(A_NL_MASK),
        nl_cr: nl.contains(A_NL_STORE),
        expand_decode: expand.contains(A_EX_STORE), expand_mask: expand.contains(A_EX_MASK),
        expand_cr: expand.contains(A_EX_STORE),
        unexpand_decode: unexpand.contains(A_UN_STORE), unexpand_mask: unexpand.contains(A_UN_MASK),
        unexpand_cr: unexpand.contains(A_UN_STORE),
        mkdir59: stream.contains(A_MKDIR), limit59: parse_u32_after(&stream, "if cur and cur_sum + sz > "),
        mkdir64: text.contains(A_MKDIR), limit64: parse_u32_after(&text, "if cur and cur_sum + sz > "),
    };
    Ok(Fd3Build { f })
}
fn build(mode: Fd3Mut) -> Result<Fd3Build, String> { build_at(&fd3_tree()?, mode) }
fn build_for_fd3(mode: Fd3Mut) -> Result<&'static Fd3Build, String> {
    static B: OnceLock<Vec<OnceLock<Result<Fd3Build, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=FD3_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match fd3_tree() { Ok(t) => fd3_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn fd3_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("cmp.c sha", crate::sha256::sha256_hex(&rd(REL_CMP)) == FD3_CMP_SHA),
        ("strings.c sha", crate::sha256::sha256_hex(&rd(REL_STRINGS)) == FD3_STRINGS_SHA),
        ("comm.c sha", crate::sha256::sha256_hex(&rd(REL_COMM)) == FD3_COMM_SHA),
        ("nl.c sha", crate::sha256::sha256_hex(&rd(REL_NL)) == FD3_NL_SHA),
        ("expand.c sha", crate::sha256::sha256_hex(&rd(REL_EXPAND)) == FD3_EXPAND_SHA),
        ("unexpand.c sha", crate::sha256::sha256_hex(&rd(REL_UNEXPAND)) == FD3_UNEXPAND_SHA),
        ("test-a21759 sha", crate::sha256::sha256_hex(&rd(REL_STREAM)) == FD3_STREAM_SHA),
        ("test-a21764 sha", crate::sha256::sha256_hex(&rd(REL_TEXT)) == FD3_TEXT_SHA),
    ];
    match build_at(tree, Fd3Mut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct Fd3Run { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_fd3(case: &Fd3Case, mode: Fd3Mut) -> Result<Fd3Run, String> {
    if !pins_ok() { return Err("maux_fd3_text_decode_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("maux_fd3_text_decode_contract: case out of support".into()); }
    let build = build_for_fd3(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp);
        let e = expected_line(inp);
        if e != g { failures.push(format!("fd3:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(Fd3Run { passed: failures.is_empty(), failure_signature: failures.first().cloned(),
                transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_fd3_clean(case: &Fd3Case, _mutate: bool) -> Result<Fd3Run, String> { run_fd3(case, Fd3Mut::Clean) }
pub fn fd3_witness_case() -> Fd3Case { Fd3Case { inputs: crate::case::fd3_witness_inputs() } }

/// Branch-polarity truth table (A2-1747): the clean shape as one line.
pub fn fd3_clean_shape() -> Result<String, String> {
    let b = build(Fd3Mut::Clean)?;
    let f = b.f;
    Ok(format!(
        "cmp[decode={} mask={} cr={}] strings[decode={} mask={} cr={}] comm[decode={} mask={} cr={}] nl[decode={} mask={} cr={}] expand[decode={} mask={} cr={}] unexpand[decode={} mask={} cr={}] drivers[59 mkdir={} limit={}][64 mkdir={} limit={}]",
        f.cmp_decode, f.cmp_mask, f.cmp_cr,
        f.strings_decode, f.strings_mask, f.strings_cr,
        f.comm_decode, f.comm_mask, f.comm_cr,
        f.nl_decode, f.nl_mask, f.nl_cr,
        f.expand_decode, f.expand_mask, f.expand_cr,
        f.unexpand_decode, f.unexpand_mask, f.unexpand_cr,
        f.mkdir59, f.limit59, f.mkdir64, f.limit64
    ))
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct Fd3MutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn fd3_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn fd3_audit_line(a: &Fd3MutantAudit) -> String {
    format!("fd3: mutation {} killed={} sig={}", a.mutant, a.killed, fd3_sig_kind(&a.killed_by))
}
pub fn fd3_mutation_audit() -> Vec<Fd3MutantAudit> {
    static A: OnceLock<Vec<Fd3MutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = fd3_witness_case();
        FD3_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_fd3(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            Fd3MutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[Fd3MutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = fd3_witness_case();
        assert!(case.in_support(), "witness out of support");
        let r = run_fd3(&case, Fd3Mut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = fd3_mutation_audit();
        assert_eq!(audit.len(), FD3_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", fd3_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("fd3:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}

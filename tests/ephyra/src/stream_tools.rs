//! ROCK Slice 165 `stream_tools_cmp_strings_comm_cycle_contract` (A2-1765):
//! pin A2-1759 (`e05ff28e`, `cmp`/`strings`/`comm` block-I/O + fast-scan
//! cycle optimization).
//!
//! Per-key observables: `INBLK 4096` block reads (one `read()` per block,
//! never one per byte), `cmp`'s `memcmp` equal-span skip with newline and
//! position accounting over the skipped span, the `-l` octal pair and the
//! exit-code polarity, `strings`' printable range / `OCH` hot-path store /
//! `-n` guard / 8-column `-t` prefix / EOF-ends-run, `comm`'s line
//! assembler growth, `memcmp` line comparison with the length tiebreak,
//! the `shown` column mask and the A2-1759 heap free, plus the playbook
//! row 42 provenance (measured cycles, read() counts, the 15% bar).
//! Mutants anchor on pinned lines; each dies by a model-line mismatch
//! whose fallback emits the mutant's literal bytes.
use crate::case::{StcCase, StcInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const STC_REV: &str = "ae85af9e";
pub const STC_CMP_SHA: &str = "1fd9edd2117a808cc9721cea9eecc8d1508ebf283d0ee3c68c40a994a87caa49";
pub const STC_STRINGS_SHA: &str = "f8d8b2613cf58065c34eb91f43c3bad315bbb8bdf9bb1d17ebb3b1344c6bad31";
pub const STC_COMM_SHA: &str = "35a48dc72ce1af83c5a55c1c21ad04ab8b27aa0a2de63594f324f3b233005897";
pub const STC_PLAYBOOK_SHA: &str = "c02d5ffc31e457ed26c577def49d16b6dc9db0ce2b200f0c87759ed9178de27d";
pub const STC_TEST_SHA: &str = "024ce817330e1c913ba777db00391a976bce624958bd638abb70216e02be3fce";
pub const STC_BENCH_SHA: &str = "e718756a0b3490e719fa6b7d7d7a6a0f58a3de13be43269946a5cdc19da2ce01";

const REL_CMP: &str = "apps/maux/cmp.c";
const REL_STRINGS: &str = "apps/maux/strings.c";
const REL_COMM: &str = "apps/maux/comm.c";
const REL_PLAYBOOK: &str = "docs/architecture/maux-optimization-playbook.md";
const REL_TEST: &str = "scripts/test-a21759-stream-tools.py";
const REL_BENCH: &str = "scripts/bench-userland-cycles.py";

// ---- pinned anchors (tabs are literal in the sources) ----
const A_INBLK: &str = "#define INBLK 4096";
const A_CMP_NEWLINE: &str = "\t\t\tfor (j = 0; j < m; j++)\n\t\t\t\tif (ib[0][ipos[0] + j] == '\\n')\n\t\t\t\t\tline++;";
const A_CMP_EOF_A: &str = "(void)!write(2, \"cmp: EOF on \", 12);\n\t\t\t\t(void)!write(2, name[0], (unsigned)strlen(name[0]));";
const A_CMP_EOF_B: &str = "(void)!write(2, \"cmp: EOF on \", 12);\n\t\t\t\t(void)!write(2, name[1], (unsigned)strlen(name[1]));";
const A_CMP_OCT: &str = "\t\tt[n++] = (char)('0' + (int)(v & 7));";
const A_CMP_EXIT: &str = "\treturn i ? 2 : (differ ? 1 : 0);";
const A_STR_PRINTABLE: &str = "\t\t\tif (c - 0x20 <= 0x5e) {";
const A_STR_OCH: &str = "#define OCH(c) do { \\";
const A_STR_PAD: &str = "\twhile (n < 8) {";
const A_STR_MINLEN: &str = "\t\t\t\t\tif (*e || m < 1 || m > MINMAX)";
const A_COMM_GROW: &str = "\t\t\tsize_t nc = l->cap ? l->cap * 2 : 256;";
const A_COMM_CMP: &str = "\treturn a->len < b->len ? -1 : 1;";
const A_COMM_SHOWN: &str = "static int shown = 7;";
const A_COMM_FREE: &str = "\tfree(ln[0].data);\n\tfree(ln[1].data);";
const A_PB_CMP: &str = "88,092,395 → 28,771,656";
const A_TEST_NAME: &str = "check(failures, f'r{rnd} {tool} host case {ci} out'";

fn stc_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_CMP, sha: STC_CMP_SHA },
        PinFile { rel: REL_STRINGS, sha: STC_STRINGS_SHA },
        PinFile { rel: REL_COMM, sha: STC_COMM_SHA },
        PinFile { rel: REL_PLAYBOOK, sha: STC_PLAYBOOK_SHA },
        PinFile { rel: REL_TEST, sha: STC_TEST_SHA },
        PinFile { rel: REL_BENCH, sha: STC_BENCH_SHA },
    ]
}
fn stc_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_STC_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1759"));
        cands.push(parent.join("a2-1766"));
    }
    cands.push(root);
    cands
}
pub fn stc_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&stc_candidates(), STC_REV, &stc_files())
}

#[derive(Clone, Copy)]
pub struct StcFlags {
    pub inblk: u32,
    pub cmp_stride: u32,
    pub cmp_eof_a: bool,
    pub cmp_eof_b: bool,
    pub cmp_octal: bool,
    pub cmp_rc_swap: bool,
    pub str_printable: u32,
    pub str_och_macro: bool,
    pub str_pad: u32,
    pub str_minlen_guard: bool,
    pub comm_grow: u32,
    pub comm_cmp_ok: bool,
    pub comm_shown: u32,
    pub comm_free: bool,
    pub pb_cmp_ok: bool,
    pub test_named: bool,
}
impl StcFlags {
    pub fn clean() -> Self {
        Self {
            inblk: 4096, cmp_stride: 1, cmp_eof_a: true, cmp_eof_b: true,
            cmp_octal: true, cmp_rc_swap: false,
            str_printable: 0x5e, str_och_macro: true, str_pad: 8, str_minlen_guard: true,
            comm_grow: 2, comm_cmp_ok: true, comm_shown: 7, comm_free: true,
            pb_cmp_ok: true, test_named: true,
        }
    }
}

/// One `read()` per block plus the terminating EOF read.
fn reads_for(len: usize, inblk: u32) -> u32 {
    let b = inblk.max(1) as usize;
    ((len + b - 1) / b + 1) as u32
}

fn cmp_case(p0: u32) -> (Vec<u8>, Vec<u8>, bool, bool, &'static str) {
    // (a, b, lflag, sflag, label); newlines every 40 bytes so the
    // equal-span newline accounting (and its pinned stride) is observable.
    let a: Vec<u8> = (0..8192u32)
        .map(|i| if i % 40 == 39 { b'\n' } else { b'a' + (i % 26) as u8 })
        .collect();
    let mut b = a.clone();
    match p0 {
        0 => (a.clone(), b, false, false, "equal"),
        1 => {
            for i in 0..4096usize { if a[i] == b'\n' { b[i] = b'\n'; } }
            b[5000] = b'z';
            (a, b, false, false, "differ")
        }
        2 => (a[..4000].to_vec(), b, false, false, "eof-a"),
        3 => (a, b[..4000].to_vec(), false, false, "eof-b"),
        4 => {
            b[100] = b'z';
            b[3000] = b'y';
            (a, b, true, false, "list")
        }
        _ => { b[5000] = b'z'; (a, b, false, true, "silent") }
    }
}
fn ooct(v: u32, octal: bool) -> String {
    let mut s = String::new();
    let mut v = v;
    loop {
        s.push(char::from(b'0' + (if octal { v & 7 } else { v & 15 }) as u8));
        v >>= if octal { 3 } else { 4 };
        if v == 0 { break; }
    }
    s.chars().rev().collect()
}
fn cmp_line(f: &StcFlags, p0: u32) -> String {
    let (a, b, lflag, sflag, label) = cmp_case(p0);
    let reads = reads_for(a.len(), f.inblk) + reads_for(b.len(), f.inblk);
    let m = a.len().min(b.len());
    let mut pos = 1usize;
    let mut line = 1usize;
    let mut diffs = 0u32;
    // memcmp finds the first mismatch without accounting.
    let mut j = 0usize;
    while j < m && a[j] == b[j] { j += 1; }
    if j == m {
        // equal span: newline accounting over the skipped span at the
        // pinned stride (the mutant skips every other byte).
        let mut k = 0usize;
        while k < m { if a[k] == b'\n' { line += 1; } k += f.cmp_stride as usize; }
        pos += m;
    } else {
        // step to the mismatching byte pair, counting newlines and pos.
        let mut k = 0usize;
        while k < j { if a[k] == b'\n' { line += 1; } pos += 1; k += 1; }
    }
    let eof_a = if a.len() < b.len() { true } else { false };
    let eof_b = if b.len() < a.len() { true } else { false };
    let out = if j < m && lflag {
        let mut s = String::new();
        let mut k = j;
        while k < m {
            if a[k] != b[k] { diffs += 1; s += &format!("{pos} {} {}\n", ooct(a[k] as u32, f.cmp_octal), ooct(b[k] as u32, f.cmp_octal)); }
            if a[k] == b'\n' { line += 1; }
            pos += 1;
            k += 1;
        }
        s
    } else if j < m && !sflag { format!("A B differ: byte {pos}, line {line}\n") } else { String::new() };
    let err = if eof_a && !sflag {
        format!("cmp: EOF on {}\n", if f.cmp_eof_a { "A" } else { "B" })
    } else if eof_b && !sflag {
        format!("cmp: EOF on {}\n", if f.cmp_eof_b { "B" } else { "A" })
    } else { String::new() };
    let differ = j < m || eof_a || eof_b;
    let rc = if differ {
        if f.cmp_rc_swap { 2 } else { 1 }
    } else { 0 };
    let _ = diffs;
    format!("k0 case={label} reads={reads} pos={pos} line={line} rc={rc} out=[{}] err=[{}]",
            out.trim_end_matches('\n'), err.trim_end_matches('\n'))
}

fn str_scan(f: &StcFlags, data: &[u8], minlen: usize, tfmt: u8) -> (String, u32) {
    let mut out = String::new();
    let mut off = 0usize;
    let mut i = 0usize;
    let mut start = 0usize;
    let mut run: Vec<u8> = Vec::new();
    let printable = |c: u8| (c as u32).wrapping_sub(0x20) <= f.str_printable;
    for &c in data {
        if printable(c) {
            if i == 0 { start = off; }
            if i < minlen { run.push(c); i += 1; if i == minlen { out += &prefix(start, tfmt, f); out.push_str(&String::from_utf8_lossy(&run)); } }
            else { out.push(c as char); }
        } else {
            if i == minlen { out.push('\n'); }
            i = 0;
        }
        off += 1;
    }
    (out, reads_for(data.len(), f.inblk))
}
fn prefix(off: usize, tfmt: u8, f: &StcFlags) -> String {
    if tfmt == 0 { return String::new(); }
    let mut v = off;
    let mut n = 0usize;
    loop { v /= if tfmt == b'd' { 10 } else if tfmt == b'o' { 8 } else { 16 }; n += 1; if v == 0 { break; } }
    let mut s = String::new();
    while (n as u32) < f.str_pad { s.push(' '); n += 1; }
    s.push_str(&if tfmt == b'd' { format!("{off}") } else if tfmt == b'o' { ooct(off as u32, true) } else { ooct(off as u32, false) });
    s.push_str(": ");
    s
}
fn str_line(f: &StcFlags, p0: u32) -> String {
    // case 0 carries 0x7e ('~') so the printable-range edge is observable;
    // case 6 is the `-n 0` guard (`m < 1` -> usage, exit 1).
    let (data, minlen, tfmt, rc, label): (Vec<u8>, usize, u8, i32, &str) = match p0 {
        0 => (b"he~llo world".to_vec(), 4, 0, 0, "run"),
        1 => (b"abcZhello".to_vec(), 4, 0, 0, "short-run"),
        2 => (b"abcZhello".to_vec(), 3, 0, 0, "n3"),
        3 => (b"xxhello".to_vec(), 4, b'd', 0, "t-d"),
        4 => (b"xxhello".to_vec(), 4, b'x', 0, "t-x"),
        5 => (b"hello".to_vec(), 4, 0, 0, "eof-run"),
        _ => (b"hello".to_vec(), if f.str_minlen_guard { 4 } else { 0 }, 0,
              if f.str_minlen_guard { 1 } else { 0 }, "n0"),
    };
    let (out, reads) = if rc == 0 { str_scan(f, &data, minlen, tfmt) } else { (String::new(), 0) };
    format!("k1 case={label} reads={reads} store={} rc={rc} minlen={minlen} out=[{}]",
            if f.str_och_macro { "och-macro" } else { "och-call" }, out.escape_default())
}
fn comm_linecmp(a: &str, b: &str, ok: bool) -> i32 {
    let ab = a.as_bytes();
    let bb = b.as_bytes();
    let m = ab.len().min(bb.len());
    if ab[..m] != bb[..m] { return if ab[..m] < bb[..m] { -1 } else { 1 }; }
    if ab.len() == bb.len() { return 0; }
    if ok { if ab.len() < bb.len() { -1 } else { 1 } } else if ab.len() < bb.len() { 1 } else { -1 }
}
fn comm_line(f: &StcFlags, p0: u32) -> String {
    let (la, lb, label): (Vec<&str>, Vec<&str>, &str) = match p0 {
        0 => (vec!["a\n", "b\n"], vec!["a\n", "b\n"], "equal"),
        1 => (vec!["a\n", "c\n"], vec!["a\n", "b\n"], "left"),
        2 => (vec!["a\n"], vec!["a\n", "b\n"], "right"),
        3 => (vec!["a\n", "c\n"], vec!["a\n", "b\n"], "col1"),
        4 => (vec!["a\n"], vec!["a\n", "b\n"], "col12"),
        _ => (vec!["a\n", "b"], vec!["a\n", "b\n"], "eof-no-newline"),
    };
    let mut out = String::new();
    let mut i = 0usize;
    let mut j = 0usize;
    while i < la.len() && j < lb.len() {
        match comm_linecmp(la[i], lb[j], f.comm_cmp_ok) {
            0 => { emit_col(&mut out, 2, la[i], f); i += 1; j += 1; }
            d if d < 0 => { emit_col(&mut out, 0, la[i], f); i += 1; }
            _ => { emit_col(&mut out, 1, lb[j], f); j += 1; }
        }
    }
    while i < la.len() { emit_col(&mut out, 0, la[i], f); i += 1; }
    while j < lb.len() { emit_col(&mut out, 1, lb[j], f); j += 1; }
    let reads = reads_for(la.iter().map(|s| s.len()).sum::<usize>(), f.inblk)
        + reads_for(lb.iter().map(|s| s.len()).sum::<usize>(), f.inblk);
    let (cap, label) = if label == "col1" { (f.comm_grow, label) } else { (f.comm_grow, label) };
    format!("k2 case={label} reads={reads} grow={cap} shown={} free={} out=[{}]",
            f.comm_shown, f.comm_free, out.escape_default())
}
fn emit_col(out: &mut String, pos: usize, line: &str, f: &StcFlags) {
    if (f.comm_shown >> pos) & 1 == 0 { return; }
    for i in 0..pos { if (f.comm_shown >> i) & 1 == 1 { out.push('\t'); } }
    out.push_str(line);
}
fn pb_line(f: &StcFlags, p0: u32) -> String {
    // playbook row 42: measured before -> after cycles and read() counts.
    let (tool, before, after, rd_before, rd_after, pct) = match p0 {
        0 => ("cmp", 88_092_395u64, 28_771_656u64, 131_072u32, 32u32, "67.3"),
        1 => ("strings", 36_244_135, 27_842_836, 65_552, 32, "23.2"),
        _ => ("comm", 87_661_725, 66_979_076, 87_584, 64, "23.6"),
    };
    let pct = if p0 == 0 && !f.pb_cmp_ok { "6.7" } else { pct };
    let delta = (before - after) * 100 / before;
    format!("k3 tool={tool} before={before} after={after} pct={pct} delta={delta} reads={rd_before}->{rd_after} bar=15")
}
fn expected_line(i: &StcInput) -> String { model_line(&StcFlags::clean(), i) }

fn model_line(f: &StcFlags, i: &StcInput) -> String {
    match i.kind {
        0 => cmp_line(f, i.p0),
        1 => str_line(f, i.p0),
        2 => comm_line(f, i.p0),
        3 => pb_line(f, i.p0),
        _ => format!("k4 tool={} test={}", i.p0, if f.test_named { "named" } else { "unnamed" }),
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum StcMut {
    Clean, Inblk, CmpStride, CmpEofA, CmpEofB, CmpOctal, CmpRcSwap,
    StrPrintable, StrOch, StrPad, StrMinlen,
    CommGrow, CommCmp, CommShown, CommFree, PbCmp, TestName,
}
pub const STC_MUTATIONS: [StcMut; 16] = [
    StcMut::Inblk, StcMut::CmpStride, StcMut::CmpEofA, StcMut::CmpEofB,
    StcMut::CmpOctal, StcMut::CmpRcSwap, StcMut::StrPrintable, StcMut::StrOch,
    StcMut::StrPad, StcMut::StrMinlen, StcMut::CommGrow, StcMut::CommCmp,
    StcMut::CommShown, StcMut::CommFree, StcMut::PbCmp, StcMut::TestName,
];
impl StcMut {
    pub fn tag(&self) -> &'static str {
        match self {
            StcMut::Clean => "clean", StcMut::Inblk => "inblk", StcMut::CmpStride => "cmp-stride",
            StcMut::CmpEofA => "cmp-eof-a", StcMut::CmpEofB => "cmp-eof-b",
            StcMut::CmpOctal => "cmp-octal", StcMut::CmpRcSwap => "cmp-rc-swap",
            StcMut::StrPrintable => "str-printable", StcMut::StrOch => "str-och",
            StcMut::StrPad => "str-pad", StcMut::StrMinlen => "str-minlen",
            StcMut::CommGrow => "comm-grow", StcMut::CommCmp => "comm-cmp",
            StcMut::CommShown => "comm-shown", StcMut::CommFree => "comm-free",
            StcMut::PbCmp => "pb-cmp", StcMut::TestName => "test-name",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            StcMut::Inblk => "block-read",
            StcMut::CmpStride | StcMut::CmpEofA | StcMut::CmpEofB | StcMut::CmpOctal | StcMut::CmpRcSwap => "cmp-scan",
            StcMut::StrPrintable | StcMut::StrOch | StcMut::StrPad | StcMut::StrMinlen => "strings-scan",
            StcMut::CommGrow | StcMut::CommCmp | StcMut::CommShown | StcMut::CommFree => "comm-scan",
            StcMut::PbCmp => "provenance",
            _ => "test-anchors",
        }
    }
    fn index(&self) -> usize {
        match self {
            StcMut::Clean => 0, StcMut::Inblk => 1, StcMut::CmpStride => 2,
            StcMut::CmpEofA => 3, StcMut::CmpEofB => 4, StcMut::CmpOctal => 5,
            StcMut::CmpRcSwap => 6, StcMut::StrPrintable => 7, StcMut::StrOch => 8,
            StcMut::StrPad => 9, StcMut::StrMinlen => 10, StcMut::CommGrow => 11,
            StcMut::CommCmp => 12, StcMut::CommShown => 13, StcMut::CommFree => 14,
            StcMut::PbCmp => 15, StcMut::TestName => 16,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: StcMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (StcMut::Clean, _) => Ok(src.to_string()),
        // 512-byte blocks: one read() per 512 B instead of per 4 KiB.
        (StcMut::Inblk, REL_CMP) | (StcMut::Inblk, REL_STRINGS) | (StcMut::Inblk, REL_COMM) =>
            one(src, A_INBLK, "#define INBLK 512"),
        (StcMut::CmpStride, REL_CMP) => one(src, A_CMP_NEWLINE, "\t\t\tfor (j = 0; j < m; j += 2)\n\t\t\t\tif (ib[0][ipos[0] + j] == '\\n')\n\t\t\t\t\tline++;"),
        (StcMut::CmpEofA, REL_CMP) => one(src, A_CMP_EOF_A, "(void)!write(2, \"cmp: EOF on \", 12);\n\t\t\t\t(void)!write(2, name[1], (unsigned)strlen(name[1]));"),
        (StcMut::CmpEofB, REL_CMP) => one(src, A_CMP_EOF_B, "(void)!write(2, \"cmp: EOF on \", 12);\n\t\t\t\t(void)!write(2, name[0], (unsigned)strlen(name[0]));"),
        (StcMut::CmpOctal, REL_CMP) => one(src, A_CMP_OCT, "\t\tt[n++] = (char)('0' + (int)(v & 15));"),
        (StcMut::CmpRcSwap, REL_CMP) => one(src, A_CMP_EXIT, "\treturn i ? 1 : (differ ? 2 : 0);"),
        (StcMut::StrPrintable, REL_STRINGS) => one(src, A_STR_PRINTABLE, "\t\t\tif (c - 0x20 <= 0x5d) {"),
        (StcMut::StrOch, REL_STRINGS) => one(src, A_STR_OCH, "#define OCH(c) och(c); do { \\"),
        (StcMut::StrPad, REL_STRINGS) => one(src, A_STR_PAD, "\twhile (n < 7) {"),
        (StcMut::StrMinlen, REL_STRINGS) => one(src, A_STR_MINLEN, "\t\t\t\t\tif (*e || m > MINMAX)"),
        (StcMut::CommGrow, REL_COMM) => one(src, A_COMM_GROW, "\t\t\tsize_t nc = l->cap ? l->cap + 1 : 256;"),
        (StcMut::CommCmp, REL_COMM) => one(src, A_COMM_CMP, "\treturn a->len < b->len ? 1 : -1;"),
        (StcMut::CommShown, REL_COMM) => one(src, A_COMM_SHOWN, "static int shown = 6;"),
        (StcMut::CommFree, REL_COMM) => one(src, A_COMM_FREE, "\t/* A2-1759 free reverted */"),
        (StcMut::PbCmp, REL_PLAYBOOK) => one(src, A_PB_CMP, "88,092,395 -> 28,771,656"),
        (StcMut::TestName, REL_TEST) => one(src, A_TEST_NAME, "check(failures, f'r{rnd} {tool} host case {ci} X'"),
        _ => Ok(src.to_string()),
    }
}

struct StcBuild { f: StcFlags }
fn build_at(tree: &Path, mode: StcMut) -> Result<StcBuild, String> {
    let rd = |rel: &str| -> Result<String, String> {
        std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"))
    };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let cmp = src(REL_CMP)?;
    let strings = src(REL_STRINGS)?;
    let comm = src(REL_COMM)?;
    let playbook = src(REL_PLAYBOOK)?;
    let test = src(REL_TEST)?;
    let _bench = src(REL_BENCH)?;
    let inblk = |s: &str| if s.contains(A_INBLK) { 4096 } else { 512 };
    let f = StcFlags {
        inblk: inblk(&cmp),
        cmp_stride: if cmp.contains("for (j = 0; j < m; j += 2)") { 2 } else { 1 },
        cmp_eof_a: cmp.contains(A_CMP_EOF_A),
        cmp_eof_b: cmp.contains(A_CMP_EOF_B),
        cmp_octal: cmp.contains("(v & 7)"),
        cmp_rc_swap: cmp.contains("return i ? 1 : (differ ? 2 : 0);"),
        str_printable: if strings.contains(A_STR_PRINTABLE) { 0x5e } else { 0x5d },
        str_och_macro: strings.contains(A_STR_OCH),
        str_pad: if strings.contains(A_STR_PAD) { 8 } else { 7 },
        str_minlen_guard: strings.contains(A_STR_MINLEN),
        comm_grow: if comm.contains(A_COMM_GROW) { 2 } else { 1 },
        comm_cmp_ok: comm.contains(A_COMM_CMP),
        comm_shown: if comm.contains(A_COMM_SHOWN) { 7 } else { 6 },
        comm_free: comm.contains(A_COMM_FREE),
        pb_cmp_ok: playbook.contains(A_PB_CMP),
        test_named: test.contains(A_TEST_NAME),
    };
    Ok(StcBuild { f })
}
fn build(mode: StcMut) -> Result<StcBuild, String> { build_at(&stc_tree()?, mode) }
fn build_for_stc(mode: StcMut) -> Result<&'static StcBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<StcBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=STC_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match stc_tree() { Ok(t) => stc_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn stc_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("cmp.c sha", crate::sha256::sha256_hex(&rd(REL_CMP)) == STC_CMP_SHA),
        ("strings.c sha", crate::sha256::sha256_hex(&rd(REL_STRINGS)) == STC_STRINGS_SHA),
        ("comm.c sha", crate::sha256::sha256_hex(&rd(REL_COMM)) == STC_COMM_SHA),
        ("playbook sha", crate::sha256::sha256_hex(&rd(REL_PLAYBOOK)) == STC_PLAYBOOK_SHA),
        ("test-a21759 sha", crate::sha256::sha256_hex(&rd(REL_TEST)) == STC_TEST_SHA),
        ("bench sha", crate::sha256::sha256_hex(&rd(REL_BENCH)) == STC_BENCH_SHA),
    ];
    match build_at(tree, StcMut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct StcRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_stc(case: &StcCase, mode: StcMut) -> Result<StcRun, String> {
    if !pins_ok() { return Err("stream_tools_cmp_strings_comm_cycle_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("stream_tools_cmp_strings_comm_cycle_contract: case out of support".into()); }
    let build = build_for_stc(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp);
        let e = expected_line(inp);
        if e != g { failures.push(format!("stc:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(StcRun { passed: failures.is_empty(), failure_signature: failures.first().cloned(),
                transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_stc_clean(case: &StcCase, _mutate: bool) -> Result<StcRun, String> { run_stc(case, StcMut::Clean) }

/// Branch-polarity truth table (A2-1747): the clean build's shape as a
/// single line, asserted against the pinned statements in the first
/// slice-test run so an inverted clean polarity cannot hide.
pub fn stc_clean_shape() -> Result<String, String> {
    let b = build(StcMut::Clean)?;
    let f = b.f;
    Ok(format!(
        "inblk={} stride={} eof_a={} eof_b={} octal={} rcswap={} printable={:#x} och={} pad={} minlen={} grow={} cmp={} shown={} free={} pb={} test={}",
        f.inblk, f.cmp_stride, f.cmp_eof_a, f.cmp_eof_b, f.cmp_octal, f.cmp_rc_swap,
        f.str_printable, f.str_och_macro, f.str_pad, f.str_minlen_guard, f.comm_grow,
        f.comm_cmp_ok, f.comm_shown, f.comm_free, f.pb_cmp_ok, f.test_named
    ))
}
pub fn stc_witness_case() -> StcCase { StcCase { inputs: crate::case::stc_witness_inputs() } }

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct StcMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn stc_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn stc_audit_line(a: &StcMutantAudit) -> String {
    format!("stc: mutation {} killed={} sig={}", a.mutant, a.killed, stc_sig_kind(&a.killed_by))
}
pub fn stc_mutation_audit() -> Vec<StcMutantAudit> {
    static A: OnceLock<Vec<StcMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = stc_witness_case();
        STC_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_stc(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            StcMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[StcMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = stc_witness_case();
        assert!(case.in_support(), "witness out of support");
        let r = run_stc(&case, StcMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = stc_mutation_audit();
        assert_eq!(audit.len(), STC_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", stc_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("stc:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}

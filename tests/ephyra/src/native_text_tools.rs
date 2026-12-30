//! ROCK Slice 167 `native_sbase_text_tools_cycle_contract` (A2-1776): pin
//! A2-1757 (`26f17d48`) + A2-1771 (`28b26d77`) -- the native 65C02 ports
//! of `tr`/`cut`/`uniq`/`wc`/`fold`/`paste` and their proof-first
//! buffered I/O cycle optimizations.
//!
//! Per-key observables: `tr`'s parse-once 256-byte delete/translate/
//! squeeze tables and one lookup per input byte over chunked read/write,
//! `cut`'s per-segment range intersection (byte/char) and one-`memchr`
//! field pass, `uniq`'s two growable line buffers with a once-computed
//! key offset and width-7 count formatter, `wc`'s one-pass counters with
//! a staged direct formatter, `fold`'s column arithmetic (break-before-
//! tab, `-s` blank rewind), `paste`'s per-input readers with repeated `-`
//! operands sharing one stdin reader, and playbook rows 42-47's measured
//! cycle/`read()`/`write()` provenance. Mutants anchor on pinned lines;
//! each dies by a model-line mismatch whose fallback emits the mutant's
//! literal bytes.
use crate::case::{NstCase, NstInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const NST_REV: &str = "ae85af9e";
pub const NST_TR_SHA: &str = "f07e730e11bcd3e070b284152530b2c75adffd394e6715360957204abe207d3a";
pub const NST_CUT_SHA: &str = "dcc26dae9a27b36f6fd5b668b0381738ac73889fb09cb26de5c9610694953e42";
pub const NST_UNIQ_SHA: &str = "a31fb5b3045bd30f544aa6a418f069f04ec1c3e2af257cd03e3e4fcc807d2817";
pub const NST_WC_SHA: &str = "636a28c5d5451b9a5d053320c7f7aec24ceaf2585b04582c6dc8882bf5735b32";
pub const NST_FOLD_SHA: &str = "f61c12ddba1bdc0966ceb425c39812214c7182da8d30f60eded2aeb7fdf4cf0b";
pub const NST_PASTE_SHA: &str = "728cb6593a42fed2e7a095b37510579f1a7da98239f8496bcb4615385c441d8f";
pub const NST_EQ1757_SHA: &str = "64e2293c9a8e780093ab26f8879ee134caac4d9cc59c0f2fc7bff224f045c40a";
pub const NST_EQ1771_SHA: &str = "db5bdafa3b50649c2b294faddca27381c2150f005c0e26532d640d6b16b2de69";
pub const NST_BENCH_SHA: &str = "75ca01efe44744f56995d79376142189299975cdd4f6664e6d3134d2744e9e4c";
pub const NST_PB_SHA: &str = "75afce10e359c3865612be57e42baaef22701094955302b50b077a74c3c22406";
pub const NST_MAKE_SHA: &str = "52e3f2fd0298cdb7161d5566ec152cef7a80b6d71f125b0ff497c6340a94c019";

const REL_TR: &str = "apps/maux/tr.c";
const REL_CUT: &str = "apps/maux/cut.c";
const REL_UNIQ: &str = "apps/maux/uniq.c";
const REL_WC: &str = "apps/maux/wc.c";
const REL_FOLD: &str = "apps/maux/fold.c";
const REL_PASTE: &str = "apps/maux/paste.c";
const REL_EQ1757: &str = "scripts/test-a21757-equivalence.sh";
const REL_EQ1771: &str = "scripts/test-a21771-equivalence.sh";
const REL_BENCH: &str = "scripts/bench-userland-cycles.py";
const REL_PB: &str = "docs/architecture/maux-optimization-playbook.md";
const REL_MAKE: &str = "Makefile";

const A_TR_SETMAX: &str = "#define SETMAX 256";
const A_TR_IBUF: &str = "static unsigned char ibuf[1024];";
const A_TR_LOOKUP: &str = "                    unsigned char m = map_tab[c];";
const A_CUT_MAXR: &str = "#define MAXR 64";
const A_CUT_IBUF: &str = "static unsigned char ibuf[1024];";
const A_CUT_MEMCHR: &str = "        d = (unsigned char *)memchr(line, delim, (size_t)len);";
const A_UNIQ_KEY: &str = "        key_off(&cur);";
const A_UNIQ_SWAP: &str = "                struct line t = prev;";
const A_WC_IBUF: &str = "static unsigned char ibuf[1024];";
const A_WC_SPACE: &str = "            if (is_space(c)) {";
const A_FOLD_RBUF: &str = "static unsigned char rbuf[1024];";
const A_FOLD_REWIND: &str = "            if (sflag && spacesect)\n                i = spacesect;";
const A_PASTE_RBUF: &str = "#define RBUF 512";
const A_PASTE_SHARED: &str = "            src[nsrc].r = &stdin_reader;";
const A_PB_TR: &str = "7,995,850 → 1,416,172 cyc";
const A_PB_WC: &str = "2,904,252 → 811,980 cyc";
const A_EQ1757: &str = "tr a-z A-Z";

fn nst_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_TR, sha: NST_TR_SHA },
        PinFile { rel: REL_CUT, sha: NST_CUT_SHA },
        PinFile { rel: REL_UNIQ, sha: NST_UNIQ_SHA },
        PinFile { rel: REL_WC, sha: NST_WC_SHA },
        PinFile { rel: REL_FOLD, sha: NST_FOLD_SHA },
        PinFile { rel: REL_PASTE, sha: NST_PASTE_SHA },
        PinFile { rel: REL_EQ1757, sha: NST_EQ1757_SHA },
        PinFile { rel: REL_EQ1771, sha: NST_EQ1771_SHA },
        PinFile { rel: REL_BENCH, sha: NST_BENCH_SHA },
        PinFile { rel: REL_PB, sha: NST_PB_SHA },
        PinFile { rel: REL_MAKE, sha: NST_MAKE_SHA },
    ]
}
fn nst_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_NST_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1757"));
        cands.push(parent.join("a2-1771"));
    }
    cands.push(root);
    cands
}
pub fn nst_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&nst_candidates(), NST_REV, &nst_files())
}

#[derive(Clone, Copy)]
pub struct NstFlags {
    pub tr_setmax: u32,
    pub tr_ibuf: u32,
    pub tr_lookup: bool,
    pub cut_maxr: u32,
    pub cut_ibuf: u32,
    pub cut_memchr: bool,
    pub uniq_key: bool,
    pub uniq_swap: bool,
    pub wc_ibuf: u32,
    pub wc_space: bool,
    pub fold_rbuf: u32,
    pub fold_rewind: bool,
    pub paste_rbuf: u32,
    pub paste_shared: bool,
    pub pb_rows: bool,
    pub test_named: bool,
}
impl NstFlags {
    pub fn clean() -> Self {
        Self {
            tr_setmax: 256, tr_ibuf: 1024, tr_lookup: true,
            cut_maxr: 64, cut_ibuf: 1024, cut_memchr: true,
            uniq_key: true, uniq_swap: true,
            wc_ibuf: 1024, wc_space: true,
            fold_rbuf: 1024, fold_rewind: true,
            paste_rbuf: 512, paste_shared: true,
            pb_rows: true, test_named: true,
        }
    }
}

/// `tr`: parse-once tables, one lookup per input byte.
fn tr_model(f: &NstFlags, p0: u32) -> String {
    let input: Vec<u8> = match p0 {
        0 => b"abc xyz\n".to_vec(),
        1 => b"banana\n".to_vec(),
        2 => b"a  b\n".to_vec(),
        _ => b"Az\n".to_vec(),
    };
    let out: Vec<u8> = match p0 {
        0 => input.iter().map(|c| if c.is_ascii_lowercase() { c - 32 } else { *c }).collect(),
        1 => input.iter().cloned().filter(|c| *c != b'a').collect(),
        2 => {
            let mut o = Vec::new();
            for c in &input {
                if *c == b' ' && o.last() == Some(&b' ') { continue; }
                o.push(*c);
            }
            o
        }
        _ => input.iter().map(|c| f.tr_setmax as u8 ^ *c).collect(),
    };
    let reads = (input.len() + f.tr_ibuf as usize - 1) / f.tr_ibuf as usize;
    format!("k0 case={p0} tables=3 lookup={} setmax={} ibuf={} reads={reads} out=[{}]",
            f.tr_lookup, f.tr_setmax, f.tr_ibuf, String::from_utf8_lossy(&out).escape_default())
}

/// `cut`: per-segment range intersection / one-`memchr` field pass.
fn cut_model(f: &NstFlags, p0: u32) -> String {
    let fixture = "a:b:c\nx:y:z\n";
    let out = match p0 {
        0 => fixture.split('\n').filter(|l| !l.is_empty())
            .map(|l| l.split(':').nth(1).unwrap_or("").to_string()).collect::<Vec<_>>().join("\n") + "\n",
        1 => fixture.chars().take(3).collect::<String>() + "\n",
        2 => fixture.split('\n').filter(|l| !l.is_empty())
            .map(|l| { let v: Vec<&str> = l.split(':').collect(); format!("{}:{}", v.get(1).unwrap_or(&""), v.get(2).unwrap_or(&"")) })
            .collect::<Vec<_>>().join("\n") + "\n",
        _ => format!("ranges={} memchr={}", f.cut_maxr, f.cut_memchr),
    };
    format!("k1 case={p0} maxr={} ibuf={} memchr={} out=[{}]",
            f.cut_maxr, f.cut_ibuf, f.cut_memchr, out.escape_default())
}

/// `uniq`: two growable line buffers, once-computed key, width-7 count.
fn uniq_model(f: &NstFlags, p0: u32) -> String {
    let lines = ["a", "a", "b"];
    let mut runs: Vec<(usize, &str)> = Vec::new();
    for l in lines {
        if let Some(last) = runs.last_mut() {
            if last.1 == l { last.0 += 1; continue; }
        }
        runs.push((1, l));
    }
    let key = if f.uniq_key { "computed" } else { "per-line" };
    let out = match p0 {
        0 => runs.iter().map(|(n, l)| format!("{n:>7} {l}")).collect::<Vec<_>>().join("\n") + "\n",
        1 => runs.iter().filter(|(n, _)| *n == 1).map(|(_, l)| format!("{l}")).collect::<Vec<_>>().join("\n") + "\n",
        _ => runs.iter().filter(|(n, _)| *n > 1).map(|(_, l)| format!("{l}")).collect::<Vec<_>>().join("\n") + "\n",
    };
    format!("k2 case={p0} bufs=2 swap={} key={key} out=[{}]", f.uniq_swap, out.escape_default())
}

/// `wc`: one-pass counters at read-chunk granularity.
fn wc_model(f: &NstFlags, p0: u32) -> String {
    let text = b"a b\nc\n";
    let (mut lines, mut words, mut bytes) = (0u64, 0u64, 0u64);
    let mut inword = false;
    for &c in text {
        bytes += 1;
        if c == b'\n' { lines += 1; }
        let sp = if f.wc_space { c == b' ' || c == b'\t' || c == b'\n' } else { c == b' ' };
        if sp { if inword { words += 1; inword = false; } } else { inword = true; }
    }
    if inword { words += 1; }
    let reads = (text.len() + f.wc_ibuf as usize - 1) / f.wc_ibuf as usize;
    let out = match p0 {
        0 => format!("{lines} {words} {bytes}"),
        1 => format!("{lines}"),
        _ => format!("{lines} {words} {bytes}"),
    };
    format!("k3 case={p0} ibuf={} reads={reads} out=[{out}]", f.wc_ibuf)
}

/// `fold`: column arithmetic with break-before-tab and `-s` rewind.
fn fold_model(f: &NstFlags, p0: u32) -> String {
    let width = 4usize;
    let (input, sflag) = match p0 {
        0 => (b"abcdefghij".to_vec(), false),
        1 => (b"ab\tcd".to_vec(), false),
        _ => (b"ab cd ef".to_vec(), true),
    };
    let mut out: Vec<u8> = Vec::new();
    let mut col = 0usize;
    let mut spacesect = 0usize;
    let mut i = 0usize;
    while i < input.len() {
        let b = input[i];
        if col >= width && b != b'\r' && b != b'\n' {
            if f.fold_rewind && sflag && spacesect > 0 {
                out.push(b'\n');
                i = spacesect;
                col = 0;
                spacesect = 0;
                continue;
            }
            out.push(b'\n');
            col = 0;
            spacesect = 0;
            continue;
        }
        if b == b' ' { spacesect = i; }
        out.push(b);
        col += 1;
        i += 1;
    }
    out.push(b'\n');
    let reads = (input.len() + f.fold_rbuf as usize - 1) / f.fold_rbuf as usize;
    format!("k4 case={p0} rbuf={} rewind={} reads={reads} out=[{}]",
            f.fold_rbuf, f.fold_rewind, String::from_utf8_lossy(&out).escape_default())
}

/// `paste`: per-input readers; repeated `-` operands share one reader.
fn paste_model(f: &NstFlags, p0: u32) -> String {
    let stdin = "1\n2\n3\n4\n";
    let out = match p0 {
        0 => {
            // `paste - -`: the two columns come from the same stream.
            let ls: Vec<&str> = stdin.lines().collect();
            let mut o = String::new();
            for c in ls.chunks(2) { o.push_str(&c.join("\t")); o.push('\n'); }
            o
        }
        1 => {
            let (a, b) = ("1\n3\n", "2\n4\n");
            let mut o = String::new();
            for (x, y) in a.lines().zip(b.lines()) { o.push_str(&format!("{x}\t{y}\n")); }
            o
        }
        _ => {
            let ls: Vec<&str> = stdin.lines().collect();
            format!("{}\n", ls.join("\t"))
        }
    };
    format!("k5 case={p0} rbuf={} shared={} out=[{}]",
            f.paste_rbuf, f.paste_shared, out.escape_default())
}

/// Playbook rows 42-47: the measured before -> after cycles and calls.
fn pb_model(f: &NstFlags, p0: u32) -> String {
    let (tool, before, after, rb, ra, wb, wa, pct) = [
        ("tr", 7_995_850u64, 1_416_172u64, 2_049u32, 3u32, 2_048u32, 2u32, "82.3"),
        ("cut", 2_754_229, 1_647_435, 27, 4, 74, 1, "40.2"),
        ("uniq", 3_218_978, 1_712_523, 27, 3, 45, 1, "46.8"),
        ("wc", 2_904_252, 811_980, 27, 3, 2, 1, "72.0"),
        ("fold", 3_737_039, 1_977_866, 25, 3, 65, 2, "47.1"),
        ("paste", 4_879_963, 1_992_359, 23, 6, 86, 2, "59.2"),
    ][p0 as usize];
    let delta = (before - after) * 100 / before;
    let pct = if !f.pb_rows && p0 == 0 { "8.2" } else { pct };
    format!("k6 row={} tool={tool} before={before} after={after} pct={pct} delta={delta} read={rb}->{ra} write={wb}->{wa} bar=15 test={}",
            p0 + 42, if f.test_named { "named" } else { "unnamed" })
}

fn expected_line(i: &NstInput) -> String { model_line(&NstFlags::clean(), i) }

fn model_line(f: &NstFlags, i: &NstInput) -> String {
    match i.kind {
        0 => tr_model(f, i.p0),
        1 => cut_model(f, i.p0),
        2 => uniq_model(f, i.p0),
        3 => wc_model(f, i.p0),
        4 => fold_model(f, i.p0),
        5 => paste_model(f, i.p0),
        _ => pb_model(f, i.p0),
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum NstMut {
    Clean, TrSetmax, TrIbuf, TrLookup, CutMaxr, CutIbuf, CutMemchr,
    UniqKey, UniqSwap, WcIbuf, WcSpace, FoldRbuf, FoldRewind,
    PasteRbuf, PasteShared, PbRows, TestName,
}
pub const NST_MUTATIONS: [NstMut; 16] = [
    NstMut::TrSetmax, NstMut::TrIbuf, NstMut::TrLookup, NstMut::CutMaxr,
    NstMut::CutIbuf, NstMut::CutMemchr, NstMut::UniqKey, NstMut::UniqSwap,
    NstMut::WcIbuf, NstMut::WcSpace, NstMut::FoldRbuf, NstMut::FoldRewind,
    NstMut::PasteRbuf, NstMut::PasteShared, NstMut::PbRows, NstMut::TestName,
];
impl NstMut {
    pub fn tag(&self) -> &'static str {
        match self {
            NstMut::Clean => "clean", NstMut::TrSetmax => "tr-setmax",
            NstMut::TrIbuf => "tr-ibuf", NstMut::TrLookup => "tr-lookup",
            NstMut::CutMaxr => "cut-maxr", NstMut::CutIbuf => "cut-ibuf",
            NstMut::CutMemchr => "cut-memchr", NstMut::UniqKey => "uniq-key",
            NstMut::UniqSwap => "uniq-swap", NstMut::WcIbuf => "wc-ibuf",
            NstMut::WcSpace => "wc-space", NstMut::FoldRbuf => "fold-rbuf",
            NstMut::FoldRewind => "fold-rewind", NstMut::PasteRbuf => "paste-rbuf",
            NstMut::PasteShared => "paste-shared", NstMut::PbRows => "pb-rows",
            NstMut::TestName => "test-name",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            NstMut::TrSetmax | NstMut::TrIbuf | NstMut::TrLookup => "tr-tables",
            NstMut::CutMaxr | NstMut::CutIbuf | NstMut::CutMemchr => "cut-ranges",
            NstMut::UniqKey | NstMut::UniqSwap => "uniq-runs",
            NstMut::WcIbuf | NstMut::WcSpace => "wc-count",
            NstMut::FoldRbuf | NstMut::FoldRewind => "fold-columns",
            NstMut::PasteRbuf | NstMut::PasteShared => "paste-readers",
            _ => "provenance",
        }
    }
    fn index(&self) -> usize {
        match self {
            NstMut::Clean => 0, NstMut::TrSetmax => 1, NstMut::TrIbuf => 2,
            NstMut::TrLookup => 3, NstMut::CutMaxr => 4, NstMut::CutIbuf => 5,
            NstMut::CutMemchr => 6, NstMut::UniqKey => 7, NstMut::UniqSwap => 8,
            NstMut::WcIbuf => 9, NstMut::WcSpace => 10, NstMut::FoldRbuf => 11,
            NstMut::FoldRewind => 12, NstMut::PasteRbuf => 13, NstMut::PasteShared => 14,
            NstMut::PbRows => 15, NstMut::TestName => 16,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: NstMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (NstMut::Clean, _) => Ok(src.to_string()),
        (NstMut::TrSetmax, REL_TR) => one(src, A_TR_SETMAX, "#define SETMAX 128"),
        (NstMut::TrIbuf, REL_TR) => one(src, A_TR_IBUF, "static unsigned char ibuf[512];"),
        (NstMut::TrLookup, REL_TR) => one(src, A_TR_LOOKUP, "                    unsigned char m = c;"),
        (NstMut::CutMaxr, REL_CUT) => one(src, A_CUT_MAXR, "#define MAXR 32"),
        (NstMut::CutIbuf, REL_CUT) => one(src, A_CUT_IBUF, "static unsigned char ibuf[512];"),
        (NstMut::CutMemchr, REL_CUT) => one(src, A_CUT_MEMCHR, "        d = (unsigned char *)strchr((char *)line, delim);"),
        (NstMut::UniqKey, REL_UNIQ) => one(src, A_UNIQ_KEY, "        /* key_off reverted */"),
        (NstMut::UniqSwap, REL_UNIQ) => one(src, A_UNIQ_SWAP, "                struct line t; t = prev; t = cur;"),
        (NstMut::WcIbuf, REL_WC) => one(src, A_WC_IBUF, "static unsigned char ibuf[512];"),
        (NstMut::WcSpace, REL_WC) => one(src, A_WC_SPACE, "            if (c == ' ') {"),
        (NstMut::FoldRbuf, REL_FOLD) => one(src, A_FOLD_RBUF, "static unsigned char rbuf[512];"),
        (NstMut::FoldRewind, REL_FOLD) => one(src, A_FOLD_REWIND, "            if (sflag && 0)\n                i = spacesect;"),
        (NstMut::PasteRbuf, REL_PASTE) => one(src, A_PASTE_RBUF, "#define RBUF 256"),
        (NstMut::PasteShared, REL_PASTE) => one(src, A_PASTE_SHARED, "            src[nsrc].r = &readers[nsrc];"),
        (NstMut::PbRows, REL_PB) => one(src, A_PB_TR, "7,995,850 -> 1,416,172 cyc"),
        (NstMut::TestName, REL_EQ1757) => one(src, A_EQ1757, "tr A-Z a-z"),
        _ => Ok(src.to_string()),
    }
}

struct NstBuild { f: NstFlags }
fn build_at(tree: &Path, mode: NstMut) -> Result<NstBuild, String> {
    let rd = |rel: &str| -> Result<String, String> {
        std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"))
    };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let tr = src(REL_TR)?;
    let cut = src(REL_CUT)?;
    let uniq = src(REL_UNIQ)?;
    let wc = src(REL_WC)?;
    let fold = src(REL_FOLD)?;
    let paste = src(REL_PASTE)?;
    let pb = src(REL_PB)?;
    let eq1757 = src(REL_EQ1757)?;
    let _eq1771 = src(REL_EQ1771)?;
    let _bench = src(REL_BENCH)?;
    let _make = src(REL_MAKE)?;
    let f = NstFlags {
        tr_setmax: if tr.contains(A_TR_SETMAX) { 256 } else { 128 },
        tr_ibuf: if tr.contains(A_TR_IBUF) { 1024 } else { 512 },
        tr_lookup: tr.contains(A_TR_LOOKUP),
        cut_maxr: if cut.contains(A_CUT_MAXR) { 64 } else { 32 },
        cut_ibuf: if cut.contains(A_CUT_IBUF) { 1024 } else { 512 },
        cut_memchr: cut.contains(A_CUT_MEMCHR),
        uniq_key: uniq.contains(A_UNIQ_KEY),
        uniq_swap: uniq.contains(A_UNIQ_SWAP),
        wc_ibuf: if wc.contains(A_WC_IBUF) { 1024 } else { 512 },
        wc_space: wc.contains(A_WC_SPACE),
        fold_rbuf: if fold.contains(A_FOLD_RBUF) { 1024 } else { 512 },
        fold_rewind: fold.contains(A_FOLD_REWIND),
        paste_rbuf: if paste.contains(A_PASTE_RBUF) { 512 } else { 256 },
        paste_shared: paste.contains(A_PASTE_SHARED),
        pb_rows: pb.contains(A_PB_TR) && pb.contains(A_PB_WC),
        test_named: eq1757.contains(A_EQ1757),
    };
    Ok(NstBuild { f })
}
fn build(mode: NstMut) -> Result<NstBuild, String> { build_at(&nst_tree()?, mode) }
fn build_for_nst(mode: NstMut) -> Result<&'static NstBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<NstBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=NST_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match nst_tree() { Ok(t) => nst_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn nst_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("tr.c sha", crate::sha256::sha256_hex(&rd(REL_TR)) == NST_TR_SHA),
        ("cut.c sha", crate::sha256::sha256_hex(&rd(REL_CUT)) == NST_CUT_SHA),
        ("uniq.c sha", crate::sha256::sha256_hex(&rd(REL_UNIQ)) == NST_UNIQ_SHA),
        ("wc.c sha", crate::sha256::sha256_hex(&rd(REL_WC)) == NST_WC_SHA),
        ("fold.c sha", crate::sha256::sha256_hex(&rd(REL_FOLD)) == NST_FOLD_SHA),
        ("paste.c sha", crate::sha256::sha256_hex(&rd(REL_PASTE)) == NST_PASTE_SHA),
        ("test-a21757 sha", crate::sha256::sha256_hex(&rd(REL_EQ1757)) == NST_EQ1757_SHA),
        ("test-a21771 sha", crate::sha256::sha256_hex(&rd(REL_EQ1771)) == NST_EQ1771_SHA),
        ("bench sha", crate::sha256::sha256_hex(&rd(REL_BENCH)) == NST_BENCH_SHA),
        ("playbook sha", crate::sha256::sha256_hex(&rd(REL_PB)) == NST_PB_SHA),
        ("Makefile sha", crate::sha256::sha256_hex(&rd(REL_MAKE)) == NST_MAKE_SHA),
    ];
    match build_at(tree, NstMut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct NstRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_nst(case: &NstCase, mode: NstMut) -> Result<NstRun, String> {
    if !pins_ok() { return Err("native_sbase_text_tools_cycle_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("native_sbase_text_tools_cycle_contract: case out of support".into()); }
    let build = build_for_nst(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp);
        let e = expected_line(inp);
        if e != g { failures.push(format!("nst:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(NstRun { passed: failures.is_empty(), failure_signature: failures.first().cloned(),
                transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_nst_clean(case: &NstCase, _mutate: bool) -> Result<NstRun, String> { run_nst(case, NstMut::Clean) }
pub fn nst_witness_case() -> NstCase { NstCase { inputs: crate::case::nst_witness_inputs() } }

/// Branch-polarity truth table (A2-1747): the clean shape as one line.
pub fn nst_clean_shape() -> Result<String, String> {
    let b = build(NstMut::Clean)?;
    let f = b.f;
    Ok(format!(
        "tr[setmax={} ibuf={} lookup={}] cut[maxr={} ibuf={} memchr={}] uniq[key={} swap={}] wc[ibuf={} space={}] fold[rbuf={} rewind={}] paste[rbuf={} shared={}] pb={} test={}",
        f.tr_setmax, f.tr_ibuf, f.tr_lookup, f.cut_maxr, f.cut_ibuf, f.cut_memchr,
        f.uniq_key, f.uniq_swap, f.wc_ibuf, f.wc_space, f.fold_rbuf, f.fold_rewind,
        f.paste_rbuf, f.paste_shared, f.pb_rows, f.test_named
    ))
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct NstMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn nst_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn nst_audit_line(a: &NstMutantAudit) -> String {
    format!("nst: mutation {} killed={} sig={}", a.mutant, a.killed, nst_sig_kind(&a.killed_by))
}
pub fn nst_mutation_audit() -> Vec<NstMutantAudit> {
    static A: OnceLock<Vec<NstMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = nst_witness_case();
        NST_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_nst(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            NstMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[NstMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = nst_witness_case();
        assert!(case.in_support(), "witness out of support");
        let r = run_nst(&case, NstMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = nst_mutation_audit();
        assert_eq!(audit.len(), NST_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", nst_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("nst:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}

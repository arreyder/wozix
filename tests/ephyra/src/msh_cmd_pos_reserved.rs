//! ROCK Slice 191 `msh_cmd_pos_reserved` (A2-1955): lock the A2-1944 (F1)
//! reserved-word command-position contract of `msh.c`.
//!
//! `cmd_pos(base, q)` decides whether the word ending just before `q` is in
//! command position: at the start, after `; & | ( )` or a newline, or after
//! the words `then do else elif { !`.  `kw_at` accepts a reserved word only
//! when it is separator-delimited and in command position (`in` stays
//! positional).  The F1 defect was `kw_at` accepting a keyword after any
//! whitespace, so `echo for` swallowed the rest of the script as an
//! unterminated loop and `echo done` inside a body closed it early.
//!
//! This slice is a deterministic host model of the scanner
//! (`cmd_pos`/`kw_at`/`compound_kind`/`skip_compound`/`skip_qcmt`) over
//! generated scripts: reserved words in argument position, inside quotes or
//! command substitutions, after redirections, or as prefixes must not be
//! keywords; real compounds (for/if/elif/else/nested/while/until/case,
//! pipe/&&/!/brace bodies) must balance and terminate.
//!
//! Mutants inject the defect classes: the original F1 argument match, a
//! missing word boundary after `then`/`do`/`else`/`elif`/`{`/`!`, case
//! folding, a missing separator check before/after the word, dropping the
//! `; & | ( )` command-position resets, not skipping whitespace backwards,
//! making `in` positional, not skipping quotes or comments, collapsing the
//! nested loop-opener equivalence, and skipping a closer by the wrong
//! length.

use crate::case::{McpCase, McpInput};
use serde::{Deserialize, Serialize};
use std::collections::BTreeSet;
use std::sync::OnceLock;

pub const MCP_MAX_INPUTS: usize = 32;
pub const MCP_WORDS: [&str; 13] = [
    "for", "if", "while", "until", "case", "do", "done", "then", "fi", "esac", "else", "elif", "in",
];
const OPENERS: [&str; 5] = ["if", "while", "until", "for", "case"];
const POS_WORDS: [&str; 6] = ["then", "do", "else", "elif", "{", "!"];

fn is_ws(c: u8) -> bool {
    c == b' ' || c == b'\t'
}
fn is_sep(c: u8) -> bool {
    c == 0 || b" \t\n;&|()".contains(&c)
}
fn sep_at(s: &[u8], i: usize) -> bool {
    s.get(i).map(|c| is_sep(*c)).unwrap_or(true)
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum McpMut {
    Clean,
    ArgMatch,
    PrefixMatch,
    CaseFold,
    NoSepAfter,
    NoSepBefore,
    SepResetMissing,
    WsNotSkipped,
    InNotPositional,
    NoQuoteSkip,
    NoCommentSkip,
    OpenerKindCollapse,
    CloserLength,
}
pub const MCP_MUTATIONS: [McpMut; 12] = [
    McpMut::ArgMatch,
    McpMut::PrefixMatch,
    McpMut::CaseFold,
    McpMut::NoSepAfter,
    McpMut::NoSepBefore,
    McpMut::SepResetMissing,
    McpMut::WsNotSkipped,
    McpMut::InNotPositional,
    McpMut::NoQuoteSkip,
    McpMut::NoCommentSkip,
    McpMut::OpenerKindCollapse,
    McpMut::CloserLength,
];
impl McpMut {
    pub fn tag(&self) -> &'static str {
        match self {
            McpMut::Clean => "clean",
            McpMut::ArgMatch => "argument-position-match",
            McpMut::PrefixMatch => "then-prefix-match",
            McpMut::CaseFold => "case-fold",
            McpMut::NoSepAfter => "no-sep-after",
            McpMut::NoSepBefore => "no-sep-before",
            McpMut::SepResetMissing => "missing-sep-reset",
            McpMut::WsNotSkipped => "ws-not-skipped",
            McpMut::InNotPositional => "in-not-positional",
            McpMut::NoQuoteSkip => "quote-not-skipped",
            McpMut::NoCommentSkip => "comment-not-skipped",
            McpMut::OpenerKindCollapse => "loop-opener-collapse",
            McpMut::CloserLength => "closer-wrong-length",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            McpMut::Clean => "clean",
            McpMut::ArgMatch | McpMut::SepResetMissing | McpMut::InNotPositional => "command-position",
            McpMut::PrefixMatch | McpMut::WsNotSkipped => "word-boundary",
            McpMut::CaseFold | McpMut::NoSepAfter | McpMut::NoSepBefore => "token-boundary",
            McpMut::NoQuoteSkip | McpMut::NoCommentSkip => "skipping",
            McpMut::OpenerKindCollapse | McpMut::CloserLength => "compound-balance",
        }
    }
    fn index(&self) -> usize {
        match self {
            McpMut::Clean => 0,
            McpMut::ArgMatch => 1,
            McpMut::PrefixMatch => 2,
            McpMut::CaseFold => 3,
            McpMut::NoSepAfter => 4,
            McpMut::NoSepBefore => 5,
            McpMut::SepResetMissing => 6,
            McpMut::WsNotSkipped => 7,
            McpMut::InNotPositional => 8,
            McpMut::NoQuoteSkip => 9,
            McpMut::NoCommentSkip => 10,
            McpMut::OpenerKindCollapse => 11,
            McpMut::CloserLength => 12,
        }
    }
}

fn word_eq(s: &[u8], at: usize, kw: &str, mode: McpMut) -> bool {
    let k = kw.as_bytes();
    if at + k.len() > s.len() {
        return false;
    }
    if mode == McpMut::CaseFold {
        s[at..at + k.len()].eq_ignore_ascii_case(k)
    } else {
        &s[at..at + k.len()] == k
    }
}

/// A2-1944 `cmd_pos`, plus the word-boundary check the fix implies
/// (`xthen if` must not count) that the shipped code omits.
fn cmd_pos(s: &[u8], q: usize, mode: McpMut) -> bool {
    let mut i = q;
    loop {
        if i == 0 {
            return true;
        }
        i -= 1;
        let c = s[i];
        if !is_ws(c) {
            break;
        }
        if mode == McpMut::WsNotSkipped {
            return false;
        }
    }
    let c = s[i];
    let reset: &[u8] = if mode == McpMut::SepResetMissing { b"\n" } else { b";&|()\n" };
    if reset.contains(&c) {
        return true;
    }
    for w in POS_WORDS {
        let n = w.len();
        if n > i + 1 {
            continue;
        }
        let start = i + 1 - n;
        let boundary_ok = start == 0 || is_sep(s[start - 1]);
        if mode == McpMut::PrefixMatch || boundary_ok {
            if &s[start..=i] == w.as_bytes() {
                return true;
            }
        }
    }
    false
}

fn kw_at(s: &[u8], p: usize, kw: &str, mode: McpMut) -> bool {
    if p >= s.len() {
        return false;
    }
    let before_ok = mode == McpMut::NoSepBefore || p == 0 || is_sep(s[p - 1]);
    let after_ok = mode == McpMut::NoSepAfter || sep_at(s, p + kw.len());
    let positional = match mode {
        McpMut::ArgMatch => true,
        McpMut::InNotPositional => cmd_pos(s, p, mode),
        _ => kw == "in" || cmd_pos(s, p, mode),
    };
    before_ok && word_eq(s, p, kw, mode) && after_ok && positional
}

fn compound_kind(s: &[u8], p: usize, mode: McpMut) -> u8 {
    if p >= s.len() {
        return 0;
    }
    if s[p] == b'(' {
        return 1;
    }
    if s[p] == b'{' && sep_at(s, p + 1) {
        return 2;
    }
    for (i, kw) in OPENERS.iter().enumerate() {
        if kw_at(s, p, kw, mode) {
            return 3 + i as u8;
        }
    }
    0
}

/// `skip_qcmt`: quotes, backticks, escapes and `$(`/`${` skip as atoms;
/// `#` at a separator starts a comment.  Returns the resume position.
fn skip_qcmt(s: &[u8], p: usize, mode: McpMut) -> Option<usize> {
    let c = *s.get(p)?;
    if c == b'#' && (p == 0 || is_sep(s[p - 1])) {
        if mode == McpMut::NoCommentSkip {
            return None;
        }
        let mut i = p;
        while i < s.len() && s[i] != b'\n' {
            i += 1;
        }
        return Some(i);
    }
    if c == b'\'' || c == b'"' || c == b'`' {
        if mode == McpMut::NoQuoteSkip {
            return None;
        }
        let mut i = p + 1;
        while i < s.len() && s[i] != c {
            i += 1;
        }
        return Some((i + 1).min(s.len()));
    }
    if c == b'\\' {
        return Some((p + 2).min(s.len()));
    }
    if c == b'$' && s.get(p + 1) == Some(&b'(') {
        let mut i = p + 2;
        while i < s.len() && s[i] != b')' {
            i += 1;
        }
        return Some((i + 1).min(s.len()));
    }
    if c == b'$' && s.get(p + 1) == Some(&b'{') {
        let mut i = p + 2;
        while i < s.len() && s[i] != b'}' {
            i += 1;
        }
        return Some((i + 1).min(s.len()));
    }
    None
}

/// `skip_compound`: returns (resume position, closed).
fn skip_compound(s: &[u8], p: usize, mode: McpMut) -> (usize, bool) {
    let k = compound_kind(s, p, mode);
    if k == 0 {
        return (p, true);
    }
    let mut p = p + 1;
    let mut d: i32 = 1;
    while p < s.len() && d > 0 {
        if let Some(nx) = skip_qcmt(s, p, mode) {
            p = nx;
            continue;
        }
        if k == 1 {
            if s[p] == b'(' {
                d += 1;
            } else if s[p] == b')' {
                d -= 1;
            }
        } else if k == 2 {
            if (p == 0 || is_sep(s[p - 1])) && sep_at(s, p + 1) {
                if s[p] == b'{' {
                    d += 1;
                } else if s[p] == b'}' {
                    d -= 1;
                }
            }
        } else {
            let c = compound_kind(s, p, mode);
            let share = k >= 4 && k <= 6 && c >= 4 && c <= 6;
            let nest = if mode == McpMut::OpenerKindCollapse { c == k } else { c == k || share };
            if nest {
                d += 1;
            } else {
                let closer = if k == 3 { "fi" } else if k == 7 { "esac" } else { "done" };
                if kw_at(s, p, closer, mode) {
                    let adv = if mode == McpMut::CloserLength {
                        if closer.len() == 2 {
                            4
                        } else {
                            2
                        }
                    } else {
                        closer.len()
                    };
                    p += adv;
                    d -= 1;
                    continue;
                }
            }
        }
        p += 1;
    }
    (p.min(s.len()), d <= 0)
}

#[derive(Default)]
struct Classified {
    hits: Vec<(usize, u8)>,
    openers: Vec<(usize, u8, usize)>,
    bal: bool,
    swallow: bool,
    stray: bool,
}

fn classify(s: &[u8], mode: McpMut) -> Classified {
    let mut out = Classified { bal: true, ..Default::default() };
    let mut p = 0usize;
    while p < s.len() {
        if let Some(nx) = skip_qcmt(s, p, mode) {
            p = nx;
            continue;
        }
        for (i, w) in MCP_WORDS.iter().enumerate() {
            if kw_at(s, p, w, mode) {
                out.hits.push((p, i as u8));
            }
        }
        if kw_at(s, p, "done", mode) || kw_at(s, p, "fi", mode) || kw_at(s, p, "esac", mode) {
            out.stray = true;
            out.bal = false;
        }
        let k = compound_kind(s, p, mode);
        if k != 0 {
            let (end, closed) = skip_compound(s, p, mode);
            out.openers.push((p, k, end));
            if !closed {
                out.swallow = true;
                out.bal = false;
                break;
            }
            p = end;
            continue;
        }
        p += 1;
    }
    out
}

/// Deterministic script per input.  `kind` selects the template family,
/// `a` the variant within it, `c` bit0 uppercases reserved words in the
/// argument-position family.
fn fixture(inp: &McpInput) -> Vec<u8> {
    let a = inp.a as usize;
    let w = MCP_WORDS[a % MCP_WORDS.len()];
    let w2 = MCP_WORDS[(a / MCP_WORDS.len()) % MCP_WORDS.len()];
    let shown = if inp.c & 1 == 1 { w.to_ascii_uppercase() } else { w.to_string() };
    let s: String = match inp.kind {
        0 => {
            if inp.c & 1 == 1 {
                format!("{shown} x\n")
            } else {
                format!("echo {shown}\necho AFTER\n")
            }
        }
        1 => format!("echo x {shown} y; echo AFTER\n"),
        2 => match a % 13 {
            0 => "for i in a b c; do echo $i; done\necho AFTER\n".into(),
            1 => "if true; then echo ok; fi\necho AFTER\n".into(),
            2 => "if false\nthen\n echo a\nelif true\nthen\n echo b\nelse\n echo c\nfi\necho AFTER\n".into(),
            3 => "if true; then if false; then echo x; else echo y; fi; fi; echo AFTER\n".into(),
            4 => "i=0; while test $i != 3; do echo $i; i=$((i+1)); done; echo AFTER\n".into(),
            5 => "i=0; until test $i = 2; do echo until $i; i=$((i+1)); done; echo AFTER\n".into(),
            6 => "case b in a) echo A;; b) echo case B;; esac; echo AFTER\n".into(),
            7 => "case x in x) for j in 1; do echo for $j; done;; esac; echo AFTER\n".into(),
            8 => "for i in 1; do for j in 2; do echo $i$j; done; done; echo AFTER\n".into(),
            9 => "echo q | while read l; do echo got $l; done; echo AFTER\n".into(),
            10 => "true && if true; then echo y; fi; echo AFTER\n".into(),
            11 => "! if false; then :; fi; echo AFTER\n".into(),
            _ => "{ for i in z; do echo $i; done; }; echo AFTER\n".into(),
        },
        3 => match a % 2 {
            0 => "for i in 1 2; do echo done $i; done; echo AFTER\n".into(),
            _ => "if true; then echo fi then; else echo no; fi; echo AFTER\n".into(),
        },
        4 => match a % 2 {
            0 => "echo \"(for)\"\necho AFTER\n".into(),
            _ => "echo '(if)'\necho AFTER\n".into(),
        },
        5 => "echo x # ; for y\necho AFTER\n".into(),
        6 => {
            let pre = ["then", "do", "else", "elif"][a % 4];
            let kw = ["if", "for", "while", "until"][(a / 4) % 4];
            format!("x{pre} {kw}\n")
        }
        7 => format!("{shown}x\n"),
        8 => {
            let pre = ["then", "do", "else", "elif"][a % 4];
            let kw = ["if", "for", "while", "until"][(a / 4) % 4];
            format!("{pre}{kw}\n")
        }
        9 => "for i in a b; do echo $i; done\necho in x\n".into(),
        10 => match a % 3 {
            0 => "echo q | while read l; do echo got $l; done; echo AFTER\n".into(),
            1 => "true && if true; then echo y; fi; echo AFTER\n".into(),
            _ => "! if false; then :; fi; echo AFTER\n".into(),
        },
        11 => match a % 3 {
            0 => "for i in 1; do for j in 2; do echo $i$j; done; done; echo AFTER\n".into(),
            1 => "for i in 1; do while false; do echo x; done; echo y; done\n".into(),
            _ => "if true; then if false; then echo x; else echo y; fi; fi; echo AFTER\n".into(),
        },
        _ => format!("echo {w}{w2}\n"),
    };
    s.into_bytes()
}

fn model_line(mode: McpMut, inp: &McpInput) -> String {
    let s = fixture(inp);
    let c = classify(&s, mode);
    let mut dig = Vec::new();
    for (p, w) in &c.hits {
        dig.extend_from_slice(&(*p as u32).to_le_bytes());
        dig.push(*w);
    }
    dig.push(0xFE);
    for (p, k, end) in &c.openers {
        dig.extend_from_slice(&(*p as u32).to_le_bytes());
        dig.push(*k);
        dig.extend_from_slice(&(*end as u32).to_le_bytes());
    }
    let ok = c.bal && !c.swallow && !c.stray;
    format!(
        "mcp kind={} a={} b={} c={} len={} hits={} openers={} bal={} swallow={} stray={} ok={} digest={}",
        inp.kind,
        inp.a,
        inp.b,
        inp.c,
        s.len(),
        c.hits.len(),
        c.openers.len(),
        c.bal,
        c.swallow,
        c.stray,
        ok,
        &crate::sha256::sha256_hex(&dig)[..12]
    )
}

pub fn mcp_witness_inputs() -> Vec<McpInput> {
    let mk = |kind: u8, a: u32, c: u32| McpInput { kind, a, b: 0, c };
    vec![
        mk(0, 0, 0),   // echo for
        mk(0, 0, 1),   // echo FOR (case)
        mk(1, 2, 0),   // echo x while y
        mk(2, 0, 0),   // real for
        mk(2, 1, 0),   // real if (fi closer)
        mk(2, 3, 0),   // nested if (then if)
        mk(2, 4, 0),   // real while
        mk(2, 9, 0),   // pipe while
        mk(2, 10, 0),  // && if
        mk(2, 11, 0),  // ! if
        mk(3, 0, 0),   // echo done in a for body
        mk(3, 1, 0),   // echo fi then in an if body
        mk(4, 0, 0),   // echo "(for)"
        mk(4, 1, 0),   // echo '(if)'
        mk(5, 0, 0),   // comment with ; for
        mk(6, 0, 0),   // xthen if
        mk(6, 1, 0),   // xdo for
        mk(7, 0, 0),   // forx (no separator after)
        mk(8, 0, 0),   // xfor (no separator before)
        mk(9, 0, 0),   // for i in ... (in positional)
        mk(10, 0, 0),  // pipe reset
        mk(10, 1, 0),  // && reset
        mk(10, 2, 0),  // ! reset
        mk(11, 1, 0),  // for ... do while ... done (loop opener sharing)
        mk(11, 2, 0),  // nested if/if
    ]
}
pub fn mcp_witness_case() -> McpCase {
    McpCase { inputs: mcp_witness_inputs() }
}

/// Truth-table shape: witness totals the model depends on.
pub fn mcp_clean_shape() -> Result<String, String> {
    let mut hits = 0usize;
    let mut openers = 0usize;
    let mut bad = 0usize;
    for inp in mcp_witness_inputs() {
        let line = model_line(McpMut::Clean, &inp);
        let get = |k: &str| -> String {
            line.split(' ')
                .find(|p| p.starts_with(&format!("{k}=")))
                .map(|p| p[k.len() + 1..].to_string())
                .unwrap_or_default()
        };
        hits += get("hits").parse().unwrap_or(0);
        openers += get("openers").parse().unwrap_or(0);
        if get("ok") != "true" {
            bad += 1;
        }
    }
    Ok(format!("witness[inputs={} hits={} openers={} unbalanced={}]", mcp_witness_inputs().len(), hits, openers, bad))
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct McpRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

pub fn run_mcp(case: &McpCase, mode: McpMut) -> Result<McpRun, String> {
    if !case.in_support() {
        return Err("msh_cmd_pos_reserved: case out of support".into());
    }
    let mut failures: Vec<String> = Vec::new();
    let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(mode, inp);
        let e = model_line(McpMut::Clean, inp);
        if e != g {
            failures.push(format!("mcp:line{i}:exp={e}:got={g}"));
        }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(McpRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}
pub fn run_mcp_clean(case: &McpCase, _m: bool) -> Result<McpRun, String> {
    run_mcp(case, McpMut::Clean)
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct McpMutantAudit {
    pub mutant: String,
    pub family: String,
    pub killed: bool,
    pub killed_by: String,
}
fn sig_kind(k: &str) -> String {
    if k == "survived" {
        "survived".into()
    } else if k.starts_with("build-error:") {
        "build-error".into()
    } else {
        k.split(':').nth(1).unwrap_or("fail").to_string()
    }
}
pub fn mcp_audit_line(a: &McpMutantAudit) -> String {
    format!("mcp: mutation {} killed={} sig={}", a.mutant, a.killed, sig_kind(&a.killed_by))
}
pub fn mcp_mutation_audit() -> Vec<McpMutantAudit> {
    static A: OnceLock<Vec<McpMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = mcp_witness_case();
        MCP_MUTATIONS
            .iter()
            .map(|&m| {
                let (killed, by) = match run_mcp(&case, m) {
                    Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                    Ok(_) => (false, "survived".to_string()),
                    Err(e) => (true, format!("build-error:{e}")),
                };
                McpMutantAudit { mutant: m.tag().into(), family: m.family().into(), killed, killed_by: by }
            })
            .collect()
    })
    .clone()
}
pub fn write_audit_json(audit: &[McpMutantAudit], path: &std::path::Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = mcp_witness_case();
        assert!(case.in_support());
        let r = run_mcp(&case, McpMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = mcp_mutation_audit();
        assert_eq!(audit.len(), MCP_MUTATIONS.len());
        assert!(audit.len() >= 8);
        for a in &audit {
            eprintln!("{}", mcp_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}

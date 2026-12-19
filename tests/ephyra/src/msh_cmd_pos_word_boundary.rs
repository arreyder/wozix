//! ROCK Slice 195 `msh_cmd_pos_word_boundary` (A2-1986): lock the A2-1975
//! (`9b332676`) command-position **word boundary** contract of `msh.c`.
//!
//! `cmd_pos(base, q)` decides whether the token starting at `q` sits in
//! command position: it walks back over spaces/tabs, and answers yes when
//! the preceding character is one of `; & | ( ) \n` (or `q` is `base`),
//! or when the text ending at that character is one of the positional
//! words `then do else elif { !` -- **as a whole word**.  A2-1944 (F1)
//! taught `kw_at` that a keyword needs a separator around it; A2-1975
//! found the missing half: `cmd_pos` compared only the word suffix, so
//! `echo xthen if` put the `if` in command position and swallowed the rest
//! of the script as an unterminated compound.  The fix is one clause:
//! `if (i == n && (n == off + 1 || is_sep(q[-n]))) return 1;` -- the word
//! must start at `base` or be preceded by a separator.
//!
//! This slice is a deterministic host model of `cmd_pos` over generated
//! command prefixes.  Every fixture states the expected answer **by
//! construction** (the template placed the token there), so the oracle is
//! the script structure, not a second scan of the same bytes: start of
//! buffer, after `; & | ( )`, after a newline, a tab, a real positional
//! word, and the false cases the fix creates (`echo xthen if`, `echo xdo
//! for`, `echo xelse while`, `echo xelif until`, a near-word, an
//! uppercase word, a non-positional preceding word).
//!
//! The TCB boundary is pinned: `apps/maux/msh.c` at `9b332676` is resolved
//! and SHA-256-verified, the positional-word table is **parsed out of the
//! pinned literal** `"\4then\2do\4else\4elif\1{\1!"` (so the model cannot
//! drift from the source's table), the fix line and the boundary helpers
//! are asserted verbatim, `9b332676^` is asserted to lack the boundary
//! clause (the slice locks the fix, not the status quo), and the project's
//! own A2-1975 acceptance vectors in `scripts/test-a21944-msh-reserved.sh`
//! are pinned as the witness pairs.
//!
//! Mutants inject: the F1 argument-position defect, the A2-1975 prefix
//! defect (suffix match without a word boundary), a missing start-of-buffer
//! term, space-only whitespace, `is_sep` without newline / without `)`, a
//! case-folded word, a shortened `else`, last-character-only matching, no
//! whitespace skip, `q == base` not a command position, and a reset set
//! without `;` plus a word table without `!`.

use crate::case::{McbCase, McbInput};
use serde::{Deserialize, Serialize};
use std::collections::BTreeSet;
use std::path::{Path, PathBuf};
use std::sync::OnceLock;

// --- TCB pins -------------------------------------------------------------
const REL_MSH: &str = "apps/maux/msh.c";
const REL_TEST: &str = "scripts/test-a21944-msh-reserved.sh";
const MCB_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";
const MCB_PARENT: &str = "9b33267602a03026214f74ba1ef6fd5062c8152f^";
const MCB_MSH_SHA: &str = "65e701b6830b510b6f4aef86c70fc47cc0816714d9ae79f4bdeb067d127be718";
const MCB_TEST_SHA: &str = "cfb467a308491c8091c57c558e4704ee6ffa43456750ed8a73887a492b9d5b94";

/// The positional-word table as the pinned source literally spells it.
pub const MCB_TABLE_LITERAL: &str = "\\4then\\2do\\4else\\4elif\\1{\\1!";
/// Decoded (word, len) pairs of that literal -- the model's table.
pub const MCB_POS_WORDS: [(&str, u8); 6] =
    [("then", 4), ("do", 2), ("else", 4), ("elif", 4), ("{", 1), ("!", 1)];
/// The reset characters of the pinned `if (c == ';' || ...)` clause.
pub const MCB_RESET: &[u8] = b";&|()\n";
/// The separator set of the pinned `is_sep`.
pub const MCB_SEP: &[u8] = b" \t\n;&|()";

pub const MCB_MAX_INPUTS: usize = 32;
pub const MCB_MAX_KIND: u8 = 16;

fn mcb_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_MSH, sha: MCB_MSH_SHA },
        PinFile { rel: REL_TEST, sha: MCB_TEST_SHA },
    ]
}

fn mcb_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_MCB_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1975"));
    }
    cands.push(root);
    cands
}

pub fn mcb_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&mcb_candidates(), MCB_REV, &mcb_files())
}

/// Decode `"\4then\2do\4else\4elif\1{\1!"`: a length byte, that many bytes,
/// repeated.  The model's table is derived from the source, not copied.
pub fn mcb_decode_table(lit: &str) -> Vec<(String, u8)> {
    // the source spells the table as C octal escapes (`"\4then..."`), so
    // unescape first: 0x04 't' 'h' 'e' 'n' 0x02 'd' 'o' ...
    let s = lit.as_bytes();
    let mut b: Vec<u8> = Vec::new();
    let mut k = 0;
    while k < s.len() {
        if s[k] == b'\\' && k + 1 < s.len() && s[k + 1].is_ascii_digit() {
            let mut j = k + 1;
            let mut v: u32 = 0;
            while j < s.len() && s[j].is_ascii_digit() && j - k <= 3 {
                v = v * 8 + (s[j] - b'0') as u32;
                j += 1;
            }
            b.push(v as u8);
            k = j;
        } else {
            b.push(s[k]);
            k += 1;
        }
    }
    let mut out = Vec::new();
    let mut i = 0;
    while i < b.len() {
        let n = b[i] as usize;
        if n == 0 || i + 1 + n > b.len() {
            break;
        }
        out.push((String::from_utf8_lossy(&b[i + 1..i + 1 + n]).to_string(), n as u8));
        i += 1 + n;
    }
    out
}

fn git_show(spec: &str) -> Vec<u8> {
    let out = std::process::Command::new("git")
        .arg("-C")
        .arg(crate::driver::root())
        .arg("show")
        .arg(spec)
        .output();
    match out {
        Ok(o) if o.status.success() => o.stdout,
        _ => Vec::new(),
    }
}

/// Boundary assertions against the pinned msh source, its parent, and the
/// project's own A2-1975 acceptance vectors.
pub fn mcb_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let msh = String::from_utf8_lossy(&std::fs::read(tree.join(REL_MSH)).unwrap_or_default()).to_string();
    let test = String::from_utf8_lossy(&std::fs::read(tree.join(REL_TEST)).unwrap_or_default()).to_string();
    let base = String::from_utf8_lossy(&git_show(&format!("{MCB_PARENT}:{REL_MSH}"))).to_string();
    let lit = msh.split("for (t = \"").nth(1).and_then(|r| r.split('"').next()).unwrap_or("");
    let table = mcb_decode_table(lit);
    let mut v = vec![
        ("msh sha", crate::sha256::sha256_hex(&std::fs::read(tree.join(REL_MSH)).unwrap_or_default()) == MCB_MSH_SHA),
        ("test sha", crate::sha256::sha256_hex(&std::fs::read(tree.join(REL_TEST)).unwrap_or_default()) == MCB_TEST_SHA),
        ("table literal", lit == MCB_TABLE_LITERAL),
        ("table decodes to the model", table
            == MCB_POS_WORDS.iter().map(|(w, n)| (w.to_string(), *n)).collect::<Vec<_>>()),
        ("table covers every positional word", table.len() == MCB_POS_WORDS.len()),
        // the fix itself, verbatim
        ("boundary clause", msh.contains("if (i == n && (n == off + 1 || is_sep(q[-n]))) return 1;")),
        ("start-of-buffer term", msh.contains("do { if (q == base) return 1; c = *--q; } while (is_ws(c));")),
        ("reset clause", msh.contains("if (c == ';' || c == '&' || c == '|' || c == '(' || c == ')' || c == '\\n') return 1;")),
        ("is_ws", msh.contains("static u8 is_ws(char c) { return (u8)(c == ' ' || c == '\\t'); }")),
        ("is_sep", msh.contains("static NOINLINE u8 is_sep(char c) { return (u8)(!c || strchr(\" \\t\\n;&|()\", c) != 0); }")),
        ("word compare", msh.contains("for (i = 0; i < n && q[1 - n + i] == t[1 + i]; ++i) {}")),
        // the slice locks the FIX: the parent must lack the boundary clause
        ("parent lacks boundary clause", !base.is_empty() && base.contains("if (i == n) return 1;") && !base.contains("q[-n]")),
        // the project's own acceptance vectors for A2-1975
        ("A2-1975 acceptance vectors", test.contains("for pair in 'xthen if' 'xdo for' 'xelse while' 'xelif until'; do")),
    ];
    v.push(("reset set matches the model", MCB_RESET == b";&|()\n"));
    v.push(("separator set matches the model", MCB_SEP == b" \t\n;&|()"));
    v
}

// --- mutants --------------------------------------------------------------
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum McbMut {
    Clean,
    ArgMatch,
    PrefixMatch,
    NoStartTerm,
    StartNotPos,
    WsSpaceOnly,
    NoSkipWs,
    SepNoNewline,
    SepNoParen,
    CaseFold,
    ShortElse,
    LastCharOnly,
    NoResetSemi,
    NoTableBang,
}
pub const MCB_MUTATIONS: [McbMut; 13] = [
    McbMut::ArgMatch,
    McbMut::PrefixMatch,
    McbMut::NoStartTerm,
    McbMut::StartNotPos,
    McbMut::WsSpaceOnly,
    McbMut::NoSkipWs,
    McbMut::SepNoNewline,
    McbMut::SepNoParen,
    McbMut::CaseFold,
    McbMut::ShortElse,
    McbMut::LastCharOnly,
    McbMut::NoResetSemi,
    McbMut::NoTableBang,
];
impl McbMut {
    pub fn tag(&self) -> &'static str {
        match self {
            McbMut::Clean => "clean",
            McbMut::ArgMatch => "argument-position-match",
            McbMut::PrefixMatch => "word-boundary-missing",
            McbMut::NoStartTerm => "no-start-of-buffer-term",
            McbMut::StartNotPos => "base-not-command-position",
            McbMut::WsSpaceOnly => "space-only-whitespace",
            McbMut::NoSkipWs => "whitespace-not-skipped",
            McbMut::SepNoNewline => "sep-without-newline",
            McbMut::SepNoParen => "sep-without-rparen",
            McbMut::CaseFold => "case-folded-word",
            McbMut::ShortElse => "shortened-else",
            McbMut::LastCharOnly => "last-char-only",
            McbMut::NoResetSemi => "reset-without-semicolon",
            McbMut::NoTableBang => "table-without-bang",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            McbMut::Clean => "clean",
            McbMut::ArgMatch | McbMut::StartNotPos | McbMut::NoResetSemi => "command-position",
            McbMut::PrefixMatch | McbMut::NoStartTerm | McbMut::LastCharOnly => "word-boundary",
            McbMut::WsSpaceOnly | McbMut::NoSkipWs => "whitespace",
            McbMut::SepNoNewline | McbMut::SepNoParen => "token-boundary",
            McbMut::CaseFold | McbMut::ShortElse | McbMut::NoTableBang => "word-table",
        }
    }
    fn index(&self) -> usize {
        match self {
            McbMut::Clean => 0,
            McbMut::ArgMatch => 1,
            McbMut::PrefixMatch => 2,
            McbMut::NoStartTerm => 3,
            McbMut::StartNotPos => 4,
            McbMut::WsSpaceOnly => 5,
            McbMut::NoSkipWs => 6,
            McbMut::SepNoNewline => 7,
            McbMut::SepNoParen => 8,
            McbMut::CaseFold => 9,
            McbMut::ShortElse => 10,
            McbMut::LastCharOnly => 11,
            McbMut::NoResetSemi => 12,
            McbMut::NoTableBang => 13,
        }
    }
}

// --- the model (msh cmd_pos) ---------------------------------------------
fn is_ws(c: u8, m: McbMut) -> bool {
    if m == McbMut::WsSpaceOnly {
        c == b' '
    } else {
        c == b' ' || c == b'\t'
    }
}

fn is_sep(c: u8, m: McbMut) -> bool {
    if c == 0 {
        return true; // the pinned is_sep counts NUL as a separator
    }
    match m {
        McbMut::SepNoNewline => b" \t;&|()".contains(&c),
        McbMut::SepNoParen => b" \t\n;&|(".contains(&c),
        _ => MCB_SEP.contains(&c),
    }
}

fn is_reset(c: u8, m: McbMut) -> bool {
    match m {
        McbMut::NoResetSemi => b"&|()\n".contains(&c),
        _ => MCB_RESET.contains(&c),
    }
}

fn word_matches(s: &[u8], start: usize, n: usize, w: &str, m: McbMut) -> bool {
    if m == McbMut::LastCharOnly {
        return s[start + n - 1] == w.as_bytes()[n - 1];
    }
    let got = &s[start..start + n];
    match m {
        McbMut::CaseFold => got.eq_ignore_ascii_case(w.as_bytes()),
        _ => got == w.as_bytes(),
    }
}

/// The pinned `cmd_pos(base, q)` with the mutants' injected defects.
pub fn mcb_cmd_pos(s: &[u8], q: usize, m: McbMut) -> bool {
    if m == McbMut::ArgMatch {
        return true;
    }
    if q == 0 {
        return m != McbMut::StartNotPos;
    }
    // walk back over whitespace (the `do { ... c = *--q } while (is_ws(c))`)
    let mut i = q;
    let c;
    loop {
        if i == 0 {
            return m != McbMut::StartNotPos;
        }
        i -= 1;
        let ch = s[i];
        if !is_ws(ch, m) {
            c = ch;
            break;
        }
        if m == McbMut::NoSkipWs {
            c = ch;
            break;
        }
    }
    if is_reset(c, m) {
        return true;
    }
    let off = i;
    for &(w, wn) in MCB_POS_WORDS.iter() {
        if m == McbMut::NoTableBang && w == "!" {
            continue;
        }
        let n = if m == McbMut::ShortElse && w == "else" { 3 } else { wn as usize };
        if n > off + 1 {
            continue;
        }
        let start = off + 1 - n;
        if !word_matches(s, start, n, w, m) {
            continue;
        }
        let boundary = if m == McbMut::PrefixMatch {
            true
        } else if n == off + 1 {
            m != McbMut::NoStartTerm
        } else {
            start > 0 && is_sep(s[start - 1], m)
        };
        if boundary {
            return true;
        }
    }
    false
}

/// Fixture: the script, the probe position, and the answer the template
/// **placed** there (the oracle is the construction, not a rescan).
pub fn mcb_fixture(inp: &McbInput) -> (Vec<u8>, usize, bool) {
    let a = inp.a as usize;
    let junk = ["abcd", "abcdefg", "ab", "abcdefghij"][a % 4];
    let mut probe = "if";
    let (prefix, expect): (String, bool) = match inp.kind {
        0 => (format!("{junk} then "), true),
        1 => (String::new(), true),
        2 => (format!("{junk}; "), true),
        3 => (format!("{junk} && "), true),
        4 => (format!("{junk} | "), true),
        5 => {
            if a % 2 == 0 {
                (format!("{junk}( "), true)
            } else {
                (format!("{junk}) "), true)
            }
        }
        6 => (format!("{junk}\n"), true),
        7 => (format!("{junk};\t"), true),
        8 => {
            // the A2-1975 defect pairs: a positional word glued to a
            // non-separator does not open a command position
            let (pair, kw) = [("xthen", "if"), ("xdo", "for"), ("xelse", "while"), ("xelif", "until")][a % 4];
            probe = kw;
            (format!("echo {pair} "), false)
        }
        9 => (format!("{junk};  "), true),
        10 => (format!("{junk}; abce "), false),
        11 => (format!("abcecho "), false),
        12 => (format!("{junk}; THEN "), false),
        13 => {
            let w = MCB_POS_WORDS[a % MCB_POS_WORDS.len()].0;
            (format!("{junk}; {w} "), true)
        }
        14 => (format!("{junk}\nthen "), true),
        15 => (format!("{junk})then "), true),
        _ => ("then ".to_string(), true), // the start-of-buffer term
    };
    let q = prefix.len();
    let mut s = prefix.into_bytes();
    s.extend_from_slice(format!("{probe} CONSUME\n").as_bytes());
    (s, q, expect)
}

fn shape(s: &[u8], q: usize, got: bool, exp: bool) -> String {
    let lo = q.saturating_sub(12);
    format!(
        "mcb q={} before={:?} got={} exp={}",
        q,
        String::from_utf8_lossy(&s[lo..q]),
        got as u8,
        exp as u8
    )
}

pub fn mcb_witness_inputs() -> Vec<McbInput> {
    let mk = |kind: u8, a: u32| McbInput { kind, a, b: 0, c: 0 };
    vec![
        mk(0, 0),  // "then " at offset 4: a real positional word
        mk(1, 0),  // q == base
        mk(2, 0),  // after ';'
        mk(3, 0),  // after '&&'
        mk(4, 0),  // after '|'
        mk(5, 0),  // after '('
        mk(5, 1),  // after ')'
        mk(6, 0),  // after a newline
        mk(7, 0),  // after ';' + tab
        mk(8, 0),  // echo xthen if   (A2-1975)
        mk(8, 1),  // echo xdo for    (A2-1975)
        mk(8, 2),  // echo xelse while(A2-1975)
        mk(8, 3),  // echo xelif until(A2-1975)
        mk(9, 0),  // two spaces: whitespace must be skipped
        mk(10, 0), // near word (only the last char matches)
        mk(11, 0), // non-positional preceding word
        mk(12, 0), // uppercase word
        mk(13, 0), // then
        mk(13, 1), // do
        mk(13, 2), // else
        mk(13, 3), // elif
        mk(13, 4), // {
        mk(13, 5), // !
        mk(14, 0), // ')' separator before a positional word
        mk(15, 0), // ')' + positional word, glued
        mk(16, 0), // "then " at the buffer start (the n == off+1 term)
    ]
}
pub fn mcb_witness_case() -> McbCase {
    McbCase { inputs: mcb_witness_inputs() }
}

/// Truth-table shape: the true/false split the model depends on.
pub fn mcb_clean_shape() -> Result<String, String> {
    let mut t = 0usize;
    let mut f = 0usize;
    for inp in mcb_witness_inputs() {
        let (s, q, exp) = mcb_fixture(&inp);
        let got = mcb_cmd_pos(&s, q, McbMut::Clean);
        if got != exp {
            return Err(format!("witness disagrees at kind {} a {}", inp.kind, inp.a));
        }
        if exp {
            t += 1
        } else {
            f += 1
        }
    }
    Ok(format!("witness[inputs={} pos={} neg={}]", mcb_witness_inputs().len(), t, f))
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct McbRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

pub fn run_mcb(case: &McbCase, mode: McbMut) -> Result<McbRun, String> {
    if !case.in_support() {
        return Err("msh_cmd_pos_word_boundary: case out of support".into());
    }
    let mut failures: Vec<String> = Vec::new();
    let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let (s, q, exp) = mcb_fixture(inp);
        let g = mcb_cmd_pos(&s, q, mode);
        if g != exp {
            failures.push(format!("mcb:input{i}:{}", shape(&s, q, g, exp)));
        }
        got.push(format!("mcb i={i} {}", shape(&s, q, g, exp)));
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(McbRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}
pub fn run_mcb_clean(case: &McbCase, _m: bool) -> Result<McbRun, String> {
    run_mcb(case, McbMut::Clean)
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct McbMutantAudit {
    pub mutant: String,
    pub family: String,
    pub killed: bool,
    pub killed_by: String,
}
fn mcb_sig_kind(k: &str) -> String {
    if k == "survived" {
        "survived".into()
    } else if k.starts_with("build-error:") {
        "build-error".into()
    } else {
        k.split(':').nth(1).unwrap_or("fail").to_string()
    }
}
pub fn mcb_audit_line(a: &McbMutantAudit) -> String {
    format!("mcb: mutation {} killed={} sig={}", a.mutant, a.killed, mcb_sig_kind(&a.killed_by))
}
pub fn mcb_mutation_audit() -> Vec<McbMutantAudit> {
    static A: OnceLock<Vec<McbMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = mcb_witness_case();
        MCB_MUTATIONS
            .iter()
            .map(|&m| {
                let (killed, by) = match run_mcb(&case, m) {
                    Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                    Ok(_) => (false, "survived".to_string()),
                    Err(e) => (true, format!("build-error:{e}")),
                };
                McbMutantAudit { mutant: m.tag().into(), family: m.family().into(), killed, killed_by: by }
            })
            .collect()
    })
    .clone()
}
pub fn write_audit_json(audit: &[McbMutantAudit], path: &std::path::Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = mcb_witness_case();
        assert!(case.in_support());
        let r = run_mcb(&case, McbMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = mcb_mutation_audit();
        assert_eq!(audit.len(), MCB_MUTATIONS.len());
        for a in &audit {
            eprintln!("{}", mcb_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
    #[test]
    fn table_literal_decodes() {
        let t = mcb_decode_table(MCB_TABLE_LITERAL);
        assert_eq!(t.len(), MCB_POS_WORDS.len());
        for ((w, n), (mw, mn)) in t.iter().zip(MCB_POS_WORDS.iter()) {
            assert_eq!(w, mw);
            assert_eq!(*n, *mn);
        }
    }
}

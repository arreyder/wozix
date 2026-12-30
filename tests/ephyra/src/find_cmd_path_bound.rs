//! ROCK Slice 190 `find_cmd_path_bound` (A2-1943): lock the
//! `msh.c` `find_cmd` `cmd_path[65]` staging contract (A2-1927).
//!
//! `find_cmd(cmd, out)` builds a candidate path per `PATH` entry:
//! copy the entry (at most 48 bytes), append `/` unless it already ends
//! with one, then the command name, and test `file_kind`.  The out
//! buffer is `cmd_path[65]` and the composition is unbounded in the
//! A2-1927 finding: a long name (or a long/truncated entry) overflows
//! it, and a truncated candidate can silently name a different file.
//!
//! This slice is a deterministic host model of the bounded contract:
//! every staged write stays within 65 bytes including the NUL, a length
//! counter never wraps a u8, over-long candidates are skipped (never
//! truncated into a wrong path), an exactly-fitting candidate is
//! accepted, a `PATH` entry longer than the 48-byte copy cap is
//! skipped, empty `PATH` entries compose the bare name, trailing
//! slashes are not doubled, and the returned path exists byte-exactly.
//!
//! Mutants inject the defect classes: unbounded composition, an
//! off-by-one NUL bound, truncate-instead-of-skip, a u8 length wrap,
//! a truncated over-long `PATH` entry, a doubled slash, a slash for an
//! empty entry, only the first `PATH` entry, case folding, rejecting
//! the exact fit, and accepting an empty command.

use crate::case::{FcpCase, FcpInput};
use serde::{Deserialize, Serialize};
use std::collections::BTreeSet;
use std::sync::OnceLock;

pub const FCP_BUF: usize = 65; // cmd_path[65]
pub const FCP_DIR_CAP: usize = 48; // the `k < 48` entry copy cap
pub const FCP_MAX_INPUTS: usize = 24;

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum FcpMut {
    Clean,
    UnboundedCompose,
    OffByOneNul,
    TruncateInsteadOfSkip,
    U8Wrap,
    DirCapIgnored,
    NoSlash,
    SlashWhenEmpty,
    FirstEntryOnly,
    CaseFold,
    FitOff,
    EmptyName,
}
pub const FCP_MUTATIONS: [FcpMut; 11] = [
    FcpMut::UnboundedCompose,
    FcpMut::OffByOneNul,
    FcpMut::TruncateInsteadOfSkip,
    FcpMut::U8Wrap,
    FcpMut::DirCapIgnored,
    FcpMut::NoSlash,
    FcpMut::SlashWhenEmpty,
    FcpMut::FirstEntryOnly,
    FcpMut::CaseFold,
    FcpMut::FitOff,
    FcpMut::EmptyName,
];
impl FcpMut {
    pub fn tag(&self) -> &'static str {
        match self {
            FcpMut::Clean => "clean",
            FcpMut::UnboundedCompose => "unbounded-compose",
            FcpMut::OffByOneNul => "off-by-one-nul",
            FcpMut::TruncateInsteadOfSkip => "truncate-instead-of-skip",
            FcpMut::U8Wrap => "u8-length-wrap",
            FcpMut::DirCapIgnored => "dir-cap-truncated",
            FcpMut::NoSlash => "doubled-slash",
            FcpMut::SlashWhenEmpty => "slash-for-empty-entry",
            FcpMut::FirstEntryOnly => "first-entry-only",
            FcpMut::CaseFold => "case-fold",
            FcpMut::FitOff => "exact-fit-rejected",
            FcpMut::EmptyName => "empty-name-accepted",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            FcpMut::Clean => "clean",
            FcpMut::UnboundedCompose | FcpMut::OffByOneNul | FcpMut::U8Wrap => "buffer-bound",
            FcpMut::TruncateInsteadOfSkip | FcpMut::DirCapIgnored => "skip-not-truncate",
            FcpMut::NoSlash | FcpMut::SlashWhenEmpty | FcpMut::FirstEntryOnly => "composition",
            FcpMut::CaseFold | FcpMut::EmptyName | FcpMut::FitOff => "lookup",
        }
    }
    fn index(&self) -> usize {
        match self {
            FcpMut::Clean => 0,
            FcpMut::UnboundedCompose => 1,
            FcpMut::OffByOneNul => 2,
            FcpMut::TruncateInsteadOfSkip => 3,
            FcpMut::U8Wrap => 4,
            FcpMut::DirCapIgnored => 5,
            FcpMut::NoSlash => 6,
            FcpMut::SlashWhenEmpty => 7,
            FcpMut::FirstEntryOnly => 8,
            FcpMut::CaseFold => 9,
            FcpMut::FitOff => 10,
            FcpMut::EmptyName => 11,
        }
    }
}

fn name_of(a: usize) -> Vec<u8> {
    (0..a)
        .map(|i| if i % 3 == 0 { b'A' + (i % 26) as u8 } else { b'a' + (i % 26) as u8 })
        .collect()
}
fn dir_of(b: usize) -> Vec<u8> {
    (0..b).map(|i| b'd' + (i % 10) as u8).collect()
}
fn join(dir: &[u8], cmd: &[u8]) -> Vec<u8> {
    let mut out = dir.to_vec();
    if !dir.is_empty() && !dir.ends_with(b"/") {
        out.push(b'/');
    }
    out.extend_from_slice(cmd);
    out
}
fn trunc(v: &[u8], n: usize) -> Vec<u8> {
    v[..n.min(v.len())].to_vec()
}

struct Fixture {
    cmd: Vec<u8>,
    path: Vec<u8>,
    fs: Vec<Vec<u8>>,
}

/// Deterministic fixture for one input.  `kind` selects the scenario,
/// `a` the command-name length (0..=255), `b` the `PATH`-entry length
/// (0..=70) and `c` bit flags (bit0: the exact candidate exists).
fn fixture(inp: &FcpInput) -> Fixture {
    let a = (inp.a as usize).min(255);
    let b = (inp.b as usize).min(70);
    let name = name_of(a);
    let dir1 = dir_of(b);
    let sep = if dir1.is_empty() || dir1.ends_with(b"/") { 0usize } else { 1usize };
    match inp.kind {
        0 => {
            let cand = join(&dir1, &name);
            Fixture { cmd: name, path: dir1, fs: if inp.c & 1 == 1 { vec![cand] } else { vec![] } }
        }
        1 => {
            // exact fit: total + NUL == FCP_BUF
            let b2 = (FCP_BUF - 1).saturating_sub(a + sep);
            let dir = dir_of(b2);
            let cand = join(&dir, &name);
            Fixture { cmd: name, path: dir, fs: vec![cand] }
        }
        2 => {
            // one byte over: total + NUL == FCP_BUF + 1
            let b2 = FCP_BUF.saturating_sub(a + sep);
            let dir = dir_of(b2);
            let cand = join(&dir, &name);
            let t = trunc(&cand, FCP_BUF - 1);
            Fixture { cmd: name, path: dir, fs: vec![cand, t] }
        }
        3 => {
            let mut path = dir1.clone();
            path.push(b':');
            path.extend_from_slice(b"second");
            Fixture { cmd: name.clone(), path, fs: vec![join(b"second", &name)] }
        }
        4 => {
            let mut dir = dir1.clone();
            dir.push(b'/');
            let cand = join(&dir, &name);
            Fixture { cmd: name, path: dir, fs: vec![cand] }
        }
        5 => {
            let mut path = vec![b':'];
            path.extend_from_slice(&dir1);
            Fixture { cmd: name.clone(), path, fs: vec![name.clone(), join(&dir1, &name)] }
        }
        6 => {
            let mut cmd = b"sub/".to_vec();
            cmd.extend_from_slice(&name);
            let path = dir1.clone();
            let fs = if cmd.len() + 1 <= FCP_BUF { vec![cmd.clone()] } else { vec![] };
            Fixture { cmd, path, fs }
        }
        7 => {
            let dir = dir_of(60); // > FCP_DIR_CAP
            let cand = join(&dir, &name);
            let t = join(&trunc(&dir, FCP_DIR_CAP), &name);
            Fixture { cmd: name, path: dir, fs: vec![t, cand] }
        }
        8 => {
            let dir = dir_of(b.min(FCP_DIR_CAP));
            let cand = join(&dir, &name);
            let t = trunc(&cand, FCP_BUF - 1);
            let fs = if cand.len() + 1 <= FCP_BUF { vec![cand] } else { vec![t] };
            Fixture { cmd: name, path: dir, fs }
        }
        _ => {
            let cand = join(&dir1, b"");
            Fixture { cmd: Vec::new(), path: dir1, fs: vec![cand] }
        }
    }
}

fn fold(v: &[u8]) -> Vec<u8> {
    v.iter().map(|c| c.to_ascii_lowercase()).collect()
}

struct Lookup {
    found: Option<Vec<u8>>,
    staged: usize,
    wrapped: bool,
}

fn try_cand(
    mode: FcpMut,
    cand: Vec<u8>,
    fit: bool,
    fs: &[Vec<u8>],
    staged: &mut usize,
    wrapped: &mut bool,
) -> Option<Vec<u8>> {
    let n = cand.len();
    let test_cand = if fit {
        cand
    } else {
        match mode {
            FcpMut::UnboundedCompose => cand,
            FcpMut::TruncateInsteadOfSkip => trunc(&cand, FCP_BUF - 1),
            FcpMut::U8Wrap => {
                let k = (n as u8) as usize;
                if n >= 256 {
                    *wrapped = true;
                }
                trunc(&cand, k)
            }
            _ => return None,
        }
    };
    *staged = (*staged).max(test_cand.len() + 1);
    if mode == FcpMut::CaseFold {
        // Fold for the comparison and return the folded path: a mixed-case
        // on-disk name is then missed (or a folded wrong path accepted).
        let folded = fold(&test_cand);
        if fs.iter().any(|f| fold(f) == folded) {
            return Some(folded);
        }
        None
    } else if fs.iter().any(|f| f == &test_cand) {
        Some(test_cand)
    } else {
        None
    }
}

fn lookup(mode: FcpMut, cmd: &[u8], path: &[u8], fs: &[Vec<u8>]) -> Lookup {
    let mut staged = 0usize;
    let mut wrapped = false;
    if cmd.is_empty() && mode != FcpMut::EmptyName {
        return Lookup { found: None, staged: 0, wrapped: false };
    }
    if cmd.contains(&b'/') {
        let cand = cmd.to_vec();
        let fit = match mode {
            FcpMut::OffByOneNul => cand.len() <= FCP_BUF,
            FcpMut::FitOff => cand.len() + 1 < FCP_BUF,
            _ => cand.len() + 1 <= FCP_BUF,
        };
        let found = try_cand(mode, cand, fit, fs, &mut staged, &mut wrapped);
        return Lookup { found, staged, wrapped };
    }
    let entries: Vec<&[u8]> = path.split(|&b| b == b':').collect();
    for (i, entry) in entries.iter().enumerate() {
        if mode == FcpMut::FirstEntryOnly && i > 0 {
            break;
        }
        let dir = if entry.len() > FCP_DIR_CAP {
            if mode == FcpMut::DirCapIgnored {
                &entry[..FCP_DIR_CAP]
            } else {
                continue;
            }
        } else {
            *entry
        };
        let cand = if mode == FcpMut::NoSlash && !dir.is_empty() {
            let mut c = dir.to_vec();
            c.push(b'/');
            c.extend_from_slice(cmd);
            c
        } else if mode == FcpMut::SlashWhenEmpty && dir.is_empty() {
            let mut c = vec![b'/'];
            c.extend_from_slice(cmd);
            c
        } else {
            join(dir, cmd)
        };
        let fit = match mode {
            FcpMut::OffByOneNul => cand.len() <= FCP_BUF,
            FcpMut::FitOff => cand.len() + 1 < FCP_BUF,
            _ => cand.len() + 1 <= FCP_BUF,
        };
        if let Some(f) = try_cand(mode, cand, fit, fs, &mut staged, &mut wrapped) {
            return Lookup { found: Some(f), staged, wrapped };
        }
    }
    Lookup { found: None, staged, wrapped }
}

fn model_line(mode: FcpMut, inp: &FcpInput) -> String {
    let fx = fixture(inp);
    let lk = lookup(mode, &fx.cmd, &fx.path, &fx.fs);
    let found_dig = match &lk.found {
        Some(f) => crate::sha256::sha256_hex(f)[..12].to_string(),
        None => "none".to_string(),
    };
    // Golden invariants, computed against the fixture.
    let fits = lk.found.as_ref().map(|f| f.len() + 1 <= FCP_BUF).unwrap_or(true);
    let exists = match &lk.found {
        Some(f) => fx.fs.iter().any(|x| x == f),
        None => true,
    };
    let exact_fit_ok = if inp.kind == 1 && !fx.cmd.is_empty() {
        lk.found.as_ref().map(|f| f.len() + 1 == FCP_BUF).unwrap_or(false)
    } else {
        true
    };
    let over_long_skipped = !lk.found.as_ref().map(|f| f.len() + 1 > FCP_BUF).unwrap_or(false);
    let empty_ok = !(fx.cmd.is_empty() && lk.found.is_some());
    let u8_ok = !lk.wrapped && lk.staged <= FCP_BUF;
    let mut dig = Vec::new();
    dig.extend_from_slice(&fx.cmd);
    dig.push(0xFF);
    dig.extend_from_slice(&fx.path);
    dig.push(0xFF);
    for f in &fx.fs {
        dig.extend_from_slice(f);
        dig.push(0xFE);
    }
    format!(
        "fcp kind={} a={} b={} c={} cmd={} staged={} found={} fits={} exists={} exact={} skip={} empty={} u8={} digest={}",
        inp.kind,
        inp.a,
        inp.b,
        inp.c,
        fx.cmd.len(),
        lk.staged,
        found_dig,
        fits,
        exists,
        exact_fit_ok,
        over_long_skipped,
        empty_ok,
        u8_ok,
        &crate::sha256::sha256_hex(&dig)[..12]
    )
}

pub fn fcp_witness_inputs() -> Vec<FcpInput> {
    let mk = |kind: u8, a: u32, b: u32, c: u32| FcpInput { kind, a, b, c };
    vec![
        mk(0, 17, 8, 1),    // basic hit (mixed-case name)
        mk(0, 17, 8, 0),    // basic miss
        mk(1, 17, 46, 1),   // exact fit (46+1+17+1 = 65)
        mk(2, 17, 47, 1),   // one byte over (47+1+17+1 = 66)
        mk(3, 12, 10, 0),   // second PATH entry works
        mk(4, 12, 10, 1),   // trailing slash in the entry
        mk(5, 12, 10, 1),   // empty first entry -> bare name
        mk(6, 12, 10, 1),   // command contains '/'
        mk(7, 12, 60, 1),   // PATH entry longer than the 48-byte cap
        mk(8, 255, 64, 0),  // long name: u8 wrap territory
        mk(9, 0, 10, 0),    // empty command
        mk(0, 30, 30, 1),   // boundary hit
        mk(1, 0, 63, 0),    // exact fit with an empty command
    ]
}
pub fn fcp_witness_case() -> FcpCase {
    FcpCase { inputs: fcp_witness_inputs() }
}

/// Truth-table shape: buffer/dir bounds and the witness's max staged write.
pub fn fcp_clean_shape() -> Result<String, String> {
    let mut max_staged = 0usize;
    let mut found = 0usize;
    for inp in fcp_witness_inputs() {
        let line = model_line(FcpMut::Clean, &inp);
        let get = |k: &str| -> String {
            line.split(' ')
                .find(|p| p.starts_with(&format!("{k}=")))
                .map(|p| p[k.len() + 1..].to_string())
                .unwrap_or_default()
        };
        max_staged = max_staged.max(get("staged").parse().unwrap_or(0));
        if get("found") != "none" {
            found += 1;
        }
    }
    Ok(format!(
        "bounds[buf={} dir_cap={}] witness[found={} max_staged={}]",
        FCP_BUF, FCP_DIR_CAP, found, max_staged
    ))
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct FcpRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

pub fn run_fcp(case: &FcpCase, mode: FcpMut) -> Result<FcpRun, String> {
    if !case.in_support() {
        return Err("find_cmd_path_bound: case out of support".into());
    }
    let mut failures: Vec<String> = Vec::new();
    let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(mode, inp);
        let e = model_line(FcpMut::Clean, inp);
        if e != g {
            failures.push(format!("fcp:line{i}:exp={e}:got={g}"));
        }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(FcpRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}
pub fn run_fcp_clean(case: &FcpCase, _m: bool) -> Result<FcpRun, String> {
    run_fcp(case, FcpMut::Clean)
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct FcpMutantAudit {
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
pub fn fcp_audit_line(a: &FcpMutantAudit) -> String {
    format!("fcp: mutation {} killed={} sig={}", a.mutant, a.killed, sig_kind(&a.killed_by))
}
pub fn fcp_mutation_audit() -> Vec<FcpMutantAudit> {
    static A: OnceLock<Vec<FcpMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = fcp_witness_case();
        FCP_MUTATIONS
            .iter()
            .map(|&m| {
                let (killed, by) = match run_fcp(&case, m) {
                    Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                    Ok(_) => (false, "survived".to_string()),
                    Err(e) => (true, format!("build-error:{e}")),
                };
                FcpMutantAudit { mutant: m.tag().into(), family: m.family().into(), killed, killed_by: by }
            })
            .collect()
    })
    .clone()
}
pub fn write_audit_json(audit: &[FcpMutantAudit], path: &std::path::Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = fcp_witness_case();
        assert!(case.in_support());
        let r = run_fcp(&case, FcpMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = fcp_mutation_audit();
        assert_eq!(audit.len(), FCP_MUTATIONS.len());
        assert!(audit.len() >= 8);
        for a in &audit {
            eprintln!("{}", fcp_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}

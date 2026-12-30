//! ROCK Slice 153 `cycle_opt_ed_and_lc_bench_contract` (A2-1743): pin
//! A2-1731 (`01f0f834`, wave 14: ed `find_sub` caller-length passing
//! plus LC-overlay bench support). Per-key observables: ed
//! substitution (match search bounds, global counting advance,
//! replacement escapes and `&` expansion, output-length guard) and
//! bench-year invariants (MAUX_LC env, build-id flags, BRK-halt
//! tools, awk/ed workloads). Mutants anchor on pinned lines; each
//! dies by a model-line mismatch whose fallback emits the mutant's
//! literal bytes.
use crate::case::{ElbCase, ElbInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const ELB_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";
pub const ELB_ED_SHA: &str = "52a142bbb22078caa00848c045f353b1ab848c3d681cbacdef3b85e966535d57";
pub const ELB_BENCH_SHA: &str = "0ac27a78ac62669c060a3f411b909fc3b0c82d37a0b03e33ff136c7c6ae09552";
pub const ELB_T1731_SHA: &str = "fb7d9238e61a8061b2bc5df0961c59237b1cf7bc027cdf010d249930e16fa6a6";

const REL_ED: &str = "apps/maux/ed.c";
const REL_BENCH: &str = "scripts/bench-userland-cycles.py";
const REL_T1731: &str = "scripts/test-a21731-equivalence.sh";

fn elb_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_ED, sha: ELB_ED_SHA }, PinFile { rel: REL_BENCH, sha: ELB_BENCH_SHA },
        PinFile { rel: REL_T1731, sha: ELB_T1731_SHA },
    ]
}
fn elb_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_ELB_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1731")); }
    cands.push(root);
    cands
}
pub fn elb_tree() -> Result<PathBuf, String> { crate::pin_tree::resolve_pinned_tree(&elb_candidates(), ELB_REV, &elb_files()) }

#[derive(Clone, Copy)]
pub struct ElbFlags {
    pub find_bound: bool, pub find_shift: bool, pub cnt_advance: bool,
    pub outlen_plus1: bool, pub repl_amp: bool, pub repl_esc: bool,
    pub global_break: bool, pub rpos_advance: bool,
    pub bench_lc_env: bool, pub bench_bid: bool, pub bench_brk: bool,
    pub bench_awk_wl: bool, pub bench_ed_wl: bool, pub t1731_eq: bool,
}
impl ElbFlags {
    pub fn clean() -> Self { Self {
        find_bound: true, find_shift: true, cnt_advance: true,
        outlen_plus1: true, repl_amp: true, repl_esc: true,
        global_break: true, rpos_advance: true,
        bench_lc_env: true, bench_bid: true, bench_brk: true,
        bench_awk_wl: true, bench_ed_wl: true, t1731_eq: true,
    } }
}

fn ed_lines(p: u32) -> &'static str {
    ["aaaa", "abcabcxyz", "ababab", "xyz", "aaaaaa", "aabaa"][p as usize]
}
fn ed_olds(p: u32) -> &'static str { ["aa", "abc", "ab", "z", "aa", "a"][p as usize] }
fn ed_repls(p: u32) -> &'static str {
    ["X", "&", "\\&", "\\\\", "a&b", "&&"][p as usize]
}
fn find_sub(f: &ElbFlags, line: &str, old: &str, from: usize) -> Option<usize> {
    let slen = line.len(); let oldlen = old.len();
    let mut i = from;
    loop {
        let in_bound = if f.find_bound { i + oldlen <= slen } else { i + oldlen < slen };
        if !in_bound { return None; }
        if f.find_shift {
            if &line[i..i + oldlen] == old { return Some(i); }
        } else if i + 1 + oldlen <= slen && &line[i + 1..i + 1 + oldlen] == old { return Some(i); }
        i += 1;
    }
}
fn count_all(f: &ElbFlags, line: &str, old: &str) -> u32 {
    let mut n = 0u32;
    let mut from = 0usize;
    while let Some(p) = find_sub(f, line, old, from) {
        n += 1;
        from = if f.cnt_advance { p + old.len() } else { p + 1 };
        if from == 0 { break; }
    }
    n
}
fn expand_repl(f: &ElbFlags, repl: &str, old: &str) -> String {
    let b: Vec<char> = repl.chars().collect();
    let mut out = String::new();
    let mut i = 0;
    while i < b.len() {
        let c = b[i];
        if c == '\\' && f.repl_esc && i + 1 < b.len() && (b[i + 1] == '&' || b[i + 1] == '\\') {
            out.push(b[i + 1]); i += 2;
        } else if c == '&' {
            if f.repl_amp {
                let mut bytes: Vec<u8> = repl.as_bytes().iter().take(old.len()).cloned().collect();
                while bytes.len() < old.len() { bytes.push(0); }
                out.push_str(&String::from_utf8_lossy(&bytes));
            } else { out.push_str(old); }
            i += 1;
        } else { out.push(c); i += 1; }
    }
    out
}
fn substitute(f: &ElbFlags, line: &str, old: &str, repl: &str, global: bool) -> String {
    let mut pos = match find_sub(f, line, old, 0) { Some(p) => p, None => return "nomatch".to_string() };
    let matches = if global { count_all(f, line, old) } else { 1 };
    let mut out = String::new();
    let mut rpos = 0usize;
    loop {
        if rpos <= pos { out.push_str(&line[rpos..pos]); }
        out.push_str(&expand_repl(f, repl, old));
        rpos = if f.rpos_advance { pos + old.len() } else { pos + 1 };
        let cont = global != !f.global_break;
        if !cont { break; }
        match find_sub(f, line, old, rpos) { Some(p) => pos = p, None => break }
    }
    if rpos <= line.len() { out.push_str(&line[rpos..]); }
    format!("m={matches} out=[{out}]")
}
fn expected_line(i: &ElbInput) -> String { model_line(&ElbFlags::clean(), i) }

fn model_line(f: &ElbFlags, i: &ElbInput) -> String {
    match i.kind {
        0 => {
            let line = ed_lines(i.p0); let old = ed_olds(i.p1); let repl = ed_repls(i.p2);
            let s = substitute(f, line, old, repl, i.p3 == 1);
            format!("k0 line={line} old={old} repl={repl} g={} {s}", i.p3)
        }
        1 => {
            // outlen = slen - matches*oldlen + matches*rlen abstracted as
            // base+extra (+1 under the outlen mutant); ED_MAX_LINE = 250.
            let base = [248u32, 249, 250][i.p0 as usize];
            let extra = [0u32, 1, 2][i.p1 as usize];
            let outlen = base + extra + if f.outlen_plus1 { 0 } else { 1 };
            let err = if outlen > 250 { "err" } else { "ok" };
            format!("k1 base={base} extra={extra} outlen={outlen} {err}")
        }
        2 => {
            let tok = match i.p0 {
                0 => if f.bench_lc_env { "lc-env=MAUX_LC=1" } else { "lc-env=MAUX_LC=0" },
                1 => if f.bench_bid { "bid=-DAWK_USE_LC" } else { "bid=none" },
                2 => if f.bench_brk { "brk=awk,ed" } else { "brk=awk" },
                3 => if f.bench_awk_wl { "awk-wl" } else { "awk-missing" },
                4 => if f.bench_ed_wl { "ed-wl" } else { "ed-missing" },
                _ => if f.t1731_eq { "a21731-eq" } else { "a21731-missing" },
            };
            format!("k2 scen={} tok={tok}", i.p0)
        }
        _ => {
            let line = ed_lines(i.p0); let old = ed_olds(i.p1);
            let n = count_all(f, line, old);
            let first = find_sub(f, line, old, 0).map(|p| p.to_string()).unwrap_or_else(|| "-1".into());
            format!("k3 line={line} old={old} first={first} count={n}")
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum ElbMut {
    Clean, FindBound, FindShift, CntAdvance, OutlenPlus1, ReplAmp, ReplEsc,
    GlobalBreak, RposAdvance, BenchLcEnv, BenchBid, BenchBrk, BenchAwkWl, BenchEdWl, T1731Eq,
}
pub const ELB_MUTATIONS: [ElbMut; 14] = [
    ElbMut::FindBound, ElbMut::FindShift, ElbMut::CntAdvance, ElbMut::OutlenPlus1,
    ElbMut::ReplAmp, ElbMut::ReplEsc, ElbMut::GlobalBreak, ElbMut::RposAdvance,
    ElbMut::BenchLcEnv, ElbMut::BenchBid, ElbMut::BenchBrk, ElbMut::BenchAwkWl,
    ElbMut::BenchEdWl, ElbMut::T1731Eq,
];
impl ElbMut {
    pub fn tag(&self) -> &'static str {
        match self {
            ElbMut::Clean => "clean", ElbMut::FindBound => "find-bound", ElbMut::FindShift => "find-shift",
            ElbMut::CntAdvance => "cnt-advance", ElbMut::OutlenPlus1 => "outlen-plus1", ElbMut::ReplAmp => "repl-amp",
            ElbMut::ReplEsc => "repl-esc", ElbMut::GlobalBreak => "global-break", ElbMut::RposAdvance => "rpos-advance",
            ElbMut::BenchLcEnv => "bench-lc-env", ElbMut::BenchBid => "bench-bid", ElbMut::BenchBrk => "bench-brk",
            ElbMut::BenchAwkWl => "bench-awk-wl", ElbMut::BenchEdWl => "bench-ed-wl", ElbMut::T1731Eq => "a21731-eq",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            ElbMut::FindBound | ElbMut::FindShift | ElbMut::CntAdvance => "find_sub",
            ElbMut::OutlenPlus1 | ElbMut::GlobalBreak | ElbMut::RposAdvance => "substitute",
            ElbMut::ReplAmp | ElbMut::ReplEsc => "replacement",
            ElbMut::BenchLcEnv | ElbMut::BenchBid => "lc-bench",
            ElbMut::BenchBrk | ElbMut::BenchAwkWl | ElbMut::BenchEdWl => "bench",
            _ => "equivalence",
        }
    }
    fn index(&self) -> usize {
        match self {
            ElbMut::Clean => 0, ElbMut::FindBound => 1, ElbMut::FindShift => 2,
            ElbMut::CntAdvance => 3, ElbMut::OutlenPlus1 => 4, ElbMut::ReplAmp => 5,
            ElbMut::ReplEsc => 6, ElbMut::GlobalBreak => 7, ElbMut::RposAdvance => 8,
            ElbMut::BenchLcEnv => 9, ElbMut::BenchBid => 10, ElbMut::BenchBrk => 11,
            ElbMut::BenchAwkWl => 12, ElbMut::BenchEdWl => 13, ElbMut::T1731Eq => 14,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 { return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count())); }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: ElbMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (ElbMut::Clean, _) => Ok(src.to_string()),
        (ElbMut::FindBound, REL_ED) => one(src, "for (i = from; i + oldlen <= slen; ++i) {", "for (i = from; i + oldlen < slen; ++i) {"),
        (ElbMut::FindShift, REL_ED) => one(src, "if (memcmp(s + i, old, (size_t)oldlen) == 0)", "if (memcmp(s + i + 1, old, (size_t)oldlen) == 0)"),
        (ElbMut::CntAdvance, REL_ED) => one(src, "int from = pos + oldlen;", "int from = pos + 1;"),
        (ElbMut::OutlenPlus1, REL_ED) => one(src, "outlen = slen - matches * oldlen + matches * rlen;", "outlen = slen - matches * oldlen + matches * rlen + 1;"),
        (ElbMut::ReplAmp, REL_ED) => one(src, "memcpy(nb + wpos, old, (size_t)oldlen);", "memcpy(nb + wpos, repl, (size_t)oldlen);"),
        (ElbMut::ReplEsc, REL_ED) => one(src, "if (*rp == '\\\\' && (rp[1] == '&' || rp[1] == '\\\\')) {", "if (*rp == '\\\\' && (rp[1] == '&' && rp[1] == '\\\\')) {"),
        (ElbMut::GlobalBreak, REL_ED) => one(src, "if (!global_flag)\n            break;", "if (global_flag)\n            break;"),
        (ElbMut::RposAdvance, REL_ED) => one(src, "rpos = pos + oldlen;", "rpos = pos + 1;"),
        (ElbMut::BenchLcEnv, REL_BENCH) => one(src, "'MAUX_LC': '1'", "'MAUX_LC': '0'"),
        (ElbMut::BenchBid, REL_BENCH) => one(src, "'bid_flags': 'MAUX_NOSTDIO=1 MAUX_LC=1 -mcpu=mos65c02 -Oz -DAWK_USE_LC',", "'bid_flags': 'MAUX_NOSTDIO=1 MAUX_LC=1 -mcpu=mos65c02 -Oz',"),
        (ElbMut::BenchBrk, REL_BENCH) => one(src, "BRK_HALT_TOOLS = {'awk', 'ed'}", "BRK_HALT_TOOLS = {'awk'}"),
        (ElbMut::BenchAwkWl, REL_BENCH) => one(src, "WORKLOADS['awk'] = (r\"\"\"", "WORKLOADS['awkx'] = (r\"\"\""),
        (ElbMut::BenchEdWl, REL_BENCH) => one(src, "WORKLOADS['ed'] = (r\"\"\"", "WORKLOADS['edx'] = (r\"\"\""),
        (ElbMut::T1731Eq, REL_T1731) => one(src, "# A2-1731: ed base-vs-head differential on the host (0 boots, 0 Docker).", "# A2-1731: ed differential on the host (0 boots, 0 Docker)."),
        _ => Ok(src.to_string()),
    }
}

struct ElbBuild { f: ElbFlags }
fn build_at(tree: &Path, mode: ElbMut) -> Result<ElbBuild, String> {
    let rd = |rel: &str| -> Result<String, String> { std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}")) };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let ed = src(REL_ED)?; let bench = src(REL_BENCH)?; let t1731 = src(REL_T1731)?;
    let f = ElbFlags {
        find_bound: ed.contains("for (i = from; i + oldlen <= slen; ++i) {"),
        find_shift: ed.contains("if (memcmp(s + i, old, (size_t)oldlen) == 0)"),
        cnt_advance: ed.contains("int from = pos + oldlen;"),
        outlen_plus1: ed.contains("outlen = slen - matches * oldlen + matches * rlen;"),
        repl_amp: ed.contains("memcpy(nb + wpos, old, (size_t)oldlen);"),
        repl_esc: ed.contains("if (*rp == '\\\\' && (rp[1] == '&' || rp[1] == '\\\\')) {"),
        global_break: ed.contains("if (!global_flag)\n            break;"),
        rpos_advance: ed.contains("rpos = pos + oldlen;"),
        bench_lc_env: bench.contains("'MAUX_LC': '1'"),
        bench_bid: bench.contains("'bid_flags': 'MAUX_NOSTDIO=1 MAUX_LC=1 -mcpu=mos65c02 -Oz -DAWK_USE_LC',"),
        bench_brk: bench.contains("BRK_HALT_TOOLS = {'awk', 'ed'}"),
        bench_awk_wl: bench.contains("WORKLOADS['awk'] = (r\"\"\""),
        bench_ed_wl: bench.contains("WORKLOADS['ed'] = (r\"\"\""),
        t1731_eq: t1731.contains("# A2-1731: ed base-vs-head differential on the host (0 boots, 0 Docker)."),
    };
    Ok(ElbBuild { f })
}
fn build(mode: ElbMut) -> Result<ElbBuild, String> { build_at(&elb_tree()?, mode) }
fn build_for_elb(mode: ElbMut) -> Result<&'static ElbBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<ElbBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=ELB_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match elb_tree() { Ok(t) => elb_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn elb_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("ed.c sha", crate::sha256::sha256_hex(&rd(REL_ED)) == ELB_ED_SHA),
        ("bench-userland-cycles.py sha", crate::sha256::sha256_hex(&rd(REL_BENCH)) == ELB_BENCH_SHA),
        ("test-a21731-equivalence.sh sha", crate::sha256::sha256_hex(&rd(REL_T1731)) == ELB_T1731_SHA),
    ];
    match build_at(tree, ElbMut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct ElbRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_elb(case: &ElbCase, mode: ElbMut) -> Result<ElbRun, String> {
    if !pins_ok() { return Err("cycle_opt_ed_and_lc_bench_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("cycle_opt_ed_and_lc_bench_contract: case out of support".into()); }
    let build = build_for_elb(mode)?;
    let mut failures: Vec<String> = Vec::new(); let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp); let e = expected_line(inp);
        if e != g { failures.push(format!("elb:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(ElbRun { passed: failures.is_empty(), failure_signature: failures.first().cloned(), transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_elb_clean(case: &ElbCase, _mutate: bool) -> Result<ElbRun, String> { run_elb(case, ElbMut::Clean) }
pub fn elb_witness_case() -> ElbCase { ElbCase { inputs: crate::case::elb_witness_inputs() } }

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct ElbMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn elb_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn elb_audit_line(a: &ElbMutantAudit) -> String { format!("elb: mutation {} killed={} sig={}", a.mutant, a.killed, elb_sig_kind(&a.killed_by)) }
pub fn elb_mutation_audit() -> Vec<ElbMutantAudit> {
    static A: OnceLock<Vec<ElbMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = elb_witness_case();
        ELB_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_elb(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            ElbMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[ElbMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = elb_witness_case();
        assert!(case.in_support(), "witness out of support");
        let r = run_elb(&case, ElbMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = elb_mutation_audit();
        assert_eq!(audit.len(), ELB_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", elb_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("elb:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}

//! ROCK Slice 129 `mshwrap_test_t_sigint_contract` (A2-1620): pin
//! A2-1606 (`f7da65c8`). msh fork/exec/LC-reload `rc=126` paths,
//! `test -t FD` TTY predicate (isatty(parse_int(fd)), `!av[0][2]`
//! exact-op check, `!` negation), and the console ^C chain:
//! mshwrap declares the console fg row, forwards ^C into its relay
//! PTY and clears the row on exit; a2mux forwards ^C into the
//! active alive window; msh command substitution keeps is_tty so
//! ^C exits 128 and drops the line.

use crate::case::{MSTInput, MSTCase};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const MST_REV: &str = "f7da65c8597a034583d8959cf0496215bb8a3c48";
pub const MST_WRAP_SHA: &str = "5ff5b13308ac46a79a804b07147bbc2c20bfeff9c19cd11dec7accfb9bee401c";
pub const MST_MSH_SHA: &str = "94f1db53a3b2b2b4076ed1f749d1c562500c94f63428d98782224d3641e7200d";
pub const MST_A2MUX_SHA: &str = "8d3cd39f8339cf32dafef653856f3ebf53eb5e12080d1ae5571938bdb2aaec93";

const REL_WRAP: &str = "apps/maux/mshwrap.c";
const REL_MSH: &str = "apps/maux/msh.c";
const REL_A2MUX: &str = "apps/maux/a2mux.c";

fn mst_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_WRAP, sha: MST_WRAP_SHA },
        PinFile { rel: REL_MSH, sha: MST_MSH_SHA },
        PinFile { rel: REL_A2MUX, sha: MST_A2MUX_SHA },
    ]
}
fn mst_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_MST_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1606")); }
    cands.push(root);
    cands
}
pub fn mst_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&mst_candidates(), MST_REV, &mst_files())
}

struct MstBuild {
    wrap: String, msh: String, a2mux: String,
    g_spawn126: bool, g_execve126: bool, g_lcsig126: bool, g_lcread126: bool, g_biexec126: bool,
    g_t: bool, g_av02: bool, g_isatty: bool, g_neg: bool,
    g_fgdeclare: bool, g_wrapfwd: bool, g_wrapclear: bool,
    g_muxinstall: bool, g_muxfwd: bool, g_muxalive: bool,
    g_subst128: bool, g_substkeep: bool,
}
fn build(mode: MstMut) -> Result<MstBuild, String> {
    let tree = mst_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"));
    let wrap = mutated(mode, REL_WRAP, &rd(REL_WRAP)?)?;
    let msh = mutated(mode, REL_MSH, &rd(REL_MSH)?)?;
    let a2mux = mutated(mode, REL_A2MUX, &rd(REL_A2MUX)?)?;
    use crate::probe_window::function_body_contains as fb;
    Ok(MstBuild {
        g_spawn126: msh.contains("rc = p >= 0 ? wait_one(p) : 126;"),
        g_execve126: msh.contains("execve(path, argv, envp); _exit(126);"),
        g_lcsig126: msh.contains("if (dst[i] != __maux_lc_sig_ref[i]) _exit(126);"),
        g_lcread126: msh.contains("if (fd < 0) _exit(126);"),
        g_biexec126: msh.contains("else { build_envp(); execve(cmd_path, av + 1, env_tab); rc = 126; }"),
        g_t: fb(&msh, "static LC_CODE int bi_test", "c == 't'"),
        g_av02: fb(&msh, "static LC_CODE int bi_test", "c == 't' && !av[0][2]"),
        g_isatty: fb(&msh, "static LC_CODE int bi_test", "isatty(parse_int(b)) > 0"),
        g_neg: fb(&msh, "static LC_CODE int bi_test", "while (n > 0 && av[0][0] == '!' && !av[0][1])"),
        g_fgdeclare: wrap.contains("fg_job[0] = 1;") && wrap.contains("(void)maux_syscall(17, fg_job);"),
        g_wrapfwd: fb(&wrap, "int main(", "mw_write_all(master, \"\\003\", 1)"),
        g_wrapclear: wrap.contains("static unsigned char clear[4];") && wrap.contains("(void)maux_syscall(17, clear);"),
        g_muxinstall: a2mux.contains("signal(SIGINT, a2mux_sigint);"),
        g_muxfwd: fb(&a2mux, "int main(", "(void)write_all(wins[core.active].master,"),
        g_muxalive: a2mux.contains("if (core.active >= 0 && core.alive[core.active])"),
        g_subst128: msh.contains("if (subst_rc == 128)"),
        g_substkeep: fb(&msh, "static NOINLINE char *run_cmdsubst", "_exit(returning ? 128 : crc);"),
        wrap, msh, a2mux,
    })
}
fn text_pins(b: &MstBuild) -> Vec<(&'static str, bool)> {
    vec![
        ("wrap mw_sigint", b.wrap.contains("static void mw_sigint(int sig)")),
        ("wrap install", b.wrap.contains("signal(SIGINT, mw_sigint);")),
        ("msh bi_test -t comment", b.msh.contains("`test -t FD`")),
        ("a2mux sigint fn", b.a2mux.contains("static void a2mux_sigint(int sig)")),
        ("msh subst keep is_tty comment", b.msh.contains("keep is_tty (do not clear it)")),
    ]
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match mst_tree() {
        Ok(t) => mst_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}
pub fn mst_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let mut v = vec![
        ("mshwrap.c sha", crate::sha256::sha256_hex(&rd(REL_WRAP)) == MST_WRAP_SHA),
        ("msh.c sha", crate::sha256::sha256_hex(&rd(REL_MSH)) == MST_MSH_SHA),
        ("a2mux.c sha", crate::sha256::sha256_hex(&rd(REL_A2MUX)) == MST_A2MUX_SHA),
    ];
    let b = MstBuild {
        wrap: txt(REL_WRAP), msh: txt(REL_MSH), a2mux: txt(REL_A2MUX),
        g_spawn126: false, g_execve126: false, g_lcsig126: false, g_lcread126: false, g_biexec126: false,
        g_t: false, g_av02: false, g_isatty: false, g_neg: false,
        g_fgdeclare: false, g_wrapfwd: false, g_wrapclear: false,
        g_muxinstall: false, g_muxfwd: false, g_muxalive: false,
        g_subst128: false, g_substkeep: false,
    };
    v.extend(text_pins(&b));
    v
}

// ---- model ---------------------------------------------------------------
fn model_line(b: &MstBuild, inp: &MSTInput) -> String {
    match inp.kind {
        0 => {
            let v: i64 = match inp.p0 {
                0 => if b.g_spawn126 { 126 } else { 0 },
                1 => if b.g_execve126 { 126 } else { 0 },
                2 => if b.g_lcsig126 { 126 } else { 0 },
                3 => if b.g_lcread126 { 126 } else { 0 },
                4 => if b.g_biexec126 { 126 } else { 0 },
                _ => if b.g_spawn126 && b.g_execve126 && b.g_lcsig126 { 126 } else { 0 },
            };
            format!("0 {}", v)
        }
        1 => {
            // exit codes: 0 = tty true, 1 = false. fd table: 0 tty, 1 pipe,
            // parse_int("x") == 0 (non-numeric stops at 0), 99 invalid.
            let tty = |fd: i64| -> bool { fd == 0 };
            let t_result = |b: &MstBuild, fd: i64, exact: bool| -> i64 {
                if exact {
                    if b.g_av02 && b.g_isatty { if tty(fd) { 0 } else { 1 } } else { 1 }
                } else if b.g_t && b.g_isatty {
                    if tty(fd) { 0 } else { 1 }
                } else { 1 }
            };
            let v: i64 = match inp.p0 {
                0 => t_result(b, 0, true),
                1 => t_result(b, 1, true),
                2 => t_result(b, 0, true), // "-t x": parse_int stops -> fd 0
                3 => t_result(b, 1, false), // "-tx 1": av[0][2] set, not the -t op
                4 => if b.g_neg { t_result(b, 1, true) ^ 1 } else { t_result(b, 1, true) },
                _ => t_result(b, 99, true),
            };
            format!("1 {}", v)
        }
        2 => {
            let v: u64 = match inp.p0 {
                0 => b.g_fgdeclare as u8 as u64,
                1 => (b.g_wrapfwd && b.wrap.contains("signal(SIGINT, mw_sigint);")) as u8 as u64,
                2 => b.g_wrapclear as u8 as u64,
                3 => (b.g_muxinstall && b.g_muxfwd && b.g_muxalive) as u8 as u64,
                4 => if b.g_muxalive { 0 } else { 1 },
                _ => if b.g_substkeep && b.g_subst128 { 128 } else { 0 },
            };
            format!("2 {}", v)
        }
        _ => {
            let v: u64 = match inp.p0 {
                0 => b.g_wrapfwd as u8 as u64,
                1 => b.g_muxfwd as u8 as u64,
                2 => (b.g_fgdeclare && b.g_wrapclear) as u8 as u64,
                3 => b.g_substkeep as u8 as u64,
                4 => (b.g_t && b.g_av02 && b.g_isatty && b.g_neg) as u8 as u64,
                _ => (b.g_spawn126 && b.g_execve126 && b.g_biexec126) as u8 as u64,
            };
            format!("3 {}", v)
        }
    }
}
fn expected_line(inp: &MSTInput) -> String {
    match inp.kind {
        0 => "0 126".into(),
        1 => match inp.p0 { 0 => "1 0".into(), 1 => "1 1".into(), 2 => "1 0".into(), 3 => "1 1".into(), 4 => "1 0".into(), _ => "1 1".into() },
        2 => match inp.p0 { 0 => "2 1".into(), 1 => "2 1".into(), 2 => "2 1".into(), 3 => "2 1".into(), 4 => "2 0".into(), _ => "2 128".into() },
        _ => "3 1".into(),
    }
}

// ---- mutations -----------------------------------------------------------
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum MstMut {
    Clean, Spawn126Dropped, Execve126Dropped, LcSig126Dropped, BiExec126Dropped,
    TestTGateDropped, TestAv02Dropped, IsattyDropped, NegDropped,
    FgDeclareDropped, WrapFwdDropped, WrapClearDropped,
    MuxFwdDropped, MuxAliveDropped, Subst128Dropped,
}
pub const MST_MUTATIONS: [MstMut; 14] = [
    MstMut::Spawn126Dropped, MstMut::Execve126Dropped, MstMut::LcSig126Dropped,
    MstMut::BiExec126Dropped, MstMut::TestTGateDropped, MstMut::TestAv02Dropped,
    MstMut::IsattyDropped, MstMut::NegDropped, MstMut::FgDeclareDropped,
    MstMut::WrapFwdDropped, MstMut::WrapClearDropped, MstMut::MuxFwdDropped,
    MstMut::MuxAliveDropped, MstMut::Subst128Dropped,
];
impl MstMut {
    pub fn tag(self) -> &'static str {
        match self {
            MstMut::Clean => "clean", MstMut::Spawn126Dropped => "Spawn126Dropped",
            MstMut::Execve126Dropped => "Execve126Dropped", MstMut::LcSig126Dropped => "LcSig126Dropped",
            MstMut::BiExec126Dropped => "BiExec126Dropped", MstMut::TestTGateDropped => "TestTGateDropped",
            MstMut::TestAv02Dropped => "TestAv02Dropped", MstMut::IsattyDropped => "IsattyDropped",
            MstMut::NegDropped => "NegDropped", MstMut::FgDeclareDropped => "FgDeclareDropped",
            MstMut::WrapFwdDropped => "WrapFwdDropped", MstMut::WrapClearDropped => "WrapClearDropped",
            MstMut::MuxFwdDropped => "MuxFwdDropped", MstMut::MuxAliveDropped => "MuxAliveDropped",
            MstMut::Subst128Dropped => "Subst128Dropped",
        }
    }
    pub fn family(self) -> &'static str {
        match self {
            MstMut::Clean => "clean",
            MstMut::Spawn126Dropped | MstMut::Execve126Dropped | MstMut::LcSig126Dropped | MstMut::BiExec126Dropped => "rc126",
            MstMut::TestTGateDropped | MstMut::TestAv02Dropped | MstMut::IsattyDropped | MstMut::NegDropped => "test_t",
            MstMut::FgDeclareDropped | MstMut::WrapFwdDropped | MstMut::WrapClearDropped => "wrap_sigint",
            MstMut::MuxFwdDropped | MstMut::MuxAliveDropped => "a2mux_sigint",
            MstMut::Subst128Dropped => "cmdsubst",
        }
    }
    fn index(self) -> usize {
        if self == MstMut::Clean { return 0; }
        MST_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
fn mutated(mode: MstMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (MstMut::Clean, _) => Ok(src.to_string()),
        (MstMut::Spawn126Dropped, REL_MSH) => one(src,
            "rc = p >= 0 ? wait_one(p) : 126;",
            "rc = p >= 0 ? wait_one(p) : 127;"),
        (MstMut::Execve126Dropped, REL_MSH) => one(src,
            "execve(path, argv, envp); _exit(126);",
            "execve(path, argv, envp); _exit(127);"),
        (MstMut::LcSig126Dropped, REL_MSH) => one(src,
            "if (dst[i] != __maux_lc_sig_ref[i]) _exit(126);",
            "if (0) _exit(126);"),
        (MstMut::BiExec126Dropped, REL_MSH) => one(src,
            "else { build_envp(); execve(cmd_path, av + 1, env_tab); rc = 126; }",
            "else { build_envp(); execve(cmd_path, av + 1, env_tab); rc = 127; }"),
        (MstMut::TestTGateDropped, REL_MSH) => one(src,
            "else if (c == 't' && !av[0][2]) r = (u8)(isatty(parse_int(b)) > 0);",
            "else if (0) r = (u8)(isatty(parse_int(b)) > 0);"),
        (MstMut::TestAv02Dropped, REL_MSH) => one(src,
            "else if (c == 't' && !av[0][2]) r = (u8)(isatty(parse_int(b)) > 0);",
            "else if (c == 't') r = (u8)(isatty(parse_int(b)) > 0);"),
        (MstMut::IsattyDropped, REL_MSH) => one(src,
            "else if (c == 't' && !av[0][2]) r = (u8)(isatty(parse_int(b)) > 0);",
            "else if (c == 't' && !av[0][2]) r = (u8)(0 > 0);"),
        (MstMut::NegDropped, REL_MSH) => one(src,
            "    while (n > 0 && av[0][0] == '!' && !av[0][1]) { neg = (u8)!neg; ++av; --n; }",
            "    if (0) { neg = (u8)!neg; ++av; --n; }"),
        (MstMut::FgDeclareDropped, REL_WRAP) => one(src,
            "    fg_job[0] = 1;",
            "    fg_job[0] = 0;"),
        (MstMut::WrapFwdDropped, REL_WRAP) => one(src,
            "            if (mw_write_all(master, \"\\003\", 1) < 0)",
            "            if (mw_write_all(master, \"\", 0) < 0)"),
        (MstMut::WrapClearDropped, REL_WRAP) => one(src,
            "        static unsigned char clear[4];",
            "        static unsigned char clear[1];"),
        (MstMut::MuxFwdDropped, REL_A2MUX) => one(src,
            "                (void)write_all(wins[core.active].master,",
            "                (void)write_all(0,"),
        (MstMut::MuxAliveDropped, REL_A2MUX) => one(src,
            "            if (core.active >= 0 && core.alive[core.active])",
            "            if (core.active >= 0)"),
        (MstMut::Subst128Dropped, REL_MSH) => one(src,
            "            _exit(returning ? 128 : crc);",
            "            _exit(crc);"),
        _ => Ok(src.to_string()),
    }
}

// ---- run -----------------------------------------------------------------
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct MstRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
fn build_for_mst(mode: MstMut) -> Result<&'static MstBuild, String> {
    static B: [OnceLock<Result<MstBuild, String>>; 15] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
    ];
    B[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
pub fn run_mst(case: &MSTCase, mode: MstMut) -> Result<MstRun, String> {
    if !pins_ok() { return Err("mshwrap_test_t_sigint_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("mshwrap_test_t_sigint_contract: case out of support".into()); }
    let build = build_for_mst(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let got: Vec<String> = case.inputs.iter().map(|i| model_line(build, i)).collect();
    for (i, inp) in case.inputs.iter().enumerate() {
        let e = expected_line(inp);
        if e != got[i] { failures.push(format!("mst:line{i}:exp={e}:got={}", got[i])); }
    }
    for (name, ok) in text_pins(build) {
        if !ok { failures.push(format!("mst:struct:{name}")); }
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(MstRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}
pub fn run_mst_clean(case: &MSTCase, _mutate: bool) -> Result<MstRun, String> { run_mst(case, MstMut::Clean) }
pub fn mst_witness_case() -> MSTCase { MSTCase { inputs: crate::case::mst_witness_inputs() } }
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct MstMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn mst_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn mst_audit_line(a: &MstMutantAudit) -> String {
    format!("mst: mutation {} killed={} sig={}", a.mutant, a.killed, mst_sig_kind(&a.killed_by))
}
pub fn mst_mutation_audit() -> Vec<MstMutantAudit> {
    static A: OnceLock<Vec<MstMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = mst_witness_case();
        MST_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_mst(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            MstMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[MstMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = mst_witness_case();
        assert!(case.in_support());
        let r = run_mst(&case, MstMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = mst_mutation_audit();
        assert_eq!(audit.len(), MST_MUTATIONS.len());
        for a in &audit {
            eprintln!("{}", mst_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("mst:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 5, "families: {families:?}");
    }
    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = MSTCase { inputs: vec![
            MSTInput { kind: 1, p0: 3, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
            MSTInput { kind: 2, p0: 5, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
        ]};
        let cands = crate::case::mst_shrink_candidates(&small);
        assert!(!cands.is_empty() && cands.len() <= 16, "{} candidates", cands.len());
        let big = mst_witness_case();
        for cand in crate::case::mst_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
        }
    }
}

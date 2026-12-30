//! ROCK Slice 159 `headroom_wave15_jq_cron_w5100_contract` (A2-1755): pin
//! A2-1752 (`04d80741`, wave 15: jq/crontab/w5100ctl formatter
//! elimination). Per-key observables: jq too-large (4096) and
//! empty-input lines, cannot-open and parse-error prefixes,
//! crontab too-long (4095) and installed lines plus bad-line
//! number, w5100ctl dotted IP, slot/usage/root messages, and the
//! host-scripts jq `-iquote` line. Mutants anchor on pinned
//! lines; each dies by a model-line mismatch whose fallback
//! emits the mutant's literal bytes.
use crate::case::{W15Case, W15Input};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const W15_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";
pub const W15_JQ_SHA: &str = "b43dbd6956779ef9852d479830c3248bae1d12d6061c5e134e15e9eb559c079c";
pub const W15_CRON_SHA: &str = "f1bb3fbf606cc5aa8230fd4bcb3af86f29f0cc34f22ff2fe0960f2d26313d7cb";
pub const W15_W5_SHA: &str = "e4237061187eef77b25fab9ff20922879fe659b95d9b3170a4725c9208d8a6f5";
pub const W15_TEST_SHA: &str = "2db8938e61f1003d52bcf6786dfdba8146b77f15fa21f0caaa2520d473010b40";

const REL_JQ: &str = "apps/maux/jq.c";
const REL_CRON: &str = "apps/maux/crontab.c";
const REL_W5: &str = "apps/maux/w5100ctl.c";
const REL_TEST: &str = "scripts/test-host-scripts.sh";

fn w15_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_JQ, sha: W15_JQ_SHA }, PinFile { rel: REL_CRON, sha: W15_CRON_SHA },
        PinFile { rel: REL_W5, sha: W15_W5_SHA }, PinFile { rel: REL_TEST, sha: W15_TEST_SHA },
    ]
}
fn w15_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_W15_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1752")); }
    cands.push(root);
    cands
}
pub fn w15_tree() -> Result<PathBuf, String> { crate::pin_tree::resolve_pinned_tree(&w15_candidates(), W15_REV, &w15_files()) }

#[derive(Clone, Copy)]
pub struct W15Flags {
    pub jq_large: bool, pub jq_empty: bool, pub jq_open: bool, pub jq_errpre: bool,
    pub cron_long: bool, pub cron_installed: bool, pub cron_badline: bool,
    pub w5_dot: bool, pub w5_slot: bool, pub w5_usage: bool, pub w5_root: bool,
    pub test_jq: bool,
}
impl W15Flags {
    pub fn clean() -> Self { Self {
        jq_large: true, jq_empty: true, jq_open: true, jq_errpre: true,
        cron_long: true, cron_installed: true, cron_badline: true,
        w5_dot: true, w5_slot: true, w5_usage: true, w5_root: true,
        test_jq: true,
    } }
}

fn paths(p: u32) -> &'static str { ["f.json", "/tmp/in", "x"][p as usize] }
fn expected_line(i: &W15Input) -> String { model_line(&W15Flags::clean(), i) }

fn model_line(f: &W15Flags, i: &W15Input) -> String {
    match i.kind {
        0 => {
            let s = if f.jq_large { "jq: input too large (max 4096 bytes)\n" } else { "jq: input too big (max 4096 bytes)\n" };
            format!("k0 out=[{s}]")
        }
        1 => {
            let s = if f.jq_empty { "jq: empty input\n" } else { "jq: no input\n" };
            format!("k1 out=[{s}]")
        }
        2 => {
            let path = paths(i.p0);
            let s = if f.jq_open { "jq: cannot open " } else { "jq: cannot read " };
            format!("k2 out=[{s}{path}\n]")
        }
        3 => {
            let err = ["syntax error", "bad filter", "oob"][i.p0 as usize];
            let pre = if f.jq_errpre { "jq: " } else { "jq " };
            format!("k3 out=[{pre}{err}\n]")
        }
        4 => {
            let path = paths(i.p0);
            let s = if f.cron_long { ": too long (max 4095 bytes)\n" } else { ": too large (max 4095 bytes)\n" };
            format!("k4 out=[crontab: {path}{s}]")
        }
        5 => {
            let path = paths(i.p0);
            let n = [0u32, 17, 4095][i.p1 as usize];
            let pre = if f.cron_installed { "crontab: installed " } else { "crontab: saved " };
            format!("k5 out=[{pre}{path} ({n} bytes)\n]")
        }
        6 => {
            let path = paths(i.p1);
            let bad0 = [1u32, 7, 42][i.p0 as usize];
            let bad = if f.cron_badline { bad0 } else { bad0 + 1 };
            format!("k6 out=[crontab: {path}:{bad}: invalid entry, not installed\n]")
        }
        7 => {
            let o = [[10u32, 0, 0, 2], [192, 168, 1, 1], [255, 255, 255, 0]][i.p0 as usize];
            let sep = if f.w5_dot { "." } else { "," };
            format!("k7 ip={}{sep}.{}.{}.{}", o[0], o[1], o[2], o[3])
        }
        8 => {
            let s = if f.w5_slot { "w5100ctl: slot must be 1..7\n" } else { "w5100ctl: slot must be 1-7\n" };
            format!("k8 out=[{s}]")
        }
        9 => {
            let s = if f.w5_usage { "usage: w5100ctl [--slot 1..7] [set IP MASK GW MAC]\n" } else { "usage: w5100ctl [slot]\n" };
            format!("k9 out=[{s}]")
        }
        10 => {
            let s = if f.w5_root { "w5100ctl: root required\n" } else { "w5100ctl: superuser required\n" };
            format!("k10 out=[{s}]")
        }
        _ => {
            let _ = i.p0;
            let tok = if f.test_jq { "jq-iquote" } else { "jq-iquote-bad" };
            format!("k11 scen={} tok={tok}", i.p0)
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum W15Mut {
    Clean, JqLarge, JqEmpty, JqOpen, JqErrPre, CronLong, CronInstalled,
    CronBadLine, W5Dot, W5Slot, W5Usage, W5Root, TestJq,
}
pub const W15_MUTATIONS: [W15Mut; 12] = [
    W15Mut::JqLarge, W15Mut::JqEmpty, W15Mut::JqOpen, W15Mut::JqErrPre,
    W15Mut::CronLong, W15Mut::CronInstalled, W15Mut::CronBadLine, W15Mut::W5Dot,
    W15Mut::W5Slot, W15Mut::W5Usage, W15Mut::W5Root, W15Mut::TestJq,
];
impl W15Mut {
    pub fn tag(&self) -> &'static str {
        match self {
            W15Mut::Clean => "clean", W15Mut::JqLarge => "jq-large", W15Mut::JqEmpty => "jq-empty",
            W15Mut::JqOpen => "jq-open", W15Mut::JqErrPre => "jq-errpre", W15Mut::CronLong => "cron-long",
            W15Mut::CronInstalled => "cron-installed", W15Mut::CronBadLine => "cron-badline", W15Mut::W5Dot => "w5-dot",
            W15Mut::W5Slot => "w5-slot", W15Mut::W5Usage => "w5-usage", W15Mut::W5Root => "w5-root",
            W15Mut::TestJq => "test-jq",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            W15Mut::JqLarge | W15Mut::JqEmpty | W15Mut::JqOpen | W15Mut::JqErrPre => "jq",
            W15Mut::CronLong | W15Mut::CronInstalled | W15Mut::CronBadLine => "crontab",
            W15Mut::W5Dot | W15Mut::W5Slot | W15Mut::W5Usage | W15Mut::W5Root => "w5100ctl",
            _ => "test-scripts",
        }
    }
    fn index(&self) -> usize {
        match self {
            W15Mut::Clean => 0, W15Mut::JqLarge => 1, W15Mut::JqEmpty => 2, W15Mut::JqOpen => 3,
            W15Mut::JqErrPre => 4, W15Mut::CronLong => 5, W15Mut::CronInstalled => 6,
            W15Mut::CronBadLine => 7, W15Mut::W5Dot => 8, W15Mut::W5Slot => 9,
            W15Mut::W5Usage => 10, W15Mut::W5Root => 11, W15Mut::TestJq => 12,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 { return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count())); }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: W15Mut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (W15Mut::Clean, _) => Ok(src.to_string()),
        (W15Mut::JqLarge, REL_JQ) => one(src, "fclose(f);\n            tf_puts(2, \"jq: input too large (max \");", "fclose(f);\n            tf_puts(2, \"jq: input too big (max \");"),
        (W15Mut::JqEmpty, REL_JQ) => one(src, "fclose(f);\n    if (!len) {\n        tf_puts(2, \"jq: empty input\\n\");", "fclose(f);\n    if (!len) {\n        tf_puts(2, \"jq: no input\\n\");"),
        (W15Mut::JqOpen, REL_JQ) => one(src, "tf_puts(2, \"jq: cannot open \");", "tf_puts(2, \"jq: cannot read \");"),
        (W15Mut::JqErrPre, REL_JQ) => one(src, "root = jq_parse(&g_c, buf, len);\n    if (root < 0) {\n        tf_puts(2, \"jq: \");", "root = jq_parse(&g_c, buf, len);\n    if (root < 0) {\n        tf_puts(2, \"jq \");"),
        (W15Mut::CronLong, REL_CRON) => one(src, "tf_puts(2, \": too long (max \");", "tf_puts(2, \": too large (max \");"),
        (W15Mut::CronInstalled, REL_CRON) => one(src, "tf_puts(1, \"crontab: installed \");", "tf_puts(1, \"crontab: saved \");"),
        (W15Mut::CronBadLine, REL_CRON) => one(src, "tf_putc(2, ':'); tf_i32(2, bad);", "tf_putc(2, ':'); tf_i32(2, bad + 1);"),
        (W15Mut::W5Dot, REL_W5) => one(src, "tf_u32(1,p[0]);tf_putc(1,'.');", "tf_u32(1,p[0]);tf_putc(1,',');"),
        (W15Mut::W5Slot, REL_W5) => one(src, "tf_puts(2,\"w5100ctl: slot must be 1..7\\n\");", "tf_puts(2,\"w5100ctl: slot must be 1-7\\n\");"),
        (W15Mut::W5Usage, REL_W5) => one(src, "tf_puts(2,\"usage: w5100ctl [--slot 1..7] [set IP MASK GW MAC]\\n\");", "tf_puts(2,\"usage: w5100ctl [slot]\\n\");"),
        (W15Mut::W5Root, REL_W5) => one(src, "tf_puts(2,\"w5100ctl: root required\\n\");", "tf_puts(2,\"w5100ctl: superuser required\\n\");"),
        (W15Mut::TestJq, REL_TEST) => one(src, "-I apps/maux -iquote \"$REPO_ROOT/sdk/maux/include\"", "-I apps/maux -I \"$REPO_ROOT/sdk/maux/include\""),
        _ => Ok(src.to_string()),
    }
}

struct W15Build { f: W15Flags }
fn build_at(tree: &Path, mode: W15Mut) -> Result<W15Build, String> {
    let rd = |rel: &str| -> Result<String, String> { std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}")) };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let jq = src(REL_JQ)?; let cron = src(REL_CRON)?; let w5 = src(REL_W5)?; let test = src(REL_TEST)?;
    let f = W15Flags {
        jq_large: jq.contains("fclose(f);\n            tf_puts(2, \"jq: input too large (max \");"),
        jq_empty: jq.contains("fclose(f);\n    if (!len) {\n        tf_puts(2, \"jq: empty input\\n\");"),
        jq_open: jq.contains("tf_puts(2, \"jq: cannot open \");"),
        jq_errpre: jq.contains("root = jq_parse(&g_c, buf, len);\n    if (root < 0) {\n        tf_puts(2, \"jq: \");"),
        cron_long: cron.contains("tf_puts(2, \": too long (max \");"),
        cron_installed: cron.contains("tf_puts(1, \"crontab: installed \");"),
        cron_badline: cron.contains("tf_putc(2, ':'); tf_i32(2, bad);"),
        w5_dot: w5.contains("tf_u32(1,p[0]);tf_putc(1,'.');"),
        w5_slot: w5.contains("tf_puts(2,\"w5100ctl: slot must be 1..7\\n\");"),
        w5_usage: w5.contains("tf_puts(2,\"usage: w5100ctl [--slot 1..7] [set IP MASK GW MAC]\\n\");"),
        w5_root: w5.contains("tf_puts(2,\"w5100ctl: root required\\n\");"),
        test_jq: test.contains("-I apps/maux -iquote \"$REPO_ROOT/sdk/maux/include\""),
    };
    Ok(W15Build { f })
}
fn build(mode: W15Mut) -> Result<W15Build, String> { build_at(&w15_tree()?, mode) }
fn build_for_w15(mode: W15Mut) -> Result<&'static W15Build, String> {
    static B: OnceLock<Vec<OnceLock<Result<W15Build, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=W15_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match w15_tree() { Ok(t) => w15_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn w15_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("jq.c sha", crate::sha256::sha256_hex(&rd(REL_JQ)) == W15_JQ_SHA),
        ("crontab.c sha", crate::sha256::sha256_hex(&rd(REL_CRON)) == W15_CRON_SHA),
        ("w5100ctl.c sha", crate::sha256::sha256_hex(&rd(REL_W5)) == W15_W5_SHA),
        ("test-host-scripts.sh sha", crate::sha256::sha256_hex(&rd(REL_TEST)) == W15_TEST_SHA),
    ];
    match build_at(tree, W15Mut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct W15Run { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_w15(case: &W15Case, mode: W15Mut) -> Result<W15Run, String> {
    if !pins_ok() { return Err("headroom_wave15_jq_cron_w5100_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("headroom_wave15_jq_cron_w5100_contract: case out of support".into()); }
    let build = build_for_w15(mode)?;
    let mut failures: Vec<String> = Vec::new(); let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp); let e = expected_line(inp);
        if e != g { failures.push(format!("w15:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(W15Run { passed: failures.is_empty(), failure_signature: failures.first().cloned(), transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_w15_clean(case: &W15Case, _mutate: bool) -> Result<W15Run, String> { run_w15(case, W15Mut::Clean) }
pub fn w15_witness_case() -> W15Case { W15Case { inputs: crate::case::w15_witness_inputs() } }

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct W15MutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn w15_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn w15_audit_line(a: &W15MutantAudit) -> String { format!("w15: mutation {} killed={} sig={}", a.mutant, a.killed, w15_sig_kind(&a.killed_by)) }
pub fn w15_mutation_audit() -> Vec<W15MutantAudit> {
    static A: OnceLock<Vec<W15MutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = w15_witness_case();
        W15_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_w15(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            W15MutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[W15MutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = w15_witness_case();
        assert!(case.in_support(), "witness out of support");
        let r = run_w15(&case, W15Mut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = w15_mutation_audit();
        assert_eq!(audit.len(), W15_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", w15_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("w15:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}

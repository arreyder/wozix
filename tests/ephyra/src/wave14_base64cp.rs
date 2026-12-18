//! ROCK Slice 158 `headroom_wave14_base64_cp_contract` (A2-1755): pin
//! A2-1750 (`3b5f3457`, wave 14: base64/viaprobe/cbank/dos33cp/pdcp/
//! nget formatter elimination). Per-key observables: base64
//! invalid-input and usage lines, cbank pool line and FAIL macro,
//! viaprobe SKIP_CARD and via yes/no words, dos33cp listing field
//! widths and usage, pdcp aux hex width and dir slash, nget error
//! prefix and FujiNet status segment, and the host-test script
//! `-iquote` / `GOFLAGS` lines. Mutants anchor on pinned lines;
//! each dies by a model-line mismatch whose fallback emits the
//! mutant's literal bytes.
use crate::case::{W14Case, W14Input};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const W14_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";
pub const W14_B64_SHA: &str = "4448270f0d795f0503bf0133a5b586d6aace812a5084c390a4252386ee130c25";
pub const W14_CBANK_SHA: &str = "2408093bddb8a2c8b85345f6de6da1671e293836ff969810dbbfcf5077546553";
pub const W14_VIA_SHA: &str = "95bf11c51051bac7b51755fceaa0bd4cc1b8a3d2276bbe69a151ba6c8ea5b8d1";
pub const W14_DOS_SHA: &str = "350e8f42ea81a71bca7d43937a17b80ce8ca0861096b72233404a3f13aaff8b0";
pub const W14_PDCP_SHA: &str = "1741ce3f1ebe8b6f7064d9be361ad7aa71d2949b843a9c1c08d3112f8287a672";
pub const W14_NGET_SHA: &str = "d509b90db81680b7d68d7a022ed78cadcb99579986fdfd8c770ce68230847c37";
pub const W14_TDOS_SHA: &str = "4062dd622b840bf5f7fec7b3eff7fcb2cb896369a0b6057af93927dadae8c087";
pub const W14_TPDCP_SHA: &str = "81c9217cf72712cd5b74aca3fe2e4ada6b316ae878b4ffab35f55c3fefda5c25";
pub const W14_TVIA_SHA: &str = "1ee61e306c679904fb1ca729cef0350e3b8e50c3543a209d03fb4e7228d5e665";

const REL_B64: &str = "apps/maux/base64.c";
const REL_CBANK: &str = "apps/maux/cbank.c";
const REL_VIA: &str = "apps/maux/viaprobe.c";
const REL_DOS: &str = "apps/maux/dos33cp.c";
const REL_PDCP: &str = "apps/maux/pdcp.c";
const REL_NGET: &str = "apps/maux/nget.c";
const REL_TDOS: &str = "scripts/test-dos33cp.sh";
const REL_TPDCP: &str = "scripts/test-prodos-ro-pdcp.sh";
const REL_TVIA: &str = "scripts/test-viaprobe.sh";

fn w14_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_B64, sha: W14_B64_SHA }, PinFile { rel: REL_CBANK, sha: W14_CBANK_SHA },
        PinFile { rel: REL_VIA, sha: W14_VIA_SHA }, PinFile { rel: REL_DOS, sha: W14_DOS_SHA },
        PinFile { rel: REL_PDCP, sha: W14_PDCP_SHA }, PinFile { rel: REL_NGET, sha: W14_NGET_SHA },
        PinFile { rel: REL_TDOS, sha: W14_TDOS_SHA }, PinFile { rel: REL_TPDCP, sha: W14_TPDCP_SHA },
        PinFile { rel: REL_TVIA, sha: W14_TVIA_SHA },
    ]
}
fn w14_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_W14_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1750")); }
    cands.push(root);
    cands
}
pub fn w14_tree() -> Result<PathBuf, String> { crate::pin_tree::resolve_pinned_tree(&w14_candidates(), W14_REV, &w14_files()) }

#[derive(Clone, Copy)]
pub struct W14Flags {
    pub b64_invalid: bool, pub b64_usage: bool, pub cbank_pool: bool, pub cbank_fail: bool,
    pub via_skip: bool, pub via_yes: bool, pub dos_w5: bool, pub dos_usage: bool,
    pub pd_hex: bool, pub pd_slash: bool, pub nget_status: bool, pub nget_pre: bool,
    pub test_dos: bool, pub test_via: bool,
}
impl W14Flags {
    pub fn clean() -> Self { Self {
        b64_invalid: true, b64_usage: true, cbank_pool: true, cbank_fail: true,
        via_skip: true, via_yes: true, dos_w5: true, dos_usage: true,
        pd_hex: true, pd_slash: true, nget_status: true, nget_pre: true,
        test_dos: true, test_via: true,
    } }
}

fn expected_line(i: &W14Input) -> String { model_line(&W14Flags::clean(), i) }

fn model_line(f: &W14Flags, i: &W14Input) -> String {
    match i.kind {
        0 => {
            let s = if f.b64_invalid { "base64: invalid input\n" } else { "base64: bad input\n" };
            format!("k0 out=[{s}]")
        }
        1 => {
            let s = if f.b64_usage { "usage: base64 [-d] [-i] [-w cols] [file]\n" } else { "usage: base64 [-d] [-i] [file]\n" };
            format!("k1 out=[{s}]")
        }
        2 => {
            let banks = [0u32, 1, 4, 16][i.p0 as usize];
            let free = [0u32, 4, 16][i.p1 as usize];
            let kib = banks * 48640 / 1024;
            let word = if f.cbank_pool { " banks (" } else { " bank (" };
            format!("k2 out=[pool: {banks}{word}{kib} KiB), {free} free\n]")
        }
        3 => {
            let what = ["alloc", "stat values", "write"][i.p0 as usize];
            let errno = [5i32, 12, 22][i.p1 as usize];
            let pre = if f.cbank_fail { "FAIL " } else { "FAILED " };
            format!("k3 out=[{pre}{what} (errno {errno})\n]")
        }
        4 => {
            let slot = [1u32, 2, 7, 3][i.p0 as usize];
            let st = if f.via_skip { "SKIP_CARD" } else { "SKIP" };
            format!("k4 out=[VIAPROBE slot={slot} status={st}\n]")
        }
        5 => {
            let v1 = if i.p0 == 1 { if f.via_yes { "yes" } else { "y" } } else { "no" };
            let v2 = if i.p1 == 1 { "yes" } else { "no" };
            format!("k5 out=[via1={v1} via2={v2}]")
        }
        6 => {
            let hex = [0x01u32, 0xFF, 0x73][i.p0 as usize];
            let size = [0u32, 42, 65535][i.p1 as usize];
            let width = if f.dos_w5 { 5 } else { 4 };
            format!("k6 out=[{hex:02X} {size:>width$}]")
        }
        7 => {
            let s = if f.dos_usage { "usage: dos33cp -l image | -x image name output\n" } else { "usage: dos33cp image\n" };
            format!("k7 out=[{s}]")
        }
        8 => {
            let aux = [0x2000u32, 0x0000, 0xFFFF, 0x0800][i.p0 as usize];
            let s = if f.pd_hex { format!("{aux:04X}") } else { format!("{aux:02X}") };
            format!("k8 out=[  ${s}]")
        }
        9 => {
            let name = ["BIN", "PRODOS", "ETC"][i.p1 as usize];
            let suf = if i.p0 == 1 { if f.pd_slash { "/" } else { "\\" } } else { "" };
            format!("k9 out=[{name}{suf}]")
        }
        10 => {
            let url = ["example.com/x", "a2.local/f", "h/u"][i.p0 as usize];
            let st = [1u32, 4, 17][i.p1 as usize];
            let pre = if f.nget_pre { "nget: " } else { "nget " };
            let seg = if f.nget_status { " (FujiNet status " } else { " (status " };
            format!("k10 out=[{pre}{url}: IO error{seg}{st})\n]")
        }
        _ => {
            let tok = match i.p0 {
                0 => if f.test_dos { "dos-iquote" } else { "dos-iquote-bad" },
                1 => if f.test_via { "via-goflags" } else { "via-goflags-bad" },
                _ => if f.b64_usage { "b64-usage" } else { "b64-usage-bad" },
            };
            format!("k11 scen={} tok={tok}", i.p0)
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum W14Mut {
    Clean, B64Invalid, B64Usage, CbankPool, CbankFail, ViaSkip, ViaYes,
    DosW5, DosUsage, PdHex, PdSlash, NgetStatus, NgetPre, TestDos, TestVia,
}
pub const W14_MUTATIONS: [W14Mut; 14] = [
    W14Mut::B64Invalid, W14Mut::B64Usage, W14Mut::CbankPool, W14Mut::CbankFail,
    W14Mut::ViaSkip, W14Mut::ViaYes, W14Mut::DosW5, W14Mut::DosUsage,
    W14Mut::PdHex, W14Mut::PdSlash, W14Mut::NgetStatus, W14Mut::NgetPre,
    W14Mut::TestDos, W14Mut::TestVia,
];
impl W14Mut {
    pub fn tag(&self) -> &'static str {
        match self {
            W14Mut::Clean => "clean", W14Mut::B64Invalid => "b64-invalid", W14Mut::B64Usage => "b64-usage",
            W14Mut::CbankPool => "cbank-pool", W14Mut::CbankFail => "cbank-fail", W14Mut::ViaSkip => "via-skip",
            W14Mut::ViaYes => "via-yes", W14Mut::DosW5 => "dos-w5", W14Mut::DosUsage => "dos-usage",
            W14Mut::PdHex => "pd-hex", W14Mut::PdSlash => "pd-slash", W14Mut::NgetStatus => "nget-status",
            W14Mut::NgetPre => "nget-pre", W14Mut::TestDos => "test-dos", W14Mut::TestVia => "test-via",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            W14Mut::B64Invalid | W14Mut::B64Usage => "base64",
            W14Mut::CbankPool | W14Mut::CbankFail => "cbank",
            W14Mut::ViaSkip | W14Mut::ViaYes => "viaprobe",
            W14Mut::DosW5 | W14Mut::DosUsage => "dos33cp",
            W14Mut::PdHex | W14Mut::PdSlash => "pdcp",
            W14Mut::NgetStatus | W14Mut::NgetPre => "nget",
            _ => "test-scripts",
        }
    }
    fn index(&self) -> usize {
        match self {
            W14Mut::Clean => 0, W14Mut::B64Invalid => 1, W14Mut::B64Usage => 2,
            W14Mut::CbankPool => 3, W14Mut::CbankFail => 4, W14Mut::ViaSkip => 5,
            W14Mut::ViaYes => 6, W14Mut::DosW5 => 7, W14Mut::DosUsage => 8,
            W14Mut::PdHex => 9, W14Mut::PdSlash => 10, W14Mut::NgetStatus => 11,
            W14Mut::NgetPre => 12, W14Mut::TestDos => 13, W14Mut::TestVia => 14,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 { return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count())); }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: W14Mut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (W14Mut::Clean, _) => Ok(src.to_string()),
        (W14Mut::B64Invalid, REL_B64) => one(src, "if (qn < 2) {\n                    tf_puts(2, \"base64: invalid input\\n\");", "if (qn < 2) {\n                    tf_puts(2, \"base64: bad input\\n\");"),
        (W14Mut::B64Usage, REL_B64) => one(src, "cli_help(argc, argv, CLI_H_PLAIN)) {\n        tf_puts(2, \"usage: base64 [-d] [-i] [-w cols] [file]\\n\");", "cli_help(argc, argv, CLI_H_PLAIN)) {\n        tf_puts(2, \"usage: base64 [-d] [-i] [file]\\n\");"),
        (W14Mut::CbankPool, REL_CBANK) => one(src, "tf_puts(1, \" banks (\");", "tf_puts(1, \" bank (\");"),
        (W14Mut::CbankFail, REL_CBANK) => one(src, "tf_puts(1, \"FAIL \");", "tf_puts(1, \"FAILED \");"),
        (W14Mut::ViaSkip, REL_VIA) => one(src, "\" status=SKIP_CARD\\n\"", "\" status=SKIP\\n\""),
        (W14Mut::ViaYes, REL_VIA) => one(src, "tf_puts(1, v1 ? \"yes\" : \"no\");", "tf_puts(1, v1 ? \"y\" : \"no\");"),
        (W14Mut::DosW5, REL_DOS) => one(src, "tf_u32w(1,(unsigned)e[33]|((unsigned)e[34]<<8),5,' ');", "tf_u32w(1,(unsigned)e[33]|((unsigned)e[34]<<8),4,' ');"),
        (W14Mut::DosUsage, REL_DOS) => one(src, "tf_puts(2,\"usage: dos33cp -l image | -x image name output\\n\");return 2;", "tf_puts(2,\"usage: dos33cp image\\n\");return 2;"),
        (W14Mut::PdHex, REL_PDCP) => one(src, "tf_hexw(1, (unsigned)e->aux_type, 4, '0', 1);", "tf_hexw(1, (unsigned)e->aux_type, 2, '0', 1);"),
        (W14Mut::PdSlash, REL_PDCP) => one(src, "pd_is_dir(e) ? \"/\" : \"\"", "pd_is_dir(e) ? \"\\\\\" : \"\""),
        (W14Mut::NgetStatus, REL_NGET) => one(src, "tf_puts(2, argv[optind]);\n        tf_puts(2, \": \");\n        tf_puts(2, strerror(errno));\n        tf_puts(2, \" (FujiNet status \");", "tf_puts(2, argv[optind]);\n        tf_puts(2, \": \");\n        tf_puts(2, strerror(errno));\n        tf_puts(2, \" (status \");"),
        (W14Mut::NgetPre, REL_NGET) => one(src, "tf_puts(2, \"nget: \");\n        tf_puts(2, argv[optind]);", "tf_puts(2, \"nget \");\n        tf_puts(2, argv[optind]);"),
        (W14Mut::TestDos, REL_TDOS) => one(src, "-iquote \"$ROOT/sdk/maux/include\"", "-I \"$ROOT/sdk/maux/include\""),
        (W14Mut::TestVia, REL_TVIA) => one(src, "export GOFLAGS=\"${GOFLAGS:--buildvcs=false}\"", "export GOFLAGS=\"${GOFLAGS}\""),
        _ => Ok(src.to_string()),
    }
}

struct W14Build { f: W14Flags }
fn build_at(tree: &Path, mode: W14Mut) -> Result<W14Build, String> {
    let rd = |rel: &str| -> Result<String, String> { std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}")) };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let b64 = src(REL_B64)?; let cbank = src(REL_CBANK)?; let via = src(REL_VIA)?;
    let dos = src(REL_DOS)?; let pdcp = src(REL_PDCP)?; let nget = src(REL_NGET)?;
    let tdos = src(REL_TDOS)?; let _tpdcp = src(REL_TPDCP)?; let tvia = src(REL_TVIA)?;
    let f = W14Flags {
        b64_invalid: b64.contains("if (qn < 2) {\n                    tf_puts(2, \"base64: invalid input\\n\");"),
        b64_usage: b64.contains("cli_help(argc, argv, CLI_H_PLAIN)) {\n        tf_puts(2, \"usage: base64 [-d] [-i] [-w cols] [file]\\n\");"),
        cbank_pool: cbank.contains("tf_puts(1, \" banks (\");"),
        cbank_fail: cbank.contains("tf_puts(1, \"FAIL \");"),
        via_skip: via.contains("\" status=SKIP_CARD\\n\""),
        via_yes: via.contains("tf_puts(1, v1 ? \"yes\" : \"no\");"),
        dos_w5: dos.contains("tf_u32w(1,(unsigned)e[33]|((unsigned)e[34]<<8),5,' ');"),
        dos_usage: dos.contains("tf_puts(2,\"usage: dos33cp -l image | -x image name output\\n\");return 2;"),
        pd_hex: pdcp.contains("tf_hexw(1, (unsigned)e->aux_type, 4, '0', 1);"),
        pd_slash: pdcp.contains("pd_is_dir(e) ? \"/\" : \"\""),
        nget_status: nget.contains("tf_puts(2, argv[optind]);\n        tf_puts(2, \": \");\n        tf_puts(2, strerror(errno));\n        tf_puts(2, \" (FujiNet status \");"),
        nget_pre: nget.contains("tf_puts(2, \"nget: \");\n        tf_puts(2, argv[optind]);"),
        test_dos: tdos.contains("-iquote \"$ROOT/sdk/maux/include\""),
        test_via: tvia.contains("export GOFLAGS=\"${GOFLAGS:--buildvcs=false}\""),
    };
    Ok(W14Build { f })
}
fn build(mode: W14Mut) -> Result<W14Build, String> { build_at(&w14_tree()?, mode) }
fn build_for_w14(mode: W14Mut) -> Result<&'static W14Build, String> {
    static B: OnceLock<Vec<OnceLock<Result<W14Build, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=W14_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match w14_tree() { Ok(t) => w14_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn w14_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("base64.c sha", crate::sha256::sha256_hex(&rd(REL_B64)) == W14_B64_SHA),
        ("cbank.c sha", crate::sha256::sha256_hex(&rd(REL_CBANK)) == W14_CBANK_SHA),
        ("viaprobe.c sha", crate::sha256::sha256_hex(&rd(REL_VIA)) == W14_VIA_SHA),
        ("dos33cp.c sha", crate::sha256::sha256_hex(&rd(REL_DOS)) == W14_DOS_SHA),
        ("pdcp.c sha", crate::sha256::sha256_hex(&rd(REL_PDCP)) == W14_PDCP_SHA),
        ("nget.c sha", crate::sha256::sha256_hex(&rd(REL_NGET)) == W14_NGET_SHA),
        ("test-dos33cp.sh sha", crate::sha256::sha256_hex(&rd(REL_TDOS)) == W14_TDOS_SHA),
        ("test-prodos-ro-pdcp.sh sha", crate::sha256::sha256_hex(&rd(REL_TPDCP)) == W14_TPDCP_SHA),
        ("test-viaprobe.sh sha", crate::sha256::sha256_hex(&rd(REL_TVIA)) == W14_TVIA_SHA),
    ];
    match build_at(tree, W14Mut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct W14Run { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_w14(case: &W14Case, mode: W14Mut) -> Result<W14Run, String> {
    if !pins_ok() { return Err("headroom_wave14_base64_cp_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("headroom_wave14_base64_cp_contract: case out of support".into()); }
    let build = build_for_w14(mode)?;
    let mut failures: Vec<String> = Vec::new(); let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp); let e = expected_line(inp);
        if e != g { failures.push(format!("w14:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(W14Run { passed: failures.is_empty(), failure_signature: failures.first().cloned(), transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_w14_clean(case: &W14Case, _mutate: bool) -> Result<W14Run, String> { run_w14(case, W14Mut::Clean) }
pub fn w14_witness_case() -> W14Case { W14Case { inputs: crate::case::w14_witness_inputs() } }

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct W14MutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn w14_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn w14_audit_line(a: &W14MutantAudit) -> String { format!("w14: mutation {} killed={} sig={}", a.mutant, a.killed, w14_sig_kind(&a.killed_by)) }
pub fn w14_mutation_audit() -> Vec<W14MutantAudit> {
    static A: OnceLock<Vec<W14MutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = w14_witness_case();
        W14_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_w14(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            W14MutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[W14MutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = w14_witness_case();
        assert!(case.in_support(), "witness out of support");
        let r = run_w14(&case, W14Mut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = w14_mutation_audit();
        assert_eq!(audit.len(), W14_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", w14_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("w14:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}

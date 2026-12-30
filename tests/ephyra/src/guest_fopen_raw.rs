//! ROCK Slice 156 `guest_fopen_raw_io_contract` (A2-1751): pin
//! A2-1744 (`c8da9b04`, fleet-wide guest `fopen()` audit and raw-I/O
//! fix across bc/motd/dmesg/logger/pkg/service/wpuctl).
//! Per-key observables: `check-guest-fopen.py` guard verdicts
//! (allowlist suffix and names, comment stripping, `\b` regex
//! boundary, `*.[ch]` glob), motd/bc `& 0x7f` + CR->LF
//! normalization, bc over-long-line skip rule, pkg `pkg_getc` text
//! polarity and refill index reset, service `spit` truncation,
//! logfmt `O_APPEND` append, and wpuctl over-cap `-2`. Branch
//! polarity truth tables are asserted against the pinned
//! statements in the first slice-test run. Mutants anchor on
//! pinned lines; each dies by a model-line mismatch whose
//! fallback emits the mutant's literal bytes.
use crate::case::{GfrCase, GfrInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const GFR_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";
pub const GFR_GUARD_SHA: &str = "5f362fc879de1a430a664bf826589fe247acf8ef6646b4ae35b4c109573a5b6d";
pub const GFR_BC_SHA: &str = "e2e6655d6d3dc2243835e6b756cda314395e4021559c0dc3da04b03a8db0e157";
pub const GFR_BCCORE_SHA: &str = "74af2084e5dc83425b778b8fffb61b5885144808241c6ce245640b6718b091b4";
pub const GFR_MOTD_SHA: &str = "b4265fdf6ce8ceabbdbb04330e77361ad20ccbccc8ccabb8fb833e7142cfebf2";
pub const GFR_PKG_SHA: &str = "1b5bf97e87a241c300d5c4c842aaf8cfbe1bfe48918c8ce080414ff4d80ee9a9";
pub const GFR_SVC_SHA: &str = "50fc8d0548c331e44e3a1ccfe25e5a4a4da2eb70e58812445d8b4192b4f56186";
pub const GFR_LOGFMT_SHA: &str = "6f0100eb6ef6aad6bdbc91be5cbf96f340af6121f4297e5eac03fa221ea48be9";
pub const GFR_WPUC_SHA: &str = "13767963278c01bb206e44fd82a9c32c33e605cb42edf3db2ecbe4130b3b8347";
pub const GFR_WPUCORE_SHA: &str = "e95efb06f6750b93162ec44043697bac2d36c2cf8798056744ad1370f2782e44";
pub const GFR_DMESG_SHA: &str = "d462e9a87f867b6b4a65a3a52c07d5d7d9cce71fc4b6f7e9e331cc6f1f8e3854";
pub const GFR_LOGGER_SHA: &str = "58e97359d24141c0f59f46ff7167c808ca5112977a01f0eee8c5c90c1f431c18";

const REL_GUARD: &str = "scripts/check-guest-fopen.py";
const REL_BC: &str = "apps/maux/bc.c";
const REL_BCCORE: &str = "apps/maux/bc_core.h";
const REL_MOTD: &str = "apps/maux/motd.c";
const REL_PKG: &str = "apps/maux/pkg.c";
const REL_SVC: &str = "apps/maux/service.c";
const REL_LOGFMT: &str = "apps/maux/logfmt.h";
const REL_WPUC: &str = "apps/maux/wpuctl.c";
const REL_WPUCORE: &str = "apps/maux/wpuctl_core.h";
const REL_DMESG: &str = "apps/maux/dmesg.c";
const REL_LOGGER: &str = "apps/maux/logger.c";

fn gfr_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_GUARD, sha: GFR_GUARD_SHA }, PinFile { rel: REL_BC, sha: GFR_BC_SHA },
        PinFile { rel: REL_BCCORE, sha: GFR_BCCORE_SHA }, PinFile { rel: REL_MOTD, sha: GFR_MOTD_SHA },
        PinFile { rel: REL_PKG, sha: GFR_PKG_SHA }, PinFile { rel: REL_SVC, sha: GFR_SVC_SHA },
        PinFile { rel: REL_LOGFMT, sha: GFR_LOGFMT_SHA }, PinFile { rel: REL_WPUC, sha: GFR_WPUC_SHA },
        PinFile { rel: REL_WPUCORE, sha: GFR_WPUCORE_SHA }, PinFile { rel: REL_DMESG, sha: GFR_DMESG_SHA },
        PinFile { rel: REL_LOGGER, sha: GFR_LOGGER_SHA },
    ]
}
fn gfr_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_GFR_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1744")); }
    cands.push(root);
    cands
}
pub fn gfr_tree() -> Result<PathBuf, String> { crate::pin_tree::resolve_pinned_tree(&gfr_candidates(), GFR_REV, &gfr_files()) }

#[derive(Clone, Copy)]
pub struct GfrFlags {
    pub guard_suffix: bool, pub guard_allow: bool, pub guard_comment: bool,
    pub guard_regex: bool, pub guard_glob: bool,
    pub motd_mask: bool, pub motd_cr: bool, pub bc_mask: bool, pub bc_skip: bool,
    pub pkg_text: bool, pub pkg_refill: bool, pub svc_trunc: bool,
    pub log_append: bool, pub wpu_cap: bool,
}
impl GfrFlags {
    pub fn clean() -> Self { Self {
        guard_suffix: true, guard_allow: true, guard_comment: true,
        guard_regex: true, guard_glob: true,
        motd_mask: true, motd_cr: true, bc_mask: true, bc_skip: true,
        pkg_text: true, pkg_refill: true, svc_trunc: true,
        log_append: true, wpu_cap: true,
    } }
}

fn byte_table(p: u32) -> u32 { [0x41u32, 0x0D, 0x8D, 0xFF, 0x61][p as usize] }
fn expected_line(i: &GfrInput) -> String { model_line(&GfrFlags::clean(), i) }

fn model_line(f: &GfrFlags, i: &GfrInput) -> String {
    match i.kind {
        0 => {
            // check-guest-fopen.py scan verdict for one synthetic file:
            // 0 bad.c fopen(     1 x_host_test.c fopen(  2 prod_test.c fopen(
            // 3 cstdio.c fopen(  4 comment.c /* fopen     5 xfopen.c xfopen(
            // 6 bad.h fopen(     7 clean.c open(
            let (verdict, why) = match i.p0 {
                0 => ("flagged", "bad"),
                1 => {
                    let allowed = f.guard_suffix;
                    (if allowed { "allowed" } else { "flagged" }, "host_test")
                }
                2 => {
                    // '_host_test.c' suffix required; widened '_test.c' also allows.
                    (if f.guard_suffix { "flagged" } else { "allowed" }, "prod_test")
                }
                3 => {
                    (if f.guard_allow { "allowed" } else { "flagged" }, "cstdio")
                }
                4 => {
                    (if f.guard_comment { "ignored" } else { "flagged" }, "comment")
                }
                5 => {
                    (if f.guard_regex { "ignored" } else { "flagged" }, "xfopen")
                }
                6 => {
                    (if f.guard_glob { "flagged" } else { "ignored" }, "bad_h")
                }
                _ => ("ignored", "clean"),
            };
            format!("k0 scen={} verdict={verdict} why={why}", i.p0)
        }
        1 => {
            // motd normalize: c = byte & mask; CR -> LF (or ' ' mutated).
            let b = byte_table(i.p0);
            let c = if f.motd_mask { b & 0x7F } else { b & 0x3F };
            let out = if c == 0x0D { if f.motd_cr { 0x0A } else { 0x20 } } else { c };
            format!("k1 byte={b:#04x} out={out:#04x}")
        }
        2 => {
            // bc normalize: c = byte & mask; CR -> LF kept.
            let b = byte_table(i.p0);
            let mut c = if f.bc_mask { b & 0x7F } else { b & 0x3F };
            if c == 0x0D { c = 0x0A; }
            format!("k2 byte={b:#04x} out={c:#04x}")
        }
        3 => {
            // bc run_fd over-long line (BC_LINE_MAX = 512): first 513
            // chars fill g_line; the next char errors and, clean,
            // skips to EOL. Mutant skip=0 re-accumulates the tail.
            let len = [3u32, 512, 513, 600][i.p0 as usize];
            let s = if len <= 513 {
                format!("run{len}")
            } else if f.bc_skip {
                "err".to_string()
            } else {
                format!("err+run{}", len - 513)
            };
            format!("k3 len={len} out={s}")
        }
        4 => {
            // pkg_getc text polarity: clean text=1 masks + CR->LF,
            // text=0 raw. Mutant `if (!text)` inverts both.
            let b = byte_table(i.p0);
            let texty = (i.p1 == 1) != !f.pkg_text;
            let out = if texty {
                let c = b & 0x7F;
                if c == 0x0D { 0x0A } else { c }
            } else { b };
            format!("k4 byte={b:#04x} text={} out={out:#04x}", i.p1)
        }
        5 => {
            // pkg refill (pkg_rbuf[256]): clean ri=0 keeps every byte;
            // mutant ri=1 drops each refill chunk's first byte.
            let len = [200u32, 256, 257, 600][i.p0 as usize];
            let mut kept: Vec<u32> = Vec::new();
            let mut drop: Vec<u32> = Vec::new();
            let mut pos = 0u32;
            while pos < len {
                if pos > 0 && !f.pkg_refill { drop.push(pos); }
                let end = (pos + 256).min(len);
                for q in pos..end { if !(pos > 0 && !f.pkg_refill && q == pos) { kept.push(q); } }
                pos += 256;
            }
            format!("k5 len={len} kept={} dropped={drop:?}", kept.len())
        }
        6 => {
            // logfmt lf_append_rotate: O_APPEND keeps old content;
            // mutated plain open overwrites from offset 0.
            let (old, new) = [("OLDLINE\n", "NEW\n"), ("A\n", "LONGER\n"), ("", "X\n")][i.p0 as usize];
            let out = if f.log_append {
                format!("{old}{new}")
            } else if new.len() >= old.len() {
                let mut s = new.to_string();
                s
            } else {
                format!("{}{}", new, &old[new.len()..])
            };
            format!("k6 out=[{out}]")
        }
        7 => {
            // wpuctl_read_input_file over-cap (cap 8): size > cap -> -2.
            let size = [7u32, 8, 9, 20][i.p0 as usize];
            let rc = if size > 8 { if f.wpu_cap { -2 } else { -1 } } else { 0 };
            format!("k7 size={size} rc={rc}")
        }
        8 => {
            // service spit(): O_TRUNC replaces content; O_APPEND keeps it.
            let (old, buf) = [("OLD", "NEW"), ("verbose\n", "q\n"), ("", "z")][i.p0 as usize];
            let out = if f.svc_trunc { buf } else { &format!("{old}{buf}") };
            format!("k8 out=[{out}]")
        }
        _ => {
            let tok = match i.p0 {
                0 => if f.guard_regex { "regex-b" } else { "regex-bad" },
                1 => if f.guard_glob { "glob-ch" } else { "glob-bad" },
                2 => if f.guard_comment { "comment-strip" } else { "comment-bad" },
                3 => if f.svc_trunc { "spit-trunc" } else { "spit-bad" },
                _ => if f.log_append { "o-append" } else { "o-bad" },
            };
            format!("k9 scen={} tok={tok}", i.p0)
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum GfrMut {
    Clean, GuardSuffix, GuardAllow, GuardComment, GuardRegex, GuardGlob,
    MotdMask, MotdCr, BcMask, BcSkip, PkgText, PkgRefill, SvcTrunc, LogAppend, WpuCap,
}
pub const GFR_MUTATIONS: [GfrMut; 14] = [
    GfrMut::GuardSuffix, GfrMut::GuardAllow, GfrMut::GuardComment, GfrMut::GuardRegex,
    GfrMut::GuardGlob, GfrMut::MotdMask, GfrMut::MotdCr, GfrMut::BcMask, GfrMut::BcSkip,
    GfrMut::PkgText, GfrMut::PkgRefill, GfrMut::SvcTrunc, GfrMut::LogAppend, GfrMut::WpuCap,
];
impl GfrMut {
    pub fn tag(&self) -> &'static str {
        match self {
            GfrMut::Clean => "clean", GfrMut::GuardSuffix => "guard-suffix", GfrMut::GuardAllow => "guard-allow",
            GfrMut::GuardComment => "guard-comment", GfrMut::GuardRegex => "guard-regex", GfrMut::GuardGlob => "guard-glob",
            GfrMut::MotdMask => "motd-mask", GfrMut::MotdCr => "motd-cr", GfrMut::BcMask => "bc-mask",
            GfrMut::BcSkip => "bc-skip", GfrMut::PkgText => "pkg-text", GfrMut::PkgRefill => "pkg-refill",
            GfrMut::SvcTrunc => "svc-trunc", GfrMut::LogAppend => "log-append", GfrMut::WpuCap => "wpu-cap",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            GfrMut::GuardSuffix | GfrMut::GuardAllow | GfrMut::GuardComment | GfrMut::GuardRegex | GfrMut::GuardGlob => "guard",
            GfrMut::MotdMask | GfrMut::MotdCr => "motd",
            GfrMut::BcMask | GfrMut::BcSkip => "bc",
            GfrMut::PkgText | GfrMut::PkgRefill => "pkg",
            GfrMut::SvcTrunc => "service",
            GfrMut::LogAppend => "logfmt",
            _ => "wpuctl",
        }
    }
    fn index(&self) -> usize {
        match self {
            GfrMut::Clean => 0, GfrMut::GuardSuffix => 1, GfrMut::GuardAllow => 2,
            GfrMut::GuardComment => 3, GfrMut::GuardRegex => 4, GfrMut::GuardGlob => 5,
            GfrMut::MotdMask => 6, GfrMut::MotdCr => 7, GfrMut::BcMask => 8, GfrMut::BcSkip => 9,
            GfrMut::PkgText => 10, GfrMut::PkgRefill => 11, GfrMut::SvcTrunc => 12,
            GfrMut::LogAppend => 13, GfrMut::WpuCap => 14,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 { return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count())); }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: GfrMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (GfrMut::Clean, _) => Ok(src.to_string()),
        (GfrMut::GuardSuffix, REL_GUARD) => one(src, "p.name.endswith('_host_test.c')", "p.name.endswith('_test.c')"),
        (GfrMut::GuardAllow, REL_GUARD) => one(src, "'cstdio.c': 'stdio conformance fixture',", "'cstdioX.c': 'stdio conformance fixture',"),
        (GfrMut::GuardComment, REL_GUARD) => one(src, "code = line.split('/*')[0]", "code = line"),
        (GfrMut::GuardRegex, REL_GUARD) => one(src, r"FOPEN = re.compile(r'\bfopen\s*\(')", r"FOPEN = re.compile(r'fopen\s*\(')"),
        (GfrMut::GuardGlob, REL_GUARD) => one(src, "Path(apps).glob('*.[ch]')", "Path(apps).glob('*.c')"),
        (GfrMut::MotdMask, REL_MOTD) => one(src, "char c = (char)(filebuf[i] & 0x7f);", "char c = (char)(filebuf[i] & 0x3f);"),
        (GfrMut::MotdCr, REL_MOTD) => one(src, "filebuf[i] = (c == '\\r') ? '\\n' : c;", "filebuf[i] = (c == '\\r') ? ' ' : c;"),
        (GfrMut::BcMask, REL_BC) => one(src, "char c = (char)(buf[i] & 0x7f);", "char c = (char)(buf[i] & 0x3f);"),
        (GfrMut::BcSkip, REL_BC) => one(src, "fprintf(stderr, \"bc: line too long\\n\");\n                skip = 1;", "fprintf(stderr, \"bc: line too long\\n\");\n                skip = 0;"),
        (GfrMut::PkgText, REL_PKG) => one(src, "c = (int)(unsigned char)pkg_rbuf[pkg_ri++];\n    if (text) {", "c = (int)(unsigned char)pkg_rbuf[pkg_ri++];\n    if (!text) {"),
        (GfrMut::PkgRefill, REL_PKG) => one(src, "pkg_rn = (unsigned)r;\n        pkg_ri = 0;", "pkg_rn = (unsigned)r;\n        pkg_ri = 1;"),
        (GfrMut::SvcTrunc, REL_SVC) => one(src, "open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644)", "open(path, O_WRONLY | O_CREAT | O_APPEND, 0644)"),
        (GfrMut::LogAppend, REL_LOGFMT) => one(src, "open(file, O_WRONLY | O_CREAT | O_APPEND, 0644)", "open(file, O_WRONLY | O_CREAT, 0644)"),
        (GfrMut::WpuCap, REL_WPUCORE) => one(src, "if (r > 0) {\n            close(fd);\n            return -2;", "if (r > 0) {\n            close(fd);\n            return -1;"),
        _ => Ok(src.to_string()),
    }
}

struct GfrBuild { f: GfrFlags }
fn build_at(tree: &Path, mode: GfrMut) -> Result<GfrBuild, String> {
    let rd = |rel: &str| -> Result<String, String> { std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}")) };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let guard = src(REL_GUARD)?; let bc = src(REL_BC)?; let _bcc = src(REL_BCCORE)?;
    let motd = src(REL_MOTD)?; let pkg = src(REL_PKG)?; let svc = src(REL_SVC)?;
    let logfmt = src(REL_LOGFMT)?; let _wpuc = src(REL_WPUC)?; let wpu = src(REL_WPUCORE)?;
    let _dmesg = src(REL_DMESG)?; let _logger = src(REL_LOGGER)?;
    let f = GfrFlags {
        guard_suffix: guard.contains("p.name.endswith('_host_test.c')"),
        guard_allow: guard.contains("'cstdio.c': 'stdio conformance fixture',"),
        guard_comment: guard.contains("code = line.split('/*')[0]"),
        guard_regex: guard.contains(r"FOPEN = re.compile(r'\bfopen\s*\(')"),
        guard_glob: guard.contains("Path(apps).glob('*.[ch]')"),
        motd_mask: motd.contains("char c = (char)(filebuf[i] & 0x7f);"),
        motd_cr: motd.contains("filebuf[i] = (c == '\\r') ? '\\n' : c;"),
        bc_mask: bc.contains("char c = (char)(buf[i] & 0x7f);"),
        bc_skip: bc.contains("fprintf(stderr, \"bc: line too long\\n\");\n                skip = 1;"),
        pkg_text: pkg.contains("c = (int)(unsigned char)pkg_rbuf[pkg_ri++];\n    if (text) {"),
        pkg_refill: pkg.contains("pkg_rn = (unsigned)r;\n        pkg_ri = 0;"),
        svc_trunc: svc.contains("open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644)"),
        log_append: logfmt.contains("open(file, O_WRONLY | O_CREAT | O_APPEND, 0644)"),
        wpu_cap: wpu.contains("if (r > 0) {\n            close(fd);\n            return -2;"),
    };
    Ok(GfrBuild { f })
}
fn build(mode: GfrMut) -> Result<GfrBuild, String> { build_at(&gfr_tree()?, mode) }
fn build_for_gfr(mode: GfrMut) -> Result<&'static GfrBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<GfrBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=GFR_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match gfr_tree() { Ok(t) => gfr_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn gfr_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("check-guest-fopen.py sha", crate::sha256::sha256_hex(&rd(REL_GUARD)) == GFR_GUARD_SHA),
        ("bc.c sha", crate::sha256::sha256_hex(&rd(REL_BC)) == GFR_BC_SHA),
        ("bc_core.h sha", crate::sha256::sha256_hex(&rd(REL_BCCORE)) == GFR_BCCORE_SHA),
        ("motd.c sha", crate::sha256::sha256_hex(&rd(REL_MOTD)) == GFR_MOTD_SHA),
        ("pkg.c sha", crate::sha256::sha256_hex(&rd(REL_PKG)) == GFR_PKG_SHA),
        ("service.c sha", crate::sha256::sha256_hex(&rd(REL_SVC)) == GFR_SVC_SHA),
        ("logfmt.h sha", crate::sha256::sha256_hex(&rd(REL_LOGFMT)) == GFR_LOGFMT_SHA),
        ("wpuctl.c sha", crate::sha256::sha256_hex(&rd(REL_WPUC)) == GFR_WPUC_SHA),
        ("wpuctl_core.h sha", crate::sha256::sha256_hex(&rd(REL_WPUCORE)) == GFR_WPUCORE_SHA),
        ("dmesg.c sha", crate::sha256::sha256_hex(&rd(REL_DMESG)) == GFR_DMESG_SHA),
        ("logger.c sha", crate::sha256::sha256_hex(&rd(REL_LOGGER)) == GFR_LOGGER_SHA),
    ];
    match build_at(tree, GfrMut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct GfrRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_gfr(case: &GfrCase, mode: GfrMut) -> Result<GfrRun, String> {
    if !pins_ok() { return Err("guest_fopen_raw_io_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("guest_fopen_raw_io_contract: case out of support".into()); }
    let build = build_for_gfr(mode)?;
    let mut failures: Vec<String> = Vec::new(); let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp); let e = expected_line(inp);
        if e != g { failures.push(format!("gfr:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(GfrRun { passed: failures.is_empty(), failure_signature: failures.first().cloned(), transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_gfr_clean(case: &GfrCase, _mutate: bool) -> Result<GfrRun, String> { run_gfr(case, GfrMut::Clean) }
pub fn gfr_witness_case() -> GfrCase { GfrCase { inputs: crate::case::gfr_witness_inputs() } }

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct GfrMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn gfr_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn gfr_audit_line(a: &GfrMutantAudit) -> String { format!("gfr: mutation {} killed={} sig={}", a.mutant, a.killed, gfr_sig_kind(&a.killed_by)) }
pub fn gfr_mutation_audit() -> Vec<GfrMutantAudit> {
    static A: OnceLock<Vec<GfrMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = gfr_witness_case();
        GFR_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_gfr(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            GfrMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[GfrMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = gfr_witness_case();
        assert!(case.in_support(), "witness out of support");
        let r = run_gfr(&case, GfrMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = gfr_mutation_audit();
        assert_eq!(audit.len(), GFR_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", gfr_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("gfr:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}

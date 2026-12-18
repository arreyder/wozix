//! ROCK Slice 160 `headroom_wave16_cogs_spflash_blkbench_contract`
//! (A2-1758): pin A2-1754 (`4ce032c9`, wave 16: cogsfetch/spflash/
//! blkbench conversions + xsysmon -Oz recipe). Per-key
//! observables: cogsfetch usage/no-card-slot/FIFO-busy/refused
//! lines, spflash root-unit and writable-units lines, mounted-root
//! refusal, ksock_open failure prefix, blkbench header and
//! `-byte blocks` suffix, blkbench_core millisecond formatting
//! (dot separator, width-3 zero pad), and the xsysmon `-Oz`
//! Makefile recipe. Mutants anchor on pinned lines (count == 1
//! verified in the pinned dumps); each dies by a model-line
//! mismatch whose fallback emits the mutant's literal bytes.
use crate::case::{W16Case, W16Input};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const W16_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";
pub const W16_COGS_SHA: &str = "80f7ddbb81757befb51c77cecf45316f77d275440603a038982c13db7bc7d343";
pub const W16_SPF_SHA: &str = "8dff132bb4becd7130c228865a21c9b6cd576336a7a74365264edb92808dafcb";
pub const W16_BLK_SHA: &str = "34fe32b0421e31cfd3978542de751a6372d30a3c760c76aa361c57ec8675290e";
pub const W16_BLKCORE_SHA: &str = "54d42df79d0304df2bbda7abe4d0e062d3502dcec0825434f8d27a15a1bf9f2a";
pub const W16_MAKE_SHA: &str = "5bac35932bb5f8d68740a746a9c73e3f003038368977c816a3641f1dcc4da2f0";

const REL_COGS: &str = "apps/maux/cogsfetch.c";
const REL_SPF: &str = "apps/maux/spflash.c";
const REL_BLK: &str = "apps/maux/blkbench.c";
const REL_BLKCORE: &str = "apps/maux/blkbench_core.h";
const REL_MAKE: &str = "Makefile";

fn w16_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_COGS, sha: W16_COGS_SHA }, PinFile { rel: REL_SPF, sha: W16_SPF_SHA },
        PinFile { rel: REL_BLK, sha: W16_BLK_SHA }, PinFile { rel: REL_BLKCORE, sha: W16_BLKCORE_SHA },
        PinFile { rel: REL_MAKE, sha: W16_MAKE_SHA },
    ]
}
fn w16_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_W16_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1754")); }
    cands.push(root);
    cands
}
pub fn w16_tree() -> Result<PathBuf, String> { crate::pin_tree::resolve_pinned_tree(&w16_candidates(), W16_REV, &w16_files()) }

#[derive(Clone, Copy)]
pub struct W16Flags {
    pub cogs_usage: bool, pub cogs_nocard: bool, pub cogs_fifo: bool, pub cogs_refused: bool,
    pub cogs_timeout: bool, pub spf_root: bool, pub spf_writable: bool, pub spf_refuse: bool,
    pub spf_ksock: bool, pub blk_head: bool, pub blk_sep: bool, pub blk_ms_dot: bool,
    pub blk_ms_pad: bool, pub make_oz: bool,
}
impl W16Flags {
    pub fn clean() -> Self { Self {
        cogs_usage: true, cogs_nocard: true, cogs_fifo: true, cogs_refused: true,
        cogs_timeout: true, spf_root: true, spf_writable: true, spf_refuse: true,
        spf_ksock: true, blk_head: true, blk_sep: true, blk_ms_dot: true,
        blk_ms_pad: true, make_oz: true,
    } }
}

fn errs(p: u32) -> &'static str { ["IO error", "No such device", "Interrupted system call"][p as usize] }
fn expected_line(i: &W16Input) -> String { model_line(&W16Flags::clean(), i) }

fn model_line(f: &W16Flags, i: &W16Input) -> String {
    match i.kind {
        0 => {
            let s = if f.cogs_usage { "usage: cogsfetch [--slot 1..7] [--json <path>] https://...\n" } else { "usage: cogsfetch https://...\n" };
            format!("k0 out=[{s}]")
        }
        1 => {
            let slot = [1u32, 2, 7][i.p0 as usize];
            let pre = if f.cogs_nocard { "cogsfetch: no A2CoGS card in slot " } else { "cogsfetch: no card in slot " };
            format!("k1 out=[{pre}{slot} ({})]\n", errs(i.p1))
        }
        2 => {
            let busy = if i.p0 == 1 { if f.cogs_fifo { "busy" } else { "occupied" } } else { "unavailable" };
            format!("k2 out=[cogsfetch: CoGS FIFO {busy} ({})]\n", errs(i.p1))
        }
        3 => {
            let code = [0u32, 3, 255][i.p0 as usize];
            let pre = if f.cogs_refused { "cogsfetch: card refused it (code " } else { "cogsfetch: card rejected it (code " };
            format!("k3 out=[{pre}{code})]")
        }
        4 => {
            let s = if f.cogs_timeout { "cogsfetch: request timed out\n" } else { "cogsfetch: request timeout\n" };
            format!("k4 out=[{s}]")
        }
        5 => {
            let unit = [1i32, 3, 8][i.p0 as usize];
            let slot = [2u32, 5, 7][i.p1 as usize];
            let pre = if f.spf_root { "spflash: root unit " } else { "spflash: root=" };
            let tail = if f.spf_writable { "); writable units 1..8 except root\n" } else { "); units 1..8\n" };
            format!("k5 out=[{pre}{unit} (slot {slot}{tail}]")
        }
        6 => {
            let unit = [1i32, 4, 8][i.p0 as usize];
            let s = if f.spf_refuse { " is the mounted root: refusing to write live /\n" } else { " is the mounted root: refusing\n" };
            format!("k6 out=[spflash: unit {unit}{s}]")
        }
        7 => {
            let pre = if f.spf_ksock { "spflash: ksock_open failed: " } else { "spflash: ksock_open failed (" };
            let suf = if f.spf_ksock { "\n" } else { ")\n" };
            format!("k7 out=[{pre}{}{suf}]", errs(i.p0))
        }
        8 => {
            let path = ["blk.bin", "/tmp/t", "big.img"][i.p0 as usize];
            let kb = [64u32, 1024, 0][i.p1 as usize];
            let bs = [512u32, 4096, 128][i.p2 as usize];
            let head = if f.blk_head { "BLKBENCH " } else { "BLKBENCH: " };
            let tail = if f.blk_sep { "-byte blocks\n" } else { "-byte block\n" };
            format!("k8 out=[{head}{path} {kb} KiB in {bs}{tail}]")
        }
        9 => {
            let ms = [0u32, 5, 999, 61001][i.p0 as usize];
            let dot = if f.blk_ms_dot { '.' } else { ',' };
            let frac = if f.blk_ms_pad { format!("{:03}", ms % 1000) } else { format!("{}", ms % 1000) };
            format!("k9 out=[{} {}{frac} s]", ms / 1000, dot)
        }
        _ => {
            let tok = if f.make_oz { "xsysmon:-Oz" } else { "xsysmon:-Os" };
            format!("k10 scen={} tok={tok}", i.p0)
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum W16Mut {
    Clean, CogsUsage, CogsNocard, CogsFifo, CogsRefused, CogsTimeout,
    SpfRoot, SpfWritable, SpfRefuse, SpfKsock,
    BlkHead, BlkSep, BlkMsDot, BlkMsPad, MakeOz,
}
pub const W16_MUTATIONS: [W16Mut; 14] = [
    W16Mut::CogsUsage, W16Mut::CogsNocard, W16Mut::CogsFifo, W16Mut::CogsRefused,
    W16Mut::CogsTimeout, W16Mut::SpfRoot, W16Mut::SpfWritable, W16Mut::SpfRefuse,
    W16Mut::SpfKsock, W16Mut::BlkHead, W16Mut::BlkSep, W16Mut::BlkMsDot,
    W16Mut::BlkMsPad, W16Mut::MakeOz,
];
impl W16Mut {
    pub fn tag(&self) -> &'static str {
        match self {
            W16Mut::Clean => "clean", W16Mut::CogsUsage => "cogs-usage", W16Mut::CogsNocard => "cogs-nocard",
            W16Mut::CogsFifo => "cogs-fifo", W16Mut::CogsRefused => "cogs-refused", W16Mut::CogsTimeout => "cogs-timeout",
            W16Mut::SpfRoot => "spf-root", W16Mut::SpfWritable => "spf-writable", W16Mut::SpfRefuse => "spf-refuse",
            W16Mut::SpfKsock => "spf-ksock", W16Mut::BlkHead => "blk-head", W16Mut::BlkSep => "blk-sep",
            W16Mut::BlkMsDot => "blk-ms-dot", W16Mut::BlkMsPad => "blk-ms-pad", W16Mut::MakeOz => "make-oz",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            W16Mut::CogsUsage | W16Mut::CogsNocard | W16Mut::CogsFifo | W16Mut::CogsRefused | W16Mut::CogsTimeout => "cogsfetch",
            W16Mut::SpfRoot | W16Mut::SpfWritable | W16Mut::SpfRefuse | W16Mut::SpfKsock => "spflash",
            W16Mut::BlkHead | W16Mut::BlkSep | W16Mut::BlkMsDot | W16Mut::BlkMsPad => "blkbench",
            _ => "makefile",
        }
    }
    fn index(&self) -> usize {
        match self {
            W16Mut::Clean => 0, W16Mut::CogsUsage => 1, W16Mut::CogsNocard => 2,
            W16Mut::CogsFifo => 3, W16Mut::CogsRefused => 4, W16Mut::CogsTimeout => 5,
            W16Mut::SpfRoot => 6, W16Mut::SpfWritable => 7, W16Mut::SpfRefuse => 8,
            W16Mut::SpfKsock => 9, W16Mut::BlkHead => 10, W16Mut::BlkSep => 11,
            W16Mut::BlkMsDot => 12, W16Mut::BlkMsPad => 13, W16Mut::MakeOz => 14,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 { return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count())); }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: W16Mut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (W16Mut::Clean, _) => Ok(src.to_string()),
        (W16Mut::CogsUsage, REL_COGS) => one(src, "tf_puts(2, \"usage: cogsfetch [--slot 1..7] [--json <path>] https://...\\n\");", "tf_puts(2, \"usage: cogsfetch https://...\\n\");"),
        (W16Mut::CogsNocard, REL_COGS) => one(src, "tf_puts(2, \"cogsfetch: no A2CoGS card in slot \");", "tf_puts(2, \"cogsfetch: no card in slot \");"),
        (W16Mut::CogsFifo, REL_COGS) => one(src, "errno == EBUSY ? \"busy\" : \"unavailable\"", "errno == EBUSY ? \"occupied\" : \"unavailable\""),
        (W16Mut::CogsRefused, REL_COGS) => one(src, "tf_puts(2, \"cogsfetch: card refused it (code \");", "tf_puts(2, \"cogsfetch: card rejected it (code \");"),
        (W16Mut::CogsTimeout, REL_COGS) => one(src, "tf_puts(2, \"cogsfetch: request timed out\\n\");", "tf_puts(2, \"cogsfetch: request timeout\\n\");"),
        (W16Mut::SpfRoot, REL_SPF) => one(src, "tf_puts(1, \"spflash: root unit \");", "tf_puts(1, \"spflash: root=\");"),
        (W16Mut::SpfWritable, REL_SPF) => one(src, "tf_puts(1, \"); writable units 1..8 except root\\n\");", "tf_puts(1, \"); units 1..8\\n\");"),
        (W16Mut::SpfRefuse, REL_SPF) => one(src, "tf_puts(2, \" is the mounted root: refusing to write live /\\n\");", "tf_puts(2, \" is the mounted root: refusing\\n\");"),
        (W16Mut::SpfKsock, REL_SPF) => one(src, "tf_puts(2, \"spflash: ksock_open failed: \");", "tf_puts(2, \"spflash: ksock_open failed (\");"),
        (W16Mut::BlkHead, REL_BLK) => one(src, "tf_puts(1, \"BLKBENCH \");", "tf_puts(1, \"BLKBENCH: \");"),
        (W16Mut::BlkSep, REL_BLK) => one(src, "tf_puts(1, \"-byte blocks\\n\");", "tf_puts(1, \"-byte block\\n\");"),
        (W16Mut::BlkMsDot, REL_BLKCORE) => one(src, "tf_buf_putc(&b, '.');", "tf_buf_putc(&b, ',');"),
        (W16Mut::BlkMsPad, REL_BLKCORE) => one(src, "tf_buf_u32w(&b, ms % 1000UL, 3, '0');", "tf_buf_u32w(&b, ms % 1000UL, 0, ' ');"),
        (W16Mut::MakeOz, REL_MAKE) => one(src, "$(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ apps/maux/xsysmon.c $(X11_SRC)", "$(MAUX_LLVM) -Os -Wl,-Map=$(@:.bin=.map) -o $@ apps/maux/xsysmon.c $(X11_SRC)"),
        _ => Ok(src.to_string()),
    }
}

struct W16Build { f: W16Flags }
fn build_at(tree: &Path, mode: W16Mut) -> Result<W16Build, String> {
    let rd = |rel: &str| -> Result<String, String> { std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}")) };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let cogs = src(REL_COGS)?; let spf = src(REL_SPF)?; let blk = src(REL_BLK)?;
    let blkcore = src(REL_BLKCORE)?; let make = src(REL_MAKE)?;
    let f = W16Flags {
        cogs_usage: cogs.contains("tf_puts(2, \"usage: cogsfetch [--slot 1..7] [--json <path>] https://...\\n\");"),
        cogs_nocard: cogs.contains("tf_puts(2, \"cogsfetch: no A2CoGS card in slot \");"),
        cogs_fifo: cogs.contains("errno == EBUSY ? \"busy\" : \"unavailable\""),
        cogs_refused: cogs.contains("tf_puts(2, \"cogsfetch: card refused it (code \");"),
        cogs_timeout: cogs.contains("tf_puts(2, \"cogsfetch: request timed out\\n\");"),
        spf_root: spf.contains("tf_puts(1, \"spflash: root unit \");"),
        spf_writable: spf.contains("tf_puts(1, \"); writable units 1..8 except root\\n\");"),
        spf_refuse: spf.contains("tf_puts(2, \" is the mounted root: refusing to write live /\\n\");"),
        spf_ksock: spf.contains("tf_puts(2, \"spflash: ksock_open failed: \");"),
        blk_head: blk.contains("tf_puts(1, \"BLKBENCH \");"),
        blk_sep: blk.contains("tf_puts(1, \"-byte blocks\\n\");"),
        blk_ms_dot: blkcore.contains("tf_buf_putc(&b, '.');"),
        blk_ms_pad: blkcore.contains("tf_buf_u32w(&b, ms % 1000UL, 3, '0');"),
        make_oz: make.contains("$(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ apps/maux/xsysmon.c $(X11_SRC)"),
    };
    Ok(W16Build { f })
}
fn build(mode: W16Mut) -> Result<W16Build, String> { build_at(&w16_tree()?, mode) }
fn build_for_w16(mode: W16Mut) -> Result<&'static W16Build, String> {
    static B: OnceLock<Vec<OnceLock<Result<W16Build, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=W16_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match w16_tree() { Ok(t) => w16_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn w16_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("cogsfetch.c sha", crate::sha256::sha256_hex(&rd(REL_COGS)) == W16_COGS_SHA),
        ("spflash.c sha", crate::sha256::sha256_hex(&rd(REL_SPF)) == W16_SPF_SHA),
        ("blkbench.c sha", crate::sha256::sha256_hex(&rd(REL_BLK)) == W16_BLK_SHA),
        ("blkbench_core.h sha", crate::sha256::sha256_hex(&rd(REL_BLKCORE)) == W16_BLKCORE_SHA),
        ("Makefile sha", crate::sha256::sha256_hex(&rd(REL_MAKE)) == W16_MAKE_SHA),
    ];
    match build_at(tree, W16Mut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct W16Run { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_w16(case: &W16Case, mode: W16Mut) -> Result<W16Run, String> {
    if !pins_ok() { return Err("headroom_wave16_cogs_spflash_blkbench_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("headroom_wave16_cogs_spflash_blkbench_contract: case out of support".into()); }
    let build = build_for_w16(mode)?;
    let mut failures: Vec<String> = Vec::new(); let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp); let e = expected_line(inp);
        if e != g { failures.push(format!("w16:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(W16Run { passed: failures.is_empty(), failure_signature: failures.first().cloned(), transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_w16_clean(case: &W16Case, _mutate: bool) -> Result<W16Run, String> { run_w16(case, W16Mut::Clean) }
pub fn w16_witness_case() -> W16Case { W16Case { inputs: crate::case::w16_witness_inputs() } }

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct W16MutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn w16_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn w16_audit_line(a: &W16MutantAudit) -> String { format!("w16: mutation {} killed={} sig={}", a.mutant, a.killed, w16_sig_kind(&a.killed_by)) }
pub fn w16_mutation_audit() -> Vec<W16MutantAudit> {
    static A: OnceLock<Vec<W16MutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = w16_witness_case();
        W16_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_w16(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            W16MutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[W16MutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = w16_witness_case();
        assert!(case.in_support(), "witness out of support");
        let r = run_w16(&case, W16Mut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = w16_mutation_audit();
        assert_eq!(audit.len(), W16_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", w16_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("w16:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}

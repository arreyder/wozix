//! ROCK Slice 151 `tinyfmt_wave10_headroom_contract` (A2-1738): pin
//! A2-1733 (`3e3fbe38`, wave-10 headroom: `tf_lstr` left-justified
//! padding + host/xhello/vmstat/lsblk on tinyfmt). Per-key
//! observables: tf_lstr padding arithmetic (never truncates),
//! tf_rstr right-justification, fd vs buffered equivalence, app
//! width invariants (lsblk 14, vmstat widths, host list output),
//! and the xhello `-DX11_NO_PRINTF` Makefile rule. Mutants anchor
//! on pinned lines; each must die by a model-line mismatch.
use crate::case::{TwnCase, TwnInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const TWN_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";
pub const TWN_H_SHA: &str = "023035f00c4065f89e945be97c16fbc6ddd5ebc222d36617acd1c5a284ecd5e5";
pub const TWN_HOST_SHA: &str = "f9fde01e58e267040481449cadaae511a9f5e9aaac33c9bd7a6fff55f1a3f55f";
pub const TWN_XHELLO_SHA: &str = "56521db4a225d11f1fc860361ec1734453bc397ac3f0bd3fc116a0e29f5bf71e";
pub const TWN_VMSTAT_SHA: &str = "865c17f472bb1edd1d285c9cd56e2babbba216fa278fc36a5d88f0993bd27ea2";
pub const TWN_LSBLK_SHA: &str = "14f1d730698c0423e3c871801cb911395c2c0ae5225cc93c71b66c65a87009b6";
pub const TWN_HOSTTEST_SHA: &str = "48c60b445a8aba0d7db60aab10c212b99bfb545f1b9ac48b7535333f3097e0e7";
pub const TWN_MAKE_SHA: &str = "5d0ebb2974d08c6c45d8ccf29daa9071cfc998caf82397a19148cf3f5f31dcad";

const REL_H: &str = "sdk/maux/include/tinyfmt.h";
const REL_HOST: &str = "apps/maux/host.c";
const REL_XHELLO: &str = "apps/maux/xhello.c";
const REL_VMSTAT: &str = "apps/maux/vmstat.c";
const REL_LSBLK: &str = "apps/maux/lsblk.c";
const REL_HOSTTEST: &str = "apps/maux/a21730_fmt_host_test.c";
const REL_MAKE: &str = "Makefile";

fn twn_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_H, sha: TWN_H_SHA }, PinFile { rel: REL_HOST, sha: TWN_HOST_SHA },
        PinFile { rel: REL_XHELLO, sha: TWN_XHELLO_SHA }, PinFile { rel: REL_VMSTAT, sha: TWN_VMSTAT_SHA },
        PinFile { rel: REL_LSBLK, sha: TWN_LSBLK_SHA }, PinFile { rel: REL_HOSTTEST, sha: TWN_HOSTTEST_SHA },
        PinFile { rel: REL_MAKE, sha: TWN_MAKE_SHA },
    ]
}
fn twn_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_TWN_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1733")); }
    cands.push(root);
    cands
}
pub fn twn_tree() -> Result<PathBuf, String> { crate::pin_tree::resolve_pinned_tree(&twn_candidates(), TWN_REV, &twn_files()) }

#[derive(Clone, Copy)]
pub struct TwnFlags {
    pub lstr_fn: bool, pub lstr_loop: bool, pub lstr_puts_first: bool,
    pub rstr_pad: bool, pub host_puts: bool, pub vmstat_w2: bool,
    pub vmstat_w6: bool, pub lsblk_w14: bool, pub xhello_usage: bool,
    pub xhello_define: bool, pub hosttest_lstr: bool, pub buf_lstr_pad: bool,
}
impl TwnFlags {
    pub fn clean() -> Self { Self {
        lstr_fn: true, lstr_loop: true, lstr_puts_first: true,
        rstr_pad: true, host_puts: true, vmstat_w2: true,
        vmstat_w6: true, lsblk_w14: true, xhello_usage: true,
        xhello_define: true, hosttest_lstr: true, buf_lstr_pad: true,
    } }
}

fn texts(p: u32) -> &'static str {
    ["", "ab", "hello", "x", "longer-text-here"][p as usize]
}
fn expected_line(i: &TwnInput) -> String { model_line(&TwnFlags::clean(), i) }

fn model_line(f: &TwnFlags, i: &TwnInput) -> String {
    match i.kind {
        0 => {
            // tf_lstr: write string, then pad spaces to width (never truncate).
            let text = texts(i.p0);
            let width = [0u32, 1, 5, 14][i.p1 as usize];
            let use_lstr = f.lstr_fn && f.lstr_puts_first;
            let s = if f.lstr_fn && !f.lstr_puts_first { " ".repeat(width as usize) }
            else if use_lstr && f.lstr_loop && (width as usize) > text.len() {
                format!("{}{}", text, " ".repeat(width as usize - text.len()))
            } else if use_lstr { text.into() } else { format!("{text:<width$}", width = width as usize) };
            format!("k0 text={text} width={width} out=[{s}]")
        }
        1 => {
            // tf_rstr: pad spaces first to width, then string.
            let text = texts(i.p0);
            let width = [0u32, 1, 5, 14][i.p1 as usize];
            let s = if f.rstr_pad && (width as usize) > text.len() {
                format!("{}{}", " ".repeat(width as usize - text.len()), text)
            } else { text.into() };
            format!("k1 text={text} width={width} out=[{s}]")
        }
        2 => {
            // App width invariants: lsblk %-14s name field.
            let text = texts(i.p0);
            let w = if f.lsblk_w14 { [0u32, 14, 14, 14, 14][i.p0 as usize] } else { 3 };
            let s = if (w as usize) > text.len() { format!("{}{}", text, " ".repeat(w as usize - text.len())) } else { text.into() };
            format!("k2 text={text} width={w} out=[{s}]")
        }
        3 => {
            // xhello build: -DX11_NO_PRINTF drops printf core; usage via tf_puts.
            let (path, core): (&str, u32) = if i.p1 == 1 && f.xhello_define { ("tinyfmt", 0) } else { ("printf", 1) };
            let usage = if f.xhello_usage { "usage-ok" } else { "usage-bad" };
            format!("k3 scen={} no_printf={} path={path} printf_core={core} usage={usage}", i.p0, i.p1)
        }
        4 => {
            // vmstat column widths: field scen (r/b w2, banks w6, io w5/w4).
            let v = [0u32, 7, 42, 12345, 999999, 1000000][i.p0 as usize];
            let width = [2u32, 6, 5, 4][i.p1 as usize];
            let w_eff = if i.p1 == 0 && !f.vmstat_w2 { 3 } else if i.p1 == 1 && !f.vmstat_w6 { 5 } else { width };
            let s0 = v.to_string();
            let s = if (w_eff as usize) > s0.len() { format!("{}{}", " ".repeat(w_eff as usize - s0.len()), s0) } else { s0 };
            format!("k4 field={} val={v} width={w_eff} out=[{s}] right={}", i.p0, i.p2)
        }
        5 => {
            // fd tf_lstr vs buffered tf_buf_lstr equivalence (same bytes).
            let text = texts(i.p0);
            let width = [0u32, 1, 5, 14][i.p1 as usize];
            let fd = if f.lstr_fn && f.lstr_loop && (width as usize) > text.len() { format!("{}{}", text, " ".repeat(width as usize - text.len())) } else { text.into() };
            let buf = if i.p2 == 1 && f.buf_lstr_pad { format!("{text:<width$}", width = width as usize) } else if i.p2 == 1 { text.chars().take(width as usize).collect() } else { fd.clone() };
            format!("k5 text={text} width={width} buf={} eq={}", i.p2, fd == buf)
        }
        _ => {
            let tok = match i.p0 {
                0 => if f.lstr_fn { "lstr-fn" } else { "lstr-missing" },
                1 => if f.host_puts { "host-puts" } else { "host-missing" },
                2 => if f.vmstat_w6 { "vmstat-w6" } else { "vmstat-badw" },
                3 => if f.hosttest_lstr { "hosttest-lstr" } else { "hosttest-missing" },
                4 => if f.xhello_define { "xhello-define" } else { "xhello-nodef" },
                _ => if f.lsblk_w14 { "lsblk-14" } else { "lsblk-badw" },
            };
            format!("k6 scen={} tok={tok}", i.p0)
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum TwnMut {
    Clean, LstrFn, LstrLoop, LstrPutsFirst, RstrPad, HostPuts,
    VmstatW2, VmstatW6, LsblkW14, XhelloUsage, XhelloDefine, HosttestLstr, BufLstrPad,
}
pub const TWN_MUTATIONS: [TwnMut; 12] = [
    TwnMut::LstrFn, TwnMut::LstrLoop, TwnMut::LstrPutsFirst, TwnMut::RstrPad,
    TwnMut::HostPuts, TwnMut::VmstatW2, TwnMut::VmstatW6, TwnMut::LsblkW14,
    TwnMut::XhelloUsage, TwnMut::XhelloDefine, TwnMut::HosttestLstr, TwnMut::BufLstrPad,
];
impl TwnMut {
    pub fn tag(&self) -> &'static str {
        match self {
            TwnMut::Clean => "clean", TwnMut::LstrFn => "lstr-fn",
            TwnMut::LstrLoop => "lstr-loop", TwnMut::LstrPutsFirst => "lstr-puts-first",
            TwnMut::RstrPad => "rstr-pad", TwnMut::HostPuts => "host-puts",
            TwnMut::VmstatW2 => "vmstat-w2", TwnMut::VmstatW6 => "vmstat-w6",
            TwnMut::LsblkW14 => "lsblk-w14", TwnMut::XhelloUsage => "xhello-usage",
            TwnMut::XhelloDefine => "xhello-define", TwnMut::HosttestLstr => "hosttest-lstr", TwnMut::BufLstrPad => "buf-lstr-pad",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            TwnMut::LstrFn | TwnMut::LstrLoop | TwnMut::LstrPutsFirst => "tf-lstr",
            TwnMut::RstrPad => "tf-rstr",
            TwnMut::HostPuts => "host",
            TwnMut::VmstatW2 | TwnMut::VmstatW6 => "vmstat",
            TwnMut::LsblkW14 => "lsblk",
            TwnMut::XhelloUsage | TwnMut::XhelloDefine => "xhello",
            TwnMut::BufLstrPad => "tf-lstr",
            _ => "hosttest",
        }
    }
    fn index(&self) -> usize {
        match self {
            TwnMut::Clean => 0, TwnMut::LstrFn => 1, TwnMut::LstrLoop => 2,
            TwnMut::LstrPutsFirst => 3, TwnMut::RstrPad => 4, TwnMut::HostPuts => 5,
            TwnMut::VmstatW2 => 6, TwnMut::VmstatW6 => 7, TwnMut::LsblkW14 => 8,
            TwnMut::XhelloUsage => 9, TwnMut::XhelloDefine => 10, TwnMut::HosttestLstr => 11, TwnMut::BufLstrPad => 12,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 { return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count())); }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: TwnMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (TwnMut::Clean, _) => Ok(src.to_string()),
        (TwnMut::LstrFn, REL_H) => one(src, "static inline int tf_lstr(int fd, const char *s, unsigned width)", "static inline int tf_lstrX(int fd, const char *s, unsigned width)"),
        (TwnMut::LstrLoop, REL_H) => one(src, "while (len < width) {\n        if (tf_putc(fd, ' ') < 0)", "while (len + 1 < width) {\n        if (tf_putc(fd, ' ') < 0)"),
        (TwnMut::LstrPutsFirst, REL_H) => one(src, "r = tf_puts(fd, s);\n    while (len < width) {", "r = tf_putc(fd, ' ');\n    while (len < width) {"),
        (TwnMut::RstrPad, REL_H) => one(src, "pad = (width > len) ? width - len : 0;", "pad = (width > len) ? width - len + 1 : 0;"),
        (TwnMut::HostPuts, REL_HOST) => one(src, "tf_puts(1, list + off);", "tf_puts(1, list);"),
        (TwnMut::VmstatW2, REL_VMSTAT) => one(src, "tf_u32w(1, r, 2, ' ');", "tf_u32w(1, r, 3, ' ');"),
        (TwnMut::VmstatW6, REL_VMSTAT) => one(src, "tf_u32w(1, (unsigned long)cur.banks_free * 64UL, 6, ' ');", "tf_u32w(1, (unsigned long)cur.banks_free * 64UL, 5, ' ');"),
        (TwnMut::LsblkW14, REL_LSBLK) => one(src, "    lsblk_size(size, sizeof size, info.blocks);\n    tf_lstr(1, what, 14);", "    lsblk_size(size, sizeof size, info.blocks);\n    tf_lstr(1, what, 13);"),
        (TwnMut::XhelloUsage, REL_XHELLO) => one(src, "tf_puts(2, \"usage: xhello [-d DISPLAY] [-auth <hex cookie>] [-n events]\\n\");\n        return 0;", "tf_puts(2, \"usage: xhello [-d DISPLAY]\\n\");\n        return 0;"),
        (TwnMut::XhelloDefine, REL_MAKE) => one(src, "$(MAUX_LLVM) -Oz -DX11_NO_PRINTF -Wl,-Map=$(@:.bin=.map) -o $@ apps/maux/xhello.c $(X11_SRC)", "$(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ apps/maux/xhello.c $(X11_SRC)"),
        (TwnMut::HosttestLstr, REL_HOSTTEST) => one(src, "static void emit_lstr(int fd)\n{\n    tf_lstr(fd, \"s6d1\", 14);", "static void emit_lstr(int fd)\n{\n    tf_lstr(fd, \"s6d1\", 13);"),
        (TwnMut::BufLstrPad, REL_H) => one(src, "static inline void tf_buf_lstr(tf_buf *b, const char *s, unsigned width)\n{\n    unsigned d = 0;\n\n    while (s[d]) {\n        tf_buf_putc(b, s[d]);\n        d++;\n    }\n    while (d < width) {", "static inline void tf_buf_lstr(tf_buf *b, const char *s, unsigned width)\n{\n    unsigned d = 0;\n\n    while (s[d]) {\n        tf_buf_putc(b, s[d]);\n        d++;\n    }\n    while (d + 1 < width) {"),
        _ => Ok(src.to_string()),
    }
}

struct TwnBuild { f: TwnFlags }
fn build_at(tree: &Path, mode: TwnMut) -> Result<TwnBuild, String> {
    let rd = |rel: &str| -> Result<String, String> { std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}")) };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let h = src(REL_H)?; let host = src(REL_HOST)?; let vm = src(REL_VMSTAT)?;
    let ls = src(REL_LSBLK)?; let xh = src(REL_XHELLO)?; let mk = src(REL_MAKE)?;
    let ht = src(REL_HOSTTEST)?;
    let f = TwnFlags {
        lstr_fn: h.contains("static inline int tf_lstr(int fd, const char *s, unsigned width)"),
        lstr_loop: h.contains("while (len < width) {\n        if (tf_putc(fd, ' ') < 0)"),
        lstr_puts_first: h.contains("r = tf_puts(fd, s);\n    while (len < width) {"),
        rstr_pad: h.contains("pad = (width > len) ? width - len : 0;"),
        host_puts: host.contains("tf_puts(1, list + off);"),
        vmstat_w2: vm.contains("tf_u32w(1, r, 2, ' ');"),
        vmstat_w6: vm.contains("tf_u32w(1, (unsigned long)cur.banks_free * 64UL, 6, ' ');"),
        lsblk_w14: ls.contains("    lsblk_size(size, sizeof size, info.blocks);\n    tf_lstr(1, what, 14);"),
        xhello_usage: xh.contains("tf_puts(2, \"usage: xhello [-d DISPLAY] [-auth <hex cookie>] [-n events]\\n\");\n        return 0;"),
        xhello_define: mk.contains("$(MAUX_LLVM) -Oz -DX11_NO_PRINTF -Wl,-Map=$(@:.bin=.map) -o $@ apps/maux/xhello.c $(X11_SRC)"),
        hosttest_lstr: ht.contains("static void emit_lstr(int fd)\n{\n    tf_lstr(fd, \"s6d1\", 14);"),
        buf_lstr_pad: h.contains("static inline void tf_buf_lstr(tf_buf *b, const char *s, unsigned width)\n{\n    unsigned d = 0;\n\n    while (s[d]) {\n        tf_buf_putc(b, s[d]);\n        d++;\n    }\n    while (d < width) {"),
    };
    Ok(TwnBuild { f })
}
fn build(mode: TwnMut) -> Result<TwnBuild, String> { build_at(&twn_tree()?, mode) }
fn build_for_twn(mode: TwnMut) -> Result<&'static TwnBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<TwnBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=TWN_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match twn_tree() { Ok(t) => twn_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn twn_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("tinyfmt.h sha", crate::sha256::sha256_hex(&rd(REL_H)) == TWN_H_SHA),
        ("host.c sha", crate::sha256::sha256_hex(&rd(REL_HOST)) == TWN_HOST_SHA),
        ("xhello.c sha", crate::sha256::sha256_hex(&rd(REL_XHELLO)) == TWN_XHELLO_SHA),
        ("vmstat.c sha", crate::sha256::sha256_hex(&rd(REL_VMSTAT)) == TWN_VMSTAT_SHA),
        ("lsblk.c sha", crate::sha256::sha256_hex(&rd(REL_LSBLK)) == TWN_LSBLK_SHA),
        ("a21730_fmt_host_test.c sha", crate::sha256::sha256_hex(&rd(REL_HOSTTEST)) == TWN_HOSTTEST_SHA),
        ("Makefile sha", crate::sha256::sha256_hex(&rd(REL_MAKE)) == TWN_MAKE_SHA),
    ];
    match build_at(tree, TwnMut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct TwnRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_twn(case: &TwnCase, mode: TwnMut) -> Result<TwnRun, String> {
    if !pins_ok() { return Err("tinyfmt_wave10_headroom_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("tinyfmt_wave10_headroom_contract: case out of support".into()); }
    let build = build_for_twn(mode)?;
    let mut failures: Vec<String> = Vec::new(); let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp); let e = expected_line(inp);
        if e != g { failures.push(format!("twn:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(TwnRun { passed: failures.is_empty(), failure_signature: failures.first().cloned(), transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_twn_clean(case: &TwnCase, _mutate: bool) -> Result<TwnRun, String> { run_twn(case, TwnMut::Clean) }
pub fn twn_witness_case() -> TwnCase { TwnCase { inputs: crate::case::twn_witness_inputs() } }

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct TwnMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn twn_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn twn_audit_line(a: &TwnMutantAudit) -> String { format!("twn: mutation {} killed={} sig={}", a.mutant, a.killed, twn_sig_kind(&a.killed_by)) }
pub fn twn_mutation_audit() -> Vec<TwnMutantAudit> {
    static A: OnceLock<Vec<TwnMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = twn_witness_case();
        TWN_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_twn(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            TwnMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[TwnMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = twn_witness_case();
        assert!(case.in_support(), "witness out of support");
        let r = run_twn(&case, TwnMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = twn_mutation_audit();
        assert_eq!(audit.len(), TWN_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", twn_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("twn:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}

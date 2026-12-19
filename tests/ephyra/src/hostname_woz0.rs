//! ROCK Slice 172 `hostname_woz0_and_uname_contract` (A2-1815):
//! pin A2-1805 (`500b5a5c`) -- `etc/hostname` = `a2e0`, `etc/hosts`
//! inside the SDK resolver's 512-byte window, and `uname -n` reading
//! the first whitespace token of `/etc/hostname` with `apple2e`
//! fallback. Each mutant's fallback emits its literal bytes.
use crate::case::{HzcCase, HzcInput};
use serde::{Deserialize, Serialize};
use std::collections::BTreeSet;
use std::path::{Path, PathBuf};
use std::sync::OnceLock;

pub const HZC_REV: &str = "ae85af9e";
pub const HZC_HOSTNAME_SHA: &str = "5f3e7bbef867048d4b4802c5a41ed3121a6d501efe86ddd82283d79304ded990";
pub const HZC_HOSTS_SHA: &str = "94085280d9857db7f1a930c4d53dcb31f014bdb39e4b14208005e493c9fcda5c";
pub const HZC_CORE_SHA: &str = "c1926a000b929e9b594524e65be4017aee86fc6e70688d6c0524a8c7dd7ff152";
pub const HZC_RESOLVE_SHA: &str = "c1c5e9dc90d6512bca1410848f4f58cb9de2ca916630a98887120f182ada12e8";
pub const HZC_TEST_SHA: &str = "bc9f3cad37a9dc15959a8271d9bd1df04947531a425ab97f0433551faeb31a14";
pub const HZC_PATCH_SHA: &str = "16658aa8eb6fdb077cc6662952e672109d998da8b5288a8b67e4c42845c4df20";
pub const HZC_IMAGE_SHA: &str = "a993a1bab6eeb815713af8ca6d4bb80227fe9bd340995be5f5cf0594f589df4c";

const REL_HOSTNAME: &str = "etc/hostname";
const REL_HOSTS: &str = "etc/hosts";
const REL_CORE: &str = "apps/maux/hostname_core.h";
const REL_RESOLVE: &str = "sdk/maux/common/resolve.c";
const REL_TEST: &str = "scripts/test-a21805-hostname.py";
const REL_PATCH: &str = "third_party/patches/maux/0035-A2-1805-uname-nodename-hostname.patch";
const REL_IMAGE: &str = "scripts/build-direct-workstation-image.sh";

const A_HNMAX: &str = "#define HN_MAX 63";
const A_FALLBACK: &str = "#define HN_FALLBACK \"apple2e\"";
const A_LEAD: &str = "if (!s || !*s || s[0] == '-')";
const A_TRAIL: &str = "return s[-1] != '-';";
const A_TRIM: &str = "(in[i] == ' ' || in[i] == '\\t' || in[i] == '\\n' || in[i] == '\\r')";
const A_RMAX: &str = "#define RESOLVE_HOSTS_MAX 512";
const A_HOSTS_WOZ0: &str = "10.42.0.2   a2e0 a2e0.wozix.org apple2e";
const A_HOSTS_LOCAL: &str = "127.0.0.1   apple2e apple2e.local";
const A_STAGE: &str = "cp etc/hosts etc/hostname ";
const A_PATCH_LEN: &str = "cmp   #64";
const A_PATCH_HI: &str = "cmp   #$8A";
const A_PATCH_PATH: &str = "HNEPATH     asc   \"/etc/hostname\"";
const A_PATCH_BUILD: &str = "BUILDNODE   lda   #<NODENAME";

fn hzc_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_HOSTNAME, sha: HZC_HOSTNAME_SHA },
        PinFile { rel: REL_HOSTS, sha: HZC_HOSTS_SHA },
        PinFile { rel: REL_CORE, sha: HZC_CORE_SHA },
        PinFile { rel: REL_RESOLVE, sha: HZC_RESOLVE_SHA },
        PinFile { rel: REL_TEST, sha: HZC_TEST_SHA },
        PinFile { rel: REL_PATCH, sha: HZC_PATCH_SHA },
        PinFile { rel: REL_IMAGE, sha: HZC_IMAGE_SHA },
    ]
}
fn hzc_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_HZC_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1805")); }
    cands.push(root);
    cands
}
pub fn hzc_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&hzc_candidates(), HZC_REV, &hzc_files())
}

fn esc(b: &[u8]) -> String {
    b.iter().map(|&c| match c {
        b'\\' => "\\\\".to_string(), b'\n' => "\\n".to_string(),
        b'\r' => "\\r".to_string(), b'\t' => "\\t".to_string(),
        0x20..=0x7E => (c as char).to_string(), _ => format!("\\x{c:02x}"),
    }).collect()
}
fn is_ws(c: u8, hi: bool) -> bool {
    matches!(c, b' ' | b'\t' | b'\n' | b'\r') || (hi && matches!(c, 0x8A | 0x8D))
}
/// uname BUILDNODE token: first token, 1..bound bytes else fallback.
fn uname_token(body: &[u8], hi: bool, bound: u32, path_ok: bool) -> Vec<u8> {
    if !path_ok { return b"apple2e".to_vec(); }
    let mut i = 0;
    while i < body.len() && is_ws(body[i], hi) { i += 1; }
    let start = i;
    while i < body.len() && !is_ws(body[i], hi) { i += 1; }
    let tok = &body[start..i];
    if tok.is_empty() || tok.len() as u32 >= bound { b"apple2e".to_vec() } else { tok.to_vec() }
}
/// hostname_core hn_trim: first token, ws = space/TAB/LF (+CR if flag).
fn hn_token(body: &[u8], cr: bool) -> Vec<u8> {
    let ws = |c: u8| c == b' ' || c == b'\t' || c == b'\n' || (cr && c == b'\r');
    let mut i = 0;
    while i < body.len() && ws(body[i]) { i += 1; }
    let s = i;
    while i < body.len() && !ws(body[i]) { i += 1; }
    body[s..i].to_vec()
}
fn hn_valid(f: &HzcFlags, s: &[u8]) -> bool {
    if s.is_empty() { return false; }
    if f.valid_lead && s[0] == b'-' { return false; }
    if s.len() as u32 > f.hn_max { return false; }
    if !s.iter().all(|&c| c.is_ascii_alphanumeric() || c == b'-') { return false; }
    if f.valid_trail && s[s.len() - 1] == b'-' { return false; }
    true
}
fn hosts_text(f: &HzcFlags) -> Vec<u8> {
    let mut lines: Vec<String> = vec![
        "# /etc/hosts -- host(1) checks this file before the gateway (A2-652).".into(),
        "# One address followed by one or more names; '#' starts a comment; names".into(),
        "# match case-insensitively as whole fields. A2-1805: the card is".into(),
        "# a2e0 / a2e0.wozix.org and apple2e stays an alias. Keep every name line".into(),
        "# inside the first 512 bytes -- the SDK resolver's /etc/hosts window".into(),
        "# (sdk/maux/common/resolve.c, RESOLVE_HOSTS_MAX).".into(),
        "127.0.0.1   localhost".into(),
    ];
    if f.hosts_local { lines.push("127.0.0.1   apple2e apple2e.local".into()); }
    else { lines.push("127.0.0.1   apple2e".into()); }
    let ip = if f.hosts_woz0_ip { "10.42.0.2" } else { "10.42.0.9" };
    if f.hosts_fqdn { lines.push(format!("{ip}   a2e0 a2e0.wozix.org apple2e")); }
    else { lines.push(format!("{ip}   a2e0 apple2e")); }
    lines.join("\n").into_bytes()
}
fn hosts_lookup(window: &[u8], name: &str) -> Vec<String> {
    let text = String::from_utf8_lossy(window);
    let mut out = Vec::new();
    for raw in text.lines() {
        let line = raw.split('#').next().unwrap_or("");
        let toks: Vec<&str> = line.split_whitespace().collect();
        if toks.len() >= 2 && toks[1..].iter().any(|t| t.eq_ignore_ascii_case(name)) {
            out.push(toks[0].to_string());
        }
    }
    out
}

#[derive(Clone)]
pub struct HzcFlags {
    pub hn_max: u32, pub hosts_max: u32,
    pub valid_lead: bool, pub valid_trail: bool, pub trim_cr: bool,
    pub fallback_ok: bool, pub hosts_woz0_ip: bool, pub hosts_fqdn: bool,
    pub hosts_local: bool, pub patch_len_ok: bool, pub patch_hi: bool,
    pub patch_path: bool, pub patch_build: bool, pub stage_ok: bool,
    pub hostname_file_ok: bool,
}
impl HzcFlags {
    pub fn clean() -> Self {
        Self { hn_max: 63, hosts_max: 512, valid_lead: true, valid_trail: true,
            trim_cr: true, fallback_ok: true, hosts_woz0_ip: true, hosts_fqdn: true,
            hosts_local: true, patch_len_ok: true, patch_hi: true, patch_path: true,
            patch_build: true, stage_ok: true, hostname_file_ok: true }
    }
    fn fallback(&self) -> &'static str { if self.fallback_ok { "apple2e" } else { "mz0e" } }
}

fn body_for(p0: u32) -> Vec<u8> {
    match p0 {
        0 => b"a2e0\n".to_vec(),
        1 => b"  a2e0 extra\n".to_vec(),
        2 => Vec::new(),
        3 => vec![b'a'; 64],
        4 => vec![b'b'; 63],
        _ => b"a2e0\r\n".to_vec(),
    }
}
fn k0_model(f: &HzcFlags, p0: u32) -> String {
    // uname: p0=6 is a high-bit-LF lead byte (0x8D) before the token.
    let (body, bound) = if p0 == 6 {
        let mut v = vec![0x8D]; v.extend_from_slice(b"a2e0\n"); (v, if f.patch_len_ok { 64 } else { 65 })
    } else { (body_for(p0), if f.patch_len_ok { 64 } else { 65 }) };
    let tok = uname_token(&body, f.patch_hi, bound, f.patch_path && f.patch_build);
    format!("k0 case={p0} hi={} len_ok={} path={} node=[{}]",
            f.patch_hi, f.patch_len_ok, f.patch_path, esc(&tok))
}
fn k1_model(f: &HzcFlags, p0: u32) -> String {
    let s: Vec<u8> = match p0 {
        0 => b"a2e0".to_vec(), 1 => b"-a2e0".to_vec(), 2 => b"a2e0-".to_vec(),
        3 => vec![b'a'; 64], 4 => b"woz_0".to_vec(), 5 => b"a-b-c".to_vec(),
        _ => Vec::new(),
    };
    format!("k1 case={p0} max={} lead={} trail={} valid={}",
            f.hn_max, f.valid_lead, f.valid_trail, hn_valid(f, &s))
}
fn k2_model(f: &HzcFlags, p0: u32) -> String {
    let text = hosts_text(f);
    let win = &text[..(text.len().min(f.hosts_max as usize))];
    let name = match p0 { 0 => "a2e0", 1 => "a2e0.wozix.org", 2 => "apple2e", _ => "apple2e.local" };
    let got = hosts_lookup(win, name);
    format!("k2 case={p0} max={} name={name} addrs={}", f.hosts_max, got.join(","))
}
fn k3_model(f: &HzcFlags, p0: u32) -> String {
    let text = hosts_text(f);
    let len = text.len();
    let woz0_off = String::from_utf8_lossy(&text).find("\n10.42.0.").map(|i| i + 1)
        .unwrap_or(usize::MAX);
    // p0=0: whole file fits; p0=1: the a2e0 line starts inside window.
    let ok = if p0 == 0 { len <= f.hosts_max as usize } else { woz0_off < f.hosts_max as usize };
    format!("k3 case={p0} len={len} max={} woz0_off={woz0_off} fits={ok}", f.hosts_max)
}
fn k4_model(f: &HzcFlags, p0: u32) -> String {
    let body = if p0 == 6 { let mut v = vec![0x8D]; v.extend_from_slice(b"a2e0\n"); v }
              else { body_for(p0) };
    let tok = hn_token(&body, f.trim_cr);
    let out = if tok.is_empty() { f.fallback().as_bytes().to_vec() } else { tok.clone() };
    format!("k4 case={p0} cr={} tok=[{}] out=[{}]", f.trim_cr, esc(&tok), esc(&out))
}
fn k5_model(f: &HzcFlags, p0: u32) -> String {
    if p0 == 0 {
        format!("k5 case=0 build={} path={} len_ok={} hi={}", f.patch_build, f.patch_path, f.patch_len_ok, f.patch_hi)
    } else {
        format!("k5 case=1 bound={} hi_ws={}", if f.patch_len_ok { 63 } else { 64 }, f.patch_hi)
    }
}
fn k6_model(f: &HzcFlags, p0: u32) -> String {
    if p0 == 0 {
        format!("k6 case=0 hostname_woz0={} stage={} fallback={}", f.hostname_file_ok, f.stage_ok, f.fallback())
    } else {
        format!("k6 case=1 woz0_in_hosts={} fqdn={} local={}", f.hosts_woz0_ip, f.hosts_fqdn, f.hosts_local)
    }
}
fn expected_line(i: &HzcInput) -> String { model_line(&HzcFlags::clean(), i) }
fn model_line(f: &HzcFlags, i: &HzcInput) -> String {
    match i.kind { 0 => k0_model(f, i.p0), 1 => k1_model(f, i.p0), 2 => k2_model(f, i.p0),
        3 => k3_model(f, i.p0), 4 => k4_model(f, i.p0), 5 => k5_model(f, i.p0), _ => k6_model(f, i.p0) }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum HzcMut {
    Clean, HnMax, ValidLead, ValidTrail, TrimCr, Fallback, HostsMax, HostsIp,
    HostsFqdn, HostsLocal, HostnameFile, PatchLen, PatchHi, PatchPath, ImageStage,
}
pub const HZC_MUTATIONS: [HzcMut; 14] = [
    HzcMut::HnMax, HzcMut::ValidLead, HzcMut::ValidTrail, HzcMut::TrimCr, HzcMut::Fallback,
    HzcMut::HostsMax, HzcMut::HostsIp, HzcMut::HostsFqdn, HzcMut::HostsLocal,
    HzcMut::HostnameFile, HzcMut::PatchLen, HzcMut::PatchHi, HzcMut::PatchPath, HzcMut::ImageStage,
];
impl HzcMut {
    pub fn tag(&self) -> &'static str {
        match self {
            HzcMut::Clean => "clean", HzcMut::HnMax => "hn-max", HzcMut::ValidLead => "valid-lead",
            HzcMut::ValidTrail => "valid-trail", HzcMut::TrimCr => "trim-cr", HzcMut::Fallback => "fallback",
            HzcMut::HostsMax => "hosts-max", HzcMut::HostsIp => "hosts-ip", HzcMut::HostsFqdn => "hosts-fqdn",
            HzcMut::HostsLocal => "hosts-local", HzcMut::HostnameFile => "hostname-file",
            HzcMut::PatchLen => "patch-len", HzcMut::PatchHi => "patch-highbit",
            HzcMut::PatchPath => "patch-path", HzcMut::ImageStage => "image-stage",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            HzcMut::HnMax | HzcMut::ValidLead | HzcMut::ValidTrail | HzcMut::TrimCr | HzcMut::Fallback => "hostname-core",
            HzcMut::HostsMax | HzcMut::HostsIp | HzcMut::HostsFqdn | HzcMut::HostsLocal => "etc-hosts",
            HzcMut::PatchLen | HzcMut::PatchHi | HzcMut::PatchPath => "uname-patch",
            _ => "card-config",
        }
    }
    fn index(&self) -> usize {
        match self {
            HzcMut::Clean => 0, HzcMut::HnMax => 1, HzcMut::ValidLead => 2, HzcMut::ValidTrail => 3,
            HzcMut::TrimCr => 4, HzcMut::Fallback => 5, HzcMut::HostsMax => 6, HzcMut::HostsIp => 7,
            HzcMut::HostsFqdn => 8, HzcMut::HostsLocal => 9, HzcMut::HostnameFile => 10,
            HzcMut::PatchLen => 11, HzcMut::PatchHi => 12, HzcMut::PatchPath => 13, HzcMut::ImageStage => 14,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: HzcMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (HzcMut::Clean, _) => Ok(src.to_string()),
        (HzcMut::HnMax, REL_CORE) => one(src, A_HNMAX, "#define HN_MAX 64"),
        (HzcMut::ValidLead, REL_CORE) => one(src, A_LEAD, "if (!s || !*s)"),
        (HzcMut::ValidTrail, REL_CORE) => one(src, A_TRAIL, "return 1;"),
        (HzcMut::TrimCr, REL_CORE) => one(src, A_TRIM, "(in[i] == ' ' || in[i] == '\\t' || in[i] == '\\n')"),
        (HzcMut::Fallback, REL_CORE) => one(src, A_FALLBACK, "#define HN_FALLBACK \"mz0e\""),
        (HzcMut::HostsMax, REL_RESOLVE) => one(src, A_RMAX, "#define RESOLVE_HOSTS_MAX 256"),
        (HzcMut::HostsIp, REL_HOSTS) => one(src, A_HOSTS_WOZ0, "10.42.0.9   a2e0 a2e0.wozix.org apple2e"),
        (HzcMut::HostsFqdn, REL_HOSTS) => one(src, A_HOSTS_WOZ0, "10.42.0.2   a2e0 apple2e"),
        (HzcMut::HostsLocal, REL_HOSTS) => one(src, A_HOSTS_LOCAL, "127.0.0.1   apple2e"),
        (HzcMut::HostnameFile, REL_HOSTNAME) => one(src, "a2e0\n", "woz9\n"),
        (HzcMut::PatchLen, REL_PATCH) => one(src, A_PATCH_LEN, "cmp   #65"),
        (HzcMut::PatchHi, REL_PATCH) => one(src, A_PATCH_HI, "cmp   #$8B"),
        (HzcMut::PatchPath, REL_PATCH) => one(src, A_PATCH_PATH, "HNEPATH     asc   \"/etc/hostnamf\""),
        (HzcMut::ImageStage, REL_IMAGE) => one(src, A_STAGE, "cp etc/hosts "),
        _ => Ok(src.to_string()),
    }
}
struct HzcBuild { f: HzcFlags }
fn parse_def(s: &str, pre: &str) -> u32 {
    match s.find(pre) {
        None => 0,
        Some(p) => s[p + pre.len()..].split_whitespace().next().unwrap_or("").trim().parse().unwrap_or(0),
    }
}
fn build_at(tree: &Path, mode: HzcMut) -> Result<HzcBuild, String> {
    let rd = |rel: &str| -> Result<String, String> {
        std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"))
    };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let core = src(REL_CORE)?; let resolve = src(REL_RESOLVE)?;
    let hosts = src(REL_HOSTS)?; let patch = src(REL_PATCH)?;
    let image = src(REL_IMAGE)?; let hnfile = src(REL_HOSTNAME)?;
    let f = HzcFlags {
        hn_max: parse_def(&core, "#define HN_MAX "),
        hosts_max: parse_def(&resolve, "#define RESOLVE_HOSTS_MAX "),
        valid_lead: core.contains(A_LEAD), valid_trail: core.contains(A_TRAIL),
        trim_cr: core.contains(A_TRIM), fallback_ok: core.contains(A_FALLBACK),
        hosts_woz0_ip: hosts.contains(A_HOSTS_WOZ0), hosts_fqdn: hosts.contains(A_HOSTS_WOZ0),
        hosts_local: hosts.contains(A_HOSTS_LOCAL),
        patch_len_ok: patch.contains(A_PATCH_LEN), patch_hi: patch.contains(A_PATCH_HI),
        patch_path: patch.contains(A_PATCH_PATH), patch_build: patch.contains(A_PATCH_BUILD),
        stage_ok: image.contains(A_STAGE), hostname_file_ok: hnfile == "a2e0\n",
    };
    Ok(HzcBuild { f })
}
fn build(mode: HzcMut) -> Result<HzcBuild, String> { build_at(&hzc_tree()?, mode) }
fn build_for(mode: HzcMut) -> Result<&'static HzcBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<HzcBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=HZC_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match hzc_tree() { Ok(t) => hzc_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn hzc_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("etc/hostname sha", crate::sha256::sha256_hex(&rd(REL_HOSTNAME)) == HZC_HOSTNAME_SHA),
        ("etc/hosts sha", crate::sha256::sha256_hex(&rd(REL_HOSTS)) == HZC_HOSTS_SHA),
        ("hostname_core.h sha", crate::sha256::sha256_hex(&rd(REL_CORE)) == HZC_CORE_SHA),
        ("resolve.c sha", crate::sha256::sha256_hex(&rd(REL_RESOLVE)) == HZC_RESOLVE_SHA),
        ("test-a21805 sha", crate::sha256::sha256_hex(&rd(REL_TEST)) == HZC_TEST_SHA),
        ("patch 0035 sha", crate::sha256::sha256_hex(&rd(REL_PATCH)) == HZC_PATCH_SHA),
        ("image script sha", crate::sha256::sha256_hex(&rd(REL_IMAGE)) == HZC_IMAGE_SHA),
    ];
    match build_at(tree, HzcMut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct HzcRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_hzc(case: &HzcCase, mode: HzcMut) -> Result<HzcRun, String> {
    if !pins_ok() { return Err("hostname_woz0_and_uname_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("hostname_woz0_and_uname_contract: case out of support".into()); }
    let build = build_for(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp);
        let e = expected_line(inp);
        if e != g { failures.push(format!("hzc:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(HzcRun { passed: failures.is_empty(), failure_signature: failures.first().cloned(),
                transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_hzc_clean(case: &HzcCase, _m: bool) -> Result<HzcRun, String> { run_hzc(case, HzcMut::Clean) }
pub fn hzc_witness_case() -> HzcCase { HzcCase { inputs: crate::case::hzc_witness_inputs() } }
pub fn hzc_clean_shape() -> Result<String, String> {
    let b = build(HzcMut::Clean)?; let f = &b.f;
    Ok(format!("core[max={} lead={} trail={} cr={} fb={}] hosts[max={} ip={} fqdn={} local={}] patch[len={} hi={} path={} build={}] card[file={} stage={}]",
        f.hn_max, f.valid_lead, f.valid_trail, f.trim_cr, f.fallback_ok,
        f.hosts_max, f.hosts_woz0_ip, f.hosts_fqdn, f.hosts_local,
        f.patch_len_ok, f.patch_hi, f.patch_path, f.patch_build, f.hostname_file_ok, f.stage_ok))
}
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct HzcMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn sig_kind(k: &str) -> String {
    if k == "survived" { "survived".into() }
    else if k.starts_with("build-error:") { "build-error".into() }
    else { k.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn hzc_audit_line(a: &HzcMutantAudit) -> String {
    format!("hzc: mutation {} killed={} sig={}", a.mutant, a.killed, sig_kind(&a.killed_by))
}
pub fn hzc_mutation_audit() -> Vec<HzcMutantAudit> {
    static A: OnceLock<Vec<HzcMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = hzc_witness_case();
        HZC_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_hzc(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            HzcMutantAudit { mutant: m.tag().into(), family: m.family().into(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[HzcMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = hzc_witness_case();
        assert!(case.in_support());
        let r = run_hzc(&case, HzcMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = hzc_mutation_audit();
        assert_eq!(audit.len(), HZC_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", hzc_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}



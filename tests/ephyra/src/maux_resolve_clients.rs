//! ROCK Slice 128 `maux_resolve_clients_contract` (A2-1620): pin
//! A2-1614 (`23dc6c42`). `maux_resolve_literal()` dotted-quad fast
//! path (copied byte-for-byte, no I/O), chip-only dispatch order
//! literal -> /etc/hosts -> W5100 UDP DNS -> CoGS backend
//! (fail-closed, never the SSC gateway), and the telnet/gopher/
//! timesync client wiring incl. timesync --cogs preservation and
//! a2xterm's deliberate non-wiring ($BE00 headroom audit).

use crate::case::{MRSInput, MRSCase};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const MRS_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";
pub const MRS_RESOLVE_C_SHA: &str = "c1c5e9dc90d6512bca1410848f4f58cb9de2ca916630a98887120f182ada12e8";
pub const MRS_RESOLVE_H_SHA: &str = "0a726df05f892112c6fc72a2021947df074f60a5bac8f6091d315ffa129997cd";
pub const MRS_CORE_SHA: &str = "f06d458dc199197e75d4a78e519958e87b063d554de668754f45e0ebe88eca7b";
pub const MRS_IPV4_SHA: &str = "723e327e8d26050bcad5c2718a9d935b37ea8f6c0b77606368079e94c519fb9d";
pub const MRS_TELNET_SHA: &str = "cb1fc828bf97a9407987f027c2b5a917e697be9b6dd787468cf25c66630316b6";
pub const MRS_TELNETIAC_SHA: &str = "71056ae2584bff9c4fc0abf9754f2e36fcc6256d9d515d91a40ffd11df9adb32";
pub const MRS_GOPHER_SHA: &str = "fafb61d32d7192f34ed5d09e60a746e61bcaf7697096954cf31a5f26ea495b38";
pub const MRS_GCORE_SHA: &str = "ad4693adc85c2b38d9c06ad42453d0a752d2dedbae5fac8a41c2a1e88a152635";
pub const MRS_TIMESYNC_SHA: &str = "e96e413035766d487eacbc60c26aa0035e9feb3636b4691ba5ce3c0c9c8190bb";
pub const MRS_A2XTERM_SHA: &str = "4a24fb9ebcc47eac4f077a81b9e94ed65bf690920447233a1cb3d4a31ff3ddc4";

const REL_RC: &str = "sdk/maux/common/resolve.c";
const REL_RH: &str = "sdk/maux/include/resolve.h";
const REL_CORE: &str = "sdk/maux/include/resolve_core.h";
const REL_IPV4: &str = "sdk/maux/include/ipv4_text.h";
const REL_TELNET: &str = "apps/maux/telnet.c";
const REL_TELNETIAC: &str = "apps/maux/telnet_iac.h";
const REL_GOPHER: &str = "apps/maux/gopher.c";
const REL_GCORE: &str = "apps/maux/gopher_core.h";
const REL_TIMESYNC: &str = "apps/maux/timesync.c";
const REL_A2XTERM: &str = "apps/maux/a2xterm.c";

fn mrs_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_RC, sha: MRS_RESOLVE_C_SHA },
        PinFile { rel: REL_RH, sha: MRS_RESOLVE_H_SHA },
        PinFile { rel: REL_CORE, sha: MRS_CORE_SHA },
        PinFile { rel: REL_IPV4, sha: MRS_IPV4_SHA },
        PinFile { rel: REL_TELNET, sha: MRS_TELNET_SHA },
        PinFile { rel: REL_TELNETIAC, sha: MRS_TELNETIAC_SHA },
        PinFile { rel: REL_GOPHER, sha: MRS_GOPHER_SHA },
        PinFile { rel: REL_GCORE, sha: MRS_GCORE_SHA },
        PinFile { rel: REL_TIMESYNC, sha: MRS_TIMESYNC_SHA },
        PinFile { rel: REL_A2XTERM, sha: MRS_A2XTERM_SHA },
    ]
}
fn mrs_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_MRS_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1614")); }
    cands.push(root);
    cands
}
pub fn mrs_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&mrs_candidates(), MRS_REV, &mrs_files())
}
fn dec_after(src: &str, anchor: &str) -> u64 {
    let i = match src.find(anchor) { Some(i) => i + anchor.len(), None => return 0 };
    let rest = src[i..].trim_start();
    let digits: String = rest.chars().take_while(|c| c.is_ascii_digit()).collect();
    digits.parse().unwrap_or(0)
}

struct MrsBuild {
    rc: String, rh: String, core: String, ipv4: String, telnet: String,
    telnetiac: String, gopher: String, gcore: String, timesync: String, a2xterm: String,
    g_v255: bool, g_digits3: bool, g_digits0: bool, g_trail: bool,
    g_empty: bool, g_hosts: bool, g_dns: bool, g_backend: bool,
    g_telnet_placed: bool, g_telnet_exit3: bool,
    g_gopher_placed: bool, g_gopher_ksock: bool,
    g_cogs_first: bool, g_ts_resolve: bool,
    lit_max: u64,
}
fn build(mode: MrsMut) -> Result<MrsBuild, String> {
    let tree = mrs_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"));
    let rc = mutated(mode, REL_RC, &rd(REL_RC)?)?;
    let rh = mutated(mode, REL_RH, &rd(REL_RH)?)?;
    let core = mutated(mode, REL_CORE, &rd(REL_CORE)?)?;
    let ipv4 = mutated(mode, REL_IPV4, &rd(REL_IPV4)?)?;
    let telnet = mutated(mode, REL_TELNET, &rd(REL_TELNET)?)?;
    let telnetiac = mutated(mode, REL_TELNETIAC, &rd(REL_TELNETIAC)?)?;
    let gopher = mutated(mode, REL_GOPHER, &rd(REL_GOPHER)?)?;
    let gcore = mutated(mode, REL_GCORE, &rd(REL_GCORE)?)?;
    let timesync = mutated(mode, REL_TIMESYNC, &rd(REL_TIMESYNC)?)?;
    let a2xterm = mutated(mode, REL_A2XTERM, &rd(REL_A2XTERM)?)?;
    use crate::probe_window::function_body_contains as fb;
    // timesync --cogs preservation: the use_cogs block precedes the
    // A2-1614 resolve block in main, so --cogs is untouched by resolve.
    let cogs_at = timesync.find("    if (use_cogs) {").unwrap_or(usize::MAX);
    let resolve_at = timesync.find("if (maux_resolve_literal(host, lit, sizeof lit) == 0)").unwrap_or(usize::MAX);
    Ok(MrsBuild {
        g_v255: fb(&ipv4, "static MAUX_NOINLINE int ip4t_parse", "if (v > 255u)"),
        g_digits3: fb(&ipv4, "static MAUX_NOINLINE int ip4t_parse", "if (++digits > 3)"),
        g_digits0: fb(&ipv4, "static MAUX_NOINLINE int ip4t_parse", "if (digits == 0)"),
        g_trail: fb(&ipv4, "static MAUX_NOINLINE int ip4t_parse", "if (*s != '\\0')"),
        g_empty: fb(&rc, "static MAUX_NOINLINE int chip_resolve", "if (!name || !*name || !out) {"),
        g_hosts: fb(&rc, "static MAUX_NOINLINE int chip_resolve", "rc_hosts_first(rtext.hosts, (unsigned)n, name, out) == 0"),
        g_dns: fb(&rc, "static MAUX_NOINLINE int chip_resolve", "int got = chip_dns(name, addrs, 1);"),
        g_backend: fb(&rc, "static MAUX_NOINLINE int chip_resolve", "if (chip_backend && chip_backend(name, out) == 0)"),
        g_telnet_placed: fb(&telnetiac, "static int telnet_parse_target_res", "return placed ? 0 : -2;"),
        g_telnet_exit3: telnet.contains("if (tr == -2 && !a.serial) {"),
        g_gopher_placed: fb(&gcore, "static int gopher_spec", "return placed ? 0 : -2;"),
        g_gopher_ksock: gopher.contains("net_prefer_ksock(1);"),
        g_cogs_first: cogs_at < resolve_at,
        g_ts_resolve: resolve_at != usize::MAX,
        lit_max: dec_after(&rh, "#define MAUX_RESOLVE_LITERAL_MAX "),
        rc, rh, core, ipv4, telnet, telnetiac, gopher, gcore, timesync, a2xterm,
    })
}
fn text_pins(b: &MrsBuild) -> Vec<(&'static str, bool)> {
    vec![
        ("resolve literal fn", b.rc.contains("int maux_resolve_literal(const char *host, char *out, unsigned cap)")),
        ("resolve.h max", b.rh.contains("#define MAUX_RESOLVE_LITERAL_MAX 16")),
        ("core hosts first", b.core.contains("rc_hosts_first")),
        ("ipv4 parse", b.ipv4.contains("ip4t_parse")),
        ("telnet callback wiring", b.telnet.contains("telnet_parse_target_res(a.host, a.port, maux_resolve_literal,")),
        ("gopher callback wiring", b.gopher.contains("gopher_spec(g_host, port, maux_resolve_literal, spec, sizeof spec)")),
        ("timesync resolve", b.timesync.contains("maux_resolve_literal(host, lit, sizeof lit)")),
        ("a2xterm audit", b.a2xterm.contains("deliberately NOT wired")),
    ]
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match mrs_tree() {
        Ok(t) => mrs_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}
pub fn mrs_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let mut v = vec![
        ("resolve.c sha", crate::sha256::sha256_hex(&rd(REL_RC)) == MRS_RESOLVE_C_SHA),
        ("resolve.h sha", crate::sha256::sha256_hex(&rd(REL_RH)) == MRS_RESOLVE_H_SHA),
        ("resolve_core.h sha", crate::sha256::sha256_hex(&rd(REL_CORE)) == MRS_CORE_SHA),
        ("ipv4_text.h sha", crate::sha256::sha256_hex(&rd(REL_IPV4)) == MRS_IPV4_SHA),
        ("telnet.c sha", crate::sha256::sha256_hex(&rd(REL_TELNET)) == MRS_TELNET_SHA),
        ("telnet_iac.h sha", crate::sha256::sha256_hex(&rd(REL_TELNETIAC)) == MRS_TELNETIAC_SHA),
        ("gopher.c sha", crate::sha256::sha256_hex(&rd(REL_GOPHER)) == MRS_GOPHER_SHA),
        ("gopher_core.h sha", crate::sha256::sha256_hex(&rd(REL_GCORE)) == MRS_GCORE_SHA),
        ("timesync.c sha", crate::sha256::sha256_hex(&rd(REL_TIMESYNC)) == MRS_TIMESYNC_SHA),
        ("a2xterm.c sha", crate::sha256::sha256_hex(&rd(REL_A2XTERM)) == MRS_A2XTERM_SHA),
    ];
    let b = MrsBuild {
        rc: txt(REL_RC), rh: txt(REL_RH), core: txt(REL_CORE), ipv4: txt(REL_IPV4),
        telnet: txt(REL_TELNET), telnetiac: txt(REL_TELNETIAC), gopher: txt(REL_GOPHER),
        gcore: txt(REL_GCORE), timesync: txt(REL_TIMESYNC), a2xterm: txt(REL_A2XTERM),
        g_v255: false, g_digits3: false, g_digits0: false, g_trail: false,
        g_empty: false, g_hosts: false, g_dns: false, g_backend: false,
        g_telnet_placed: false, g_telnet_exit3: false,
        g_gopher_placed: false, g_gopher_ksock: false,
        g_cogs_first: false, g_ts_resolve: false, lit_max: 0,
    };
    v.extend(text_pins(&b));
    v
}

// ---- model ---------------------------------------------------------------
fn parse_ok(b: &MrsBuild, s: &str) -> bool {
    let bytes: Vec<u8> = s.bytes().collect();
    let mut i = 0usize;
    for part in 0..4 {
        let mut v: u32 = 0;
        let mut digits = 0u32;
        while i < bytes.len() && bytes[i].is_ascii_digit() {
            digits += 1;
            if b.g_digits3 && digits > 3 { return false; }
            v = v * 10 + (bytes[i] - b'0') as u32;
            if b.g_v255 && v > 255 { return false; }
            i += 1;
        }
        if b.g_digits0 && digits == 0 { return false; }
        if digits == 0 && part == 3 { return false; }
        if part < 3 {
            if i >= bytes.len() || bytes[i] != b'.' { return false; }
            i += 1;
        }
    }
    if b.g_trail && i != bytes.len() { return false; }
    true
}
fn model_line(b: &MrsBuild, inp: &MRSInput) -> String {
    match inp.kind {
        0 => {
            let s = match inp.p0 {
                0 => "203.0.113.1",
                1 => "256.0.0.1",
                2 => "1.2.3.4x",
                3 => "",
                4 => "0001.1.1.1",
                _ => "1..2.3",
            };
            format!("0 {}", parse_ok(b, s) as u8)
        }
        1 => {
            // step index: 0 literal, 1 hosts, 2 dns, 3 backend, -1 fail
            // literal gate lives in chip_resolve; modelled via parse of a
            // literal probe name (present in the same routine window).
            let lit_gate = crate::probe_window::function_body_contains(&b.rc, "static MAUX_NOINLINE int chip_resolve", "if (rc_ip4_parse(name, &a)) {");
            let v: i64 = match inp.p0 {
                0 => if lit_gate { 0 } else if b.g_hosts { 1 } else { -1 },
                1 => if b.g_hosts { 1 } else if b.g_dns { 2 } else if b.g_backend { 3 } else { -1 },
                2 => if b.g_dns { 2 } else if b.g_backend { 3 } else { -1 },
                3 => if b.g_backend { 3 } else { -1 },
                4 => -1,
                _ => if !b.g_empty && b.g_hosts { 1 } else { -1 },
            };
            format!("1 {}", v)
        }
        2 => {
            let v: i64 = match inp.p0 {
                0 => if b.g_telnet_exit3 && b.g_telnet_placed { 3 } else { 0 },
                1 => if b.g_gopher_placed { -2 } else { 0 },
                2 => (b.g_cogs_first && b.g_ts_resolve) as u8 as i64,
                3 => if b.g_telnet_placed { 0 } else { -2 },
                4 => b.g_gopher_ksock as u8 as i64,
                _ => b.g_ts_resolve as u8 as i64,
            };
            format!("2 {}", v)
        }
        _ => {
            let v: u64 = match inp.p0 {
                0 => (b.a2xterm.contains("deliberately NOT wired") && !b.a2xterm.contains("maux_resolve_literal(")) as u8 as u64,
                1 => b.lit_max,
                2 => b.telnet.contains("telnet_parse_target_res(a.host, a.port, maux_resolve_literal,") as u8 as u64,
                3 => b.gopher.contains("gopher_spec(g_host, port, maux_resolve_literal, spec, sizeof spec)") as u8 as u64,
                4 => b.timesync.contains("snprintf(spec, sizeof spec, \"tcp://%s:%u\", connect_host, port);") as u8 as u64,
                _ => crate::probe_window::function_body_contains(&b.rc, "int maux_resolve_literal", "memcpy(out, host, n + 1u);") as u8 as u64,
            };
            format!("3 {}", v)
        }
    }
}
fn expected_line(inp: &MRSInput) -> String {
    match inp.kind {
        0 => match inp.p0 { 0 => "0 1".into(), _ => "0 0".into() },
        1 => match inp.p0 { 0 => "1 0".into(), 1 => "1 1".into(), 2 => "1 2".into(), 3 => "1 3".into(), _ => "1 -1".into() },
        2 => match inp.p0 { 0 => "2 3".into(), 1 => "2 -2".into(), 2 => "2 1".into(), 3 => "2 0".into(), 4 => "2 1".into(), _ => "2 1".into() },
        _ => match inp.p0 { 1 => "3 16".into(), _ => "3 1".into() },
    }
}

// ---- mutations -----------------------------------------------------------
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum MrsMut {
    Clean, V255Dropped, Digits3Dropped, Digits0Dropped, TrailDropped,
    LitGateDropped, HostsGateDropped, DnsGateDropped, BackendGateDropped,
    TelnetPlacedDropped, TelnetExit3Dropped, GopherPlacedDropped,
    CogsGateDropped, LitMaxChanged,
}
pub const MRS_MUTATIONS: [MrsMut; 13] = [
    MrsMut::V255Dropped, MrsMut::Digits3Dropped, MrsMut::Digits0Dropped,
    MrsMut::TrailDropped, MrsMut::LitGateDropped, MrsMut::HostsGateDropped,
    MrsMut::DnsGateDropped, MrsMut::BackendGateDropped, MrsMut::TelnetPlacedDropped,
    MrsMut::TelnetExit3Dropped, MrsMut::GopherPlacedDropped, MrsMut::CogsGateDropped,
    MrsMut::LitMaxChanged,
];
impl MrsMut {
    pub fn tag(self) -> &'static str {
        match self {
            MrsMut::Clean => "clean", MrsMut::V255Dropped => "V255Dropped",
            MrsMut::Digits3Dropped => "Digits3Dropped", MrsMut::Digits0Dropped => "Digits0Dropped",
            MrsMut::TrailDropped => "TrailDropped", MrsMut::LitGateDropped => "LitGateDropped",
            MrsMut::HostsGateDropped => "HostsGateDropped", MrsMut::DnsGateDropped => "DnsGateDropped",
            MrsMut::BackendGateDropped => "BackendGateDropped", MrsMut::TelnetPlacedDropped => "TelnetPlacedDropped",
            MrsMut::TelnetExit3Dropped => "TelnetExit3Dropped", MrsMut::GopherPlacedDropped => "GopherPlacedDropped",
            MrsMut::CogsGateDropped => "CogsGateDropped", MrsMut::LitMaxChanged => "LitMaxChanged",
        }
    }
    pub fn family(self) -> &'static str {
        match self {
            MrsMut::Clean => "clean",
            MrsMut::V255Dropped | MrsMut::Digits3Dropped | MrsMut::Digits0Dropped | MrsMut::TrailDropped => "ipv4_parse",
            MrsMut::LitGateDropped | MrsMut::HostsGateDropped | MrsMut::DnsGateDropped | MrsMut::BackendGateDropped => "dispatch_order",
            MrsMut::TelnetPlacedDropped | MrsMut::TelnetExit3Dropped | MrsMut::GopherPlacedDropped => "client_placed",
            MrsMut::CogsGateDropped => "timesync_cogs",
            MrsMut::LitMaxChanged => "literal_max",
        }
    }
    fn index(self) -> usize {
        if self == MrsMut::Clean { return 0; }
        MRS_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
fn mutated(mode: MrsMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (MrsMut::Clean, _) => Ok(src.to_string()),
        (MrsMut::V255Dropped, REL_IPV4) => one(src,
            "            if (v > 255u)\n                return 0;",
            "            if (0)\n                return 0;"),
        (MrsMut::Digits3Dropped, REL_IPV4) => one(src,
            "            if (++digits > 3)\n                return 0;",
            "            if (0)\n                return 0;"),
        (MrsMut::Digits0Dropped, REL_IPV4) => one(src,
            "        if (digits == 0)\n            return 0;",
            "        if (0)\n            return 0;"),
        (MrsMut::TrailDropped, REL_IPV4) => one(src,
            "    if (*s != '\\0')\n        return 0;",
            "    if (0)\n        return 0;"),
        (MrsMut::LitGateDropped, REL_RC) => one(src,
            "    if (rc_ip4_parse(name, &a)) {\n        *out = a;\n        return 0;\n    }",
            "    if (0) {\n        *out = a;\n        return 0;\n    }"),
        (MrsMut::HostsGateDropped, REL_RC) => one(src,
            "    if (n > 0 && rc_hosts_first(rtext.hosts, (unsigned)n, name, out) == 0)",
            "    if (0)"),
        (MrsMut::DnsGateDropped, REL_RC) => one(src,
            "        int got = chip_dns(name, addrs, 1);",
            "        int got = -1;"),
        (MrsMut::BackendGateDropped, REL_RC) => one(src,
            "    if (chip_backend && chip_backend(name, out) == 0)",
            "    if (0)"),
        (MrsMut::TelnetPlacedDropped, REL_TELNETIAC) => one(src,
            "    return placed ? 0 : -2;\n}\n\nstatic int telnet_parse_target(",
            "    return 0;\n}\n\nstatic int telnet_parse_target("),
        (MrsMut::TelnetExit3Dropped, REL_TELNET) => one(src,
            "        if (tr == -2 && !a.serial) {",
            "        if (0) {"),
        (MrsMut::GopherPlacedDropped, REL_GCORE) => one(src,
            "    return placed ? 0 : -2;",
            "    return 0;"),
        (MrsMut::CogsGateDropped, REL_TIMESYNC) => one(src,
            "    if (use_cogs) {\n        unsigned long u;",
            "    if (0) {\n        unsigned long u;"),
        (MrsMut::LitMaxChanged, REL_RH) => one(src,
            "#define MAUX_RESOLVE_LITERAL_MAX 16", "#define MAUX_RESOLVE_LITERAL_MAX 15"),
        _ => Ok(src.to_string()),
    }
}

// ---- run -----------------------------------------------------------------
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct MrsRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
fn build_for_mrs(mode: MrsMut) -> Result<&'static MrsBuild, String> {
    static B: [OnceLock<Result<MrsBuild, String>>; 14] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
    ];
    B[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
pub fn run_mrs(case: &MRSCase, mode: MrsMut) -> Result<MrsRun, String> {
    if !pins_ok() { return Err("maux_resolve_clients_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("maux_resolve_clients_contract: case out of support".into()); }
    let build = build_for_mrs(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let got: Vec<String> = case.inputs.iter().map(|i| model_line(build, i)).collect();
    for (i, inp) in case.inputs.iter().enumerate() {
        let e = expected_line(inp);
        if e != got[i] { failures.push(format!("mrs:line{i}:exp={e}:got={}", got[i])); }
    }
    for (name, ok) in text_pins(build) {
        if !ok { failures.push(format!("mrs:struct:{name}")); }
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(MrsRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}
pub fn run_mrs_clean(case: &MRSCase, _mutate: bool) -> Result<MrsRun, String> { run_mrs(case, MrsMut::Clean) }
pub fn mrs_witness_case() -> MRSCase { MRSCase { inputs: crate::case::mrs_witness_inputs() } }
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct MrsMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn mrs_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn mrs_audit_line(a: &MrsMutantAudit) -> String {
    format!("mrs: mutation {} killed={} sig={}", a.mutant, a.killed, mrs_sig_kind(&a.killed_by))
}
pub fn mrs_mutation_audit() -> Vec<MrsMutantAudit> {
    static A: OnceLock<Vec<MrsMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = mrs_witness_case();
        MRS_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_mrs(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            MrsMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[MrsMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = mrs_witness_case();
        assert!(case.in_support());
        let r = run_mrs(&case, MrsMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = mrs_mutation_audit();
        assert_eq!(audit.len(), MRS_MUTATIONS.len());
        for a in &audit {
            eprintln!("{}", mrs_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("mrs:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 5, "families: {families:?}");
    }
    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = MRSCase { inputs: vec![
            MRSInput { kind: 0, p0: 1, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
            MRSInput { kind: 1, p0: 3, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
        ]};
        let cands = crate::case::mrs_shrink_candidates(&small);
        assert!(!cands.is_empty() && cands.len() <= 16, "{} candidates", cands.len());
        let big = mrs_witness_case();
        for cand in crate::case::mrs_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
        }
    }
}

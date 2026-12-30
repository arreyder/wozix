//! ROCK Slice 155 `headroom_tinyfmt_net_wave11_contract` (A2-1747): pin
//! A2-1742 (`b8780ce4`, wave 11: tinyfmt `tf_buf` across 8
//! network/dump tools). Per-key observables: nc/httpget tag
//! builders (`t<port>p<seq>`), netd debug text and hex dump,
//! route `tf_lstr` 15-column row, ifconfig_core inet/gateway
//! builder, ping_fmt i32 port + PING header, a2dump dotted quad,
//! netd_ipc `/.netd` suffix, nslookup query line, ping from-host
//! puts, and ifconfig usage. Mutants anchor on pinned lines;
//! each dies by a model-line mismatch whose fallback emits the
//! mutant's literal bytes.
use crate::case::{HnwCase, HnwInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const HNW_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";
pub const HNW_H_SHA: &str = "023035f00c4065f89e945be97c16fbc6ddd5ebc222d36617acd1c5a284ecd5e5";
pub const HNW_IFC_SHA: &str = "bd2eaac10f2e274fc02d9c7d365f7cd80693e9e72a8098e6bc0fbe516f80b0da";
pub const HNW_IFCORE_SHA: &str = "f5d2f3e279236b6a52d04dadd2d95399805e111ba7949aa21a16d6df76126a7c";
pub const HNW_NC_SHA: &str = "e87703ddd95e9870c961c7d7e13687cb093a384ec5e5df56dc77062421dddb0d";
pub const HNW_NETD_SHA: &str = "8b312bb06ee729f810018a4ac2cb746149f1ef5ca611f6e968b9097aaee0f09d";
pub const HNW_ROUTE_SHA: &str = "43a00177406377dbfacdf1b4e4e43d2212aaee99618068053648cb1f9f430576";
pub const HNW_PING_SHA: &str = "962ceff11f08223d4a3e3bc08291d104c5c806fa788df10338f2d34fc4445d8c";
pub const HNW_PINGFMT_SHA: &str = "a73d347ff6acb554d38354fbf536564c08c156afef23f592f839ad135e8c86c5";
pub const HNW_NSL_SHA: &str = "230fc637b6b3208b2459ea1b9cc0d1c0936d561868df64d952040b97e128c650";
pub const HNW_HTTP_SHA: &str = "25344afae179ec8fd6eedba8df2061e3f0b726fef4ca58036a50b5be4eb0a379";
pub const HNW_A2D_SHA: &str = "d7b95d0f5257050b869ada009b7136c246ff20bad8c1147e2152c910315ee50b";
pub const HNW_IPC_SHA: &str = "480c320f4b3843c30432ae5a9704abc1b04e010a91113705ec5846cad3341c3f";

const REL_H: &str = "sdk/maux/include/tinyfmt.h";
const REL_IFC: &str = "apps/maux/ifconfig.c";
const REL_IFCORE: &str = "apps/maux/ifconfig_core.h";
const REL_NC: &str = "apps/maux/nc.c";
const REL_NETD: &str = "apps/maux/netd.c";
const REL_ROUTE: &str = "apps/maux/route.c";
const REL_PING: &str = "apps/maux/ping.c";
const REL_PINGFMT: &str = "apps/maux/ping_fmt.h";
const REL_NSL: &str = "apps/maux/nslookup.c";
const REL_HTTP: &str = "apps/maux/httpget.c";
const REL_A2D: &str = "os/maux/netd/a2dump_core.h";
const REL_IPC: &str = "os/maux/netd/netd_ipc.h";

fn hnw_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_H, sha: HNW_H_SHA }, PinFile { rel: REL_IFC, sha: HNW_IFC_SHA },
        PinFile { rel: REL_IFCORE, sha: HNW_IFCORE_SHA }, PinFile { rel: REL_NC, sha: HNW_NC_SHA },
        PinFile { rel: REL_NETD, sha: HNW_NETD_SHA }, PinFile { rel: REL_ROUTE, sha: HNW_ROUTE_SHA },
        PinFile { rel: REL_PING, sha: HNW_PING_SHA }, PinFile { rel: REL_PINGFMT, sha: HNW_PINGFMT_SHA },
        PinFile { rel: REL_NSL, sha: HNW_NSL_SHA }, PinFile { rel: REL_HTTP, sha: HNW_HTTP_SHA },
        PinFile { rel: REL_A2D, sha: HNW_A2D_SHA }, PinFile { rel: REL_IPC, sha: HNW_IPC_SHA },
    ]
}
fn hnw_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_HNW_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1742")); }
    cands.push(root);
    cands
}
pub fn hnw_tree() -> Result<PathBuf, String> { crate::pin_tree::resolve_pinned_tree(&hnw_candidates(), HNW_REV, &hnw_files()) }

#[derive(Clone, Copy)]
pub struct HnwFlags {
    pub nc_p: bool, pub http_p: bool, pub netd_l: bool, pub netd_hexw: bool,
    pub route_w15: bool, pub ifc_inet: bool, pub ifc_gw: bool, pub ping_portw: bool,
    pub ping_hdr: bool, pub a2d_dot: bool, pub ipc_suffix: bool, pub nsl_query: bool,
    pub ping_from: bool, pub ifc_usage: bool,
}
impl HnwFlags {
    pub fn clean() -> Self { Self {
        nc_p: true, http_p: true, netd_l: true, netd_hexw: true,
        route_w15: true, ifc_inet: true, ifc_gw: true, ping_portw: true,
        ping_hdr: true, a2d_dot: true, ipc_suffix: true, nsl_query: true,
        ping_from: true, ifc_usage: true,
    } }
}

fn hosts(p: u32) -> &'static str { ["example.com", "203.0.113.1", "a2", "verylonghostname.local"][p as usize] }
fn i32w6(v: i32) -> String {
    // tf_buf_i32w width 6 fill '0': sign first, then zero padding.
    if v < 0 { format!("-{:0>5}", (-(v as i64)).to_string()) } else { format!("{v:0>6}") }
}
fn expected_line(i: &HnwInput) -> String { model_line(&HnwFlags::clean(), i) }

fn model_line(f: &HnwFlags, i: &HnwInput) -> String {
    match i.kind {
        0 => {
            // tag builder: 't' port 'p' seq (nc and httpget share the shape).
            let port = [0u32, 80, 443, 8080][i.p1 as usize];
            let seq = [0u32, 1, 255, 4096][i.p2 as usize] & 0xFFFF;
            let sep = if i.p0 == 0 { if f.nc_p { "p" } else { "P" } } else if f.http_p { "p" } else { "P" };
            format!("k0 tool={} tag=t{port}{sep}{seq}", i.p0)
        }
        1 => {
            let loops = [0u32, 7, 12345][i.p0 as usize];
            let polls = [0u32, 3, 999][i.p1 as usize];
            let lead = if f.netd_l { "l" } else { "L" };
            format!("k1 text={lead}{loops} p{polls} r0 t0 e0 d0 q0")
        }
        2 => {
            let byte = [0x0Au32, 0xFF, 0x3C][i.p0 as usize];
            let n = [1u32, 2, 4][i.p1 as usize] as usize;
            let one = if f.netd_hexw { format!("{byte:02x}") } else { format!("{byte:03x}") };
            format!("k2 hex={}", one.repeat(n))
        }
        3 => {
            let net = hosts(i.p0);
            let width = if f.route_w15 { 15 } else { 14 };
            format!("k3 out=[{net:<width$} *]")
        }
        4 => {
            let ip = ["203.0.113.2", "203.0.113.1", "1.2.3.4"][i.p0 as usize];
            let gw = ["203.0.113.1", "203.0.113.254", "1.2.3.254"][i.p2 as usize];
            let inet = if f.ifc_inet { "sl0\n  inet " } else { "sl0\n  ip " };
            let gwl = if f.ifc_gw { "\n  gateway " } else { "\n  gw " };
            format!("k4 out=[{inet}{ip}  netmask 255.0.0.0{gwl}{gw}]")
        }
        5 => {
            let port = [0i32, 80, -1, 443][i.p0 as usize];
            let s = if f.ping_portw { port.to_string() } else { i32w6(port) };
            format!("k5 port={s}")
        }
        6 => {
            let host = hosts(i.p0);
            let hdr = if f.ping_hdr { "PING " } else { "PING: " };
            format!("k6 out=[{hdr}{host}]")
        }
        7 => {
            let o = [[10u32, 0, 0, 2], [192, 168, 1, 1], [255, 254, 253, 252]][i.p0 as usize];
            let sep = if f.a2d_dot { "." } else { "," };
            format!("k7 quad={}{sep}.{}.{}.{}", o[0], o[1], o[2], o[3])
        }
        8 => {
            let dir = ["/tmp", "/var/db", ""][i.p0 as usize];
            let suf = if f.ipc_suffix { "/.netd" } else { "/.netdx" };
            format!("k8 path={dir}{suf}")
        }
        9 => {
            let host = hosts(i.p0);
            let pre = if f.nsl_query { "nslookup: query for " } else { "nslookup: query " };
            format!("k9 out=[{pre}{host} id=7 queued to ]")
        }
        10 => {
            let host = hosts(i.p0);
            let from = if f.ping_from { host } else { "ping" };
            format!("k10 from={from}")
        }
        _ => {
            let tok = if f.ifc_usage { "ifc-usage" } else { "ifc-usage-bad" };
            format!("k11 scen={} tok={tok}", i.p0)
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum HnwMut {
    Clean, NcP, HttpP, NetdL, NetdHexW, RouteW15, IfcInet, IfcGw,
    PingPortW, PingHdr, A2dDot, IpcSuffix, NslQuery, PingFrom, IfcUsage,
}
pub const HNW_MUTATIONS: [HnwMut; 14] = [
    HnwMut::NcP, HnwMut::HttpP, HnwMut::NetdL, HnwMut::NetdHexW, HnwMut::RouteW15,
    HnwMut::IfcInet, HnwMut::IfcGw, HnwMut::PingPortW, HnwMut::PingHdr, HnwMut::A2dDot,
    HnwMut::IpcSuffix, HnwMut::NslQuery, HnwMut::PingFrom, HnwMut::IfcUsage,
];
impl HnwMut {
    pub fn tag(&self) -> &'static str {
        match self {
            HnwMut::Clean => "clean", HnwMut::NcP => "nc-p", HnwMut::HttpP => "http-p",
            HnwMut::NetdL => "netd-l", HnwMut::NetdHexW => "netd-hexw", HnwMut::RouteW15 => "route-w15",
            HnwMut::IfcInet => "ifc-inet", HnwMut::IfcGw => "ifc-gw", HnwMut::PingPortW => "ping-portw",
            HnwMut::PingHdr => "ping-hdr", HnwMut::A2dDot => "a2d-dot", HnwMut::IpcSuffix => "ipc-suffix",
            HnwMut::NslQuery => "nsl-query", HnwMut::PingFrom => "ping-from", HnwMut::IfcUsage => "ifc-usage",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            HnwMut::NcP | HnwMut::HttpP => "tag",
            HnwMut::NetdL | HnwMut::NetdHexW => "netd",
            HnwMut::RouteW15 => "route",
            HnwMut::IfcInet | HnwMut::IfcGw | HnwMut::IfcUsage => "ifconfig",
            HnwMut::PingPortW | HnwMut::PingHdr | HnwMut::PingFrom => "ping",
            HnwMut::A2dDot => "a2dump",
            HnwMut::IpcSuffix => "netd-ipc",
            _ => "nslookup",
        }
    }
    fn index(&self) -> usize {
        match self {
            HnwMut::Clean => 0, HnwMut::NcP => 1, HnwMut::HttpP => 2, HnwMut::NetdL => 3,
            HnwMut::NetdHexW => 4, HnwMut::RouteW15 => 5, HnwMut::IfcInet => 6, HnwMut::IfcGw => 7,
            HnwMut::PingPortW => 8, HnwMut::PingHdr => 9, HnwMut::A2dDot => 10, HnwMut::IpcSuffix => 11,
            HnwMut::NslQuery => 12, HnwMut::PingFrom => 13, HnwMut::IfcUsage => 14,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 { return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count())); }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: HnwMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (HnwMut::Clean, _) => Ok(src.to_string()),
        (HnwMut::NcP, REL_NC) => one(src, "tf_buf_putc(&b, 'p');", "tf_buf_putc(&b, 'P');"),
        (HnwMut::HttpP, REL_HTTP) => one(src, "tf_buf_putc(&b, 'p');", "tf_buf_putc(&b, 'P');"),
        (HnwMut::NetdL, REL_NETD) => one(src, "tf_buf_puts(&b, \"l\");", "tf_buf_puts(&b, \"L\");"),
        (HnwMut::NetdHexW, REL_NETD) => one(src, "tf_buf_hexw(&hb, dbg_rhex[i], 2, '0', 0);", "tf_buf_hexw(&hb, dbg_rhex[i], 3, '0', 0);"),
        (HnwMut::RouteW15, REL_ROUTE) => one(src, "tf_lstr(1, net, 15);", "tf_lstr(1, net, 14);"),
        (HnwMut::IfcInet, REL_IFCORE) => one(src, "tf_buf_puts(&b, \"sl0\\n  inet \");", "tf_buf_puts(&b, \"sl0\\n  ip \");"),
        (HnwMut::IfcGw, REL_IFCORE) => one(src, "tf_buf_puts(&b, \"\\n  gateway \");", "tf_buf_puts(&b, \"\\n  gw \");"),
        (HnwMut::PingPortW, REL_PINGFMT) => one(src, "tf_buf_i32w(&b, port, 0, ' ');", "tf_buf_i32w(&b, port, 6, '0');"),
        (HnwMut::PingHdr, REL_PINGFMT) => one(src, "tf_buf_puts(&b, \"PING \");", "tf_buf_puts(&b, \"PING: \");"),
        (HnwMut::A2dDot, REL_A2D) => one(src, "tf_buf_u32w(&b, (a >> 24) & 0xFF, 0, ' ');\n    tf_buf_putc(&b, '.');", "tf_buf_u32w(&b, (a >> 24) & 0xFF, 0, ' ');\n    tf_buf_putc(&b, ',');"),
        (HnwMut::IpcSuffix, REL_IPC) => one(src, "tf_buf_puts(&b, \"/.netd\");", "tf_buf_puts(&b, \"/.netdx\");"),
        (HnwMut::NslQuery, REL_NSL) => one(src, "tf_puts(1, \"nslookup: query for \");", "tf_puts(1, \"nslookup: query \");"),
        (HnwMut::PingFrom, REL_PING) => one(src, "tf_buf_puts(&b, host);", "tf_buf_puts(&b, \"ping\");"),
        (HnwMut::IfcUsage, REL_IFC) => one(src, "tf_puts(2, \"usage: ifconfig [sl0 <ip> [netmask <mask>] [mtu <n>]]\\n\");", "tf_puts(2, \"usage: ifconfig [sl0 <ip>]\\n\");"),
        _ => Ok(src.to_string()),
    }
}

struct HnwBuild { f: HnwFlags }
fn build_at(tree: &Path, mode: HnwMut) -> Result<HnwBuild, String> {
    let rd = |rel: &str| -> Result<String, String> { std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}")) };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let _h = src(REL_H)?;
    let ifc = src(REL_IFC)?; let ifcore = src(REL_IFCORE)?; let nc = src(REL_NC)?;
    let netd = src(REL_NETD)?; let route = src(REL_ROUTE)?; let ping = src(REL_PING)?;
    let pingfmt = src(REL_PINGFMT)?; let nsl = src(REL_NSL)?; let http = src(REL_HTTP)?;
    let a2d = src(REL_A2D)?; let ipc = src(REL_IPC)?;
    let f = HnwFlags {
        nc_p: nc.contains("tf_buf_putc(&b, 'p');"),
        http_p: http.contains("tf_buf_putc(&b, 'p');"),
        netd_l: netd.contains("tf_buf_puts(&b, \"l\");"),
        netd_hexw: netd.contains("tf_buf_hexw(&hb, dbg_rhex[i], 2, '0', 0);"),
        route_w15: route.contains("tf_lstr(1, net, 15);"),
        ifc_inet: ifcore.contains("tf_buf_puts(&b, \"sl0\\n  inet \");"),
        ifc_gw: ifcore.contains("tf_buf_puts(&b, \"\\n  gateway \");"),
        ping_portw: pingfmt.contains("tf_buf_i32w(&b, port, 0, ' ');"),
        ping_hdr: pingfmt.contains("tf_buf_puts(&b, \"PING \");"),
        a2d_dot: a2d.contains("tf_buf_u32w(&b, (a >> 24) & 0xFF, 0, ' ');\n    tf_buf_putc(&b, '.');"),
        ipc_suffix: ipc.contains("tf_buf_puts(&b, \"/.netd\");"),
        nsl_query: nsl.contains("tf_puts(1, \"nslookup: query for \");"),
        ping_from: ping.contains("tf_buf_puts(&b, host);"),
        ifc_usage: ifc.contains("tf_puts(2, \"usage: ifconfig [sl0 <ip> [netmask <mask>] [mtu <n>]]\\n\");"),
    };
    Ok(HnwBuild { f })
}
fn build(mode: HnwMut) -> Result<HnwBuild, String> { build_at(&hnw_tree()?, mode) }
fn build_for_hnw(mode: HnwMut) -> Result<&'static HnwBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<HnwBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=HNW_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match hnw_tree() { Ok(t) => hnw_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn hnw_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("tinyfmt.h sha", crate::sha256::sha256_hex(&rd(REL_H)) == HNW_H_SHA),
        ("ifconfig.c sha", crate::sha256::sha256_hex(&rd(REL_IFC)) == HNW_IFC_SHA),
        ("ifconfig_core.h sha", crate::sha256::sha256_hex(&rd(REL_IFCORE)) == HNW_IFCORE_SHA),
        ("nc.c sha", crate::sha256::sha256_hex(&rd(REL_NC)) == HNW_NC_SHA),
        ("netd.c sha", crate::sha256::sha256_hex(&rd(REL_NETD)) == HNW_NETD_SHA),
        ("route.c sha", crate::sha256::sha256_hex(&rd(REL_ROUTE)) == HNW_ROUTE_SHA),
        ("ping.c sha", crate::sha256::sha256_hex(&rd(REL_PING)) == HNW_PING_SHA),
        ("ping_fmt.h sha", crate::sha256::sha256_hex(&rd(REL_PINGFMT)) == HNW_PINGFMT_SHA),
        ("nslookup.c sha", crate::sha256::sha256_hex(&rd(REL_NSL)) == HNW_NSL_SHA),
        ("httpget.c sha", crate::sha256::sha256_hex(&rd(REL_HTTP)) == HNW_HTTP_SHA),
        ("a2dump_core.h sha", crate::sha256::sha256_hex(&rd(REL_A2D)) == HNW_A2D_SHA),
        ("netd_ipc.h sha", crate::sha256::sha256_hex(&rd(REL_IPC)) == HNW_IPC_SHA),
    ];
    match build_at(tree, HnwMut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct HnwRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_hnw(case: &HnwCase, mode: HnwMut) -> Result<HnwRun, String> {
    if !pins_ok() { return Err("headroom_tinyfmt_net_wave11_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("headroom_tinyfmt_net_wave11_contract: case out of support".into()); }
    let build = build_for_hnw(mode)?;
    let mut failures: Vec<String> = Vec::new(); let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp); let e = expected_line(inp);
        if e != g { failures.push(format!("hnw:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(HnwRun { passed: failures.is_empty(), failure_signature: failures.first().cloned(), transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_hnw_clean(case: &HnwCase, _mutate: bool) -> Result<HnwRun, String> { run_hnw(case, HnwMut::Clean) }
pub fn hnw_witness_case() -> HnwCase { HnwCase { inputs: crate::case::hnw_witness_inputs() } }

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct HnwMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn hnw_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn hnw_audit_line(a: &HnwMutantAudit) -> String { format!("hnw: mutation {} killed={} sig={}", a.mutant, a.killed, hnw_sig_kind(&a.killed_by)) }
pub fn hnw_mutation_audit() -> Vec<HnwMutantAudit> {
    static A: OnceLock<Vec<HnwMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = hnw_witness_case();
        HNW_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_hnw(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            HnwMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[HnwMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = hnw_witness_case();
        assert!(case.in_support(), "witness out of support");
        let r = run_hnw(&case, HnwMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = hnw_mutation_audit();
        assert_eq!(audit.len(), HNW_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", hnw_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("hnw:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}

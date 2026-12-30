//! ROCK Slice 80 `cogs_resolve_fallthrough` (A2-1430): pin the shipped
//! A2-1424 (`9ea4fcde`) `cogs_aq_resolve_once` + `maux_resolve` CoGS-first
//! fall-through HOST-side. The real `resolve.c` + `cogs_async.c` are
//! materialized through `pin_tree` (git-object fallback, no `A2_*_TREE`
//! env) and compiled against a fake ksock UDP transport, a fake a2netgw
//! gateway and a fake CoGS FIFO, so the whole order runs deterministically:
//!
//!   numeric IPv4 literal   -> no I/O;
//!   /etc/hosts             -> no I/O;
//!   CoGS $0B via the real `cogs_aq_resolve_once` -> exact IPv4 and the
//!                            lease released on every path;
//!   ENODEV/EBUSY/timeout/short/ERROR -> clean fall-through to UDP DNS;
//!   a truncated UDP A reply -> no address; the gateway is last resort.
//!
//! Six targeted mutations of the pinned sources must all be killed.

use crate::case::{RfCase, RF_MAX_INPUTS};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::OnceLock;

pub const RF_RESOLVE_SHA: &str =
    "e225bbbc3fa46d88e6fc00e2aa58dd607c03adca49bc338bf675b07f37ea04af";
pub const RF_ASYNC_SHA: &str =
    "402f114da05954c494d4ccd0b679e5ec95082b7cbd9b0a246e37887cb4c1f8a7";
pub const RF_COGS_H_SHA: &str =
    "6a718efc44e00dfba0f076ca9808ab533d517876a28901a73dae0842a42c833f";
pub const RF_RESOLVE_H_SHA: &str =
    "1a2098bfb5eb0c5ba23f7951848a6014ff8123fa37a7c69fd9b261a29eb66f38";
// A2-1445: the driver/resolve.c include closure, so the git-object fallback
// tree compiles standalone once the a2-1424 sibling is pruned.
pub const RF_KSTAT_H_SHA: &str =
    "6c433c8b5b02d99498d8f8007c495d3ebb633870c0093e69598e0a58224749e4";
pub const RF_KSOCK_H_SHA: &str =
    "5731c938f11ca6511599dad245bdff40b9459b44070dd239771c01aa5511d883";
pub const RF_MAUX_H_SHA: &str =
    "f60a54a30c3833c931920be98e1e58bd5c63661fd26cce35c83826b61f2d978f";
pub const RF_NET_H_SHA: &str =
    "1241741a27e9e356628c33d776ff643f4187921bcf65eaa79add1cdc3117aa90";
pub const RF_RESOLVE_CORE_H_SHA: &str =
    "f06d458dc199197e75d4a78e519958e87b063d554de668754f45e0ebe88eca7b";
pub const RF_IPV4_TEXT_H_SHA: &str =
    "723e327e8d26050bcad5c2718a9d935b37ea8f6c0b77606368079e94c519fb9d";
pub const RF_DNS_CORE_H_SHA: &str =
    "462d77a7dc6480d30fa28bbc4867c9d0ef246c86e25c173b8cae2f08fd012278";
pub const RF_IPV4_CORE_H_SHA: &str =
    "6dc1a6fe7dc209775ca4fe669e6126c4355212a0053abd25d6db5c0e5f7e6436";
pub const RF_VJHC_H_SHA: &str =
    "155885dd3d55553912b98f5c608c19225ee7ecdc97593f820bfd2d769f171ee7";
pub const RF_REV: &str = "9ea4fcdeabc8719cbfe6d8ce7b7e878ba5f494fb";

const REL_RESOLVE: &str = "sdk/maux/common/resolve.c";
const REL_ASYNC: &str = "sdk/maux/common/cogs_async.c";
const REL_COGS_H: &str = "sdk/maux/include/cogs.h";
const REL_RESOLVE_H: &str = "sdk/maux/include/resolve.h";
const REL_KSTAT_H: &str = "sdk/maux/include/kstat.h";
const REL_KSOCK_H: &str = "sdk/maux/include/ksock.h";
const REL_MAUX_H: &str = "sdk/maux/include/maux.h";
const REL_NET_H: &str = "sdk/maux/include/net.h";
const REL_RESOLVE_CORE_H: &str = "sdk/maux/include/resolve_core.h";
const REL_IPV4_TEXT_H: &str = "sdk/maux/include/ipv4_text.h";
const REL_DNS_CORE_H: &str = "os/maux/netd/dns_core.h";
const REL_IPV4_CORE_H: &str = "os/maux/netd/ipv4_core.h";
const REL_VJHC_H: &str = "os/maux/netd/vjhc.h";

/// Resolve the pinned A2-1424 tree via `pin_tree` (env, siblings, root,
/// then git objects -- no `A2_*_TREE` needed).
pub fn rf_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(
        &rf_candidates(),
        RF_REV,
        &[
            crate::pin_tree::PinFile { rel: REL_RESOLVE, sha: RF_RESOLVE_SHA },
            crate::pin_tree::PinFile { rel: REL_ASYNC, sha: RF_ASYNC_SHA },
            crate::pin_tree::PinFile { rel: REL_COGS_H, sha: RF_COGS_H_SHA },
            crate::pin_tree::PinFile { rel: REL_RESOLVE_H, sha: RF_RESOLVE_H_SHA },
            crate::pin_tree::PinFile { rel: REL_KSTAT_H, sha: RF_KSTAT_H_SHA },
            crate::pin_tree::PinFile { rel: REL_KSOCK_H, sha: RF_KSOCK_H_SHA },
            crate::pin_tree::PinFile { rel: REL_MAUX_H, sha: RF_MAUX_H_SHA },
            crate::pin_tree::PinFile { rel: REL_NET_H, sha: RF_NET_H_SHA },
            crate::pin_tree::PinFile { rel: REL_RESOLVE_CORE_H, sha: RF_RESOLVE_CORE_H_SHA },
            crate::pin_tree::PinFile { rel: REL_IPV4_TEXT_H, sha: RF_IPV4_TEXT_H_SHA },
            crate::pin_tree::PinFile { rel: REL_DNS_CORE_H, sha: RF_DNS_CORE_H_SHA },
            crate::pin_tree::PinFile { rel: REL_IPV4_CORE_H, sha: RF_IPV4_CORE_H_SHA },
            crate::pin_tree::PinFile { rel: REL_VJHC_H, sha: RF_VJHC_H_SHA },
        ],
    )
}

fn rf_candidates() -> Vec<PathBuf> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_COGS_RESOLVE_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1424"));
    }
    cands.push(root);
    cands
}

pub fn rf_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let r = String::from_utf8_lossy(&rd(REL_RESOLVE)).into_owned();
    let a = String::from_utf8_lossy(&rd(REL_ASYNC)).into_owned();
    vec![
        ("resolve.c sha", crate::sha256::sha256_hex(&rd(REL_RESOLVE)) == RF_RESOLVE_SHA),
        ("cogs_async.c sha", crate::sha256::sha256_hex(&rd(REL_ASYNC)) == RF_ASYNC_SHA),
        ("cogs.h sha", crate::sha256::sha256_hex(&rd(REL_COGS_H)) == RF_COGS_H_SHA),
        ("resolve.h sha", crate::sha256::sha256_hex(&rd(REL_RESOLVE_H)) == RF_RESOLVE_H_SHA),
        ("kstat.h sha", crate::sha256::sha256_hex(&rd(REL_KSTAT_H)) == RF_KSTAT_H_SHA),
        ("ksock.h sha", crate::sha256::sha256_hex(&rd(REL_KSOCK_H)) == RF_KSOCK_H_SHA),
        ("maux.h sha", crate::sha256::sha256_hex(&rd(REL_MAUX_H)) == RF_MAUX_H_SHA),
        ("net.h sha", crate::sha256::sha256_hex(&rd(REL_NET_H)) == RF_NET_H_SHA),
        ("resolve_core.h sha", crate::sha256::sha256_hex(&rd(REL_RESOLVE_CORE_H)) == RF_RESOLVE_CORE_H_SHA),
        ("ipv4_text.h sha", crate::sha256::sha256_hex(&rd(REL_IPV4_TEXT_H)) == RF_IPV4_TEXT_H_SHA),
        ("dns_core.h sha", crate::sha256::sha256_hex(&rd(REL_DNS_CORE_H)) == RF_DNS_CORE_H_SHA),
        ("ipv4_core.h sha", crate::sha256::sha256_hex(&rd(REL_IPV4_CORE_H)) == RF_IPV4_CORE_H_SHA),
        ("vjhc.h sha", crate::sha256::sha256_hex(&rd(REL_VJHC_H)) == RF_VJHC_H_SHA),
        ("cogs_aq_resolve_once", a.contains("int cogs_aq_resolve_once(")),
        ("chip-first order", r.contains("if (chip_backend)") && r.contains("int got = chip_dns(name, addrs, RC_MAX_ADDRS);")),
        ("fall-through comment", r.contains("try the W5100/65C02 DNS path exactly as before")),
        ("gateway last", r.contains("if (gateway)") && r.contains("net_resolve(name, out, cap)")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match rf_tree() {
        Ok(t) => rf_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

// ---- mutations -----------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum RfMut {
    Clean,
    ResolveNoCloseError,
    ResolveStaleOut,
    ResolveByteOrder,
    ResolveShortAccept,
    ResolveNoChip,
    ResolveNoFallthrough,
}

pub const RF_MUTATIONS: [RfMut; 6] = [
    RfMut::ResolveNoCloseError,
    RfMut::ResolveStaleOut,
    RfMut::ResolveByteOrder,
    RfMut::ResolveShortAccept,
    RfMut::ResolveNoChip,
    RfMut::ResolveNoFallthrough,
];

impl RfMut {
    fn tag(self) -> &'static str {
        match self {
            RfMut::Clean => "clean",
            RfMut::ResolveNoCloseError => "resolve_no_close_error",
            RfMut::ResolveStaleOut => "resolve_stale_out",
            RfMut::ResolveByteOrder => "resolve_byte_order",
            RfMut::ResolveShortAccept => "resolve_short_accept",
            RfMut::ResolveNoChip => "resolve_no_chip",
            RfMut::ResolveNoFallthrough => "resolve_no_fallthrough",
        }
    }
    fn index(self) -> usize {
        if self == RfMut::Clean {
            return 0;
        }
        RF_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
    /// 0 = resolve.c, 1 = cogs_async.c.
    fn file(self) -> u8 {
        match self {
            RfMut::ResolveNoChip | RfMut::ResolveNoFallthrough => 0,
            _ => 1,
        }
    }
}

fn patched(src: &str, mode: RfMut) -> Result<String, String> {
    let one = |old: &str, new: &str| -> Result<String, String> {
        if src.matches(old).count() != 1 {
            return Err(format!("patch anchor {:?} not unique ({})", old, src.matches(old).count()));
        }
        Ok(src.replacen(old, new, 1))
    };
    match mode {
        RfMut::Clean => Ok(src.to_string()),
        RfMut::ResolveNoCloseError => one(
            "    cogs_aq_close(aq);\n    return -1;\n}\n\nint cogs_aq_random_build",
            "    return -1;\n}\n\nint cogs_aq_random_build",
        ),
        RfMut::ResolveStaleOut => one(
            "                *out = ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) |\n                       ((uint32_t)b[2] << 8) | (uint32_t)b[3];",
            "                (void)b;",
        ),
        RfMut::ResolveByteOrder => one(
            "                *out = ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) |\n                       ((uint32_t)b[2] << 8) | (uint32_t)b[3];",
            "                *out = ((uint32_t)b[3] << 24) | ((uint32_t)b[2] << 16) |\n                       ((uint32_t)b[1] << 8) | (uint32_t)b[0];",
        ),
        RfMut::ResolveShortAccept => one(
            "    if (naddr > 4 || 2u + naddr * 4u > len || (int)naddr > max) {",
            "    if (naddr > 4 || 2u + naddr * 4u > len + 3u || (int)naddr > max) {",
        ),
        RfMut::ResolveNoChip => one(
            "    if (chip_backend) {\n        ip4_addr one;",
            "    if (0) {\n        ip4_addr one;",
        ),
        RfMut::ResolveNoFallthrough => one(
            "        /* ENODEV/EBUSY/timeout/ERROR: keep errno for the final failure, but\n         * try the W5100/65C02 DNS path exactly as before. */\n    }",
            "        return -1;\n    }",
        ),
    }
}

fn build_exe(mode: RfMut) -> Result<PathBuf, String> {
    let tree = rf_tree()?;
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!(
        "a2-ephyra-rf-build-{}-{}",
        std::process::id(),
        mode.tag()
    )));
    let fix = dir.join("fixtures");
    std::fs::create_dir_all(&fix).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    std::fs::write(fix.join("hosts"), "203.0.113.3 host.test\n").map_err(|e| e.to_string())?;
    std::fs::write(fix.join("resolv.conf"), "nameserver 203.0.113.1\nsearch lan\n")
        .map_err(|e| e.to_string())?;
    let rd = |rel: &str| -> Result<String, String> {
        Ok(String::from_utf8_lossy(&std::fs::read(tree.join(rel)).map_err(|e| e.to_string())?).into_owned())
    };
    let mut files: Vec<(&str, String)> = vec![
        ("resolve.c", rd(REL_RESOLVE)?),
        ("cogs_async.c", rd(REL_ASYNC)?),
    ];
    if mode != RfMut::Clean {
        let idx = mode.file() as usize;
        let src = files[idx].1.clone();
        files[idx].1 = patched(&src, mode)?;
    }
    for (name, content) in &files {
        std::fs::write(dir.join(name), content).map_err(|e| e.to_string())?;
    }
    std::fs::write(dir.join("driver.c"), DRIVER_C).map_err(|e| e.to_string())?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("rf_driver");
    let st = Command::new(&gcc)
        .args([
            "-std=gnu99", "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter",
            "-Wno-unused-function", "-no-pie", "-D_POSIX_C_SOURCE=200809L",
            &format!("-DMAUX_RESOLVE_HOSTS_PATH=\"{}\"", fix.join("hosts").display()),
            &format!("-DMAUX_RESOLVE_CONF_PATH=\"{}\"", fix.join("resolv.conf").display()),
            "-Wl,--wrap=read", "-Wl,--wrap=write", "-Wl,--wrap=close",
        ])
        .arg(format!("-I{}", dir.display()))
        .arg(format!("-I{}", tree.join("sdk/maux/include").display()))
        .arg(format!("-I{}", tree.join("sdk/maux/include/llvm").display()))
        .arg(dir.join("driver.c"))
        .arg(dir.join("resolve.c"))
        .arg(dir.join("cogs_async.c"))
        .arg("-o")
        .arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!(
            "gcc cogs_resolve_fallthrough ({}) failed: {}",
            mode.tag(),
            String::from_utf8_lossy(&st.stderr)
        ));
    }
    Ok(exe)
}

fn exe(mode: RfMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; 8] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
    ];
    S[mode.index()].get_or_init(|| build_exe(mode)).as_ref().map_err(|e| e.clone())
}

/// One tripwire per mutation family.
pub fn rf_witness_case() -> RfCase {
    RfCase { inputs: crate::case::rf_witness_inputs() }
}

pub const RF_MAX: usize = RF_MAX_INPUTS;

// ---- the Rust model ------------------------------------------------------

const EINVAL: i32 = 22;
const ENODEV: i32 = 19;
const EBUSY: i32 = 16;
const ETIMEDOUT: i32 = 110;
const EHOSTUNREACH: i32 = 113;
const ENOENT: i32 = 2;

struct Sim {
    udp_opens: u32,
    udp_writes: u32,
    udp_reads: u32,
    gw_calls: u32,
    chip_calls: u32,
    acq: u32,
    rel: u32,
    sent: u32,
    errno: i32,
    ip: u32,
}

fn rf_name(kind: u32) -> Option<String> {
    match kind {
        0 => Some("cogs.test".into()),
        1 => Some("1.2.3.4".into()),
        2 => Some("host.test".into()),
        3 => Some("".into()),
        _ => Some("a".repeat(256)),
    }
}

/// Mirror of the pinned `maux_resolve` order with the fake transports.
fn model(chip: u32, udp: u32, name: u32, gw: u32) -> String {
    let mut s = Sim {
        udp_opens: 0, udp_writes: 0, udp_reads: 0, gw_calls: 0, chip_calls: 0,
        acq: 0, rel: 0, sent: 0, errno: 0, ip: 0,
    };
    let nm = rf_name(name).unwrap_or_default();
    let mut rc: i32 = -1;
    let mut done = false;
    if nm.is_empty() {
        s.errno = EINVAL;
        done = true;
    } else if name == 1 {
        s.ip = 0x01020304;
        rc = 0;
        done = true;
    } else if name == 2 {
        s.ip = 0xcb007103;
        rc = 0;
        done = true;
    }
    if !done {
        let overlong = name == 4;
        let mut chip_ok = false;
        if chip != 6 {
            s.chip_calls = 1;
            if chip == 4 {
                s.errno = ENODEV;
            } else if chip == 5 {
                s.errno = EBUSY;
            } else {
                s.acq = 1;
                if overlong {
                    s.rel = 1;          /* open, then the build rejects > 255 */
                } else {
                    s.sent = 1;
                    s.rel = 1;
                    match chip {
                        0 => {
                            s.ip = 0xcb007104;
                            rc = 0;
                            chip_ok = true;
                        }
                        1 => s.errno = ENOENT,      /* short reply */
                        2 => s.errno = EHOSTUNREACH,
                        _ => s.errno = ETIMEDOUT,
                    }
                }
            }
        }
        if !chip_ok {
            /* chip_dns: one candidate for a dotted name; overlong fails the
             * query build before any socket. */
            let mut udp_ok = false;
            if overlong {
                s.errno = ENOENT;       /* chip_dns fails the query build */
            } else {
                s.udp_opens = 1;
                if udp == 2 {
                    s.errno = ENODEV;
                } else {
                    s.udp_writes = 1;
                    if udp == 3 {
                        s.errno = ENOENT;   /* deadline */
                    } else {
                        s.udp_reads = 1;
                        if udp == 1 {
                            s.errno = ENOENT;   /* truncated A reply */
                        } else {
                            s.ip = 0xcb007107;
                            rc = 0;
                            udp_ok = true;
                        }
                    }
                }
            }
            if !udp_ok {
                if gw == 1 {
                    s.gw_calls = 1;
                    s.ip = 0xcb007107;
                    rc = 0;
                } else if s.errno == 0 {
                    s.errno = ENOENT;
                }
            }
        }
    }
    format!(
        "{chip} {udp} {name} {gw} {rc} {} {:08x} {} {} {} {} {} {} {} {}",
        s.errno, s.ip, s.udp_opens, s.udp_writes, s.udp_reads, s.gw_calls,
        s.chip_calls, s.acq, s.rel, s.sent
    )
}

fn run_case(case: &RfCase, mode: RfMut) -> Result<RfRun, String> {
    let exe_path = exe(mode)?;
    let mut input = String::new();
    let mut expected: Vec<String> = Vec::new();
    for i in &case.inputs {
        input.push_str(&format!("{} {} {} {}\n", i.p0, i.p1, i.p2, i.p3));
        expected.push(model(i.p0, i.p1, i.p2, i.p3));
    }
    let sp = format!("{}-{}", std::process::id(), {
        static N: AtomicU64 = AtomicU64::new(0);
        N.fetch_add(1, Ordering::Relaxed)
    });
    let in_path = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-rf-{sp}.in")));
    std::fs::write(&in_path, &input).map_err(|e| e.to_string())?;
    let fin = std::fs::File::open(&in_path).map_err(|e| e.to_string())?;
    let timeout_ms: u64 = std::env::var("A2_RF_TIMEOUT_MS")
        .ok()
        .and_then(|v| v.parse().ok())
        .unwrap_or(5000);
    let mut child = Command::new(exe_path)
        .stdin(Stdio::from(fin))
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| format!("spawn driver: {e}"))?;
    let start = std::time::Instant::now();
    let status = loop {
        if let Some(st) = child.try_wait().map_err(|e| e.to_string())? {
            break st;
        }
        if start.elapsed().as_millis() as u64 > timeout_ms {
            let _ = child.kill();
            let _ = child.wait();
            let _ = std::fs::remove_file(&in_path);
            return Ok(RfRun { passed: false, failure_signature: Some("rf:timeout".into()), transcript_sha: String::new() });
        }
        std::thread::sleep(std::time::Duration::from_millis(5));
    };
    let mut stdout = String::new();
    {
        use std::io::Read;
        if let Some(mut o) = child.stdout.take() {
            o.read_to_string(&mut stdout).map_err(|e| e.to_string())?;
        }
    }
    let _ = std::fs::remove_file(&in_path);
    if !status.success() {
        return Ok(RfRun { passed: false, failure_signature: Some("rf:driver_crash".into()), transcript_sha: String::new() });
    }
    let actual: Vec<&str> = stdout.lines().collect();
    let mut failure: Option<String> = None;
    for i in 0..expected.len().max(actual.len()) {
        let e = expected.get(i).map(|s| s.as_str()).unwrap_or("");
        let a = actual.get(i).copied().unwrap_or("");
        if e != a {
            if std::env::var_os("A2_RF_DEBUG").is_some() {
                let inp_txt = input.lines().nth(i).unwrap_or("");
                eprintln!("RF MISMATCH line {i} ({inp_txt}): expected {e:?} actual {a:?}");
            }
            failure = Some(format!("rf:line{i}:{:08x}", fnv32(a.as_bytes())));
            break;
        }
    }
    if failure.is_none() && actual.len() != expected.len() {
        failure = Some("rf:frame".into());
    }
    Ok(RfRun {
        passed: failure.is_none(),
        failure_signature: failure,
        transcript_sha: format!("{:08x}", fnv32(stdout.as_bytes())),
    })
}

fn fnv32(bytes: &[u8]) -> u32 {
    let mut h: u32 = 0x811c9dc5;
    for &b in bytes {
        h ^= b as u32;
        h = h.wrapping_mul(0x01000193);
    }
    h
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct RfRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

pub fn run_rf(case: &RfCase, mode: RfMut) -> Result<RfRun, String> {
    if !pins_ok() {
        return Err("cogs_resolve_fallthrough: source pins do not hold".into());
    }
    run_case(case, mode)
}

pub fn run_rf_clean(case: &RfCase, _mutate: bool) -> Result<RfRun, String> {
    run_case(case, RfMut::Clean)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = rf_witness_case();
        assert!(case.in_support());
        let r = run_rf(&case, RfMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = rf_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in RF_MUTATIONS {
            let r = run_rf(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            sigs.insert(r.failure_signature.expect("signature"));
        }
        assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
    }
}

const DRIVER_C: &str = r##"/* Host driver: pinned A2-1424 resolve.c + cogs_async.c against a fake
 * ksock UDP transport, a fake a2netgw gateway and a fake CoGS FIFO.
 * One scenario per stdin line: chip udp name gw
 * One transcript line per scenario:
 *   chip udp name gw rc errno ip udp_opens udp_writes udp_reads gw_calls chip_calls acq rel sent
 * chip 0 valid $8B / 1 short / 2 $93 ERROR / 3 timeout / 4 ENODEV / 5 EBUSY / 6 no backend
 * udp  0 ok / 1 truncated / 2 open ENODEV / 3 deadline
 * name 0 cogs.test / 1 1.2.3.4 / 2 host.test / 3 "" / 4 256-byte
 * gw   0 disabled / 1 enabled
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "cogs.h"
#include <kstat.h>
#include <maux.h>
#include "resolve.h"

int _errno;
unsigned char __oserror;

/* ---- fake ksock UDP transport (A2-1424) --------------------------------- */
#define FAKE_FD 42
static int udp_opens, udp_writes, udp_reads;
static int udp_open_errno, udp_ready = 1, udp_malformed;
static unsigned char qbuf[300], rbuf[300];
static int qlen, rlen, rpos;

int ksock_open(int type, const unsigned char *addr, unsigned port, unsigned lport)
{
    (void)type; (void)addr; (void)port; (void)lport;
    ++udp_opens;
    if (udp_open_errno) { errno = udp_open_errno; return -1; }
    return FAKE_FD;
}

static void build_reply(void)
{
    int qend = 12, p;

    if (qlen < 16) { rlen = 0; return; }
    while (qend < qlen && qbuf[qend])
        qend += qbuf[qend] + 1;
    qend += 1 + 4;
    if (qend > qlen) { rlen = 0; return; }
    memcpy(rbuf, qbuf, (size_t)qend);
    rbuf[2] = 0x81; rbuf[3] = 0x80;
    rbuf[6] = 0; rbuf[7] = 1;
    rbuf[8] = rbuf[9] = rbuf[10] = rbuf[11] = 0;
    p = qend;
    rbuf[p++] = 0xC0; rbuf[p++] = 0x0C;
    rbuf[p++] = 0; rbuf[p++] = 1;
    rbuf[p++] = 0; rbuf[p++] = 1;
    rbuf[p++] = 0; rbuf[p++] = 0; rbuf[p++] = 0; rbuf[p++] = 60;
    rbuf[p++] = 0; rbuf[p++] = 4;
    rbuf[p++] = 203; rbuf[p++] = 0; rbuf[p++] = 113; rbuf[p++] = 7;
    rlen = udp_malformed ? p - 2 : p;
    rpos = 0;
}

ssize_t __real_write(int fd, const void *buf, size_t n);
ssize_t __wrap_write(int fd, const void *buf, size_t n)
{
    if (fd == FAKE_FD) {
        qlen = (int)n;
        if (qlen > (int)sizeof qbuf) qlen = sizeof qbuf;
        memcpy(qbuf, buf, (size_t)qlen);
        ++udp_writes;
        build_reply();
        return (ssize_t)n;
    }
    return __real_write(fd, buf, n);
}

ssize_t __real_read(int fd, void *buf, size_t n);
ssize_t __wrap_read(int fd, void *buf, size_t n)
{
    size_t left;

    if (fd != FAKE_FD)
        return __real_read(fd, buf, n);
    ++udp_reads;
    left = (size_t)(rlen - rpos);
    if (left == 0) { errno = EAGAIN; return -1; }
    if (n > left) n = left;
    memcpy(buf, rbuf + rpos, n);
    rpos += (int)n;
    return (ssize_t)n;
}

int __real_close(int fd);
int __wrap_close(int fd)
{
    if (fd == FAKE_FD)
        return 0;
    return __real_close(fd);
}

int maux_poll(unsigned char mask, unsigned long deadline)
{
    (void)mask; (void)deadline;
    return udp_ready ? 1 : 0;
}

int maux_tick(struct maux_tickinfo *out)
{
    static unsigned long ticks;

    if (out) { out->mode = 0; out->ticks = ++ticks; }
    return 0;
}

/* ---- fake a2netgw gateway ----------------------------------------------- */
static int gw_calls;

int net_resolve(const char *name, char *out, unsigned int cap)
{
    (void)name;
    ++gw_calls;
    if (strlen("203.0.113.7") + 1 > cap) { errno = ENAMETOOLONG; return -1; }
    strcpy(out, "203.0.113.7");
    return 1;
}

/* ---- fake CoGS FIFO + the real cogs_aq_resolve_once --------------------- */
#define QMAX 8
struct frame { unsigned char op; unsigned char payload[300]; unsigned len; };
static struct fake {
    int lease, lease_err;
    unsigned acq, rel;
    unsigned long clock;
    struct frame q[QMAX];
    int qh, qn;
    struct frame sent[4];
    int sn;
} F;
static struct cogs_aq AQ;

static int fx_acquire(void *ctx)
{
    struct fake *f = (struct fake *)ctx;
    if (f->lease_err) { errno = f->lease_err; return -1; }
    if (f->lease) { errno = EBUSY; return -1; }
    f->lease = 1; ++f->acq; return 0;
}
static void fx_release(void *ctx) { struct fake *f = (struct fake *)ctx; f->lease = 0; ++f->rel; }
static int fx_send(void *ctx, const unsigned char *fr, unsigned len)
{
    struct fake *f = (struct fake *)ctx; struct frame *s;

    if (!f->lease || f->sn >= 4) { errno = EBUSY; return -1; }
    s = &f->sent[f->sn]; s->op = fr[0];
    s->len = (unsigned)fr[1] | ((unsigned)fr[2] << 8);
    if (s->len > sizeof s->payload || len != 3 + s->len) { errno = EINVAL; return -1; }
    memcpy(s->payload, fr + 3, s->len);
    ++f->sn;
    return 0;
}
static int fx_recv(void *ctx, unsigned char *payload, unsigned cap, unsigned *len, unsigned char *op)
{
    struct fake *f = (struct fake *)ctx; struct frame *r;

    if (!f->qn) return 0;
    r = &f->q[f->qh]; *op = r->op; *len = r->len;
    memcpy(payload, r->payload, r->len <= cap ? r->len : cap);
    f->qh = (f->qh + 1) % QMAX; --f->qn;
    return 1;
}
static unsigned long fx_now(void *ctx) { return ((struct fake *)ctx)->clock; }
static const struct cogs_aq_xport XPORT = { fx_acquire, fx_release, fx_send, fx_recv, fx_now };

static void push(const unsigned char *p, unsigned n, unsigned char op)
{
    struct frame *r;

    if (F.qn >= QMAX) return;
    r = &F.q[(F.qh + F.qn) % QMAX];
    r->op = op; r->len = n;
    if (n) memcpy(r->payload, p, n);
    ++F.qn;
}
static void chip_idle(void) { F.clock += 100; }

static int chip_calls;
static unsigned chip_mode;

static int fake_chip(const char *name, ip4_addr *out)
{
    static const unsigned char ok[] = { 0, 1, 203, 0, 113, 4 };
    static const unsigned char shortp[] = { 0, 1, 203 };
    static const unsigned char err[] = { 0xFF, 6 };
    uint32_t ip = 0;
    int rc;

    ++chip_calls;
    memset(&F, 0, sizeof F);
    memset(&AQ, 0, sizeof AQ);
    if (chip_mode == 4) F.lease_err = ENODEV;
    if (chip_mode == 5) F.lease = 1;
    if (chip_mode == 0) push(ok, sizeof ok, 0x8B);
    if (chip_mode == 1) push(shortp, sizeof shortp, 0x8B);
    if (chip_mode == 2) push(err, sizeof err, 0x93);
    if (cogs_aq_open(&AQ, &XPORT, &F) != 0)
        return -1;
    rc = cogs_aq_resolve_once(&AQ, name, &ip, 8000, chip_idle);
    if (rc == 0)
        *(uint32_t *)out = ip;
    return rc;
}

int main(void)
{
    static char long_name[257];
    char line[256];

    memset(long_name, 'a', 256);
    long_name[256] = 0;
    while (fgets(line, sizeof line, stdin)) {
        unsigned chip, udp, name, gw;
        ip4_addr a = 0;
        const char *nm;
        int rc, e;

        if (sscanf(line, "%u %u %u %u", &chip, &udp, &name, &gw) != 4)
            continue;
        udp_opens = udp_writes = udp_reads = 0;
        gw_calls = 0;
        chip_calls = 0;
        chip_mode = chip;
        udp_open_errno = udp == 2 ? ENODEV : 0;
        udp_ready = udp == 3 ? 0 : 1;
        udp_malformed = udp == 1;
        memset(&F, 0, sizeof F);
        memset(&AQ, 0, sizeof AQ);
        maux_resolve_set_gateway(gw ? 1 : 0);
        maux_resolve_set_chip_backend(chip == 6 ? NULL : fake_chip);
        nm = name == 0 ? "cogs.test" : name == 1 ? "1.2.3.4"
           : name == 2 ? "host.test" : name == 3 ? "" : long_name;
        errno = 0;
        rc = maux_resolve(nm, &a);
        e = errno;
        printf("%u %u %u %u %d %d %08x %d %d %d %d %d %u %u %u\n",
               chip, udp, name, gw, rc, e, (unsigned)a,
               udp_opens, udp_writes, udp_reads, gw_calls, chip_calls,
               F.acq, F.rel, (unsigned)F.sn);
    }
    return 0;
}
"##;

//! ROCK Slice 38 `ping_telnet_guard` (A2-1269): the A2-1249 (`ping_fmt.h`)
//! and A2-1253 (`telnet_cli.h`) W5100 chip-first / SSC-guard / CLI contracts,
//! differential against an independent Rust reference model and the pinned
//! read-only `a2-1263` (`4773466`) tree.
//!
//! * **ping probe path** (`ping_pick_mode` + `ping_serial_block`): a bare
//!   IPv4 with a chip and no netd is refused (`ERR_CHIP_ICMP`, exit 2), never
//!   silently demoted to the serial gateway; the gateway is blocked when a
//!   getty holds the SSC (`HELD`) or a chip is present (`CHIP`) unless `-S`
//!   (or `MAUX_NET_BACKEND=netd`, ping's own opt-in) asked for it;
//! * **ping argv scan** (transcribed from `ping.c` `main`, which has no pure
//!   helper): `-h`/`--help` are *unknown* options there -- usage, exit 2 --
//!   plus the `-c`/`-i` range gates and the missing-value fall-through;
//! * **telnet CLI** (`tel_args_parse` + `tel_transport_pick` +
//!   `tel_env_forces_gateway`): `-h`/`--help` stops the scan at once and
//!   exits 0 opening nothing, the chip is always preferred, the serial
//!   gateway is opt-in (`-s`/`--serial`), and `MAUX_NET_BACKEND=netd`
//!   without `--serial` exits 3 -- the A2-1253 bench bug;
//! * **ping target build/parse** (`ping_build_target`,
//!   `ping_parse_chip_target`, `ping_is_ipv4`): explicit ports only, `-T`
//!   alone appends `:80`, ports are 1..=65535, hosts carry no whitespace.
//!
//! The harness host-compiles the pinned headers unchanged (they are pure
//! C99); only the two `main()` scans are transcribed and source-pinned.

use crate::case::{PtgCase, PTG_MAX_INPUTS};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::OnceLock;

/// The read-only A2-1263 revision markers: a stale tree must never pass.
const PTG_MARKERS: [(&str, &str); 4] = [
    ("apps/maux/ping_fmt.h", "ping_pick_mode"),
    ("apps/maux/telnet_cli.h", "tel_transport_pick"),
    ("apps/maux/ping.c", "serial_requested"),
    ("apps/maux/telnet.c", "TEL_EXIT_NO_SERIAL"),
];

/// Resolve the pinned tree (`$A2_PTG_TREE`, the sibling `a2-1263` worktree,
/// then this repo once the A2-1249/A2-1253 headers have merged into it).
const PTG_PING_FMT_H_SHA: &str = "8fa69448f4900482a10688cf71c99893db38275beafc5fb7ff201107077cf09d";
const PTG_TELNET_CLI_H_SHA: &str = "200f44389b4f4f014456702aa07ccde2cfecd9f0b772c92f926e2ed984846577";
const PTG_PING_C_SHA: &str = "c5879d79b5d82cb887bed10b573b992ad50e235773683b07b03dee962994eab7";
const PTG_TELNET_C_SHA: &str = "58b2d77c6aca88ac1b5c2031c96db12cb1a0bb4b7e6a0afdb8c8a10b5a8d3d08";
pub fn ptg_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_per_file(Some("A2_PTG_TREE"), &["a2-1263"], &[crate::pin_tree::PinFile { rel: "apps/maux/ping_fmt.h", sha: PTG_PING_FMT_H_SHA }, crate::pin_tree::PinFile { rel: "apps/maux/telnet_cli.h", sha: PTG_TELNET_CLI_H_SHA }, crate::pin_tree::PinFile { rel: "apps/maux/ping.c", sha: PTG_PING_C_SHA }, crate::pin_tree::PinFile { rel: "apps/maux/telnet.c", sha: PTG_TELNET_C_SHA }])
}

fn ptg_markers_ok(p: &Path) -> bool {
    PTG_MARKERS.iter().all(|(f, needle)| {
        std::fs::read_to_string(p.join(f))
            .map(|t| t.contains(needle))
            .unwrap_or(false)
    })
}

/// The fail-closed source pins: headers and both callers must still carry
/// the guard contracts this slice claims to pin.
pub fn ptg_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let read = |rel: &str| std::fs::read_to_string(tree.join(rel)).unwrap_or_default();
    let ping = read("apps/maux/ping_fmt.h");
    let tel = read("apps/maux/telnet_cli.h");
    let ping_c = read("apps/maux/ping.c");
    let tel_c = read("apps/maux/telnet.c");
    vec![
        (
            "ping_guard",
            ping.contains("#define PING_MODE_ERR_CHIP_ICMP (-2)")
                && ping.contains("return chip_present ? PING_MODE_ERR_CHIP_ICMP : PING_MODE_GATEWAY;")
                && ping.contains("if (serial_requested)\n        return PING_MODE_GATEWAY;")
                && ping.contains("ping_serial_block")
                && ping.contains("return PING_SERIAL_CHIP;")
                && ping.contains("port = 80;"),
        ),
        (
            "telnet_guard",
            tel.contains("t->prefer_ksock = 1;")
                && tel.contains("t->refuse_gateway = !a->serial;")
                && tel.contains("return backend != 0 && strcmp(backend, \"netd\") == 0;")
                && tel.contains("#define TEL_EXIT_NO_SERIAL 3")
                && tel.contains("strcmp(s, \"--help\") == 0"),
        ),
        (
            "callers",
            ping_c.contains("strcmp(argv[i], \"-S\") == 0")
                && ping_c.contains("serial = serial_requested(serial);")
                && ping_c.contains("ping_format_refusal(msg, sizeof msg, why, host)")
                && tel_c.contains("tel_env_forces_gateway(getenv(\"MAUX_NET_BACKEND\"))")
                && tel_c.contains("net_refuse_gateway(tx.refuse_gateway)")
                && tel_c.contains("return TEL_EXIT_NO_SERIAL;"),
        ),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| {
        ptg_tree()
            .map(|t| ptg_pins(&t).iter().all(|(_, ok)| *ok))
            .unwrap_or(false)
    })
}

/// Ping argv pool (`ping.c` scan). Shared byte-for-byte with the harness's
/// `ping_argv_pool`; a drift fails the `ping_argv` check.
pub fn ping_argv_pool() -> &'static [&'static [&'static str]] {
    &[
        &["1.2.3.4"],
        &["-S", "1.2.3.4:80"],
        &["-h", "1.2.3.4"],
        &["--help"],
        &["-I", "-T", "host"],
        &["-c", "0", "host"],
        &["-c", "1001", "host"],
        &["-p", "0", "host"],
        &["-x", "host"],
        &["host", "extra"],
        &[],
        &["-c"],
        &["-"],
        &["-i", "601", "host"],
        &["-T", "-S", "-c", "2", "-i", "5"],
    ]
}

/// Telnet argv pool (no program name). Shared with the harness.
pub fn telnet_argv_pool() -> &'static [&'static [&'static str]] {
    &[
        &["--help"],
        &["-h", "host", "9999"],
        &["host"],
        &["-s", "host"],
        &["--serial", "host:23"],
        &["-x", "host"],
        &["host", "23", "extra"],
        &["--", "-h"],
        &["host", "23"],
        &[],
        &["--nope"],
        &["-", "23"],
        &["host", "--help"],
        &["-s", "--serial", "host"],
        &["--", "--help", "23"],
        &["-h"],
    ]
}

/// Ping host pool for target build/parse. Shared with the harness.
pub fn ping_host_pool() -> &'static [&'static str] {
    &[
        "1.2.3.4",
        "example.com",
        "1.2.3.4:80",
        "1.2.3.4:0",
        "1.2.3.4:65536",
        "1.2.3.4:abc",
        "256.1.1.1",
        "1.2.3",
        "host:",
        "a b",
        "",
        ":80",
        "1.2.3.4:80:90",
        "host-name_1",
    ]
}

/// Optional `-p` port pool (index 0 at call sites means *no* `-p`; pool
/// entries are `-p` values). Shared with the harness.
pub fn ping_port_pool() -> &'static [&'static str] {
    &["80", "0", "65535", "65536", "abc", ""]
}

/// `MAUX_NET_BACKEND` pool: 0 unset, 1 `netd`, 2 anything else.
pub fn backend_str(b: u8) -> Option<&'static str> {
    match b {
        1 => Some("netd"),
        2 => Some("ksock"),
        _ => None,
    }
}

const PTG_HARNESS: &str = include_str!("ping_telnet_guard/harness.c");

/// One mutation of the device under test.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum PtgMut {
    Clean,
    /// `ping_serial_block` stops reporting a present chip.
    SerialChipIgnored,
    /// Bare IPv4 + chip + no netd silently demotes to the gateway.
    PickChipIcmpGateway,
    /// `-S` stops forcing the gateway in `ping_pick_mode`.
    SerialReqNotGateway,
    /// `tel_transport_pick` stops refusing the gateway by default.
    TelRefuseOff,
    /// `MAUX_NET_BACKEND=netd` stops forcing the gateway question.
    TelEnvIgnored,
    /// `-h`/`--help` no longer stops the telnet argv scan.
    TelHelpNoReturn,
    /// `-T` appends `:0` instead of `:80`.
    PingBuildNo80,
    /// `ping_is_ipv4` accepts group values past 255.
    PingIpv4Loose,
}

impl PtgMut {
    fn tag(self) -> &'static str {
        match self {
            PtgMut::Clean => "clean",
            PtgMut::SerialChipIgnored => "serial-chip-ignored",
            PtgMut::PickChipIcmpGateway => "pick-chip-icmp-gateway",
            PtgMut::SerialReqNotGateway => "serial-req-not-gateway",
            PtgMut::TelRefuseOff => "tel-refuse-off",
            PtgMut::TelEnvIgnored => "tel-env-ignored",
            PtgMut::TelHelpNoReturn => "tel-help-no-return",
            PtgMut::PingBuildNo80 => "ping-build-no80",
            PtgMut::PingIpv4Loose => "ping-ipv4-loose",
        }
    }
    fn index(self) -> usize {
        match self {
            PtgMut::Clean => 0,
            PtgMut::SerialChipIgnored => 1,
            PtgMut::PickChipIcmpGateway => 2,
            PtgMut::SerialReqNotGateway => 3,
            PtgMut::TelRefuseOff => 4,
            PtgMut::TelEnvIgnored => 5,
            PtgMut::TelHelpNoReturn => 6,
            PtgMut::PingBuildNo80 => 7,
            PtgMut::PingIpv4Loose => 8,
        }
    }
}

fn patch(text: &str, needle: &str, repl: &str, what: &str) -> Result<String, String> {
    let hits = text.matches(needle).count();
    if hits != 1 {
        return Err(format!("{what} mutation site not unique ({hits} hits)"));
    }
    Ok(text.replace(needle, repl))
}

fn build_dir(mode: PtgMut) -> PathBuf {
    crate::tmp::track_path(std::env::temp_dir().join(format!(
        "a2-ephyra-ptg-{}-{}",
        std::process::id(),
        mode.tag()
    )))
}

fn build_exe(mode: PtgMut) -> Result<PathBuf, String> {
    let tree = ptg_tree()?;
    let dir = build_dir(mode);
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let read = |rel: &str| -> Result<String, String> {
        let p = tree.join(rel);
        std::fs::read_to_string(&p).map_err(|e| format!("read {}: {e}", p.display()))
    };
    let mut ping = read("apps/maux/ping_fmt.h")?;
    let mut tel = read("apps/maux/telnet_cli.h")?;
    match mode {
        PtgMut::SerialChipIgnored => {
            ping = patch(
                &ping,
                "    if (chip_present)\n        return PING_SERIAL_CHIP;",
                "    if (chip_present)\n        return PING_SERIAL_OK; /* A2-1269 mutation */",
                "SerialChipIgnored",
            )?;
        }
        PtgMut::PickChipIcmpGateway => {
            ping = patch(
                &ping,
                "return chip_present ? PING_MODE_ERR_CHIP_ICMP : PING_MODE_GATEWAY;",
                "return PING_MODE_GATEWAY; /* A2-1269 mutation */",
                "PickChipIcmpGateway",
            )?;
        }
        PtgMut::SerialReqNotGateway => {
            ping = patch(
                &ping,
                "    if (serial_requested)\n        return PING_MODE_GATEWAY;",
                "    if (serial_requested && 0)\n        return PING_MODE_GATEWAY; /* A2-1269 mutation */",
                "SerialReqNotGateway",
            )?;
        }
        PtgMut::PingBuildNo80 => {
            ping = patch(&ping, "        port = 80;", "        port = 0; /* A2-1269 mutation */", "PingBuildNo80")?;
        }
        PtgMut::PingIpv4Loose => {
            ping = patch(
                &ping,
                "            if (v > 255)\n                return 0;\n            digits++;",
                "            if (v > 9999)\n                return 0;\n            digits++; /* A2-1269 mutation */",
                "PingIpv4Loose",
            )?;
        }
        PtgMut::TelRefuseOff => {
            tel = patch(
                &tel,
                "t->refuse_gateway = !a->serial;",
                "t->refuse_gateway = 0; /* A2-1269 mutation */",
                "TelRefuseOff",
            )?;
        }
        PtgMut::TelEnvIgnored => {
            tel = patch(
                &tel,
                "return backend != 0 && strcmp(backend, \"netd\") == 0;",
                "return 0; /* A2-1269 mutation */",
                "TelEnvIgnored",
            )?;
        }
        PtgMut::TelHelpNoReturn => {
            tel = patch(
                &tel,
                "                a->help = 1;\n                return;",
                "                a->help = 1; /* A2-1269 mutation */",
                "TelHelpNoReturn",
            )?;
        }
        _ => {}
    }
    if !ping.contains("ping_pick_mode") || !tel.contains("tel_transport_pick") {
        return Err("mutated source lost a contract marker".into());
    }
    std::fs::write(dir.join("ping_fmt.h"), &ping).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("telnet_cli.h"), &tel).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("harness.c"), PTG_HARNESS).map_err(|e| e.to_string())?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("ptg");
    let st = Command::new(&gcc)
        .args(["-std=c99", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-unused-parameter", "-O2", "-I"])
        .arg(&dir)
        .arg(format!("-DPTG_BUILD_TAG=\"{}\"", mode.tag()))
        .arg(dir.join("harness.c"))
        .arg("-o")
        .arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!(
            "gcc ping_telnet_guard ({}) failed: {}",
            mode.tag(),
            String::from_utf8_lossy(&st.stderr)
        ));
    }
    Ok(exe)
}

fn exe(mode: PtgMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; 9] = [
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
    ];
    S[mode.index()].get_or_init(|| build_exe(mode)).as_ref().map_err(|e| e.clone())
}

fn render_script(case: &PtgCase) -> String {
    let mut s = String::new();
    for i in &case.inputs {
        match i.kind {
            0 => s.push_str(&format!("P {} {} {}\n", i.a, i.b, i.c & 1)),
            1 => s.push_str(&format!("A {}\n", i.a)),
            2 => s.push_str(&format!("T {} {}\n", i.a, i.b)),
            _ => s.push_str(&format!("G {} {} {}\n", i.a, i.b, i.c & 1)),
        }
    }
    s
}

fn run_script(exe: &Path, mode: PtgMut, script: &str) -> Result<Vec<u8>, String> {
    use std::io::Write as _;
    let mut child = Command::new(exe)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| format!("spawn ping_telnet_guard harness: {e}"))?;
    child
        .stdin
        .as_mut()
        .ok_or("no stdin")?
        .write_all(script.as_bytes())
        .map_err(|e| format!("write ping_telnet_guard harness: {e}"))?;
    let out = child
        .wait_with_output()
        .map_err(|e| format!("wait ping_telnet_guard harness: {e}"))?;
    if !out.status.success() {
        return Err(format!(
            "ping_telnet_guard harness exit {:?}: {}",
            out.status.code(),
            String::from_utf8_lossy(&out.stderr)
        ));
    }
    let first = out.stdout.split(|&b| b == b'\n').next().unwrap_or(b"");
    let expect = format!("Z {}", mode.tag());
    if first != expect.as_bytes() {
        return Err(format!(
            "stale harness build: got {:?}, expected {expect}",
            String::from_utf8_lossy(first)
        ));
    }
    Ok(out.stdout)
}

/// One executed case: the observed (or reference) outputs.
#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct PtgRec {
    pub kind: u8,
    /// Kind 0: ping mode / serial requested / block / refusal / exit.
    pub mode: i32,
    pub serial_req: i32,
    pub block: i32,
    pub reason: i32,
    pub exit: i32,
    /// Kind 1: ping argv scan.
    pub host: Option<String>,
    pub port_opt: Option<String>,
    pub flags: i32,
    pub count: i64,
    pub interval: i64,
    /// Kind 2: telnet parse + transport.
    pub tel_port: Option<String>,
    pub serial: i32,
    pub help: i32,
    pub error: i32,
    pub bad: Option<String>,
    pub prefer: i32,
    pub refuse: i32,
    pub env_forces: i32,
    /// Kind 3: ping target.
    pub is_ipv4: i32,
    pub build_rc: i32,
    pub target: Option<String>,
    pub chip_rc: i32,
    pub chip_ip: [u8; 4],
    pub chip_port: u32,
}

fn hex_decode(s: &str) -> Option<String> {
    if s == "-" {
        None
    } else if s == "00" {
        Some(String::new())
    } else {
        let b: Vec<u8> = (0..s.len() / 2)
            .map(|i| u8::from_str_radix(&s[2 * i..2 * i + 2], 16).unwrap_or(0))
            .collect();
        Some(String::from_utf8_lossy(&b).to_string())
    }
}

pub fn parse_output(text: &str) -> Result<Vec<PtgRec>, String> {
    let mut out: Vec<PtgRec> = Vec::new();
    let bad = |line: &str| format!("bad harness line {line:?}");
    for line in text.lines() {
        if line.starts_with("Z ") || line.is_empty() {
            continue;
        }
        let mut it = line.splitn(2, ' ');
        let tag = it.next().unwrap_or("");
        let rest = it.next().unwrap_or("");
        match tag {
            "X" => out.push(PtgRec {
                kind: rest.trim().parse().map_err(|_| bad(line))?,
                ..Default::default()
            }),
            "E" if line.starts_with("E bad") => return Err(bad(line)),
            _ => {
                let cur = out.last_mut().ok_or_else(|| bad(line))?;
                let num = |s: &str| s.trim().parse::<i32>().map_err(|_| bad(line));
                match (cur.kind, tag) {
                    (0, "M") => cur.mode = num(rest)?,
                    (0, "S") => cur.serial_req = num(rest)?,
                    (0, "B") => cur.block = num(rest)?,
                    (0, "R") => cur.reason = num(rest)?,
                    (0, "E") => cur.exit = num(rest)?,
                    (1, "E") => cur.exit = num(rest)?,
                    (1, "H") => cur.host = hex_decode(rest.trim()),
                    (1, "F") => cur.flags = num(rest)?,
                    (1, "C") => cur.count = rest.trim().parse().map_err(|_| bad(line))?,
                    (1, "I") => cur.interval = rest.trim().parse().map_err(|_| bad(line))?,
                    (1, "p") => cur.port_opt = hex_decode(rest.trim()),
                    (2, "H") => cur.host = hex_decode(rest.trim()),
                    (2, "P") => cur.tel_port = hex_decode(rest.trim()),
                    (2, "s") => cur.serial = num(rest)?,
                    (2, "h") => cur.help = num(rest)?,
                    (2, "e") => cur.error = num(rest)?,
                    (2, "b") => cur.bad = hex_decode(rest.trim()),
                    (2, "f") => cur.prefer = num(rest)?,
                    (2, "r") => cur.refuse = num(rest)?,
                    (2, "v") => cur.env_forces = num(rest)?,
                    (2, "E") => cur.exit = num(rest)?,
                    (3, "V") => cur.is_ipv4 = num(rest)?,
                    (3, "B") => cur.build_rc = num(rest)?,
                    (3, "T") => cur.target = hex_decode(rest.trim()),
                    (3, "C") => cur.chip_rc = num(rest)?,
                    (3, "i") => {
                        let s = rest.trim();
                        for k in 0..4 {
                            cur.chip_ip[k] =
                                u8::from_str_radix(&s[2 * k..2 * k + 2], 16).unwrap_or(0);
                        }
                    }
                    (3, "p") => cur.chip_port = rest.trim().parse().map_err(|_| bad(line))?,
                    _ => return Err(bad(line)),
                }
            }
        }
    }
    Ok(out)
}

// ---- the reference specification (independent Rust transcription) ----

const MODE_GATEWAY: i32 = 0;
const MODE_ICMP: i32 = 1;
const MODE_CHIP: i32 = 2;
const MODE_ERR_USAGE: i32 = -1;
const MODE_ERR_CHIP_ICMP: i32 = -2;
const SERIAL_OK: i32 = 0;
const SERIAL_HELD: i32 = 1;
const SERIAL_CHIP: i32 = 2;

fn ref_ping_mode(flags: u8, backend: u8, held: bool) -> (i32, i32, i32, i32, i32) {
    let force_icmp = flags & 1 != 0;
    let force_tcp = flags & 2 != 0;
    let explicit_port = flags & 4 != 0;
    let is_ip = flags & 8 != 0;
    let netd = flags & 16 != 0;
    let chip = flags & 32 != 0;
    let serial = (flags & 64 != 0) || backend == 1;
    let mode = if force_icmp && (force_tcp || serial) {
        MODE_ERR_USAGE
    } else if force_icmp {
        MODE_ICMP
    } else if serial {
        MODE_GATEWAY
    } else if explicit_port || force_tcp {
        if is_ip && chip { MODE_CHIP } else { MODE_GATEWAY }
    } else if !is_ip {
        MODE_GATEWAY
    } else if netd {
        MODE_ICMP
    } else if chip {
        MODE_ERR_CHIP_ICMP
    } else {
        MODE_GATEWAY
    };
    let block = if serial {
        SERIAL_OK
    } else if held {
        SERIAL_HELD
    } else if chip {
        SERIAL_CHIP
    } else {
        SERIAL_OK
    };
    let (reason, exit) = if mode == MODE_ERR_USAGE {
        (0, 2)
    } else if mode == MODE_ERR_CHIP_ICMP {
        (MODE_ERR_CHIP_ICMP, 2)
    } else if mode == MODE_GATEWAY && block != SERIAL_OK {
        (block, 2)
    } else {
        (0, 0)
    };
    (mode, serial as i32, block, reason, exit)
}

fn ref_ping_argv(tokens: &[&str]) -> (i32, Option<String>, i32, i64, i64, Option<String>) {
    let (mut host, mut port_opt) = (None::<String>, None::<String>);
    let (mut count, mut interval) = (4i64, 60i64);
    let (mut icmp, mut tcp, mut serial, mut exit) = (0i32, 0i32, 0i32, 0i32);
    let mut i = 0;
    while i < tokens.len() && exit == 0 {
        let s = tokens[i];
        if s == "-c" && i + 1 < tokens.len() {
            count = tokens[i + 1].parse().unwrap_or(0);
            i += 1;
        } else if s == "-p" && i + 1 < tokens.len() {
            port_opt = Some(tokens[i + 1].to_string());
            i += 1;
        } else if s == "-i" && i + 1 < tokens.len() {
            interval = tokens[i + 1].parse().unwrap_or(0);
            i += 1;
        } else if s == "-I" {
            icmp = 1;
        } else if s == "-T" {
            tcp = 1;
        } else if s == "-S" {
            serial = 1;
        } else if s.starts_with('-') && s.len() > 1 {
            exit = 2;
        } else if host.is_none() {
            host = Some(s.to_string());
        } else {
            exit = 2;
        }
        i += 1;
    }
    if exit == 0 && host.is_none() {
        exit = 2;
    }
    if exit == 0 && !(1..=1000).contains(&count) || exit == 0 && !(0..=600).contains(&interval) {
        exit = 2;
    }
    (exit, host, icmp | tcp << 1 | serial << 2, count, interval, port_opt)
}

fn ref_telnet(tokens: &[&str], backend: u8) -> PtgRec {
    let (mut host, mut port, mut bad) =
        (None::<String>, None::<String>, None::<String>);
    let (mut serial, mut help, mut error) = (0i32, 0i32, 0i32);
    let mut end = false;
    for s in tokens {
        if !end && s.starts_with('-') && s.len() > 1 {
            if *s == "--" {
                end = true;
            } else if *s == "-h" || *s == "--help" {
                help = 1;
                break;
            } else if *s == "-s" || *s == "--serial" {
                serial = 1;
            } else {
                error = 1;
                bad = Some(s.to_string());
                break;
            }
        } else if host.is_none() {
            host = Some(s.to_string());
        } else if port.is_none() {
            port = Some(s.to_string());
        } else {
            error = 2;
            bad = Some(s.to_string());
            break;
        }
    }
    let refuse = (serial == 0) as i32;
    let env_forces = (backend == 1) as i32;
    let exit = if help == 1 {
        0
    } else if error != 0 || host.is_none() {
        2
    } else if refuse == 1 && env_forces == 1 {
        3
    } else {
        99
    };
    PtgRec {
        kind: 2,
        host,
        tel_port: port,
        serial,
        help,
        error,
        bad,
        prefer: 1,
        refuse,
        env_forces,
        exit,
        ..Default::default()
    }
}

fn ref_is_ipv4(s: &str) -> bool {
    let b = s.as_bytes();
    let mut i = 0usize;
    if b.is_empty() {
        return false;
    }
    for g in 0..4 {
        if i >= b.len() || !b[i].is_ascii_digit() {
            return false;
        }
        let (mut v, mut digits) = (0u32, 0u32);
        while i < b.len() && b[i].is_ascii_digit() {
            v = v * 10 + (b[i] - b'0') as u32;
            if v > 255 {
                return false;
            }
            digits += 1;
            i += 1;
        }
        if digits == 0 || digits > 3 {
            return false;
        }
        if g < 3 {
            if i >= b.len() || b[i] != b'.' {
                return false;
            }
            i += 1;
        }
    }
    i == b.len()
}

fn ref_host_is_ipv4(host: &str, port_opt: Option<&str>) -> bool {
    if port_opt.is_some() {
        return ref_is_ipv4(host);
    }
    match host.rfind(':') {
        None => ref_is_ipv4(host),
        Some(c) => {
            let n = c;
            if n == 0 || n >= 64 {
                return false;
            }
            ref_is_ipv4(&host[..n])
        }
    }
}

/// C `strtol` whole-string port parse as `ping_build_target` uses it.
fn ref_strtol_port(s: &str) -> Option<i64> {
    let b = s.as_bytes();
    let mut i = 0usize;
    while i < b.len() && (b[i] as char).is_whitespace() {
        i += 1;
    }
    let (mut neg, mut v, mut any) = (false, 0i64, false);
    if i < b.len() && (b[i] == b'+' || b[i] == b'-') {
        neg = b[i] == b'-';
        i += 1;
    }
    while i < b.len() && b[i].is_ascii_digit() {
        v = v * 10 + (b[i] - b'0') as i64;
        any = true;
        i += 1;
    }
    if !any || i != b.len() {
        return None;
    }
    Some(if neg { -v } else { v })
}

fn ref_build_target(host: &str, port_opt: Option<&str>, force_tcp: bool) -> (i32, Option<String>) {
    if host.is_empty() {
        return (-1, None);
    }
    let (hlen, mut port, mut have_port) = match host.rfind(':') {
        Some(c) => {
            if c + 1 == host.len() || port_opt.is_some() {
                return (-1, None);
            }
            match ref_strtol_port(&host[c + 1..]) {
                Some(p) if (1..=65535).contains(&p) => (c, p, true),
                _ => return (-1, None),
            }
        }
        None => match port_opt {
            Some(p) => match ref_strtol_port(p) {
                Some(v) if (1..=65535).contains(&v) => (host.len(), v, true),
                _ => return (-1, None),
            },
            None => (host.len(), 0, false),
        },
    };
    if hlen == 0 || hlen >= 64 {
        return (-1, None);
    }
    let h = &host[..hlen];
    if h.bytes().any(|c| c <= b' ' || c == 0x7F) {
        return (-1, None);
    }
    if !have_port {
        if !force_tcp {
            return if hlen + 1 > 80 { (-1, None) } else { (0, Some(h.to_string())) };
        }
        port = 80;
        have_port = true;
    }
    let out = format!("{h}:{port}");
    if hlen + 1 + port.to_string().len() + 1 > 80 {
        return (-1, None);
    }
    let _ = have_port;
    (0, Some(out))
}

fn ref_parse_chip_target(spec: &str) -> (i32, [u8; 4], u32) {
    let b = spec.as_bytes();
    let mut i = 0usize;
    let mut ip = [0u8; 4];
    for g in 0..4 {
        let (mut v, mut digits) = (0u32, 0u32);
        while i < b.len() && b[i].is_ascii_digit() {
            v = v * 10 + (b[i] - b'0') as u32;
            digits += 1;
            i += 1;
            if digits > 3 || v > 255 {
                return (-1, ip, 0);
            }
        }
        if digits == 0 {
            return (-1, ip, 0);
        }
        ip[g] = v as u8;
        if g < 3 {
            if i >= b.len() || b[i] != b'.' {
                return (-1, ip, 0);
            }
            i += 1;
        }
    }
    if i >= b.len() || b[i] != b':' {
        return (-1, ip, 0);
    }
    i += 1;
    if i >= b.len() || !(b'1'..=b'9').contains(&b[i]) {
        return (-1, ip, 0);
    }
    let mut v = 0u32;
    while i < b.len() && b[i].is_ascii_digit() {
        v = v * 10 + (b[i] - b'0') as u32;
        i += 1;
        if v > 65535 {
            return (-1, ip, 0);
        }
    }
    if i != b.len() {
        return (-1, ip, 0);
    }
    (0, ip, v)
}

/// The pinned contracts, transcribed for every generated input.
pub fn ref_replay(case: &PtgCase) -> Vec<PtgRec> {
    case.inputs
        .iter()
        .map(|i| {
            let mut r = PtgRec { kind: i.kind, ..Default::default() };
            match i.kind {
                0 => {
                    let (mode, serial, block, reason, exit) =
                        ref_ping_mode(i.a, i.b, i.c & 1 != 0);
                    r.mode = mode;
                    r.serial_req = serial;
                    r.block = block;
                    r.reason = reason;
                    r.exit = exit;
                }
                1 => {
                    let (exit, host, flags, count, interval, port_opt) =
                        ref_ping_argv(ping_argv_pool()[i.a as usize]);
                    r.exit = exit;
                    r.host = host;
                    r.flags = flags;
                    r.count = count;
                    r.interval = interval;
                    r.port_opt = port_opt;
                }
                2 => {
                    r = ref_telnet(telnet_argv_pool()[i.a as usize], i.b);
                }
                _ => {
                    let host = ping_host_pool()[i.a as usize];
                    let port_opt = if i.b == 0 {
                        None
                    } else {
                        Some(ping_port_pool()[(i.b - 1) as usize])
                    };
                    r.is_ipv4 = ref_host_is_ipv4(host, port_opt) as i32;
                    let (rc, target) = ref_build_target(host, port_opt, i.c & 1 != 0);
                    r.build_rc = rc;
                    r.target = target.clone();
                    if let Some(t) = target {
                        let (crc, ip, port) = ref_parse_chip_target(&t);
                        r.chip_rc = crc;
                        r.chip_ip = ip;
                        r.chip_port = port;
                    } else {
                        r.chip_rc = -1;
                    }
                }
            }
            r
        })
        .collect()
}

#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct PtgChecks {
    pub ping_pick: bool,
    pub ping_serial: bool,
    pub tel_parse: bool,
    pub tel_guard: bool,
    pub tel_env: bool,
    pub ping_target: bool,
    pub ping_argv: bool,
    pub pin: bool,
    pub replay: bool,
}

#[derive(Clone, Debug, Serialize)]
pub struct PtgRun {
    pub checks: PtgChecks,
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub inputs: usize,
    pub records: usize,
    #[serde(skip)]
    pub dut: Vec<PtgRec>,
    #[serde(skip)]
    pub refs: Vec<PtgRec>,
}

fn compute_checks(dut: &[PtgRec], refs: &[PtgRec], replay: bool) -> PtgChecks {
    let mut c = PtgChecks {
        replay,
        pin: pins_ok(),
        ..Default::default()
    };
    if dut.len() != refs.len() {
        return c;
    }
    c.ping_pick = true;
    c.ping_serial = true;
    c.tel_parse = true;
    c.tel_guard = true;
    c.tel_env = true;
    c.ping_target = true;
    c.ping_argv = true;
    for (d, r) in dut.iter().zip(refs.iter()) {
        if d.kind != r.kind {
            c.ping_pick = false;
            c.ping_serial = false;
            c.tel_parse = false;
            c.tel_guard = false;
            c.tel_env = false;
            c.ping_target = false;
            c.ping_argv = false;
            continue;
        }
        match d.kind {
            0 => {
                if d.mode != r.mode || d.serial_req != r.serial_req {
                    c.ping_pick = false;
                }
                if d.block != r.block || d.reason != r.reason || d.exit != r.exit {
                    c.ping_serial = false;
                }
            }
            1 => {
                if d.exit != r.exit
                    || d.host != r.host
                    || d.flags != r.flags
                    || d.count != r.count
                    || d.interval != r.interval
                    || d.port_opt != r.port_opt
                {
                    c.ping_argv = false;
                }
            }
            2 => {
                if d.host != r.host
                    || d.tel_port != r.tel_port
                    || d.serial != r.serial
                    || d.help != r.help
                    || d.error != r.error
                    || d.bad != r.bad
                {
                    c.tel_parse = false;
                }
                if d.prefer != r.prefer || d.refuse != r.refuse {
                    c.tel_guard = false;
                }
                if d.env_forces != r.env_forces || d.exit != r.exit {
                    c.tel_env = false;
                }
            }
            _ => {
                if d.is_ipv4 != r.is_ipv4
                    || d.build_rc != r.build_rc
                    || d.target != r.target
                    || d.chip_rc != r.chip_rc
                    || d.chip_ip != r.chip_ip
                    || d.chip_port != r.chip_port
                {
                    c.ping_target = false;
                }
            }
        }
    }
    c
}

/// Differential run: the pinned A2-1249/A2-1253 code against the reference.
pub fn run_ptg(case: &PtgCase, mode: PtgMut) -> Result<PtgRun, String> {
    if !case.in_support() {
        return Err("ping_telnet_guard case out of support".into());
    }
    let exe = exe(mode)?;
    let script = render_script(case);
    let out1 = run_script(exe, mode, &script)?;
    let out2 = run_script(exe, mode, &script)?;
    let replay = out1 == out2;
    let text = String::from_utf8_lossy(&out1);
    let dut = parse_output(&text)?;
    let refs = ref_replay(case);
    let checks = compute_checks(&dut, &refs, replay);
    let order: [(&str, bool); 9] = [
        ("ping_pick", checks.ping_pick),
        ("ping_serial", checks.ping_serial),
        ("tel_parse", checks.tel_parse),
        ("tel_guard", checks.tel_guard),
        ("tel_env", checks.tel_env),
        ("ping_target", checks.ping_target),
        ("ping_argv", checks.ping_argv),
        ("pin", checks.pin),
        ("replay", checks.replay),
    ];
    let sig = order.iter().find(|(_, ok)| !*ok).map(|(n, _)| format!("ptg:{n}"));
    Ok(PtgRun {
        checks,
        passed: sig.is_none(),
        failure_signature: sig,
        inputs: case.inputs.len(),
        records: dut.len(),
        dut,
        refs,
    })
}

/// A field-by-field mismatch report (test failures and evidence).
pub fn diff_report(case: &PtgCase) -> Result<String, String> {
    let run = run_ptg(case, PtgMut::Clean)?;
    let mut rep = String::new();
    if run.dut.len() != run.refs.len() {
        rep.push_str(&format!("records: {} vs {}\n", run.dut.len(), run.refs.len()));
    }
    for (i, (d, r)) in run.dut.iter().zip(run.refs.iter()).enumerate() {
        if d != r {
            rep.push_str(&format!("rec[{i}] C {d:?}\n     ref {r:?}\n"));
        }
        if rep.len() > 8000 {
            rep.push_str("... (truncated)\n");
            break;
        }
    }
    if rep.is_empty() {
        rep.push_str("no differences\n");
    }
    Ok(rep)
}

/// `find_failure` adapter: `mutate = true` selects the primary mutation
/// (the chip-ICMP refusal demoted to a silent gateway trip).
pub fn run_ptg_clean(case: &PtgCase, mutate: bool) -> Result<PtgRun, String> {
    run_ptg(case, if mutate { PtgMut::PickChipIcmpGateway } else { PtgMut::Clean })
}

/// The maximum inputs the case model allows (kept here for the runner).
pub const PTG_CAP: usize = PTG_MAX_INPUTS;

/// All non-clean mutations, for the mutation-kill evidence test.
pub const PTG_MUTATIONS: [PtgMut; 8] = [
    PtgMut::SerialChipIgnored,
    PtgMut::PickChipIcmpGateway,
    PtgMut::SerialReqNotGateway,
    PtgMut::TelRefuseOff,
    PtgMut::TelEnvIgnored,
    PtgMut::TelHelpNoReturn,
    PtgMut::PingBuildNo80,
    PtgMut::PingIpv4Loose,
];

#[cfg(test)]
mod tests {
    use super::*;

    fn witness(kind: u8, a: u8, b: u8, c: u8) -> PtgCase {
        PtgCase {
            inputs: vec![crate::case::PtgInput { kind, a, b, c, d: 0 }],
        }
    }

    #[test]
    fn clean_pins_pass_on_witnesses() {
        for (k, a, b, c) in [
            (0u8, 40u8, 0u8, 0u8),  // bare IPv4 + chip, no netd: ERR_CHIP_ICMP
            (0, 32, 0, 0),          // gateway + chip: SERIAL_CHIP block
            (0, 32, 0, 1),          // gateway + held line: SERIAL_HELD
            (0, 96, 0, 1),          // -S overrides both blocks
            (0, 8, 1, 0),           // backend=netd: serial requested for ping
            (2, 0, 0, 0),           // telnet --help: exit 0, nothing opened
            (2, 2, 1, 0),           // telnet host + env netd: exit 3
            (2, 3, 1, 0),           // --serial + env netd: proceeds
            (3, 0, 0, 1),           // -T appends :80
            (3, 6, 0, 0),           // 256.1.1.1 is not an IPv4
        ] {
            let case = witness(k, a, b, c);
            let run = run_ptg(&case, PtgMut::Clean).expect("clean run");
            assert!(run.passed, "kind{k} a{a} b{b} c{c}: {}", diff_report(&case).unwrap());
        }
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        // One witness case carrying a tripwire for every mutation.
        let case = PtgCase {
            inputs: vec![
                crate::case::PtgInput { kind: 0, a: 40, b: 0, c: 0, d: 0 },
                crate::case::PtgInput { kind: 0, a: 32, b: 0, c: 0, d: 0 },
                crate::case::PtgInput { kind: 0, a: 32, b: 0, c: 1, d: 0 },
                crate::case::PtgInput { kind: 0, a: 104, b: 0, c: 0, d: 0 },
                crate::case::PtgInput { kind: 2, a: 2, b: 0, c: 0, d: 0 },
                crate::case::PtgInput { kind: 2, a: 2, b: 1, c: 0, d: 0 },
                crate::case::PtgInput { kind: 2, a: 1, b: 0, c: 0, d: 0 },
                crate::case::PtgInput { kind: 3, a: 0, b: 0, c: 1, d: 0 },
                crate::case::PtgInput { kind: 3, a: 6, b: 0, c: 0, d: 0 },
            ],
        };
        let clean = run_ptg(&case, PtgMut::Clean).expect("clean run");
        assert!(clean.passed, "{}", diff_report(&case).unwrap());
        let mut sigs = std::collections::BTreeSet::new();
        for m in PTG_MUTATIONS {
            let run = run_ptg(&case, m).expect("mutant run");
            assert!(!run.passed, "{m:?} survived");
            if let Some(s) = &run.failure_signature {
                sigs.insert(s.clone());
            }
        }
        assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
    }
}


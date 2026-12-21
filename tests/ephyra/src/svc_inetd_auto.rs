//! ROCK Slice 33 `svc_inetd_auto` (A2-1259): the A2-1246 P6.14 contracts,
//! differential against an independent Rust reference model and the read-only
//! `a2-1246` tree.
//!
//! The harness host-compiles the **guest branch** of the pinned
//! `apps/maux/service.c` (plus the real `rc_conf.h` and `inetd_conf.h`) with
//! only the maux launch/poll primitives shimmed, so the exact code shipped on
//! the 6502 runs on the host:
//!
//! * the `ENABLE_INETD=AUTO` boot rule in `cmd_boot` -- a machine with
//!   `>= SVC_INETD_AUTO_BANKS` probed banks and a socket chip starts inetd
//!   even when the runlevel would leave it off, unless `ENABLE_INETD=NO` is
//!   explicit or `/boot/cmdline` carries `noinetd`, and never twice;
//! * the boot-time chip probe `svc_boot_chip()` (`ksock_listen(49153)` then
//!   `close`), whose port must be a real non-zero one because the W5100
//!   driver's `ls_listen` rejects 0 with `SKE_INVAL` -- the guard is
//!   transcribed from `os/maux/direct/drv/w5100.s` (and the pin is checked
//!   against the real file);
//! * the `build_argv` service contract: `service inetd` passes **no**
//!   service-name marker (`argv[1] == 0`), the bug A2-1246 fixed;
//! * `inetd_conf.h` masking every byte with `0x7F` and ending lines on a
//!   masked CR or LF (CRLF is one line end), so an echo-written Apple II
//!   file parses.
//!
//! Checks: `conf` (the inetd.conf parse verdict and table), `probe` (the
//! boot probe, the port-0 listen and the direct probe-port listen), `argv`
//! (the per-service argv table), `boot` (the effective runlevel and the
//! exact spawn sequence) and `replay` (two byte-identical runs). A `driver`
//! pin reads the real `w5100.s` guard so the transcription cannot drift.
//!
//! Named mutations patch the pinned source copies: `AutoBankFloor` (8 -> 7),
//! `AutoOptOut` (the `noinetd` term dropped), `AutoExplicitNo` (the
//! `exp_inetd != 0` term dropped), `ArgvNameMarker` (the fixed bug
//! re-introduced), `ProbeZero` (the probe port 0), `CrNotLine` (CR stops
//! ending a line), `HighBitMask` (the `& 0x7F` dropped), `StoreUnmasked`
//! (the line stored unmasked), `GuardDropped` (the driver port-0 guard
//! removed) and `ChipAlways` (the driver ignores chip presence).

use crate::case::{SiaCase, SIA_MAX_INPUTS};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::OnceLock;

/// The A2-1246 auto-start bank floor and probe port (pinned constants).
pub const SIA_AUTO_BANKS: u32 = 8;
pub const SIA_PROBE_PORT: u32 = 49153;
pub const SIA_HTTPD_PORT: u32 = 80;
pub const SIA_GOPHERD_PORT: u32 = 70;
pub const SIA_TIMESYNC_DEFAULT: &str = "127.0.0.1:37";
/// Linux errno values the schema reports (the harness is a Linux child).
pub const SIA_EINVAL: i32 = 22;
pub const SIA_ENODEV: i32 = 19;
/// The driver handle the W5100 transcription hands back.
const SIA_FAKE_FD: i32 = 7;

const SERVICE_NAMES: [&str; 8] = [
    "vidmode", "dmesg", "timesync", "inetd", "crond", "netd", "httpd", "gopherd",
];

/// The four read-only A2-1246 marker files the slice refuses to test without
/// (a stale tree would silently pin the pre-A2-1246 behaviour).
const SIA_MARKERS: [(&str, &str); 3] = [
    ("apps/maux/service.c", "SVC_INETD_PROBE_PORT"),
    ("apps/maux/inetd_conf.h", "0x7Fu"),
    ("apps/maux/rc_conf.h", "ENABLE_INETD=AUTO"),
];

/// Resolve the read-only A2-1246 revision tree (`$A2_SIA_TREE`, the sibling
/// `a2-1246` worktree, then this repo once A2-1246 is merged). Errors when no
/// candidate carries the A2-1246 markers.
const SIA_SERVICE_SHA: &str = "093ac8958f44566e6b07c364e46f176b6ba8a42b3e9c47ecd74b73320259bda9";
const SIA_INETD_CONF_SHA: &str = "719b7710d74fc5b805488e787e4f31ed636f39459641d19c7958e182da89a34b";
const SIA_RC_CONF_SHA: &str = "cc58fe42dba3169f77b311a01c54ca53d08ac403dac673c4e24c7dd9f0f93927";
const SIA_W5100_SHA: &str = "10cccc12b41d217d98fb0fcbd7cf696f5ecb3309ec890b76c64e272b26e35048";
const SIA_KSOCK_SHA: &str = "5731c938f11ca6511599dad245bdff40b9459b44070dd239771c01aa5511d883";
pub fn sia_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_per_file(Some("A2_SIA_TREE"), &["a2-1246"], &[crate::pin_tree::PinFile { rel: "apps/maux/service.c", sha: SIA_SERVICE_SHA }, crate::pin_tree::PinFile { rel: "apps/maux/inetd_conf.h", sha: SIA_INETD_CONF_SHA }, crate::pin_tree::PinFile { rel: "apps/maux/rc_conf.h", sha: SIA_RC_CONF_SHA }, crate::pin_tree::PinFile { rel: "os/maux/direct/drv/w5100.s", sha: SIA_W5100_SHA }, crate::pin_tree::PinFile { rel: "sdk/maux/include/ksock.h", sha: SIA_KSOCK_SHA }])
}

fn sia_markers_ok(p: &Path) -> bool {
    SIA_MARKERS.iter().all(|(f, needle)| {
        std::fs::read_to_string(p.join(f))
            .map(|t| t.contains(needle))
            .unwrap_or(false)
    })
}

/// The W5100 `ls_listen` port-0 guard is really in the pinned driver.
pub fn sia_driver_pin(tree: &Path) -> bool {
    std::fs::read_to_string(tree.join("os/maux/direct/drv/w5100.s"))
        .map(|t| {
            t.contains("ls_listen:")
                && t.contains("lda SK_LPORT")
                && t.contains("ora SK_LPORT+1")
                && t.contains("beq @inval")
        })
        .unwrap_or(false)
}

fn driver_pin() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| sia_tree().map(|t| sia_driver_pin(&t)).unwrap_or(false))
}

/// `/etc/rc.conf` pool (boot runlevel, every `ENABLE_*` decision, VIDMODE).
pub fn conf_pool() -> &'static [&'static str] {
    &[
        "",
        "DEFAULT_RUNLEVEL=1\n",
        "DEFAULT_RUNLEVEL=2\n",
        "DEFAULT_RUNLEVEL=3\n",
        "DEFAULT_RUNLEVEL=2\nENABLE_INETD=AUTO\n",
        "DEFAULT_RUNLEVEL=2\nENABLE_INETD=YES\n",
        "DEFAULT_RUNLEVEL=2\nENABLE_INETD=NO\n",
        "DEFAULT_RUNLEVEL=3\nENABLE_INETD=NO\n",
        "DEFAULT_RUNLEVEL=1\nENABLE_INETD=AUTO\nVIDMODE=40\nENABLE_HTTPD=YES\n",
        "DEFAULT_RUNLEVEL=3\nENABLE_INETD=auto\nENABLE_INETD=AUTO\n",
        "DEFAULT_RUNLEVEL=1\nVIDMODE=\nENABLE_DMESG=YES\nENABLE_INETD=YES\n",
        "RUNLEVEL=3\nENABLE_NETD=NO\nENABLE_INETD=AUTO\n",
    ]
}

/// `/boot/cmdline` pool (runlevel overrides and the `noinetd` opt-out).
pub fn cmdline_pool() -> &'static [&'static str] {
    &[
        "",
        "runlevel=1",
        "runlevel=2",
        "runlevel=3",
        "single",
        "noinetd",
        "single noinetd",
        "noinetd runlevel=3",
        "runlevel=9",
        "runlevel=2 single",
    ]
}

/// `/etc/inetd.conf` pool: LF, lone CR and CRLF files, high-bit files (an
/// Apple II echo writes every byte with bit 7 set) and every reject path.
pub fn iconf_pool() -> &'static [Vec<u8>] {
    static P: OnceLock<Vec<Vec<u8>>> = OnceLock::new();
    P.get_or_init(|| {
        fn hb(s: &str) -> Vec<u8> {
            s.bytes().map(|b| b | 0x80).collect()
        }
        vec![
            b"23 tcp /bin/telnetd\n".to_vec(),
            b"23 tcp /bin/msh\n7071 tcp /bin/echo INETD-RAW-OK\n".to_vec(),
            b"7071 tcp /bin/echo INETD-RAW-OK".to_vec(),
            hb("23 tcp /bin/msh\r7071 tcp /bin/echo OK\r"),
            hb("23 tcp /bin/msh\r\n7071 tcp /bin/echo OK\r\n"),
            b"23 tcp /bin/telnetd # the shell\r\n# comment\r7071 tcp /bin/echo hi\n".to_vec(),
            b"23 udp /bin/telnetd\n".to_vec(),
            b"23 tcp bin/telnetd\n".to_vec(),
            b"23 tcp /bin/a\n23 tcp /bin/b\n".to_vec(),
            b"0 tcp /bin/a\n".to_vec(),
            b"70000 tcp /bin/a\n".to_vec(),
            b"23 tcp /bin/a 1 2 3 4 5\n".to_vec(),
            b"1 tcp /a\n2 tcp /b\n3 tcp /c\n4 tcp /d\n5 tcp /e\n".to_vec(),
            b"23 tcp /bin/a aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\n".to_vec(),
            b"23 tcp /bin/a b c d e f g h i j k l m n o\n".to_vec(),
            {
                let mut v = b"23 tcp /bin/a ".to_vec();
                v.extend(std::iter::repeat(b'x').take(250));
                v.push(b'\n');
                v
            },
            hb("23 tcp /bin/telnetd # note\n"),
            b"23 tcp /bin/x p1\n80 tcp /bin/y p2\n8080 tcp /bin/z p3\n".to_vec(),
        ]
    })
}

const SIA_HARNESS: &str = include_str!("svc_inetd_auto/harness.c");
const SIA_MAUX_SHIM: &str = include_str!("svc_inetd_auto/maux_shim.h");
const SIA_KSTAT_SHIM: &str = include_str!("svc_inetd_auto/kstat_shim.h");
const SIA_W5100_MODEL: &str = include_str!("svc_inetd_auto/w5100_model.h");

/// One mutation of the device under test.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum SiaMut {
    Clean,
    /// `SVC_INETD_AUTO_BANKS` 8 -> 7.
    AutoBankFloor,
    /// `noinetd` is never found in the cmdline (the opt-out dropped).
    AutoOptOut,
    /// The `exp_inetd != 0` (explicit `ENABLE_INETD=NO`) term dropped.
    AutoExplicitNo,
    /// The service-name marker put back on `inetd`'s argv.
    ArgvNameMarker,
    /// The boot probe listens on port 0.
    ProbeZero,
    /// A masked CR no longer ends an inetd.conf line.
    CrNotLine,
    /// The `0x7F` mask dropped while scanning.
    HighBitMask,
    /// The line stored unmasked after the terminator test.
    StoreUnmasked,
    /// The W5100 driver accepts a port-0 listen.
    GuardDropped,
    /// The W5100 driver reports a chip when there is none.
    ChipAlways,
}

impl SiaMut {
    fn tag(self) -> &'static str {
        match self {
            SiaMut::Clean => "clean",
            SiaMut::AutoBankFloor => "auto-bank-floor",
            SiaMut::AutoOptOut => "auto-opt-out",
            SiaMut::AutoExplicitNo => "auto-explicit-no",
            SiaMut::ArgvNameMarker => "argv-name-marker",
            SiaMut::ProbeZero => "probe-zero",
            SiaMut::CrNotLine => "cr-not-line",
            SiaMut::HighBitMask => "high-bit-mask",
            SiaMut::StoreUnmasked => "store-unmasked",
            SiaMut::GuardDropped => "guard-dropped",
            SiaMut::ChipAlways => "chip-always",
        }
    }
    fn index(self) -> usize {
        match self {
            SiaMut::Clean => 0,
            SiaMut::AutoBankFloor => 1,
            SiaMut::AutoOptOut => 2,
            SiaMut::AutoExplicitNo => 3,
            SiaMut::ArgvNameMarker => 4,
            SiaMut::ProbeZero => 5,
            SiaMut::CrNotLine => 6,
            SiaMut::HighBitMask => 7,
            SiaMut::StoreUnmasked => 8,
            SiaMut::GuardDropped => 9,
            SiaMut::ChipAlways => 10,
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

fn mutate_w5100(mode: SiaMut) -> Result<String, String> {
    match mode {
        SiaMut::GuardDropped => patch(
            SIA_W5100_MODEL,
            "if (port == 0) {",
            "if (0) { /* A2-1259 mutation */",
            "GuardDropped",
        ),
        SiaMut::ChipAlways => patch(
            SIA_W5100_MODEL,
            "if (!w5_chip) {",
            "if (0) { /* A2-1259 mutation */",
            "ChipAlways",
        ),
        _ => Ok(SIA_W5100_MODEL.to_string()),
    }
}

fn build_dir(mode: SiaMut) -> PathBuf {
    crate::tmp::track_path(std::env::temp_dir().join(format!(
        "a2-ephyra-sia-{}-{}",
        std::process::id(),
        mode.tag()
    )))
}

fn build_exe(mode: SiaMut) -> Result<PathBuf, String> {
    let tree = sia_tree()?;
    let dir = build_dir(mode);
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let read = |rel: &str| -> Result<String, String> {
        let p = tree.join(rel);
        std::fs::read_to_string(&p).map_err(|e| format!("read {}: {e}", p.display()))
    };
    let mut service = read("apps/maux/service.c")?;
    let rc_conf = read("apps/maux/rc_conf.h")?;
    let mut inetd = read("apps/maux/inetd_conf.h")?;
    match mode {
        SiaMut::AutoBankFloor => {
            service = patch(&service, "SVC_INETD_AUTO_BANKS 8", "SVC_INETD_AUTO_BANKS 7", "AutoBankFloor")?;
        }
        SiaMut::AutoOptOut => {
            // Keep boot_word used: make it never find the opt-out word.
            service = patch(
                &service,
                "if ((size_t)(p - w) == wl && strncmp(w, word, wl) == 0)",
                "if (0 && (size_t)(p - w) == wl && strncmp(w, word, wl) == 0) /* A2-1259 mutation */",
                "AutoOptOut",
            )?;
        }
        SiaMut::AutoExplicitNo => {
            service = patch(&service, "c->exp_inetd != 0 &&", "1 &&", "AutoExplicitNo")?;
        }
        SiaMut::ArgvNameMarker => {
            service = patch(
                &service,
                "so argv[1] stays 0. */",
                "so argv[1] stays 0. */\n        av[ac++] = (char *)s->name; /* A2-1259 mutation */",
                "ArgvNameMarker",
            )?;
        }
        SiaMut::ProbeZero => {
            service = patch(&service, "SVC_INETD_PROBE_PORT 49153u", "SVC_INETD_PROBE_PORT 0u", "ProbeZero")?;
        }
        SiaMut::CrNotLine => {
            inetd = patch(&inetd, "if (ch == '\\n' || ch == '\\r')", "if (ch == '\\n' || 0)", "CrNotLine")?;
        }
        SiaMut::HighBitMask => {
            inetd = patch(
                &inetd,
                "            unsigned ch = (unsigned char)*p & 0x7Fu;\n            if (ch == '\\n' || ch == '\\r')\n                break;",
                "            unsigned ch = (unsigned char)*p;\n            if (ch == '\\n' || ch == '\\r')\n                break;",
                "HighBitMask",
            )?;
        }
        SiaMut::StoreUnmasked => {
            inetd = patch(&inetd, "line[len++] = (char)ch;", "line[len++] = (char)*p;", "StoreUnmasked")?;
        }
        _ => {}
    }
    std::fs::write(dir.join("service.c"), service).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("rc_conf.h"), rc_conf).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("inetd_conf.h"), inetd).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("maux.h"), SIA_MAUX_SHIM).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("kstat.h"), SIA_KSTAT_SHIM).map_err(|e| e.to_string())?;
    // Only ksock.h comes from the SDK include tree: adding the whole tree to
    // the search path would shadow glibc's sys/*.h with the maux ones.
    std::fs::write(dir.join("ksock.h"), read("sdk/maux/include/ksock.h")?)
        .map_err(|e| e.to_string())?;
    std::fs::write(dir.join("w5100.h"), mutate_w5100(mode)?).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("harness.c"), SIA_HARNESS).map_err(|e| e.to_string())?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("sia");
    let st = Command::new(&gcc)
        .args(["-std=c99", "-Wall", "-Wextra", "-Werror", "-O2", "-I"])
        .arg(&dir)
        .arg(format!("-DSIA_BUILD_TAG=\"{}\"", mode.tag()))
        .arg(dir.join("harness.c"))
        .arg("-o")
        .arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!(
            "gcc svc_inetd_auto ({}) failed: {}",
            mode.tag(),
            String::from_utf8_lossy(&st.stderr)
        ));
    }
    Ok(exe)
}

fn exe(mode: SiaMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; 11] = [
        OnceLock::new(),
        OnceLock::new(),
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

fn hex_field(b: &[u8]) -> String {
    if b.is_empty() {
        "00".to_string()
    } else {
        b.iter().map(|x| format!("{x:02x}")).collect()
    }
}

fn render_script(case: &SiaCase) -> String {
    let conf = conf_pool();
    let cmd = cmdline_pool();
    let ic = iconf_pool();
    let mut s = String::new();
    for i in &case.inputs {
        s.push_str(&format!(
            "C {} {} {} {} {}\n",
            i.banks,
            i.chip,
            hex_field(conf[i.conf as usize].as_bytes()),
            hex_field(cmd[i.cmdline as usize].as_bytes()),
            hex_field(&ic[i.iconf as usize])
        ));
    }
    s
}

fn run_script(exe: &Path, mode: SiaMut, script: &str) -> Result<Vec<u8>, String> {
    use std::io::Write as _;
    let mut child = Command::new(exe)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| format!("spawn svc_inetd_auto harness: {e}"))?;
    child
        .stdin
        .as_mut()
        .ok_or("no stdin")?
        .write_all(script.as_bytes())
        .map_err(|e| format!("write svc_inetd_auto harness: {e}"))?;
    let out = child
        .wait_with_output()
        .map_err(|e| format!("wait svc_inetd_auto harness: {e}"))?;
    if !out.status.success() {
        return Err(format!(
            "svc_inetd_auto harness exit {:?}: {}",
            out.status.code(),
            String::from_utf8_lossy(&out.stderr)
        ));
    }
    let first = out.stdout.split(|&b| b == b'\n').next().unwrap_or(b"");
    let expect = format!("K {}", mode.tag());
    if first != expect.as_bytes() {
        return Err(format!(
            "stale harness build: got {:?}, expected {expect}",
            String::from_utf8_lossy(first)
        ));
    }
    Ok(out.stdout)
}

/// One executed case: the observed (or reference) outputs.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct SiaRec {
    pub banks: u8,
    pub chip: u8,
    pub parse_rc: i32,
    pub level: u8,
    /// `D`: probe rc, armed port, closed.
    pub probe: (i32, u32, bool),
    /// `G`: `ksock_listen(0)` rc, errno, armed port, closed.
    pub p0: (i32, i32, u32, bool),
    /// `Q`: direct `ksock_listen(SVC_INETD_PROBE_PORT)` rc, errno, armed.
    pub q: (i32, i32, u32),
    /// `I`/`i`/`t`: parse rc, error text, parsed services.
    pub conf_rc: i32,
    pub conf_err: String,
    pub svcs: Vec<SiaSvc>,
    /// `B`/`S`: the boot spawn sequence (argv per spawn).
    pub boot: Vec<Vec<String>>,
    /// `A`: the argv table for every service name.
    pub argv: Vec<(String, Vec<String>)>,
    #[serde(skip)]
    pub parse_level: (),
}

impl Default for SiaRec {
    fn default() -> Self {
        SiaRec {
            banks: 0,
            chip: 0,
            parse_rc: 0,
            level: 0,
            probe: (0, 0, false),
            p0: (0, 0, 0, false),
            q: (0, 0, 0),
            conf_rc: 0,
            conf_err: String::new(),
            svcs: Vec::new(),
            boot: Vec::new(),
            argv: Vec::new(),
            parse_level: (),
        }
    }
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct SiaSvc {
    pub port: u32,
    pub prog: String,
    pub args: Vec<String>,
}

pub fn parse_output(text: &str) -> Result<Vec<SiaRec>, String> {
    let mut out: Vec<SiaRec> = Vec::new();
    for line in text.lines() {
        if line.starts_with("K ") || line.is_empty() {
            continue;
        }
        let tag = line.split(' ').next().unwrap_or("");
        match tag {
            "C" => {
                let f: Vec<&str> = line.split_whitespace().collect();
                if f.len() != 3 {
                    return Err(format!("bad harness header {line:?}"));
                }
                out.push(SiaRec {
                    banks: f[1].parse().map_err(|_| format!("bad banks {line:?}"))?,
                    chip: f[2].parse().map_err(|_| format!("bad chip {line:?}"))?,
                    ..Default::default()
                });
            }
            "R" | "L" | "D" | "G" | "Q" | "I" | "i" | "t" | "B" | "S" | "A" => {
                let cur = out.last_mut().ok_or_else(|| format!("{tag} before C"))?;
                match tag {
                    "R" => {
                        cur.parse_rc = line[2..].trim().parse().map_err(|_| format!("bad R {line:?}"))?;
                    }
                    "L" => {
                        cur.level = line[2..].trim().parse().map_err(|_| format!("bad L {line:?}"))?;
                    }
                    "D" => {
                        let f: Vec<&str> = line.split_whitespace().collect();
                        if f.len() != 5 {
                            return Err(format!("bad D {line:?}"));
                        }
                        cur.probe = (
                            f[1].parse().map_err(|_| format!("bad D rc {line:?}"))?,
                            f[2].parse().map_err(|_| format!("bad D port {line:?}"))?,
                            f[3] == "1",
                        );
                    }
                    "G" => {
                        let f: Vec<&str> = line.split_whitespace().collect();
                        if f.len() != 5 {
                            return Err(format!("bad G {line:?}"));
                        }
                        cur.p0 = (
                            f[1].parse().map_err(|_| format!("bad G rc {line:?}"))?,
                            f[2].parse().map_err(|_| format!("bad G errno {line:?}"))?,
                            f[3].parse().map_err(|_| format!("bad G port {line:?}"))?,
                            f[4] == "1",
                        );
                    }
                    "Q" => {
                        let f: Vec<&str> = line.split_whitespace().collect();
                        if f.len() != 4 {
                            return Err(format!("bad Q {line:?}"));
                        }
                        cur.q = (
                            f[1].parse().map_err(|_| format!("bad Q rc {line:?}"))?,
                            f[2].parse().map_err(|_| format!("bad Q errno {line:?}"))?,
                            f[3].parse().map_err(|_| format!("bad Q port {line:?}"))?,
                        );
                    }
                    "I" => {
                        let parts: Vec<&str> = line.splitn(3, ' ').collect();
                        if parts.len() < 2 {
                            return Err(format!("bad I {line:?}"));
                        }
                        cur.conf_rc = parts[1].parse().map_err(|_| format!("bad I rc {line:?}"))?;
                        let err = parts.get(2).copied().unwrap_or("-");
                        cur.conf_err = if err == "-" { String::new() } else { err.to_string() };
                    }
                    "i" => {}
                    "t" => {
                        // argv entries may be empty strings (VIDMODE=), so
                        // split on the single spaces the harness prints.
                        let rest = line.splitn(4, ' ').nth(3).ok_or_else(|| format!("bad t {line:?}"))?;
                        let mut it = rest.split(' ');
                        let nargs: usize = it.next().ok_or_else(|| format!("bad t {line:?}"))?
                            .parse().map_err(|_| format!("bad t nargs {line:?}"))?;
                        let args: Vec<String> = it.map(|s| s.to_string()).collect();
                        if args.len() != nargs {
                            return Err(format!("t arg count {line:?}"));
                        }
                        let head: Vec<&str> = line.splitn(4, ' ').collect();
                        cur.svcs.push(SiaSvc {
                            port: head[1].parse().map_err(|_| format!("bad t port {line:?}"))?,
                            prog: head[2].to_string(),
                            args,
                        });
                    }
                    "B" => {}
                    "S" => {
                        cur.boot.push(
                            line[2..].split(' ').map(|s| s.to_string()).collect(),
                        );
                    }
                    "A" => {
                        let mut it = line.splitn(3, ' ');
                        it.next();
                        let name = it.next().ok_or_else(|| format!("bad A {line:?}"))?;
                        let rest = it.next().ok_or_else(|| format!("bad A {line:?}"))?;
                        let mut nums = rest.split(' ');
                        let nargs: usize = nums.next().ok_or_else(|| format!("bad A {line:?}"))?
                            .parse().map_err(|_| format!("bad A nargs {line:?}"))?;
                        let args: Vec<String> = nums.map(|s| s.to_string()).collect();
                        if args.len() != nargs {
                            return Err(format!("A arg count {line:?}"));
                        }
                        cur.argv.push((name.to_string(), args));
                    }
                    _ => unreachable!(),
                }
            }
            "E" => return Err(format!("harness error {line:?}")),
            _ => {}
        }
    }
    Ok(out)
}

// ---- the reference specification ----

struct RefConf {
    vidmode: String,
    timesync_host: String,
    default_runlevel: u8,
    exp: [i32; 7],
}

fn ref_bool(v: &str) -> i32 {
    let v = v.to_ascii_lowercase();
    match v.as_str() {
        "yes" | "1" | "true" | "on" => 1,
        "no" | "0" | "false" | "off" => 0,
        _ => -1,
    }
}

fn trim_bytes(b: &[u8]) -> &[u8] {
    let mut s = b;
    while let Some((&c, rest)) = s.split_first() {
        if c == b' ' || c == b'\t' {
            s = rest;
        } else {
            break;
        }
    }
    while let Some((&c, rest)) = s.split_last() {
        if c == b' ' || c == b'\t' || c == b'\r' || c == b'\n' {
            s = rest;
        } else {
            break;
        }
    }
    s
}

/// The pool's rc.conf entries parse cleanly; this transcribes rc_conf_parse
/// for the fields the boot decision reads.
fn ref_conf(text: &[u8]) -> RefConf {
    let mut c = RefConf {
        vidmode: "80".into(),
        timesync_host: String::new(),
        default_runlevel: 2,
        exp: [-1; 7],
    };
    for raw in text.split(|&b| b == b'\n') {
        let mut line = raw.to_vec();
        if let Some(h) = line.iter().position(|&b| b == b'#') {
            line.truncate(h);
        }
        let line = trim_bytes(&line).to_vec();
        if line.is_empty() {
            continue;
        }
        let eq = line.iter().position(|&b| b == b'=').expect("pool line has =");
        let key = String::from_utf8_lossy(trim_bytes(&line[..eq])).to_ascii_lowercase();
        let mut val = trim_bytes(&line[eq + 1..]).to_vec();
        if val.len() >= 2
            && ((val[0] == b'"' && val[val.len() - 1] == b'"')
                || (val[0] == b'\'' && val[val.len() - 1] == b'\''))
        {
            val = val[1..val.len() - 1].to_vec();
        }
        let val = String::from_utf8_lossy(&val).to_string();
        match key.as_str() {
            "vidmode" => c.vidmode = val.clone(),
            "default_runlevel" | "runlevel" => {
                c.default_runlevel = val.as_bytes().first().copied().unwrap_or(b'2') - b'0';
            }
            "timesync_host" => c.timesync_host = val.clone(),
            k @ ("enable_dmesg" | "enable_timesync" | "enable_inetd" | "enable_crond"
            | "enable_netd" | "enable_httpd" | "enable_gopherd") => {
                let i = match k {
                    "enable_dmesg" => 0,
                    "enable_timesync" => 1,
                    "enable_inetd" => 2,
                    "enable_crond" => 3,
                    "enable_netd" => 4,
                    "enable_httpd" => 5,
                    _ => 6,
                };
                let b = ref_bool(&val);
                // A2-1246: AUTO keeps the unset sentinel (-1).
                c.exp[i] = if k == "enable_inetd" && b < 0 && val.eq_ignore_ascii_case("auto") {
                    -1
                } else {
                    b
                };
            }
            _ => {}
        }
    }
    c
}

fn ref_exp_for<'a>(c: &'a RefConf, name: &str) -> i32 {
    match name {
        "dmesg" => c.exp[0],
        "timesync" => c.exp[1],
        "inetd" => c.exp[2],
        "crond" => c.exp[3],
        "netd" => c.exp[4],
        "httpd" => c.exp[5],
        "gopherd" => c.exp[6],
        _ => -1,
    }
}

/// rc_parse_boot_runlevel over the pool's cmdline texts.
fn ref_level(c: &RefConf, cmdline: &[u8]) -> u8 {
    let text = String::from_utf8_lossy(cmdline);
    let mut level = c.default_runlevel;
    let mut found = false;
    for w in text.split(|ch: char| ch <= ' ') {
        if w.is_empty() {
            continue;
        }
        if w == "single" {
            level = 1;
            found = true;
        } else if let Some(v) = w.strip_prefix("runlevel=") {
            if v.len() != 1 || !matches!(v, "1" | "2" | "3") {
                return c.default_runlevel; // bad word: fall back to the default
            }
            level = v.as_bytes()[0] - b'0';
            found = true;
        }
    }
    if found {
        level
    } else {
        c.default_runlevel
    }
}

fn ref_noinetd(cmdline: &[u8]) -> bool {
    String::from_utf8_lossy(cmdline)
        .split(|ch: char| ch <= ' ')
        .any(|w| w == "noinetd")
}

fn ref_enabled(c: &RefConf, level: u8, name: &str) -> bool {
    let e = ref_exp_for(c, name);
    if e >= 0 {
        e == 1
    } else if name == "dmesg" {
        level >= 2
    } else {
        level >= 3
    }
}

fn ref_argv(name: &str, c: &RefConf) -> Vec<String> {
    let path = format!("/bin/{name}");
    match name {
        "vidmode" => vec![path, "vidmode".into(), c.vidmode.clone()],
        "timesync" => vec![
            path,
            "timesync".into(),
            if c.timesync_host.is_empty() {
                SIA_TIMESYNC_DEFAULT.into()
            } else {
                c.timesync_host.clone()
            },
        ],
        "httpd" => vec![path, "-p".into(), SIA_HTTPD_PORT.to_string()],
        "gopherd" => vec![path, "-p".into(), SIA_GOPHERD_PORT.to_string()],
        "netd" => vec![path, "-t".into()],
        "inetd" => vec![path],
        _ => vec![path, name.into()],
    }
}

fn ref_boot(c: &RefConf, level: u8, banks: u8, chip: bool, noinetd: bool) -> Vec<Vec<String>> {
    let mut out: Vec<Vec<String>> = Vec::new();
    for name in SERVICE_NAMES {
        let start = if name == "vidmode" {
            !c.vidmode.is_empty()
        } else {
            ref_enabled(c, level, name)
        };
        if !start {
            continue;
        }
        if name == "timesync" && c.timesync_host.is_empty() {
            continue; // no TIMESYNC_HOST: skipped, not spawned
        }
        out.push(ref_argv(name, c));
    }
    let auto = ref_exp_for(c, "inetd") != 0
        && !ref_enabled(c, level, "inetd")
        && !noinetd
        && (banks as u32) >= SIA_AUTO_BANKS
        && chip;
    if auto {
        out.push(ref_argv("inetd", c));
    }
    out
}

/// The inetd_conf.h parser, transcribed (masked bytes, CR/LF/CRLF line
/// ends, inline comments, the exact reject ladder).
pub fn ref_inetd(text: &[u8]) -> Result<Vec<SiaSvc>, String> {
    const LINE_MAX: usize = 200;
    const MAX_SERVICES: usize = 4;
    const MAX_ARGS: usize = 4;
    const PROG_MAX: usize = 64;
    const ARG_MAX: usize = 32;

    let mut svcs: Vec<SiaSvc> = Vec::new();
    let mut p = 0usize;
    while p < text.len() {
        let mut line: Vec<u8> = Vec::new();
        while p < text.len() {
            let ch = text[p] & 0x7F;
            if ch == b'\n' || ch == b'\r' {
                break;
            }
            if line.len() >= LINE_MAX - 1 {
                return Err("line too long".into());
            }
            line.push(ch);
            p += 1;
        }
        if p < text.len() {
            let ch = text[p] & 0x7F;
            p += 1;
            if ch == b'\r' && p < text.len() && (text[p] & 0x7F) == b'\n' {
                p += 1;
            }
        }
        if let Some(h) = line.iter().position(|&b| b == b'#') {
            line.truncate(h);
        }
        let line = trim_bytes(&line).to_vec();
        if line.is_empty() {
            continue;
        }
        let mut i = 0usize;
        let mut tok: Vec<&[u8]> = Vec::new();
        while i < line.len() && tok.len() < 16 {
            while i < line.len() && (line[i] == b' ' || line[i] == b'\t') {
                i += 1;
            }
            if i >= line.len() {
                break;
            }
            let start = i;
            while i < line.len() && line[i] != b' ' && line[i] != b'\t' {
                i += 1;
            }
            tok.push(&line[start..i]);
            if i < line.len() {
                i += 1;
            }
        }
        if i < line.len() {
            return Err("too many fields".into());
        }
        if tok.len() < 3 {
            return Err("need <port> <proto> <program>".into());
        }
        if tok.len() - 2 > MAX_ARGS {
            return Err("too many args".into());
        }
        if svcs.len() >= MAX_SERVICES {
            return Err("too many services".into());
        }
        let proto = tok[1];
        if !(matches!(proto.first(), Some(b't' | b'T'))
            && matches!(proto.get(1), Some(b'c' | b'C'))
            && matches!(proto.get(2), Some(b'p' | b'P'))
            && proto.len() == 3)
        {
            return Err("unsupported proto (only tcp)".into());
        }
        if tok[2].first() != Some(&b'/') {
            return Err("program must be an absolute path".into());
        }
        let port = match ref_port(tok[0]) {
            Some(p) => p,
            None => return Err("bad port".into()),
        };
        if svcs.iter().any(|s| s.port == port) {
            return Err("duplicate port".into());
        }
        if tok[2].len() >= PROG_MAX {
            return Err("program path too long".into());
        }
        for a in &tok[2..] {
            if a.len() >= ARG_MAX {
                return Err("arg too long".into());
            }
        }
        svcs.push(SiaSvc {
            port,
            prog: String::from_utf8_lossy(tok[2]).to_string(),
            args: tok[2..].iter().map(|a| String::from_utf8_lossy(a).to_string()).collect(),
        });
    }
    Ok(svcs)
}

/// strtol(tok, &end, 10) + the 1..=65535 range check.
fn ref_port(t: &[u8]) -> Option<u32> {
    let s = std::str::from_utf8(t).ok()?;
    let (sign, rest) = match s.strip_prefix('-') {
        Some(r) => (-1i128, r),
        None => match s.strip_prefix('+') {
            Some(r) => (1i128, r),
            None => (1i128, s),
        },
    };
    if rest.is_empty() || !rest.bytes().all(|b| b.is_ascii_digit()) {
        return None; // *end != '\0' (or an empty token)
    }
    let mut n: i128 = 0;
    for b in rest.bytes() {
        n = n.saturating_mul(10).saturating_add((b - b'0') as i128);
    }
    let v = sign.saturating_mul(n);
    if v >= 1 && v <= 65535 {
        Some(v as u32)
    } else {
        None
    }
}

/// The pinned contract, transcribed for every generated input.
pub fn ref_replay(case: &SiaCase) -> Vec<SiaRec> {
    let conf = conf_pool();
    let cmd = cmdline_pool();
    let ic = iconf_pool();
    case.inputs
        .iter()
        .map(|i| {
            let c = ref_conf(conf[i.conf as usize].as_bytes());
            let cmdline = cmd[i.cmdline as usize].as_bytes();
            let level = ref_level(&c, cmdline);
            let noinetd = ref_noinetd(cmdline);
            let chip = i.chip == 1;
            let parsed = ref_inetd(&ic[i.iconf as usize]);
            let (conf_rc, conf_err, svcs) = match parsed {
                Ok(v) => (0, String::new(), v),
                Err(e) => (-1, e, Vec::new()),
            };
            SiaRec {
                banks: i.banks,
                chip: i.chip,
                parse_rc: 0,
                level,
                probe: if chip { (1, SIA_PROBE_PORT, true) } else { (0, 0, false) },
                p0: if chip {
                    (-1, SIA_EINVAL, 0, false)
                } else {
                    (-1, SIA_ENODEV, 0, false)
                },
                q: if chip {
                    (SIA_FAKE_FD, 0, SIA_PROBE_PORT)
                } else {
                    (-1, SIA_ENODEV, 0)
                },
                conf_rc,
                conf_err,
                svcs,
                boot: ref_boot(&c, level, i.banks, chip, noinetd),
                argv: SERVICE_NAMES
                    .iter()
                    .map(|n| ((*n).to_string(), ref_argv(n, &c)))
                    .collect(),
                parse_level: (),
            }
        })
        .collect()
}

#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct SiaChecks {
    pub conf: bool,
    pub probe: bool,
    pub argv: bool,
    pub boot: bool,
    pub driver: bool,
    pub replay: bool,
}

#[derive(Clone, Debug, Serialize)]
pub struct SiaRun {
    pub checks: SiaChecks,
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub inputs: usize,
    pub records: usize,
    #[serde(skip)]
    pub dut: Vec<SiaRec>,
    #[serde(skip)]
    pub refs: Vec<SiaRec>,
}

fn compute_checks(dut: &[SiaRec], refs: &[SiaRec], replay: bool) -> SiaChecks {
    let mut c = SiaChecks {
        replay,
        driver: driver_pin(),
        ..Default::default()
    };
    if dut.len() != refs.len() {
        return c;
    }
    c.conf = true;
    c.probe = true;
    c.argv = true;
    c.boot = true;
    for (d, r) in dut.iter().zip(refs.iter()) {
        if d.conf_rc != r.conf_rc || d.conf_err != r.conf_err || d.svcs != r.svcs {
            c.conf = false;
        }
        if d.probe != r.probe || d.p0 != r.p0 || d.q != r.q {
            c.probe = false;
        }
        if d.argv != r.argv {
            c.argv = false;
        }
        if d.boot != r.boot || d.level != r.level {
            c.boot = false;
        }
    }
    c
}

/// Differential run: the pinned A2-1246 code against the reference model.
pub fn run_sia(case: &SiaCase, mode: SiaMut) -> Result<SiaRun, String> {
    if !case.in_support() {
        return Err("svc_inetd_auto case out of support".into());
    }
    let exe = exe(mode)?;
    let script = render_script(case);
    let out1 = run_script(exe, mode, &script)?;
    let out2 = run_script(exe, mode, &script)?;
    let replay = out1 == out2;
    let text = String::from_utf8_lossy(&out1);
    let dut = parse_output(&text)?;
    if dut.iter().any(|d| d.parse_rc != 0) {
        return Err("svc_inetd_auto case has an invalid rc.conf (out of support)".into());
    }
    let refs = ref_replay(case);
    let checks = compute_checks(&dut, &refs, replay);
    let order: [(&str, bool); 6] = [
        ("conf", checks.conf),
        ("probe", checks.probe),
        ("argv", checks.argv),
        ("boot", checks.boot),
        ("driver", checks.driver),
        ("replay", checks.replay),
    ];
    let sig = order.iter().find(|(_, ok)| !*ok).map(|(n, _)| format!("sia:{n}"));
    Ok(SiaRun {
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
pub fn diff_report(case: &SiaCase) -> Result<String, String> {
    let run = run_sia(case, SiaMut::Clean)?;
    let mut rep = String::new();
    if run.dut.len() != run.refs.len() {
        rep.push_str(&format!("records: {} vs {}\n", run.dut.len(), run.refs.len()));
    }
    for (i, (d, r)) in run.dut.iter().zip(run.refs.iter()).enumerate() {
        if d.conf_rc != r.conf_rc || d.conf_err != r.conf_err || d.svcs != r.svcs {
            rep.push_str(&format!(
                "rec[{i}] banks={} chip={} conf: C rc={} err={:?} svcs={:?} ref rc={} err={:?} svcs={:?}\n",
                d.banks, d.chip, d.conf_rc, d.conf_err, d.svcs, r.conf_rc, r.conf_err, r.svcs
            ));
        }
        if d.probe != r.probe || d.p0 != r.p0 || d.q != r.q {
            rep.push_str(&format!(
                "rec[{i}] banks={} chip={} probe: C {:?}/{:?}/{:?} ref {:?}/{:?}/{:?}\n",
                d.banks, d.chip, d.probe, d.p0, d.q, r.probe, r.p0, r.q
            ));
        }
        if d.argv != r.argv {
            rep.push_str(&format!(
                "rec[{i}] argv: C {:?} ref {:?}\n",
                d.argv, r.argv
            ));
        }
        if d.boot != r.boot || d.level != r.level {
            rep.push_str(&format!(
                "rec[{i}] banks={} chip={} level: C {} ref {}; boot: C {:?} ref {:?}\n",
                d.banks, d.chip, d.level, r.level, d.boot, r.boot
            ));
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
/// (the AUTO bank floor lowered to 7).
pub fn run_sia_clean(case: &SiaCase, mutate: bool) -> Result<SiaRun, String> {
    run_sia(case, if mutate { SiaMut::AutoBankFloor } else { SiaMut::Clean })
}

/// The maximum inputs the case model allows (kept here for the runner).
pub const SIA_CAP: usize = SIA_MAX_INPUTS;

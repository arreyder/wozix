//! ROCK Slice 88 `wozix_ssh_bridge` (A2-1476): pin the shipped
//! A2-1471 (`1a64ab34`) Stage-1 SSH PTY bridge. The pinned
//! `tools/wozix-ssh-bridge.py` module functions run under
//! `python3 -I -B` and every observable is compared with an
//! independent Rust model:
//!
//!   auth gate: `ssh_auth_ok()` requires a `publickey ` line in
//!   `$SSH_USER_AUTH` (unset/missing/password-only refuse; bare
//!   `publickey` and mixed files pass with the right detail);
//!   target guard: `target_is_private()` accepts loopback/RFC1918/
//!   link-local literals and refuses public ones (172.16/12 boundary
//!   cases included); NAWS: announce + resize framing with
//!   0..=0xFFFF clamping; SessionSlot: exclusive-create slot cap,
//!   dead-pid reclaim across two passes, clean release, limit 0 =
//!   uncapped; `bridge()` gate order and exit codes (4 target/auth
//!   refusal, 3 cap, 1 unreachable); JSON log records (event,
//!   session, fields); `strip_iac`/`translate_lf` byte transforms.
//!   The sshd example's publickey-only anchors are checked on every
//!   build copy.
//!
//! Eight targeted mutations must all be killed.

use crate::case::{WSB_IPS, WSB_PAYLOADS, WsbCase};
use serde::{Deserialize, Serialize};
use std::io::Write;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::OnceLock;

pub const WSB_BRIDGE_SHA: &str =
    "8eaced2d5e5d0d74e3213fb29e3b837a3dabd551f3c69f5109fd78337be411ca";
pub const WSB_CONF_SHA: &str =
    "c0f8d946febf4896f86a89434951ed196e73c77efd96cab8d7f9980463f8b6e0";
pub const WSB_TEST_SHA: &str =
    "974066283cdbd7e678f62b938603578f913dc4fbee63a08137d55d293f2a0e93";
pub const WSB_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";

const REL_BRIDGE: &str = "tools/wozix-ssh-bridge.py";
const REL_CONF: &str = "tools/wozix-sshd.conf.example";
const REL_TEST: &str = "scripts/test-wozix-ssh-bridge.py";

fn wsb_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_BRIDGE, sha: WSB_BRIDGE_SHA },
        PinFile { rel: REL_CONF, sha: WSB_CONF_SHA },
        PinFile { rel: REL_TEST, sha: WSB_TEST_SHA },
    ]
}

/// Resolve the pinned A2-1471 tree via `pin_tree` (env, sibling
/// `a2-1471`, root, then git objects).
pub fn wsb_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&wsb_candidates(), WSB_REV, &wsb_files())
}

fn wsb_candidates() -> Vec<PathBuf> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_WOZIX_SSH_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1471"));
    }
    cands.push(root);
    cands
}

pub fn wsb_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let (bridge, conf, test) = (txt(REL_BRIDGE), txt(REL_CONF), txt(REL_TEST));
    vec![
        ("wozix-ssh-bridge.py sha", crate::sha256::sha256_hex(&rd(REL_BRIDGE)) == WSB_BRIDGE_SHA),
        ("wozix-sshd.conf.example sha", crate::sha256::sha256_hex(&rd(REL_CONF)) == WSB_CONF_SHA),
        ("test-wozix-ssh-bridge.py sha", crate::sha256::sha256_hex(&rd(REL_TEST)) == WSB_TEST_SHA),
        ("auth gate", bridge.contains("ln.startswith('publickey ')")),
        ("auth env", bridge.contains("os.environ.get('SSH_USER_AUTH')")),
        ("target guard", bridge.contains("def target_is_private(host):")),
        ("target refuse rc4", bridge.contains("log('refusing non-private target'")),
        ("auth refuse rc4", bridge.contains("log('public-key authentication required'")),
        ("cap rc3", bridge.contains("log('session cap reached'")),
        ("slot exclusive", bridge.contains("os.O_CREAT | os.O_EXCL | os.O_WRONLY")),
        ("naws resize", bridge.contains("def naws_resize(cols, rows):")),
        ("naws clamp", bridge.contains("cols = max(0, min(0xFFFF, int(cols)))")),
        ("json log", bridge.contains("rec = {'ts': round(time.time(), 3), 'event': event}")),
        ("conf pubkey only", conf.contains("AuthenticationMethods publickey")),
        ("conf no password", conf.contains("PasswordAuthentication no")),
        ("conf no kbd", conf.contains("KbdInteractiveAuthentication no")),
        ("conf expose", conf.contains("ExposeAuthInfo yes")),
        ("conf require-auth", conf.contains("--require-ssh-auth")),
        ("conf allowusers", conf.contains("AllowUsers wozix")),
        ("oracle auth gate", test.contains("def test_auth_gate")),
        ("oracle session cap", test.contains("def test_session_cap")),
        ("oracle naws", test.contains("def test_naws_sigwinch")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match wsb_tree() {
        Ok(t) => wsb_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

// ---- mutations -----------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum WsbMut {
    Clean,
    WsbAuthBypass,
    WsbTargetRelaxed,
    WsbCapBroken,
    WsbNawsCorrupt,
    WsbLogFieldDropped,
    WsbSshdConfBroken,
    WsbStripIacBroken,
    WsbAuthExitBroken,
}

pub const WSB_MUTATIONS: [WsbMut; 8] = [
    WsbMut::WsbAuthBypass,
    WsbMut::WsbTargetRelaxed,
    WsbMut::WsbCapBroken,
    WsbMut::WsbNawsCorrupt,
    WsbMut::WsbLogFieldDropped,
    WsbMut::WsbSshdConfBroken,
    WsbMut::WsbStripIacBroken,
    WsbMut::WsbAuthExitBroken,
];

impl WsbMut {
    fn tag(self) -> &'static str {
        match self {
            WsbMut::Clean => "clean",
            WsbMut::WsbAuthBypass => "WsbAuthBypass",
            WsbMut::WsbTargetRelaxed => "WsbTargetRelaxed",
            WsbMut::WsbCapBroken => "WsbCapBroken",
            WsbMut::WsbNawsCorrupt => "WsbNawsCorrupt",
            WsbMut::WsbLogFieldDropped => "WsbLogFieldDropped",
            WsbMut::WsbSshdConfBroken => "WsbSshdConfBroken",
            WsbMut::WsbStripIacBroken => "WsbStripIacBroken",
            WsbMut::WsbAuthExitBroken => "WsbAuthExitBroken",
        }
    }
    fn index(self) -> usize {
        if self == WsbMut::Clean {
            return 0;
        }
        WSB_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("patch anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}

fn patched_bridge(src: &str, mode: WsbMut) -> Result<String, String> {
    match mode {
        WsbMut::WsbAuthBypass => one(src,
            "keys = [ln for ln in lines if ln.startswith('publickey ')]",
            "keys = lines"),
        WsbMut::WsbTargetRelaxed => one(src,
            "    if ip.is_private or ip.is_loopback or ip.is_link_local:\n        return True, str(ip)",
            "    if True:\n        return True, str(ip)"),
        WsbMut::WsbCapBroken => one(src,
            "            for i in range(self.limit):",
            "            for i in range(self.limit + 1):"),
        WsbMut::WsbNawsCorrupt => one(src,
            "                  (cols >> 8) & 0xFF, cols & 0xFF,",
            "                  (rows >> 8) & 0xFF, cols & 0xFF,"),
        WsbMut::WsbLogFieldDropped => one(src,
            "        rec.update(fields)",
            "        pass"),
        WsbMut::WsbStripIacBroken => one(src,
            "                out.append(IAC)",
            "                pass"),
        WsbMut::WsbAuthExitBroken => one(src,
            "            log('public-key authentication required', detail=detail)\n            return 4",
            "            log('public-key authentication required', detail=detail)\n            return 0"),
        _ => Ok(src.to_string()),
    }
}

fn patched_conf(src: &str, mode: WsbMut) -> Result<String, String> {
    match mode {
        WsbMut::WsbSshdConfBroken => one(src,
            "AuthenticationMethods publickey",
            "AuthenticationMethods password publickey"),
        _ => Ok(src.to_string()),
    }
}

// ---- driver ----------------------------------------------------------------

const WSB_DRIVER: &str = r##"import atexit, importlib.util, io, os, re, socket, subprocess, sys, tempfile, types

_TMP = tempfile.TemporaryDirectory(prefix="wsb-run-")
atexit.register(_TMP.cleanup)

spec = importlib.util.spec_from_file_location("wozix_bridge", sys.argv[1])
mod = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mod)

IPS = ["127.0.0.1", "10.42.0.2", "172.16.0.5", "172.31.255.255",
       "172.32.0.1", "203.0.113.1", "169.254.1.1", "8.8.8.8",
       "1.1.1.1", "11.0.0.1", "172.15.0.1", "192.167.1.1",
       "::1", "fe80::1", "fd00::1", "2606:4700:4700::1111"]
PAYLOADS = ["61ff6662", "61ffff62", "61fff06162", "61fff06162fff062",
            "610a62", "610d0a62", "0a0a", "ff"]

def hx(b):
    return b.hex() if isinstance(b, (bytes, bytearray)) else str(b).encode().hex()

def auth_file(content):
    fd, path = tempfile.mkstemp(prefix="wsb-auth-", dir=_TMP.name)
    with os.fdopen(fd, "w") as f:
        f.write(content)
    return path

def setup_auth(mode):
    if mode == 0:
        os.environ.pop("SSH_USER_AUTH", None)
    elif mode == 1:
        os.environ["SSH_USER_AUTH"] = "/nonexistent/wsb-auth"
    elif mode == 2:
        os.environ["SSH_USER_AUTH"] = auth_file("password\n")
    elif mode == 3:
        os.environ["SSH_USER_AUTH"] = auth_file("publickey AAAAC3-key-id\n")
    elif mode == 4:
        os.environ["SSH_USER_AUTH"] = auth_file("publickey\n")
    else:
        os.environ["SSH_USER_AUTH"] = auth_file("password\npublickey mixed-id\n")

def dead_pid():
    p = subprocess.Popen(["/bin/true"])
    p.wait()
    return p.pid

def dead_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port

def do_slot(limit, live_mask, dead_mask):
    root = tempfile.mkdtemp(prefix="wsb-slots-", dir=_TMP.name)
    d = os.path.join(root, "slots")
    os.makedirs(d, exist_ok=True)
    dp = dead_pid()
    for i in range(limit):
        path = os.path.join(d, "slot-%d.pid" % i)
        if live_mask & (1 << i):
            with open(path, "w") as f:
                f.write("%d %d\n" % (os.getpid(), 1))
        elif dead_mask & (1 << i):
            with open(path, "w") as f:
                f.write("%d %d\n" % (dp, 1))
    slot = mod.SessionSlot(d, limit)
    ok = slot.acquire()
    idx = -1
    if ok and slot.path:
        idx = int(slot.path.rsplit("-", 1)[1].split(".")[0])
    before = "-" if limit <= 0 else ",".join(sorted(os.listdir(d)))
    slot.release()
    return "3 %d %d %s %s" % (1 if ok else 0, idx, hx(before), hx(",".join(sorted(os.listdir(d)))))

def do_bridge(scen):
    root = tempfile.mkdtemp(prefix="wsb-bridge-", dir=_TMP.name)
    sdir = os.path.join(root, "slots")
    os.makedirs(sdir, exist_ok=True)
    args = types.SimpleNamespace(
        host="127.0.0.1", port=dead_port(), allow_public=False,
        require_ssh_auth=False, max_sessions=8, session_dir=sdir,
        log_format="text", bind=None, connect_timeout=0.3,
        idle_timeout=5, max_session=10, crlf=False, strip_iac=False,
        naws=False, cols=0, rows=0)
    if scen == 0:
        args.host = "8.8.8.8"
    elif scen == 1:
        args.require_ssh_auth = True
        os.environ.pop("SSH_USER_AUTH", None)
    elif scen == 2:
        args.require_ssh_auth = True
        os.environ["SSH_USER_AUTH"] = auth_file("password\n")
    elif scen == 3:
        args.require_ssh_auth = True
        os.environ["SSH_USER_AUTH"] = auth_file("publickey AAAAC3-key-id\n")
    elif scen == 4:
        args.require_ssh_auth = True
        os.environ["SSH_USER_AUTH"] = auth_file("publickey AAAAC3-key-id\n")
        args.max_sessions = 2
        for i in range(2):
            with open(os.path.join(sdir, "slot-%d.pid" % i), "w") as f:
                f.write("%d %d\n" % (os.getpid(), 1))
    else:
        args.allow_public = True
        args.host = "8.8.8.8"
        args.port = 23
    old = sys.stderr
    buf = io.StringIO()
    sys.stderr = buf
    try:
        rc = mod.bridge(args)
    finally:
        sys.stderr = old
    scrubbed = buf.getvalue().replace(str(args.port), "PORT")
    scrubbed = re.sub(r"\[Errno \d+\][^\n]*", "", scrubbed)
    return "4 %d %s" % (rc, hx(scrubbed))

def do_log(idx):
    mod.LOGFMT = "json"
    mod.SESSION = "4242-abcd"
    old = sys.stderr
    buf = io.StringIO()
    sys.stderr = buf
    try:
        if idx == 0:
            mod.log("session_start", host="10.42.0.2", port=23, tty=True, naws=True)
        elif idx == 1:
            mod.log("error", message="boom", detail="kaput")
        elif idx == 2:
            mod.log("naws", cols=80, rows=24)
        else:
            mod.log("session_end", status=0, bytes_in=12, bytes_out=34, seconds=1.25)
    finally:
        sys.stderr = old
    return "5 %s" % hx(re.sub(r'"ts": [0-9.]+', '"ts": 0', buf.getvalue().strip()))

for line in sys.stdin:
    parts = line.split()
    if not parts:
        continue
    kind = int(parts[0]); p0 = int(parts[1]); p1 = int(parts[2])
    if kind == 0:
        setup_auth(p0)
        ok, detail = mod.ssh_auth_ok()
        print("0 %d %s" % (1 if ok else 0, hx(detail)))
    elif kind == 1:
        ok, detail = mod.target_is_private(IPS[p0])
        print("1 %d %s" % (1 if ok else 0, hx(detail)))
    elif kind == 2:
        print("2 %s" % hx(mod.naws_announce() + mod.naws_resize(p0, p1)))
    elif kind == 3:
        print(do_slot(p0, p1, int(parts[3])))
    elif kind == 4:
        print(do_bridge(p0))
    elif kind == 5:
        print(do_log(p0))
    else:
        data = bytes.fromhex(PAYLOADS[p1])
        out = mod.strip_iac(data) if p0 == 0 else mod.translate_lf(data)
        print("6 %s" % hx(out))
    sys.stdout.flush()
"##;

struct WsbBuild {
    bridge_src: PathBuf,
    conf_src: PathBuf,
    driver: PathBuf,
}

fn build_check(mode: WsbMut) -> Result<WsbBuild, String> {
    let tree = wsb_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel))
        .map_err(|e| format!("read {rel}: {e}"));
    let bridge = patched_bridge(&rd(REL_BRIDGE)?, mode)?;
    let conf = patched_conf(&rd(REL_CONF)?, mode)?;
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!(
        "a2-ephyra-wsb-build-{}-{}",
        std::process::id(),
        mode.tag()
    )));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let bridge_src = dir.join("wozix-ssh-bridge.py");
    std::fs::write(&bridge_src, &bridge).map_err(|e| e.to_string())?;
    let conf_src = dir.join("wozix-sshd.conf.example");
    std::fs::write(&conf_src, &conf).map_err(|e| e.to_string())?;
    let driver = dir.join("driver.py");
    std::fs::write(&driver, WSB_DRIVER).map_err(|e| e.to_string())?;
    Ok(WsbBuild { bridge_src, conf_src, driver })
}

fn build_dir(mode: WsbMut) -> Result<&'static WsbBuild, String> {
    static S: [OnceLock<Result<WsbBuild, String>>; 9] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(),
    ];
    S[mode.index()].get_or_init(|| build_check(mode)).as_ref().map_err(|e| e.clone())
}

// ---- the Rust model --------------------------------------------------------

fn hexbytes(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:02x}")).collect()
}

fn unhex(s: &str) -> Vec<u8> {
    (0..s.len()).step_by(2)
        .filter_map(|i| u8::from_str_radix(&s[i..i + 2], 16).ok())
        .collect()
}

fn wsb_model_auth(mode: u32) -> (bool, &'static str) {
    match mode {
        0 => (false, "SSH_USER_AUTH is not set (sshd ExposeAuthInfo off?)"),
        1 => (false, "cannot read SSH_USER_AUTH"),
        2 => (false, "no publickey entry in SSH_USER_AUTH"),
        3 => (true, "AAAAC3-key-id"),
        4 => (false, "no publickey entry in SSH_USER_AUTH"),
        _ => (true, "mixed-id"),
    }
}

fn wsb_ip_private(ip: &str) -> bool {
    if let Ok(v4) = ip.parse::<std::net::Ipv4Addr>() {
        let o = v4.octets();
        return o[0] == 10
            || o[0] == 127
            || (o[0] == 172 && (16..=31).contains(&o[1]))
            || (o[0] == 192 && o[1] == 168)
            || (o[0] == 169 && o[1] == 254)
            || (o[0] == 203 && o[1] == 0 && o[2] == 113);
    }
    if let Ok(v6) = ip.parse::<std::net::Ipv6Addr>() {
        let seg = v6.segments();
        return v6.is_loopback()
            || (seg[0] & 0xffc0) == 0xfe80
            || (seg[0] & 0xfe00) == 0xfc00;
    }
    false
}

fn wsb_model_naws(cols: u32, rows: u32) -> Vec<u8> {
    let c = cols.min(0xFFFF);
    let r = rows.min(0xFFFF);
    vec![
        255, 251, 31,
        255, 250, 31,
        ((c >> 8) & 0xFF) as u8, (c & 0xFF) as u8,
        ((r >> 8) & 0xFF) as u8, (r & 0xFF) as u8,
        255, 240,
    ]
}

fn wsb_model_slot(inp: &crate::case::WsbInput) -> (bool, i32, String, String) {
    let limit = inp.p0 as usize;
    if limit == 0 {
        return (true, -1, "-".into(), String::new());
    }
    // state per slot: 0 absent, 1 live, 2 dead
    let mut state: Vec<u8> = (0..limit)
        .map(|i| {
            if inp.p1 & (1 << i) != 0 {
                1
            } else if inp.p2 & (1 << i) != 0 {
                2
            } else {
                0
            }
        })
        .collect();
    let mut claimed: Option<usize> = None;
    for _attempt in 0..2 {
        for i in 0..limit {
            match state[i] {
                0 => {
                    state[i] = 1;
                    claimed = Some(i);
                    break;
                }
                2 if _attempt == 0 => {
                    state[i] = 0;
                }
                _ => {}
            }
        }
        if claimed.is_some() {
            break;
        }
    }
    let names = |st: &[u8]| -> String {
        let v: Vec<String> = (0..limit)
            .filter(|&i| st[i] != 0)
            .map(|i| format!("slot-{i}.pid"))
            .collect();
        v.join(",")
    };
    match claimed {
        Some(i) => {
            let before = names(&state);
            let mut after_state = state.clone();
            after_state[i] = 0;
            (true, i as i32, before, names(&after_state))
        }
        None => {
            let all = names(&state);
            (false, -1, all.clone(), all)
        }
    }
}

fn wsb_model_bridge(scen: u32) -> (i32, &'static str) {
    match scen {
        0 => (4, "refusing non-private target"),
        1 | 2 => (4, "public-key authentication required"),
        4 => (3, "session cap reached"),
        _ => (1, "cannot reach"),
    }
}

fn wsb_strip(data: &[u8]) -> Vec<u8> {
    let mut out = Vec::new();
    let mut i = 0;
    while i < data.len() {
        if data[i] == 255 && i + 1 < data.len() {
            let cmd = data[i + 1];
            if cmd == 255 {
                out.push(255);
                i += 2;
            } else if (251..=254).contains(&cmd) {
                i += 3;
            } else if cmd == 250 {
                let mut j = i + 2;
                while j + 1 < data.len() && !(data[j] == 255 && data[j + 1] == 240) {
                    j += 1;
                }
                i = if j + 1 < data.len() { j + 2 } else { data.len() };
            } else {
                i += 2;
            }
        } else {
            out.push(data[i]);
            i += 1;
        }
    }
    out
}

fn wsb_translate(data: &[u8]) -> Vec<u8> {
    let mut out = Vec::new();
    for (i, b) in data.iter().enumerate() {
        if *b == 10 && (i == 0 || data[i - 1] != 13) {
            out.push(13);
        } else {
            out.push(*b);
        }
    }
    out
}

// ---- the run ---------------------------------------------------------------

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct WsbRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

pub fn run_wsb(case: &WsbCase, mode: WsbMut) -> Result<WsbRun, String> {
    if !pins_ok() {
        return Err("wozix_ssh_bridge: source pins do not hold".into());
    }
    run_case(case, mode)
}

pub fn run_wsb_clean(case: &WsbCase, _mutate: bool) -> Result<WsbRun, String> {
    run_case(case, WsbMut::Clean)
}

fn fmt_inp(inp: &crate::case::WsbInput) -> String {
    format!("{} {} {} {} {} {} {} {} {}", inp.kind, inp.p0, inp.p1, inp.p2, inp.p3, inp.p4, inp.p5, inp.p6, inp.p7)
}

fn run_case(case: &WsbCase, mode: WsbMut) -> Result<WsbRun, String> {
    if !case.in_support() {
        return Err("wozix_ssh_bridge: case out of support".into());
    }
    let build = build_dir(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let mut transcript = String::new();
    // sshd.conf publickey-only anchors checked on the build copy.
    let conf = std::fs::read_to_string(&build.conf_src).unwrap_or_default();
    for anchor in [
        "AuthenticationMethods publickey",
        "PasswordAuthentication no",
        "KbdInteractiveAuthentication no",
        "ExposeAuthInfo yes",
        "--require-ssh-auth",
    ] {
        if !conf.contains(anchor) {
            failures.push(format!("wsb:sshdconf:anchor_missing:{anchor}"));
            transcript.push_str(&format!("sshdconf anchor {anchor:?} FAIL\n"));
        }
    }
    if failures.is_empty() {
        transcript.push_str("sshdconf anchors ok\n");
    }
    let py = std::env::var("A2_PYTHON").unwrap_or_else(|_| "python3".to_string());
    let lines: Vec<String> = case.inputs.iter().map(fmt_inp).collect();
    let mut child = Command::new(&py)
        .arg("-I")
        .arg("-B")
        .arg(&build.driver)
        .arg(&build.bridge_src)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| format!("spawn {py}: {e}"))?;
    {
        let stdin = child.stdin.as_mut().ok_or("driver stdin")?;
        for l in &lines {
            writeln!(stdin, "{l}").map_err(|e| format!("write driver stdin: {e}"))?;
        }
    }
    let out = child.wait_with_output().map_err(|e| format!("driver wait: {e}"))?;
    if !out.status.success() {
        return Err(format!(
            "driver exit {:?}: {}",
            out.status.code(),
            String::from_utf8_lossy(&out.stderr)
        ));
    }
    let stdout_s = String::from_utf8_lossy(&out.stdout).into_owned();
    let got_lines: Vec<&str> = stdout_s.lines().collect();
    if got_lines.len() != case.inputs.len() {
        return Err(format!(
            "wozix_ssh_bridge: driver returned {} lines for {} inputs",
            got_lines.len(),
            case.inputs.len()
        ));
    }
    for (inp, line) in case.inputs.iter().zip(got_lines.iter()) {
        let parts: Vec<&str> = line.split_whitespace().collect();
        let (ok, exp_desc) = match inp.kind {
            0 => {
                let (eok, edet) = wsb_model_auth(inp.p0);
                let got_ok = parts.get(1) == Some(&if eok { "1" } else { "0" });
                let det = parts.get(2).map(|h| String::from_utf8_lossy(&unhex(h)).into_owned()).unwrap_or_default();
                let det_ok = if inp.p0 == 1 {
                    det.starts_with(edet)
                } else {
                    det == edet
                };
                (got_ok && det_ok, format!("ok={eok} detail={edet}"))
            }
            1 => {
                let ip = WSB_IPS[inp.p0 as usize];
                let eok = wsb_ip_private(ip);
                let got_ok = parts.get(1) == Some(&if eok { "1" } else { "0" });
                let det = parts.get(2).map(|h| String::from_utf8_lossy(&unhex(h)).into_owned()).unwrap_or_default();
                (got_ok && det == ip, format!("ok={eok} detail={ip}"))
            }
            2 => {
                let e = hexbytes(&wsb_model_naws(inp.p0, inp.p1));
                (parts.get(1) == Some(&e.as_str()), e)
            }
            3 => {
                let (eok, eidx, ebefore, eafter) = wsb_model_slot(inp);
                let ok = parts.get(1) == Some(&if eok { "1" } else { "0" })
                    && parts.get(2) == Some(&eidx.to_string().as_str())
                    && parts.get(3) == Some(&hexbytes(ebefore.as_bytes()).as_str())
                    && parts.get(4).copied().unwrap_or("") == hexbytes(eafter.as_bytes()).as_str();
                (ok, format!("ok={eok} idx={eidx} before={ebefore} after={eafter}"))
            }
            4 => {
                let (erc, needle) = wsb_model_bridge(inp.p0);
                let err_text = parts.get(2).map(|h| String::from_utf8_lossy(&unhex(h)).into_owned()).unwrap_or_default();
                let ok = parts.get(1).map(|s| s.parse::<i32>().unwrap_or(-9)) == Some(erc)
                    && err_text.contains(needle);
                (ok, format!("rc={erc} contains={needle}"))
            }
            5 => {
                let txt = parts.get(1).map(|h| String::from_utf8_lossy(&unhex(h)).into_owned()).unwrap_or_default();
                let parsed: Result<serde_json::Value, _> = serde_json::from_str(&txt);
                let ok = match (&parsed, inp.p0) {
                    (Ok(v), 0) => v["event"] == "session_start" && v["session"] == "4242-abcd"
                        && v["host"] == "10.42.0.2" && v["port"] == 23 && v["tty"] == true && v["naws"] == true && v["ts"].is_number(),
                    (Ok(v), 1) => v["event"] == "error" && v["session"] == "4242-abcd"
                        && v["message"] == "boom" && v["detail"] == "kaput" && v["ts"].is_number(),
                    (Ok(v), 2) => v["event"] == "naws" && v["session"] == "4242-abcd"
                        && v["cols"] == 80 && v["rows"] == 24 && v["ts"].is_number(),
                    (Ok(v), _) => v["event"] == "session_end" && v["session"] == "4242-abcd"
                        && v["status"] == 0 && v["bytes_in"] == 12 && v["bytes_out"] == 34 && v["seconds"] == 1.25 && v["ts"].is_number(),
                    _ => false,
                };
                (ok, format!("event{}", inp.p0))
            }
            _ => {
                let data = unhex(WSB_PAYLOADS[inp.p1 as usize]);
                let transformed = if inp.p0 == 0 { wsb_strip(&data) } else { wsb_translate(&data) };
                let e = hexbytes(&transformed);
                (parts.get(1) == Some(&e.as_str()), e)
            }
        };
        transcript.push_str(&format!(
            "kind{} p0={} p1={} p2={} exp={} got={} {}\n",
            inp.kind, inp.p0, inp.p1, inp.p2, exp_desc, line,
            if ok { "ok" } else { "FAIL" }
        ));
        if !ok {
            failures.push(format!(
                "wsb:kind{}:p0={}:p1={}:p2={}:exp={}:got={}",
                inp.kind, inp.p0, inp.p1, inp.p2, exp_desc, line
            ));
        }
    }
    Ok(WsbRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}

/// One tripwire per mutation family in `WSB_MUTATIONS`.
pub fn wsb_witness_case() -> WsbCase {
    WsbCase { inputs: crate::case::wsb_witness_inputs() }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = wsb_witness_case();
        assert!(case.in_support());
        let r = run_wsb(&case, WsbMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = wsb_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in WSB_MUTATIONS {
            let r = run_wsb(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            sigs.insert(r.failure_signature.expect("signature"));
        }
        assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
    }
}

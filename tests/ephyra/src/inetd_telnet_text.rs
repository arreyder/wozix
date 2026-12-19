//! ROCK Slice 52 `inetd_telnet_text` (A2-1302): pin the A2-1293
//! (`5ae7c14`, read-only sibling `a2-1293`) `apps/maux/inetd.c`
//! `untext()` maux-text folding, `is_telnet()` gating, the real
//! `telnetd_iac.h` `td_escape()` NVT escaping, and the shipped
//! `etc/inetd.conf` `23 tcp /bin/msh -i` contract HOST-side.
//! `untext`/`is_telnet` are `static` in `inetd.c`, so the driver
//! host-compiles them extracted verbatim (source-sha pinned) plus
//! the sha-pinned `telnetd_iac.h`/`inetd_conf.h` headers unchanged.
//! Independent Rust models reimplement each contract from the
//! A2-1293 wire spec and predict exact outputs.
//!
//! Pinned contracts: maux high-bit bytes fold `& 0x7F`; CR or LF
//! folds to LF; a CRLF pair (even split across chunks via
//! `*last_cr`) is one LF; NUL (incl. masked `0x80`) is dropped;
//! other control/printable bytes (incl. `0xFF`->`0x7F`) pass
//! through; telnet mode escapes LF->CRLF and IAC->IAC IAC while
//! raw mode is byte-transparent; `is_telnet` is port 23 or a
//! `*telnetd*` prog basename; the shipped conf parses to exactly
//! one service `23 tcp /bin/msh -i` (interactive `-i`, so msh does
//! not slurp pipe stdin to EOF).

use crate::case::{IttCase, IttInput, ITT_MAX_INPUTS};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::OnceLock;

const INETD_C_SHA: &str = "1fdea3f7cf95c50ac837e8a45ed07607ea7189e2a4da0ba948ea3e80ef3e39e7";
const IAC_SHA: &str = "c153b4e1971af578d5781c0c5aeefb21cfded5e825defb4bec779f6dd270e8bf";
const CONF_H_SHA: &str = "719b7710d74fc5b805488e787e4f31ed636f39459641d19c7958e182da89a34b";
const ETC_SHA: &str = "7acff6f861dd562e468e469ba828ed3c37ce3142b2cdbfc976703e81a4cc8a61";

/// Resolve the pinned A2-1293 tree (`$A2_INETD_TREE`, sibling
/// `a2-1293`, then root).
pub const ITT_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";

fn itt_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: "apps/maux/inetd.c", sha: INETD_C_SHA },
        PinFile { rel: "apps/maux/telnetd_iac.h", sha: IAC_SHA },
        PinFile { rel: "apps/maux/inetd_conf.h", sha: CONF_H_SHA },
        PinFile { rel: "etc/inetd.conf", sha: ETC_SHA },
    ]
}

pub fn itt_tree() -> Result<PathBuf, String> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_INETD_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1293"));
    }
    cands.push(root);
    crate::pin_tree::resolve_pinned_tree(&cands, ITT_REV, &itt_files())
}

/// Extract one `static ... name(...) { ... }` function verbatim
/// (brace-balanced) from `inetd.c`.
fn extract_fn(src: &str, name: &str) -> Result<String, String> {
    let needle = format!("static ");
    let at = src.find(&format!(" {name}(")).ok_or_else(|| format!("{name} not found"))?;
    // walk back to the start of the enclosing `static` declaration
    let start = src[..at].rfind(&needle).ok_or_else(|| format!("{name} static decl"))?;
    let open = src[start..].find('{').ok_or("no opening brace")? + start;
    let mut depth = 0i32;
    for (i, ch) in src[open..].char_indices() {
        match ch {
            '{' => depth += 1,
            '}' => {
                depth -= 1;
                if depth == 0 {
                    return Ok(src[start..open + i + 1].to_string());
                }
            }
            _ => {}
        }
    }
    Err(format!("{name} unbalanced"))
}

/// Fail-closed source pins against the pinned A2-1293 bytes.
pub fn itt_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let (c, iac, ch, etc) = (
        rd("apps/maux/inetd.c"),
        rd("apps/maux/telnetd_iac.h"),
        rd("apps/maux/inetd_conf.h"),
        rd("etc/inetd.conf"),
    );
    let (cs, is, es) = (
        String::from_utf8_lossy(&c).into_owned(),
        String::from_utf8_lossy(&iac).into_owned(),
        String::from_utf8_lossy(&etc).into_owned(),
    );
    vec![
        ("inetd_c_sha", crate::sha256::sha256_hex(&c) == INETD_C_SHA),
        ("iac_sha", crate::sha256::sha256_hex(&iac) == IAC_SHA),
        ("conf_h_sha", crate::sha256::sha256_hex(&ch) == CONF_H_SHA),
        ("etc_sha", crate::sha256::sha256_hex(&etc) == ETC_SHA),
        ("untext_mask", cs.contains("in[i] & 0x7F")),
        ("untext_fn", cs.contains("static unsigned untext(")),
        ("is_telnet_fn", cs.contains("static int is_telnet(")),
        ("telnet_gate_23", cs.contains("if (svc->port == 23)")),
        ("escape_fn", is.contains("static unsigned td_escape(")),
        ("etc_dash_i", es.contains("23 tcp /bin/msh -i")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| itt_tree().map(|t| itt_pins(&t).iter().all(|(_, ok)| *ok)).unwrap_or(false))
}

/// One mutation of the pinned sources (temp copy only).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum IttMut {
    Clean,
    HighBit,
    CrFold,
    CrlfSwallow,
    NulKeep,
    EscapeLf,
    EscapeIac,
    EscapeRaw,
    GatePort,
    GateTelnetd,
    ConfDropArg,
}

pub const ITT_MUTATIONS: [IttMut; 10] = [
    IttMut::HighBit,
    IttMut::CrFold,
    IttMut::CrlfSwallow,
    IttMut::NulKeep,
    IttMut::EscapeLf,
    IttMut::EscapeIac,
    IttMut::EscapeRaw,
    IttMut::GatePort,
    IttMut::GateTelnetd,
    IttMut::ConfDropArg,
];

impl IttMut {
    fn tag(self) -> &'static str {
        match self {
            IttMut::Clean => "clean",
            IttMut::HighBit => "high-bit",
            IttMut::CrFold => "cr-fold",
            IttMut::CrlfSwallow => "crlf-swallow",
            IttMut::NulKeep => "nul-keep",
            IttMut::EscapeLf => "escape-lf",
            IttMut::EscapeIac => "escape-iac",
            IttMut::EscapeRaw => "escape-raw",
            IttMut::GatePort => "gate-port",
            IttMut::GateTelnetd => "gate-telnetd",
            IttMut::ConfDropArg => "conf-drop-arg",
        }
    }
    fn index(self) -> usize {
        match self {
            IttMut::Clean => 0,
            IttMut::HighBit => 1,
            IttMut::CrFold => 2,
            IttMut::CrlfSwallow => 3,
            IttMut::NulKeep => 4,
            IttMut::EscapeLf => 5,
            IttMut::EscapeIac => 6,
            IttMut::EscapeRaw => 7,
            IttMut::GatePort => 8,
            IttMut::GateTelnetd => 9,
            IttMut::ConfDropArg => 10,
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

const DRIVER_C: &str = r##"
/* a2-ephyra inetd_telnet_text driver: host-compiles the extracted real
 * untext()/is_telnet() from inetd.c plus telnetd_iac.h/inetd_conf.h and
 * executes numeric ops from stdin:
 *   U <lastcr> <hex|->          -> R <hex|-> <lastcr>
 *   E <lastcr> <telnet> <hex|-> -> R <hex|-> <lastcr>  (untext+td_escape)
 *   T <port> <proghex>          -> R <0|1>
 *   P <confhex>                 -> R <ret> <n|-> <port|-> <proghex|->
 *                                   <nargs|-> <arg1hex|->
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "telnetd_iac.h"
#include "inetd_conf.h"
#include "extracted.h"
static void hexout_n(const unsigned char *p, unsigned n){
    if (!n) { printf("-"); return; }
    for (unsigned i=0;i<n;i++) printf("%02x", p[i]);
}
static unsigned unhex(const char *s, unsigned char *out, unsigned cap){
    unsigned n=0;
    if (!strcmp(s,"-")) { out[0]=0; return 0; }
    while (s[0] && s[1] && n<cap) {
        unsigned v=0;
        for (int k=0;k<2;++k) {
            char c=s[k]; v<<=4;
            if (c>='0'&&c<='9') v|=(unsigned)(c-'0');
            else if (c>='a'&&c<='f') v|=(unsigned)(c-'a'+10);
            else if (c>='A'&&c<='F') v|=(unsigned)(c-'A'+10);
        }
        out[n++]=(unsigned char)v; s+=2;
    }
    return n;
}
int main(void){
    static char line[8192];
    static unsigned char inb[1024], outb[4096], abuf[1024];
    while (fgets(line, sizeof line, stdin)) {
        char op[8]={0};
        if (sscanf(line, "%7s", op) != 1) continue;
        if (!strcmp(op,"U")) {
            int last=0; char hx[4096]={0};
            sscanf(line, "%*s %d %4095s", &last, hx);
            unsigned n = unhex(hx, inb, sizeof inb);
            unsigned m = untext(inb, n, outb, &last);
            printf("R "); hexout_n(outb, m); printf(" %d\n", last);
        } else if (!strcmp(op,"E")) {
            int last=0, tel=0; char hx[4096]={0};
            sscanf(line, "%*s %d %d %4095s", &last, &tel, hx);
            unsigned n = unhex(hx, inb, sizeof inb);
            unsigned an = untext(inb, n, abuf, &last);
            unsigned m=0;
            for (unsigned j=0;j<an;j++) {
                unsigned char e[2]; unsigned el = td_escape(abuf[j], e, tel);
                for (unsigned k=0;k<el;k++) outb[m++]=e[k];
            }
            printf("R "); hexout_n(outb, m); printf(" %d\n", last);
        } else if (!strcmp(op,"X")) {
            int tel=0; char hx[4096]={0};
            sscanf(line, "%*s %d %4095s", &tel, hx);
            unsigned n = unhex(hx, inb, sizeof inb);
            unsigned m=0;
            for (unsigned j=0;j<n;j++) {
                unsigned char e[2]; unsigned el = td_escape(inb[j], e, tel);
                for (unsigned k=0;k<el;k++) outb[m++]=e[k];
            }
            printf("R "); hexout_n(outb, m); printf("\n");
        } else if (!strcmp(op,"T")) {
            unsigned port=0; char hx[512]={0};
            sscanf(line, "%*s %u %511s", &port, hx);
            static unsigned char pb[256];
            { unsigned pn = unhex(hx, pb, sizeof pb - 1); pb[pn]=0; }
            struct inetd_service svc; memset(&svc,0,sizeof svc);
            svc.port = port; strcpy(svc.prog, (const char*)pb);
            printf("R %d\n", is_telnet(&svc));
        } else if (!strcmp(op,"P")) {
            char hx[8192]={0};
            sscanf(line, "%*s %8191s", hx);
            static unsigned char tb[4096];
            unsigned n = unhex(hx, tb, sizeof tb - 1); tb[n]=0;
            struct inetd_conf cfg; const char *err=0; memset(&cfg,0,sizeof cfg);
            int r = inetd_parse((const char*)tb, &cfg, &err);
            if (r != 0) { printf("R %d 0 - - - -\n", r); }
            else {
                printf("R %d %d %u ", r, cfg.n, cfg.svc[0].port);
                hexout_n((const unsigned char*)cfg.svc[0].prog, (unsigned)strlen(cfg.svc[0].prog));
                printf(" %d ", cfg.svc[0].nargs);
                if (cfg.svc[0].nargs > 1)
                    hexout_n((const unsigned char*)cfg.svc[0].args[1], (unsigned)strlen(cfg.svc[0].args[1]));
                else printf("-");
                printf("\n");
            }
        }
        fflush(stdout);
    }
    return 0;
}
"##;

fn build_exe(mode: IttMut) -> Result<PathBuf, String> {
    let tree = itt_tree()?;
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-itt-build-{}-{}", std::process::id(), mode.tag())));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let rd = |rel: &str| -> Result<String, String> {
        let p = tree.join(rel);
        std::fs::read_to_string(&p).map_err(|e| format!("read {}: {e}", p.display()))
    };
    let mut c = rd("apps/maux/inetd.c")?;
    let mut iac = rd("apps/maux/telnetd_iac.h")?;
    let mut conf = rd("apps/maux/inetd_conf.h")?;
    let mut ext = format!("{}\n{}\n", extract_fn(&c, "untext")?, extract_fn(&c, "is_telnet")?);
    match mode {
        IttMut::Clean => {}
        IttMut::HighBit => {
            ext = patch(&ext, "in[i] & 0x7F", "in[i] & 0xFF /* A2-1302 mutation */", "HighBit")?;
        }
        IttMut::CrFold => {
            ext = patch(&ext, "out[m++] = '\\n';", "out[m++] = '\\r'; /* A2-1302 mutation */", "CrFold")?;
        }
        IttMut::CrlfSwallow => {
            ext = patch(&ext, "if (c == '\\n' && *last_cr)", "if (c == '\\n' && 0) /* A2-1302 mutation */", "CrlfSwallow")?;
        }
        IttMut::NulKeep => {
            ext = patch(&ext, "else if (c)", "else if (1) /* A2-1302 mutation */", "NulKeep")?;
        }
        IttMut::EscapeLf => {
            iac = patch(&iac, "        out[0] = '\\r';\n        out[1] = '\\n';", "        out[0] = '\\n'; /* A2-1302 mutation */\n        out[1] = '\\n';", "EscapeLf")?;
        }
        IttMut::EscapeIac => {
            iac = patch(&iac, "    if (c == TD_IAC) {\n        out[0] = TD_IAC;\n        out[1] = TD_IAC;", "    if (c == TD_IAC) {\n        out[0] = TD_IAC;\n        out[1] = 0; /* A2-1302 mutation */", "EscapeIac")?;
        }
        IttMut::EscapeRaw => {
            iac = patch(&iac, "    if (!telnet_mode) {", "    if (!telnet_mode && 0) { /* A2-1302 mutation */", "EscapeRaw")?;
        }
        IttMut::GatePort => {
            ext = patch(&ext, "if (svc->port == 23)", "if (svc->port == 24) /* A2-1302 mutation */", "GatePort")?;
        }
        IttMut::GateTelnetd => {
            ext = patch(&ext, "strstr(base, \"telnetd\")", "strstr(base, \"telnetx\") /* A2-1302 mutation */", "GateTelnetd")?;
        }
        IttMut::ConfDropArg => {
            conf = patch(&conf, "s->nargs = nt - 2;", "s->nargs = (nt - 2 > 0) ? nt - 3 : 0; /* A2-1302 mutation */", "ConfDropArg")?;
        }
    }
    let _ = &mut c;
    std::fs::write(dir.join("extracted.h"), &ext).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("telnetd_iac.h"), &iac).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("inetd_conf.h"), &conf).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("driver.c"), DRIVER_C).map_err(|e| e.to_string())?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("itt_driver");
    let st = Command::new(&gcc)
        .args(["-std=c99", "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-unused-function", "-no-pie"])
        .arg("-I").arg(&dir)
        .arg(dir.join("driver.c"))
        .arg("-o").arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!("gcc inetd_telnet_text ({}) failed: {}", mode.tag(), String::from_utf8_lossy(&st.stderr)));
    }
    Ok(exe)
}

fn exe(mode: IttMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; 11] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(),
    ];
    S[mode.index()].get_or_init(|| build_exe(mode)).as_ref().map_err(|e| e.clone())
}

// ---- independent Rust reference models (from the A2-1293 spec) ----

fn hexs(bytes: &[u8]) -> String {
    if bytes.is_empty() { "-".to_string() } else { bytes.iter().map(|b| format!("{b:02x}")).collect() }
}

fn fnv(bytes: &[u8]) -> u32 {
    let mut h: u32 = 0x811c9dc5;
    for &b in bytes {
        h ^= b as u32;
        h = h.wrapping_mul(0x01000193);
    }
    h
}

/// untext model: returns (out, last_cr).
fn untext_model(input: &[u8], mut last_cr: bool) -> (Vec<u8>, bool) {
    let mut out = Vec::new();
    for &b in input {
        let c = b & 0x7F;
        if c == b'\n' && last_cr {
            last_cr = false;
            continue;
        }
        last_cr = c == b'\r';
        if c == b'\r' || c == b'\n' {
            out.push(b'\n');
        } else if c != 0 {
            out.push(c);
        }
    }
    (out, last_cr)
}

fn escape_model(input: &[u8], telnet: bool) -> Vec<u8> {
    let mut out = Vec::new();
    for &c in input {
        if !telnet {
            out.push(c);
        } else if c == 0xFF {
            out.push(0xFF);
            out.push(0xFF);
        } else if c == b'\n' {
            out.push(b'\r');
            out.push(b'\n');
        } else {
            out.push(c);
        }
    }
    out
}

fn is_telnet_model(port: u32, prog: &str) -> i32 {
    if port == 23 {
        return 1;
    }
    let base = prog.rsplit('/').next().unwrap_or(prog);
    if base.contains("telnetd") { 1 } else { 0 }
}

pub const PATTERNS: [&[u8]; 8] = [
    &[0xC8, 0xE5, 0xEC, 0xEC, 0xEF, 0x8D],
    b"a\r\nb\nc\r",
    &[0x41, 0x00, 0x80, 0xFF, 0x00, 0x42],
    &[0x01, 0x03, 0x09, 0x7F, 0x0D],
    b"\n\n",
    b"\r\r\n\r",
    &[0x8A],
    b"",
];

pub const PORTS_T: [u32; 5] = [23, 24, 4000, 0, 2323];
pub const PROGS_T: [&str; 6] = ["/bin/msh", "/bin/telnetd", "/usr/sbin/xtelnetd2", "/bin/httpd", "telnetd", "/bin/msh-telnetd"];

/// Conf variants: (text, expected driver line suffix after "R ").
fn conf_variant(idx: u8) -> (Vec<u8>, String) {
    let hx = |s: &str| hexs(s.as_bytes());
    let dash_i = format!("0 1 23 {} 2 {}", hx("/bin/msh"), hx("-i"));
    match idx {
        0 => (b"23 tcp /bin/msh -i\n".to_vec(), dash_i),
        1 => (b"23 tcp /bin/msh\n".to_vec(), format!("0 1 23 {} 1 -", hx("/bin/msh"))),
        2 => (b"23 tcp /bin/msh -i -x\n".to_vec(), format!("0 1 23 {} 3 {}", hx("/bin/msh"), hx("-i"))),
        3 => (b"# comment\n23 tcp /bin/msh -i\n".to_vec(), dash_i),
        4 => (b"4000 tcp /bin/msh -i\n".to_vec(), format!("0 1 4000 {} 2 {}", hx("/bin/msh"), hx("-i"))),
        5 => (b"23 udp /bin/msh -i\n".to_vec(), "-1 0 - - - -".to_string()),
        6 => {
            let hb: Vec<u8> = b"23 tcp /bin/msh -i\n".iter().map(|b| b | 0x80).collect();
            (hb, dash_i)
        }
        _ => (b"23 tcp /bin/telnetd\n".to_vec(), format!("0 1 23 {} 1 -", hx("/bin/telnetd"))),
    }
}

fn signature_for(kind: u8) -> &'static str {
    match kind {
        0 => "itt:untext",
        1 => "itt:escape",
        2 => "itt:gate",
        _ => "itt:conf",
    }
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct IttRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn run_case(case: &IttCase, mode: IttMut) -> Result<IttRun, String> {
    if !pins_ok() {
        return Ok(IttRun { passed: false, failure_signature: Some("itt:pin".into()), transcript_sha: String::new() });
    }
    let exe_path = exe(mode)?;
    let mut input = String::new();
    let mut expected: Vec<String> = Vec::new();
    let mut groups: Vec<u8> = Vec::new();
    for inp in &case.inputs {
        groups.push(inp.kind);
        match inp.kind {
            0 => {
                let pat = PATTERNS[(inp.a % 8) as usize];
                let last = inp.b != 0;
                let (out, nl) = untext_model(pat, last);
                input.push_str(&format!("U {} {}\n", last as u32, hexs(pat)));
                expected.push(format!("R {} {}", hexs(&out), nl as u32));
            }
            1 => {
                let pat = PATTERNS[(inp.a % 8) as usize];
                if inp.c >= 2 {
                    // direct td_escape (no untext): the only path where a
                    // raw 0xFF byte reaches the IAC escape.
                    let tel = inp.c == 2;
                    let out = escape_model(pat, tel);
                    input.push_str(&format!("X {} {}\n", tel as u32, hexs(pat)));
                    expected.push(format!("R {}", hexs(&out)));
                } else {
                    let last = inp.b != 0;
                    let tel = inp.c != 0;
                    let (mid, nl) = untext_model(pat, last);
                    let out = escape_model(&mid, tel);
                    input.push_str(&format!("E {} {} {}\n", last as u32, tel as u32, hexs(pat)));
                    expected.push(format!("R {} {}", hexs(&out), nl as u32));
                }
            }
            2 => {
                let port = PORTS_T[(inp.a % 5) as usize];
                let prog = PROGS_T[(inp.b % 6) as usize];
                input.push_str(&format!("T {port} {}\n", hexs(prog.as_bytes())));
                expected.push(format!("R {}", is_telnet_model(port, prog)));
            }
            _ => {
                let (text, suffix) = conf_variant(inp.a % 8);
                input.push_str(&format!("P {}\n", hexs(&text)));
                expected.push(format!("R {suffix}"));
            }
        }
    }
    static CTR: AtomicU64 = AtomicU64::new(0);
    let sp = std::process::id() as u64 * 1_000_000 + CTR.fetch_add(1, Ordering::Relaxed);
    let in_path = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-itt-{sp}.in")));
    std::fs::write(&in_path, &input).map_err(|e| e.to_string())?;
    let fin = std::fs::File::open(&in_path).map_err(|e| e.to_string())?;
    let out = Command::new(exe_path).stdin(Stdio::from(fin)).output().map_err(|e| format!("spawn driver: {e}"))?;
    let _ = std::fs::remove_file(&in_path);
    if !out.status.success() {
        return Ok(IttRun { passed: false, failure_signature: Some("itt:driver_crash".into()), transcript_sha: String::new() });
    }
    let stdout = String::from_utf8_lossy(&out.stdout);
    let actual: Vec<&str> = stdout.lines().collect();
    let mut failure: Option<String> = None;
    for i in 0..expected.len().max(actual.len()) {
        let e = expected.get(i).map(|s| s.as_str()).unwrap_or("");
        let a = actual.get(i).copied().unwrap_or("");
        if e != a {
            if std::env::var_os("A2_ITT_DEBUG").is_some() {
                let inp_txt = input.lines().nth(i).unwrap_or("");
                eprintln!("ITT MISMATCH line {i} ({inp_txt}): expected {e:?} actual {a:?}");
            }
            let g = groups.get(i).copied().unwrap_or(9);
            failure = Some(signature_for(g).to_string());
            break;
        }
    }
    let sha = format!("{:x}", fnv(stdout.as_bytes()));
    if failure.is_none() && actual.len() != expected.len() {
        failure = Some("itt:untext".into());
    }
    Ok(IttRun { passed: failure.is_none(), failure_signature: failure, transcript_sha: sha })
}

pub fn run_itt(case: &IttCase, mode: IttMut) -> Result<IttRun, String> {
    run_case(case, mode)
}

pub fn run_itt_clean(case: &IttCase, _mutate: bool) -> Result<IttRun, String> {
    run_case(case, IttMut::Clean)
}

pub fn itt_witness_case() -> IttCase {
    let raw: &[(u8, u8, u8, u8, u8)] = &[
        (0, 0, 0, 0, 0),
        (0, 1, 0, 0, 0),
        (0, 2, 0, 0, 0),
        (0, 5, 1, 0, 0),
        (1, 1, 0, 1, 0),
        (1, 1, 0, 0, 0),
        (1, 2, 0, 2, 0),
        (1, 2, 0, 3, 0),
        (2, 0, 0, 0, 0),
        (2, 3, 1, 0, 0),
        (3, 0, 0, 0, 0),
        (0, 3, 0, 0, 0),
    ];
    IttCase {
        inputs: raw.iter().map(|&(kind, a, b, c, d)| IttInput { kind, a, b, c, d }).collect(),
    }
}

pub const ITT_MAX: usize = ITT_MAX_INPUTS;

/// Per-mutant audit row (A2-1518 retrofit, matching the `hn:`/`ahp:`
/// structured audit shape): one row per mutant with its kill reason.
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct IttMutantAudit {
    pub mutant: String,
    pub family: String,
    pub killed: bool,
    pub killed_by: String,
}

fn itt_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" {
        "survived".to_string()
    } else if killed_by.starts_with("run-error:") {
        "run-error".to_string()
    } else {
        killed_by.split(':').nth(1).unwrap_or("fail").to_string()
    }
}

/// One structured audit line: `<prefix>: mutation <tag> killed=<bool> sig=<kind>`.
pub fn itt_audit_line(a: &IttMutantAudit) -> String {
    format!("itt: mutation {} killed={} sig={}", a.mutant, a.killed, itt_sig_kind(&a.killed_by))
}

/// Per-mutant audit over the witness case; 100% killed is the contract.
pub fn itt_mutation_audit() -> Vec<IttMutantAudit> {
    static A: OnceLock<Vec<IttMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = itt_witness_case();
        let mut v = Vec::new();
        for m in ITT_MUTATIONS {
            let tag = m.tag();
            let (killed, by) = match run_itt(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("run-error:{e}")),
            };
            v.push(IttMutantAudit {
                mutant: tag.to_string(),
                family: tag.split('-').next().unwrap_or("").to_string(),
                killed,
                killed_by: by,
            });
        }
        v
    }).clone()
}

/// Audit JSON must not use the reserved `a2-ephyra-` /tmp prefix.
pub fn write_audit_json(audit: &[IttMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = itt_witness_case();
        assert!(case.in_support());
        let r = run_itt(&case, IttMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = itt_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in ITT_MUTATIONS {
            let r = run_itt(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            sigs.insert(r.failure_signature.expect("signature"));
        }
        assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
    }
}

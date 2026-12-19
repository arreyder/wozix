//! ROCK Slice 46 `telnet_iac_proto` (A2-1283): pin the production
//! Telnet IAC state machines (`apps/maux/telnetd_iac.h` server and
//! `apps/maux/telnet_iac.h` client, read-only a2-1263 `4773466`)
//! HOST-side by host-compiling both real headers unchanged and
//! driving `td_feed`/`td_escape`/`td_initial` and
//! `tel_iac_feed`/`tel_iac_escape`/`tel_escape_key`/
//! `telnet_parse_target` over a hex op protocol. Independent Rust
//! reference models predict exact output/reply bytes and end state.
//!
//! Pinned contracts: `IAC IAC` -> literal `0xFF`; 3-byte option
//! negotiation (server: `DO SGA/ECHO` -> `WILL` once-only, other
//! `DO` -> `WONT`, `WILL` -> `DONT`, `WONT`/`DONT` silent; client:
//! `WILL SGA/ECHO` -> `DO`, other `WILL` -> `DONT`, `DO` -> `WONT`,
//! `WONT`/`DONT` silent, `WILL/WONT ECHO` drives `remote_echo`);
//! subnegotiation `SB..IAC SE` skipped incl. escaped `IAC IAC`
//! inside `SB` and unterminated streams; server `CR NUL`/`CR LF`/
//! bare `CR` -> `\n` (client: `CR NUL` -> `CR`, `CR LF` -> `LF`,
//! bare `CR` reprocesses); `BRK`/`IP` -> `0x03` (server only);
//! chunk-boundary invariance (any chunk split == bytewise);
//! outbound escaping (`0xFF` -> `IAC IAC`, server `LF` -> `CRLF`
//! in telnet mode) and target parsing bounds.

use crate::case::{TipCase, TipInput, TIP_MAX_INPUTS};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::OnceLock;

const TIP_MARKERS: [(&str, &str); 2] = [
    ("apps/maux/telnetd_iac.h", "static void td_feed(struct td_iac *s, unsigned char c,"),
    ("apps/maux/telnet_iac.h", "static void tel_iac_feed(struct tel_iac *s, unsigned char c,"),
];
/// Exact SHA-256 of the pinned headers at a2-1263 `4773466`.
const TD_SHA: &str = "c153b4e1971af578d5781c0c5aeefb21cfded5e825defb4bec779f6dd270e8bf";
const TEL_SHA: &str = "a3c9953bd21e6ece65085c25a777510d62d04aea2bb95322d073f09cbf5003c9";

/// Resolve the pinned tree (`$A2_TELNET_IAC_TREE`, sibling `a2-1263`, then root).
pub fn tip_tree() -> Result<PathBuf, String> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_TELNET_IAC_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1263"));
    }
    cands.push(root);
    let mut tried = Vec::new();
    for p in cands {
        if TIP_MARKERS.iter().all(|(f, needle)| {
            std::fs::read_to_string(p.join(f)).map(|t| t.contains(needle)).unwrap_or(false)
        }) {
            return Ok(p);
        }
        tried.push(p.display().to_string());
    }
    Err(format!("no pinned telnet_iac tree ({}); set A2_TELNET_IAC_TREE", tried.join(", ")))
}

/// Fail-closed source pins against both pinned headers.
pub fn tip_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let b1 = std::fs::read(tree.join("apps/maux/telnetd_iac.h")).unwrap_or_default();
    let b2 = std::fs::read(tree.join("apps/maux/telnet_iac.h")).unwrap_or_default();
    let t1 = String::from_utf8_lossy(&b1).into_owned();
    let t2 = String::from_utf8_lossy(&b2).into_owned();
    vec![
        ("td_sha", crate::sha256::sha256_hex(&b1) == TD_SHA),
        ("tel_sha", crate::sha256::sha256_hex(&b2) == TEL_SHA),
        ("td_initial", t1.contains("static unsigned td_initial(")),
        ("td_once", t1.contains("if ((c == TD_OPT_SGA && !s->sga) || (c == TD_OPT_ECHO && !s->echo))")),
        ("tel_echo", t2.contains("s->remote_echo = 1;")),
        ("tel_escape_key", t2.contains("static int tel_escape_key(")),
        ("tel_parse_target", t2.contains("static int telnet_parse_target(")),
        ("tel_default_port", t2.contains("long port = 23;")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| tip_tree().map(|t| tip_pins(&t).iter().all(|(_, ok)| *ok)).unwrap_or(false))
}

/// One mutation of the pinned headers (temp copy only).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum TipMut {
    Clean,
    SgaOnce,
    ServerWill,
    ClientWillDont,
    ClientEchoFlag,
    ServerCr,
    ClientCr,
    ServerSbSe,
    ClientEscapeFf,
    TdEscapeLf,
    TargetPort,
}

pub const TIP_MUTATIONS: [TipMut; 10] = [
    TipMut::SgaOnce,
    TipMut::ServerWill,
    TipMut::ClientWillDont,
    TipMut::ClientEchoFlag,
    TipMut::ServerCr,
    TipMut::ClientCr,
    TipMut::ServerSbSe,
    TipMut::ClientEscapeFf,
    TipMut::TdEscapeLf,
    TipMut::TargetPort,
];

impl TipMut {
    fn tag(self) -> &'static str {
        match self {
            TipMut::Clean => "clean",
            TipMut::SgaOnce => "sga-once",
            TipMut::ServerWill => "server-will",
            TipMut::ClientWillDont => "client-will-dont",
            TipMut::ClientEchoFlag => "client-echo-flag",
            TipMut::ServerCr => "server-cr",
            TipMut::ClientCr => "client-cr",
            TipMut::ServerSbSe => "server-sb-se",
            TipMut::ClientEscapeFf => "client-escape-ff",
            TipMut::TdEscapeLf => "td-escape-lf",
            TipMut::TargetPort => "target-port",
        }
    }
    fn index(self) -> usize {
        match self {
            TipMut::Clean => 0,
            TipMut::SgaOnce => 1,
            TipMut::ServerWill => 2,
            TipMut::ClientWillDont => 3,
            TipMut::ClientEchoFlag => 4,
            TipMut::ServerCr => 5,
            TipMut::ClientCr => 6,
            TipMut::ServerSbSe => 7,
            TipMut::ClientEscapeFf => 8,
            TipMut::TdEscapeLf => 9,
            TipMut::TargetPort => 10,
        }
    }
    fn file(self) -> &'static str {
        match self {
            TipMut::SgaOnce | TipMut::ServerWill | TipMut::ServerCr | TipMut::ServerSbSe | TipMut::TdEscapeLf => {
                "telnetd_iac.h"
            }
            _ => "telnet_iac.h",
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
/* a2-ephyra telnet_iac_proto driver: host-compiles the real
 * telnetd_iac.h + telnet_iac.h and executes hex lines from stdin:
 *   S <hex> <chunk>  -> R <out|-> <rpy|-> <state> <sga> <echo>
 *   C <hex> <chunk>  -> R <out|-> <rpy|-> <state> <remote_echo>
 *   E <byte> <mode>  -> R <td_escape|-> <tel_iac_escape|->
 *   K <esc> <byte>   -> R <action> <sendhex|->
 *   T <hexhost|-> <hexport|-> <cap> -> R <ret> <spec|->
 *   I                -> R <td_initial|->          ("-" = empty field)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "telnetd_iac.h"
#include "telnet_iac.h"
static void hexout(const unsigned char *p, unsigned n){
    if (!n) { printf("-"); return; }
    for (unsigned i=0;i<n;++i) printf("%02x", p[i]);
}
static unsigned unhex(const char *s, unsigned char *out, unsigned cap){
    unsigned n=0;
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
    static char line[16384];
    static unsigned char buf[8192], acco[8192], accr[8192];
    while (fgets(line, sizeof line, stdin)) {
        char op[8]={0};
        if (sscanf(line, "%7s", op) != 1) continue;
        if (!strcmp(op,"S") || !strcmp(op,"C")) {
            char hex[16384]={0}; unsigned chunk=1;
            sscanf(line, "%*s %16383s %u", hex, &chunk);
            if (!chunk) chunk=1;
            unsigned n = unhex(hex, buf, sizeof buf - 1);
            unsigned on=0, rn=0;
            if (!strcmp(op,"S")) {
                struct td_iac s; td_init(&s);
                for (unsigned base=0; base<n; ) {
                    unsigned lim = base + chunk; if (lim>n) lim=n;
                    for (unsigned i=base;i<lim && on<sizeof acco;i++) {
                        unsigned char o[2], r[3]; unsigned ol=0, rl=0;
                        td_feed(&s, buf[i], o, &ol, r, &rl);
                        for (unsigned k=0;k<ol && on<sizeof acco;k++) acco[on++]=o[k];
                        for (unsigned k=0;k<rl && rn<sizeof accr;k++) accr[rn++]=r[k];
                    }
                    base=lim;
                }
                printf("R "); hexout(acco,on); printf(" "); hexout(accr,rn);
                printf(" %d %d %d\n", s.state, s.sga, s.echo);
            } else {
                struct tel_iac s; tel_iac_init(&s);
                for (unsigned base=0; base<n; ) {
                    unsigned lim = base + chunk; if (lim>n) lim=n;
                    for (unsigned i=base;i<lim && on<sizeof acco;i++) {
                        unsigned char o[2], r[3]; unsigned ol=0, rl=0;
                        tel_iac_feed(&s, buf[i], o, &ol, r, &rl);
                        for (unsigned k=0;k<ol && on<sizeof acco;k++) acco[on++]=o[k];
                        for (unsigned k=0;k<rl && rn<sizeof accr;k++) accr[rn++]=r[k];
                    }
                    base=lim;
                }
                printf("R "); hexout(acco,on); printf(" "); hexout(accr,rn);
                printf(" %d %d\n", s.state, s.remote_echo);
            }
        } else if (!strcmp(op,"E")) {
            unsigned b=0, m=0; sscanf(line, "%*s %u %u", &b, &m);
            unsigned char o[2]; unsigned n1 = td_escape((unsigned char)b, o, (int)m);
            printf("R "); hexout(o,n1);
            unsigned n2 = tel_iac_escape((unsigned char)b, o);
            printf(" "); hexout(o,n2); printf("\n");
        } else if (!strcmp(op,"K")) {
            unsigned esc=0, b=0; sscanf(line, "%*s %u %u", &esc, &b);
            unsigned char send=0xEE; int act = tel_escape_key((int)esc, (unsigned char)b, &send);
            printf("R %d ", act);
            if (act == TEL_KEY_DATA) { unsigned char t=send; hexout(&t,1); } else printf("-");
            printf("\n");
        } else if (!strcmp(op,"T")) {
            char hh[8192]={0}, hp[256]={0}; unsigned cap=0;
            sscanf(line, "%*s %8191s %255s %u", hh, hp, &cap);
            static unsigned char hb[1024], pb[256]; static char spec[1024];
            if (strcmp(hh,"-")) unhex(hh, hb, sizeof hb - 1); else hb[0]=0;
            hb[sizeof hb - 1]=0;
            const char *portarg = NULL;
            if (strcmp(hp,"-")) { unhex(hp, pb, sizeof pb - 1); pb[sizeof pb - 1]=0; portarg=(const char*)pb; }
            if (cap > sizeof spec) cap = sizeof spec;
            int r = telnet_parse_target((const char*)hb, portarg, spec, cap);
            printf("R %d ", r);
            if (r==0) hexout((const unsigned char*)spec, (unsigned)strlen(spec)); else printf("-");
            printf("\n");
        } else if (!strcmp(op,"I")) {
            unsigned char o[6]; unsigned n = td_initial(o);
            printf("R "); hexout(o,n); printf("\n");
        }
        fflush(stdout);
    }
    return 0;
}
"##;

fn build_exe(mode: TipMut) -> Result<PathBuf, String> {
    let tree = tip_tree()?;
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-tip-build-{}-{}", std::process::id(), mode.tag())));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    for fname in ["telnetd_iac.h", "telnet_iac.h"] {
        let hpath = tree.join("apps/maux").join(fname);
        let mut h = std::fs::read_to_string(&hpath).map_err(|e| format!("read {}: {e}", hpath.display()))?;
        if mode.file() == fname {
            h = match mode {
                TipMut::Clean => h,
                TipMut::SgaOnce => patch(&h, "(c == TD_OPT_SGA && !s->sga) || (c == TD_OPT_ECHO && !s->echo)", "(c == TD_OPT_SGA) || (c == TD_OPT_ECHO && !s->echo)", "SgaOnce")?,
                TipMut::ServerWill => patch(&h, "rpy[1] = TD_DONT;", "rpy[1] = TD_DO;", "ServerWill")?,
                TipMut::ClientWillDont => patch(&h, "rpy[1] = TEL_DONT;", "rpy[1] = TEL_DO;", "ClientWillDont")?,
                TipMut::ClientEchoFlag => patch(&h, "if (c == TEL_OPT_ECHO)\n                s->remote_echo = 1;", "if (c == TEL_OPT_SGA)\n                s->remote_echo = 1;", "ClientEchoFlag")?,
                TipMut::ServerCr => patch(&h, "if (c == 0 || c == '\\n')", "if (c == 1 || c == '\\n')", "ServerCr")?,
                TipMut::ClientCr => patch(&h, "if (c == 0) {", "if (c == 1) {", "ClientCr")?,
                TipMut::ServerSbSe => patch(&h, "s->state = (c == TD_SE) ? TDS_DATA : TDS_SB;", "s->state = (c == TD_SE) ? TDS_SB : TDS_DATA;", "ServerSbSe")?,
                TipMut::ClientEscapeFf => patch(&h, "    if (c == TEL_IAC) {\n        out[0] = TEL_IAC;\n        out[1] = TEL_IAC;\n        return 2;\n    }", "    if (c == TEL_IAC) {\n        out[0] = TEL_IAC;\n        out[1] = TEL_IAC;\n        return 1; /* A2-1283 mutation */\n    }", "ClientEscapeFf")?,
                TipMut::TdEscapeLf => patch(&h, "    if (c == '\\n') {\n        out[0] = '\\r';", "    if (c == '\\n') {\n        out[0] = '\\n'; /* A2-1283 mutation */", "TdEscapeLf")?,
                TipMut::TargetPort => patch(&h, "long port = 23;", "long port = 24; /* A2-1283 mutation */", "TargetPort")?,
            };
        }
        std::fs::write(dir.join(fname), &h).map_err(|e| e.to_string())?;
    }
    std::fs::write(dir.join("driver.c"), DRIVER_C).map_err(|e| e.to_string())?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("tip_driver");
    let st = Command::new(&gcc)
        .args(["-std=c99", "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-unused-function", "-no-pie"])
        .arg("-I").arg(&dir)
        .arg(dir.join("driver.c"))
        .arg("-o").arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!("gcc telnet_iac_proto ({}) failed: {}", mode.tag(), String::from_utf8_lossy(&st.stderr)));
    }
    Ok(exe)
}

fn exe(mode: TipMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; 11] = [OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new()];
    S[mode.index()].get_or_init(|| build_exe(mode)).as_ref().map_err(|e| e.clone())
}

// ---- independent Rust reference models ----

const SE: u8 = 240;
const NOP: u8 = 241;
const BRK: u8 = 243;
const IP: u8 = 244;
const SB: u8 = 250;
const WILL: u8 = 251;
const WONT: u8 = 252;
const DO: u8 = 253;
const DONT: u8 = 254;
const IAC: u8 = 255;
const OPT_ECHO: u8 = 1;
const OPT_SGA: u8 = 3;
// server states: DATA0 IAC1 DO2 WILL3 WONT4 DONT5 SB6 SB_IAC7 CR8
// client states: DATA0 IAC1 WILL2 WONT3 DO4 DONT5 SB6 SB_IAC7 CR8

#[derive(Clone)]
struct Td { state: i32, sga: i32, echo: i32 }
impl Td {
    fn new() -> Self { Td { state: 0, sga: 0, echo: 0 } }
    fn feed(&mut self, c: u8, out: &mut Vec<u8>, rpy: &mut Vec<u8>) {
        match self.state {
            0 => {
                if c == IAC { self.state = 1; return; }
                if c == b'\r' { self.state = 8; return; }
                out.push(c);
            }
            8 => {
                self.state = 0;
                if c == 0 || c == b'\n' { out.push(b'\n'); return; }
                out.push(b'\n');
                let (mut o2, mut r2) = (Vec::new(), Vec::new());
                self.feed(c, &mut o2, &mut r2);
                if !o2.is_empty() { out.push(o2[0]); }
                rpy.extend_from_slice(&r2);
            }
            1 => {
                match c {
                    IAC => { out.push(IAC); self.state = 0; }
                    DO => self.state = 2,
                    WILL => self.state = 3,
                    WONT => self.state = 4,
                    DONT => self.state = 5,
                    SB => self.state = 6,
                    BRK | IP => { out.push(0x03); self.state = 0; }
                    _ => self.state = 0,
                }
            }
            2 => {
                self.state = 0;
                if c == OPT_SGA || c == OPT_ECHO {
                    let once = (c == OPT_SGA && self.sga == 0) || (c == OPT_ECHO && self.echo == 0);
                    if once {
                        rpy.extend_from_slice(&[IAC, WILL, c]);
                        if c == OPT_SGA { self.sga = 1; } else { self.echo = 1; }
                    }
                } else {
                    rpy.extend_from_slice(&[IAC, WONT, c]);
                }
            }
            3 => { self.state = 0; rpy.extend_from_slice(&[IAC, DONT, c]); }
            4 | 5 => { self.state = 0; }
            6 => { if c == IAC { self.state = 7; } }
            7 => { self.state = if c == SE { 0 } else { 6 }; }
            _ => {}
        }
    }
}

#[derive(Clone)]
struct Tel { state: i32, remote_echo: i32 }
impl Tel {
    fn new() -> Self { Tel { state: 0, remote_echo: 0 } }
    fn feed(&mut self, c: u8, out: &mut Vec<u8>, rpy: &mut Vec<u8>) {
        match self.state {
            0 => {
                if c == IAC { self.state = 1; return; }
                if c == b'\r' { self.state = 8; return; }
                out.push(c);
            }
            8 => {
                self.state = 0;
                if c == 0 { out.push(b'\r'); return; }
                if c == b'\n' { out.push(b'\n'); return; }
                let (mut o2, mut r2) = (Vec::new(), Vec::new());
                self.feed(c, &mut o2, &mut r2);
                out.push(b'\r');
                if !o2.is_empty() { out.push(o2[0]); }
                rpy.extend_from_slice(&r2);
            }
            1 => {
                match c {
                    IAC => { out.push(IAC); self.state = 0; }
                    WILL => self.state = 2,
                    WONT => self.state = 3,
                    DO => self.state = 4,
                    DONT => self.state = 5,
                    SB => self.state = 6,
                    _ => self.state = 0,
                }
            }
            2 => {
                self.state = 0;
                if c == OPT_SGA || c == OPT_ECHO {
                    rpy.extend_from_slice(&[IAC, DO, c]);
                    if c == OPT_ECHO { self.remote_echo = 1; }
                } else {
                    rpy.extend_from_slice(&[IAC, DONT, c]);
                }
            }
            3 => { self.state = 0; if c == OPT_ECHO { self.remote_echo = 0; } }
            4 => { self.state = 0; rpy.extend_from_slice(&[IAC, WONT, c]); }
            5 => { self.state = 0; }
            6 => { if c == IAC { self.state = 7; } }
            7 => { self.state = if c == SE { 0 } else { 6 }; }
            _ => {}
        }
    }
}

fn model_server(bytes: &[u8]) -> (Vec<u8>, Vec<u8>, i32, i32, i32) {
    let mut s = Td::new();
    let (mut o, mut r) = (Vec::new(), Vec::new());
    for &c in bytes { s.feed(c, &mut o, &mut r); }
    (o, r, s.state, s.sga, s.echo)
}
fn model_client(bytes: &[u8]) -> (Vec<u8>, Vec<u8>, i32, i32) {
    let mut s = Tel::new();
    let (mut o, mut r) = (Vec::new(), Vec::new());
    for &c in bytes { s.feed(c, &mut o, &mut r); }
    (o, r, s.state, s.remote_echo)
}
fn model_td_escape(c: u8, mode: i32) -> Vec<u8> {
    if mode == 0 { return vec![c]; }
    if c == IAC { return vec![IAC, IAC]; }
    if c == b'\n' { return vec![b'\r', b'\n']; }
    vec![c]
}
fn model_tel_escape(c: u8) -> Vec<u8> {
    if c == IAC { vec![IAC, IAC] } else { vec![c] }
}
/// tel_escape_key: (action, send). actions ESC0 DATA1 QUIT2 BRK3 HELP4 RESUME5
fn model_escape_key(esc: i32, c: u8) -> (i32, Option<u8>) {
    if esc == 0 {
        if c == 0x1D { return (0, None); }
        return (1, Some(c));
    }
    match c {
        b'q' | b'Q' => (2, None),
        0x1D => (1, Some(0x1D)),
        b'b' | b'B' => (3, None),
        b'?' | b'h' | b'H' => (4, None),
        _ => (5, None),
    }
}
fn model_target(hostarg: &[u8], portarg: Option<&[u8]>, cap: usize) -> (i32, Vec<u8>) {
    // hostarg/portarg are NUL-free C strings in our patterns (no NUL bytes).
    let parse_port = |s: &[u8]| -> Option<i64> {
        if s.is_empty() { return None; }
        // strtol: leading whitespace/sign accepted by C; patterns avoid them,
        // but mirror strtol prefix rules: optional ws/sign then digits, whole rest.
        let mut i = 0;
        while i < s.len() && matches!(s[i], b' ' | b'\t' | b'\n' | 0x0B | 0x0C | b'\r') { i += 1; }
        let mut neg = false;
        if i < s.len() && (s[i] == b'+' || s[i] == b'-') { neg = s[i] == b'-'; i += 1; }
        if i >= s.len() || !s[i].is_ascii_digit() { return None; }
        let mut v: i64 = 0;
        while i < s.len() && s[i].is_ascii_digit() {
            v = v.saturating_mul(10).saturating_add((s[i] - b'0') as i64);
            i += 1;
        }
        if i != s.len() { return None; }
        Some(if neg { -v } else { v })
    };
    if hostarg.is_empty() { return (-1, Vec::new()); }
    let (mut host, mut port): (&[u8], i64) = (hostarg, 23);
    if let Some(pos) = hostarg.iter().rposition(|&x| x == b':') {
        if pos + 1 >= hostarg.len() || portarg.is_some() { return (-1, Vec::new()); }
        match parse_port(&hostarg[pos + 1..]) {
            Some(p) if (1..=65535).contains(&p) => { port = p; }
            _ => return (-1, Vec::new()),
        }
        host = &hostarg[..pos];
    } else if let Some(pa) = portarg {
        match parse_port(pa) {
            Some(p) if (1..=65535).contains(&p) => { port = p; }
            _ => return (-1, Vec::new()),
        }
    }
    if host.is_empty() || host.len() >= 128 { return (-1, Vec::new()); }
    if host.iter().any(|&ch| ch <= b' ' || ch == 0x7F) { return (-1, Vec::new()); }
    let pbuf = port.to_string();
    if 10 + host.len() + pbuf.len() + 1 > cap { return (-1, Vec::new()); }
    let mut spec = b"N:TCP://".to_vec();
    spec.extend_from_slice(host);
    spec.push(b':');
    spec.extend_from_slice(pbuf.as_bytes());
    (0, spec)
}

fn hexs(bytes: &[u8]) -> String {
    if bytes.is_empty() { return "-".to_string(); }
    bytes.iter().map(|b| format!("{b:02x}")).collect()
}
fn fnv(bytes: &[u8]) -> u32 {
    let mut h: u32 = 0x811c9dc5;
    for &b in bytes { h ^= b as u32; h = h.wrapping_mul(0x01000193); }
    h
}

fn server_stream(p: u8) -> Vec<u8> {
    match p {
        0 => vec![IAC, DO, OPT_SGA, IAC, DO, OPT_SGA, IAC, DO, OPT_ECHO, IAC, DO, OPT_ECHO, IAC, DO, 24, b'h', b'i'],
        1 => vec![IAC, WILL, 24, IAC, WILL, OPT_ECHO, IAC, WONT, 1, IAC, DONT, 1, b'x'],
        2 => vec![IAC, IAC, b'A', IAC, BRK, IAC, IP, IAC, NOP, IAC, SE, 0, 1, 127, 128, 254],
        3 => vec![IAC, SB, 24, 1, IAC, IAC, 65, IAC, SE, b'x', IAC, SB, 3, b'y'],
        4 => vec![b'\r', 0, b'\r', b'\n', b'\r', b'A', b'\r', IAC, DO, OPT_SGA],
        5 => vec![b'a', IAC],
        6 => vec![IAC, DO],
        7 => vec![IAC, SB, 1, 2, 3],
        8 => vec![b'\r', b'\r', b'\n', b'b'],
        9 => vec![IAC, WILL, OPT_SGA, IAC, DO, OPT_SGA],
        10 => vec![IAC, IAC, IAC, IAC, IAC, IAC],
        11 => vec![b'\r', IAC, IAC, b'\r', 0],
        12 => vec![IAC, SB, IAC, SE, b'z', IAC, SB, IAC, IAC, IAC, SE, b'w'],
        13 => b"hello\r\nworld\rX\n".to_vec(),
        14 => vec![IAC, DO, 0, IAC, DO, 255, IAC, WILL, 255],
        _ => vec![IAC, SB, 0, IAC, DO, 1, b'q'],
    }
}
fn client_stream(p: u8) -> Vec<u8> {
    match p {
        0 => vec![IAC, WILL, OPT_ECHO, IAC, WILL, OPT_SGA, IAC, WILL, 24, IAC, WONT, OPT_ECHO, IAC, DO, 1, IAC, DONT, 1, b'x'],
        1 => vec![IAC, IAC, b'A', IAC, NOP, IAC, BRK, IAC, SB, 24, IAC, IAC, 66, IAC, SE, b'o', b'k'],
        2 => vec![b'\r', 0, b'\r', b'\n', b'\r', b'x', b'\r', IAC, WILL, OPT_ECHO],
        3 => vec![b'a', IAC],
        4 => vec![IAC, WILL],
        5 => vec![IAC, SB, 1, 2],
        6 => vec![b'\r'],
        7 => vec![IAC, WONT, OPT_SGA, IAC, WONT, OPT_ECHO, IAC, WILL, OPT_ECHO],
        8 => vec![IAC, DO, OPT_SGA, IAC, DO, OPT_ECHO],
        9 => vec![IAC, IAC, IAC, IAC],
        10 => vec![b'\r', b'\r', 0, b'\r', b'\n'],
        11 => b"hi\r\nthere\rY\n".to_vec(),
        12 => vec![0, 1, 2, 127, 128, 254, IAC, SE, b'z'],
        13 => vec![IAC, SB, IAC, SE, b'w', IAC, SB, IAC, IAC, 65, IAC, SE],
        14 => vec![IAC, WILL, 0, IAC, WILL, 255, IAC, DO, 255],
        _ => vec![IAC, IP, IAC, 241, b'q'],
    }
}
const ESC_BYTES: [u8; 8] = [IAC, b'\n', b'\r', b'A', 0, 0x03, 0x80, b' '];
const KEY_BYTES: [u8; 10] = [b'q', b'Q', 0x1D, b'b', b'B', b'?', b'h', b'H', b'x', 0x00];
const CAPS: [usize; 6] = [8, 16, 23, 24, 32, 256];

fn target_case(p: u8) -> (Vec<u8>, Option<Vec<u8>>) {
    match p {
        0 => (b"example.com".to_vec(), None),
        1 => (b"host:2323".to_vec(), None),
        2 => (b"host".to_vec(), Some(b"2323".to_vec())),
        3 => (b"host:0".to_vec(), None),
        4 => (b"host:65536".to_vec(), None),
        5 => (b"host:abc".to_vec(), None),
        6 => (Vec::new(), None),
        7 => (b"ho st".to_vec(), Some(b"23".to_vec())),
        8 => (b"host:".to_vec(), None),
        9 => (b"host:23".to_vec(), Some(b"24".to_vec())),
        10 => (b":23".to_vec(), None),
        _ => (vec![b'a'; 128], Some(b"23".to_vec())),
    }
}
fn random_stream(b: u8, c: u8, d: u8) -> Vec<u8> {
    let table: [u8; 20] = [IAC, IAC, DO, WILL, WONT, DONT, SB, SE, BRK, IP, b'\r', 0, b'\n', OPT_SGA, OPT_ECHO, 24, b'A', b'x', 0xFF, 1];
    let mut s: u32 = ((b as u32) << 16) | ((c as u32) << 8) | d as u32 | 0xA2;
    let mut v = Vec::new();
    for _ in 0..24 {
        s = s.wrapping_mul(1664525).wrapping_add(1013904223);
        let r = (s >> 24) as u8;
        v.push(if r % 4 == 0 { (s >> 8) as u8 } else { table[(r % 20) as usize] });
    }
    v
}

fn signature_for(group: &str) -> &'static str {
    match group {
        "server_do" => "tip:server_do",
        "server_will" => "tip:server_will",
        "client_will" => "tip:client_will",
        "server_cr" => "tip:server_cr",
        "client_cr" => "tip:client_cr",
        "server_sb" => "tip:server_sb",
        "client_sb" => "tip:client_sb",
        "client_escape" => "tip:client_escape",
        "server_escape" => "tip:server_escape",
        "target" => "tip:target",
        "escape_key" => "tip:escape_key",
        _ => "tip:mismatch",
    }
}
fn server_group(p: u8) -> &'static str {
    match p { 0 | 9 | 14 => "server_do", 1 => "server_will", 3 | 12 => "server_sb", 4 | 8 | 11 => "server_cr", _ => "server_feed" }
}
fn client_group(p: u8) -> &'static str {
    match p { 0 | 7 | 14 => "client_will", 2 | 10 => "client_cr", 1 | 13 => "client_sb", _ => "client_feed" }
}

/// Public run result for the campaign harness.
#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct TipRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn run_case(case: &TipCase, mode: TipMut) -> Result<TipRun, String> {
    if !pins_ok() {
        return Ok(TipRun { passed: false, failure_signature: Some("tip:pin".into()), transcript_sha: String::new() });
    }
    let exe_path = exe(mode)?;
    let mut input = String::new();
    let mut expected: Vec<String> = Vec::new();
    let mut line_group: Vec<&'static str> = Vec::new();
    // td_initial line first so the initial-negotiation bytes are pinned too.
    input.push_str("I\n");
    expected.push(format!("R {}", hexs(&[IAC, WILL, OPT_SGA, IAC, WILL, OPT_ECHO])));
    line_group.push("server_feed");
    for inp in &case.inputs {
        match inp.kind {
            0 => {
                let bytes = server_stream(inp.a);
                let (o, r, st, sga, echo) = model_server(&bytes);
                input.push_str(&format!("S {} 1\n", hexs_raw(&bytes)));
                expected.push(format!("R {} {} {st} {sga} {echo}", hexs(&o), hexs(&r)));
                line_group.push(server_group(inp.a));
            }
            1 => {
                let bytes = client_stream(inp.a);
                let (o, r, st, re) = model_client(&bytes);
                input.push_str(&format!("C {} 1\n", hexs_raw(&bytes)));
                expected.push(format!("R {} {} {st} {re}", hexs(&o), hexs(&r)));
                line_group.push(client_group(inp.a));
            }
            2 => {
                let byte = ESC_BYTES[(inp.a % 8) as usize];
                input.push_str(&format!("E {byte} {}\n", inp.b));
                expected.push(format!("R {} {}", hexs(&model_td_escape(byte, inp.b as i32)), hexs(&model_tel_escape(byte))));
                line_group.push(if byte == IAC { "client_escape" } else if byte == b'\n' { "server_escape" } else { "escape" });
            }
            3 => {
                let byte = KEY_BYTES[(inp.a % 10) as usize];
                let (act, send) = model_escape_key(inp.b as i32, byte);
                input.push_str(&format!("K {} {byte}\n", inp.b));
                expected.push(format!("R {act} {}", match send { Some(s) => hexs(&[s]), None => "-".to_string() }));
                line_group.push("escape_key");
            }
            4 => {
                let (host, port) = target_case(inp.a);
                let cap = CAPS[(inp.b % 6) as usize];
                let (r, spec) = model_target(&host, port.as_deref(), cap);
                let h = if host.is_empty() { "-".to_string() } else { hexs_raw(&host) };
                let p = port.as_ref().map(|x| hexs_raw(x)).unwrap_or_else(|| "-".to_string());
                input.push_str(&format!("T {h} {p} {cap}\n"));
                expected.push(format!("R {r} {}", if r == 0 { hexs(&spec) } else { "-".to_string() }));
                line_group.push("target");
            }
            5 => {
                let bytes = random_stream(inp.b, inp.c, inp.d);
                let (o, r, st, sga, echo) = model_server(&bytes);
                input.push_str(&format!("S {} 1\n", hexs_raw(&bytes)));
                expected.push(format!("R {} {} {st} {sga} {echo}", hexs(&o), hexs(&r)));
                line_group.push("server_feed");
            }
            6 => {
                let bytes = random_stream(inp.b, inp.c, inp.d);
                let (o, r, st, re) = model_client(&bytes);
                input.push_str(&format!("C {} 1\n", hexs_raw(&bytes)));
                expected.push(format!("R {} {} {st} {re}", hexs(&o), hexs(&r)));
                line_group.push("client_feed");
            }
            _ => {
                // kind 7 chunk invariance: even a = server pattern, odd = client.
                if inp.a % 2 == 0 {
                    let bytes = server_stream(inp.a);
                    let (o, r, st, sga, echo) = model_server(&bytes);
                    input.push_str(&format!("S {} {}\n", hexs_raw(&bytes), inp.b));
                    expected.push(format!("R {} {} {st} {sga} {echo}", hexs(&o), hexs(&r)));
                    line_group.push(server_group(inp.a));
                } else {
                    let bytes = client_stream(inp.a);
                    let (o, r, st, re) = model_client(&bytes);
                    input.push_str(&format!("C {} {}\n", hexs_raw(&bytes), inp.b));
                    expected.push(format!("R {} {} {st} {re}", hexs(&o), hexs(&r)));
                    line_group.push(client_group(inp.a));
                }
            }
        }
    }
    static CTR: AtomicU64 = AtomicU64::new(0);
    let sp = std::process::id() as u64 * 1_000_000 + CTR.fetch_add(1, Ordering::Relaxed);
    let in_path = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-tip-{sp}.in")));
    std::fs::write(&in_path, &input).map_err(|e| e.to_string())?;
    let fin = std::fs::File::open(&in_path).map_err(|e| e.to_string())?;
    let out = Command::new(exe_path).stdin(Stdio::from(fin)).output().map_err(|e| format!("spawn driver: {e}"))?;
    let _ = std::fs::remove_file(&in_path);
    if !out.status.success() {
        return Ok(TipRun { passed: false, failure_signature: Some("tip:driver_crash".into()), transcript_sha: String::new() });
    }
    let stdout = String::from_utf8_lossy(&out.stdout);
    let actual: Vec<&str> = stdout.lines().collect();
    let mut failure: Option<String> = None;
    for i in 0..expected.len().max(actual.len()) {
        let e = expected.get(i).map(|s| s.as_str()).unwrap_or("");
        let a = actual.get(i).copied().unwrap_or("");
        if e != a {
            if std::env::var_os("A2_TIP_DEBUG").is_some() {
                eprintln!("TIP MISMATCH line {i}: expected {e:?} actual {a:?}");
            }
            let group = line_group.get(i).copied().unwrap_or("mismatch");
            failure = Some(signature_for(group).to_string());
            break;
        }
    }
    let sha = format!("{:x}", fnv(stdout.as_bytes()));
    Ok(TipRun { passed: failure.is_none(), failure_signature: failure, transcript_sha: sha })
}

/// Raw hex for driver input fields (empty input uses "-" sentinel upstream).
fn hexs_raw(bytes: &[u8]) -> String {
    bytes.iter().map(|b| format!("{b:02x}")).collect()
}

pub fn run_tip(case: &TipCase, mode: TipMut) -> Result<TipRun, String> {
    run_case(case, mode)
}

pub fn run_tip_clean(case: &TipCase, _mutate: bool) -> Result<TipRun, String> {
    run_case(case, TipMut::Clean)
}

pub fn tip_witness_case() -> TipCase {
    TipCase {
        inputs: vec![
            TipInput { kind: 0, a: 0, b: 0, c: 0, d: 0 },
            TipInput { kind: 0, a: 1, b: 0, c: 0, d: 0 },
            TipInput { kind: 1, a: 0, b: 0, c: 0, d: 0 },
            TipInput { kind: 0, a: 4, b: 0, c: 0, d: 0 },
            TipInput { kind: 1, a: 2, b: 0, c: 0, d: 0 },
            TipInput { kind: 0, a: 3, b: 0, c: 0, d: 0 },
            TipInput { kind: 2, a: 0, b: 1, c: 0, d: 0 },
            TipInput { kind: 2, a: 1, b: 1, c: 0, d: 0 },
            TipInput { kind: 4, a: 0, b: 5, c: 0, d: 0 },
        ],
    }
}

pub const TIP_MAX: usize = TIP_MAX_INPUTS;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = tip_witness_case();
        assert!(case.in_support());
        let r = run_tip(&case, TipMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = tip_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in TIP_MUTATIONS {
            let r = run_tip(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            let sig = r.failure_signature.expect("signature");
            sigs.insert(sig);
        }
        eprintln!("TIP distinct signatures ({}) : {:?}", sigs.len(), sigs);
        assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
    }
}




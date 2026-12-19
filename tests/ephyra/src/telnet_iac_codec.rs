//! ROCK Slice 42 `telnet_iac_codec` (A2-1275): pin the production
//! Telnet IAC engines (`apps/maux/telnet_iac.h` client and
//! `apps/maux/telnetd_iac.h` server, read-only a2-1263 `4773466`)
//! HOST-side by host-compiling the real headers unchanged and driving
//! `tel_iac_feed`/`td_feed` (plus `tel_iac_escape`/`td_escape`/
//! `td_initial`) over a hex op protocol. Independent Rust reference
//! models (`ClientModel`/`ServerModel`) predict exact decoded bytes,
//! reply bytes, final state and flags. Every inbound stream is fed at
//! several chunk sizes (whole, 1, 2, 3, 7, huge); all chunkings must
//! produce the identical transcript (chunk-boundary invariance).
//!
//! Pinned contracts:
//! * `IAC IAC` -> literal `0xFF`; other lone `IAC <cmd>` (NOP etc.)
//!   ignored. Client: WILL SGA/ECHO -> DO (+`remote_echo` on ECHO),
//!   unknown WILL -> DONT, WONT ECHO clears `remote_echo`, DO -> WONT,
//!   WONT/DONT never answered. Server: DO SGA/ECHO -> WILL once per
//!   option (loop guard, `sga`/`echo` flags), unknown DO -> WONT,
//!   any WILL -> DONT, WONT/DONT silent, `IAC BRK`/`IAC IP` -> `0x03`.
//! * `IAC SB ... IAC SE` payload is skipped bytewise with NO buffer
//!   (unbounded: pinned to 400 payload bytes); embedded `IAC IAC`
//!   does not end it, `IAC <non-SE>` inside SB returns to SB, truncated
//!   SB leaves the engine in SB/SB_IAC at end of stream.
//! * CR handling differs by side: client CR NUL -> CR, CR LF -> LF,
//!   bare CR -> CR then reprocess; server CR NUL/CR LF/bare CR -> LF
//!   (bare CR still reprocesses the next byte).
//! * Outbound: client escapes only `0xFF`; server telnet mode escapes
//!   `0xFF` and `\n`->CRLF, raw mode is byte-transparent; server
//!   initial negotiation is exactly `IAC WILL SGA, IAC WILL ECHO`.

use crate::case::{TioCase, TioInput, TIO_MAX_INPUTS};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::OnceLock;

/// Revision markers for the fail-closed source pin.
const TIO_MARKERS: [(&str, &str); 4] = [
    ("apps/maux/telnet_iac.h", "static void tel_iac_feed("),
    ("apps/maux/telnetd_iac.h", "static void td_feed("),
    ("apps/maux/telnet_host_test.c", "telnet-host-test: ALL PASS"),
    ("apps/maux/telnetd_host_test.c", "telnetd-host-test: ALL PASS"),
];

/// Exact SHA-256 of the pinned headers at a2-1263 `4773466`
/// (verified byte-identical in this worktree's base `edfdb51`).
const TIO_CLIENT_SHA: &str = "a3c9953bd21e6ece65085c25a777510d62d04aea2bb95322d073f09cbf5003c9";
const TIO_SERVER_SHA: &str = "c153b4e1971af578d5781c0c5aeefb21cfded5e825defb4bec779f6dd270e8bf";

/// Resolve the pinned tree (`$A2_TELNET_TREE`, sibling `a2-1263`,
/// then this worktree root, which carries byte-identical headers).
pub fn tio_tree() -> Result<PathBuf, String> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_TELNET_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1263"));
    }
    cands.push(root);
    let mut tried = Vec::new();
    for p in cands {
        if TIO_MARKERS.iter().all(|(f, needle)| {
            std::fs::read_to_string(p.join(f)).map(|t| t.contains(needle)).unwrap_or(false)
        }) {
            return Ok(p);
        }
        tried.push(p.display().to_string());
    }
    Err(format!("no pinned telnet tree ({}); set A2_TELNET_TREE", tried.join(", ")))
}

fn sha256_hex(bytes: &[u8]) -> String {
    crate::sha256::sha256_hex(bytes)
}

/// Fail-closed source pins against the pinned telnet headers.
pub fn tio_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let c = std::fs::read(tree.join("apps/maux/telnet_iac.h")).unwrap_or_default();
    let s = std::fs::read(tree.join("apps/maux/telnetd_iac.h")).unwrap_or_default();
    let (ct, st) = (String::from_utf8_lossy(&c).into_owned(), String::from_utf8_lossy(&s).into_owned());
    vec![
        ("client_sha", sha256_hex(&c) == TIO_CLIENT_SHA),
        ("server_sha", sha256_hex(&s) == TIO_SERVER_SHA),
        ("client_states", ct.contains("TELST_SB_IAC") && ct.contains("TELST_CR")),
        ("client_will_accept", ct.contains("if (c == TEL_OPT_SGA || c == TEL_OPT_ECHO)")),
        ("client_sga_echo_opts", ct.contains("#define TEL_OPT_ECHO 1") && ct.contains("#define TEL_OPT_SGA  3")),
        ("server_once_guard", st.contains("if ((c == TD_OPT_SGA && !s->sga) || (c == TD_OPT_ECHO && !s->echo))")),
        ("server_brk_ip", st.contains("case TD_BRK:") && st.contains("case TD_IP:")),
        ("server_initial", st.contains("static unsigned td_initial(")),
        ("sb_se_both", ct.contains("(c == TEL_SE) ? TELST_DATA : TELST_SB") && st.contains("(c == TD_SE) ? TDS_DATA : TDS_SB")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| tio_tree().map(|t| tio_pins(&t).iter().all(|(_, ok)| *ok)).unwrap_or(false))
}

/// One mutation of the pinned telnet headers (temp copy only).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum TioMut {
    Clean,
    /// Client WILL SGA/ECHO no longer accepted (always DONT).
    ClientWillRefuse,
    /// Client answers WONT (loop guard removed).
    ClientWontAnswers,
    /// Server DO SGA/ECHO replied every time (once-guard removed).
    ServerDoRepeats,
    /// SB_IAC ends subnegotiation on any byte after IAC (payload leaks).
    SbEndsEarly,
    /// Client CR NUL decodes to LF instead of CR.
    ClientCrNulLf,
    /// Server telnet-mode escape drops the doubled 0xFF.
    ServerEscapeFF,
}

pub const TIO_MUTATIONS: [TioMut; 6] = [
    TioMut::ClientWillRefuse,
    TioMut::ClientWontAnswers,
    TioMut::ServerDoRepeats,
    TioMut::SbEndsEarly,
    TioMut::ClientCrNulLf,
    TioMut::ServerEscapeFF,
];

impl TioMut {
    fn tag(self) -> &'static str {
        match self {
            TioMut::Clean => "clean",
            TioMut::ClientWillRefuse => "client-will-refuse",
            TioMut::ClientWontAnswers => "client-wont-answers",
            TioMut::ServerDoRepeats => "server-do-repeats",
            TioMut::SbEndsEarly => "sb-ends-early",
            TioMut::ClientCrNulLf => "client-cr-nul-lf",
            TioMut::ServerEscapeFF => "server-escape-ff",
        }
    }
    fn index(self) -> usize {
        match self {
            TioMut::Clean => 0,
            TioMut::ClientWillRefuse => 1,
            TioMut::ClientWontAnswers => 2,
            TioMut::ServerDoRepeats => 3,
            TioMut::SbEndsEarly => 4,
            TioMut::ClientCrNulLf => 5,
            TioMut::ServerEscapeFF => 6,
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
/* a2-ephyra telnet_iac_codec driver: host-compiles the real
 * telnet_iac.h + telnetd_iac.h and executes hex lines from stdin:
 *   F <eng> <chunk> <hex>   -> R <outhex> <rpyhex> <state> <f1> <f2>
 *   E <eng> <mode> <hex>    -> X <escapdhex>
 *   I                       -> N <hex>   (td_initial)
 * eng 0=client 1=server; chunk 0=whole input, else chunk size.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "telnet_iac.h"
#include "telnetd_iac.h"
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
    static char line[8192];
    static unsigned char in[4096], outb[8192], rpyb[8192];
    while (fgets(line, sizeof line, stdin)) {
        char op[8]={0};
        if (sscanf(line, "%7s", op) != 1) continue;
        if (!strcmp(op,"F")) {
            unsigned eng=0, chunk=0;
            char hex[8192]={0};
            sscanf(line, "%*s %u %u %8191s", &eng, &chunk, hex);
            unsigned n = unhex(hex, in, sizeof in);
            unsigned olen=0, rlen=0;
            struct tel_iac cs; struct td_iac ss;
            tel_iac_init(&cs); td_init(&ss);
            unsigned step = chunk ? chunk : (n ? n : 1);
            for (unsigned base=0; base<n; ) {
                unsigned lim = base + step; if (lim>n) lim=n;
                for (unsigned i=base;i<lim;++i) {
                    unsigned char o[2], r[3]; unsigned ol=0, rl=0;
                    if (eng==0) tel_iac_feed(&cs, in[i], o, &ol, r, &rl);
                    else td_feed(&ss, in[i], o, &ol, r, &rl);
                    for (unsigned k=0;k<ol && olen<sizeof outb;++k) outb[olen++]=o[k];
                    for (unsigned k=0;k<rl && rlen<sizeof rpyb;++k) rpyb[rlen++]=r[k];
                }
                base=lim;
            }
            printf("R "); hexout(outb, olen); printf(" "); hexout(rpyb, rlen);
            if (eng==0) printf(" %d %d 0\n", cs.state, cs.remote_echo);
            else printf(" %d %d %d\n", ss.state, ss.sga, ss.echo);
        } else if (!strcmp(op,"E")) {
            unsigned eng=0, mode=0;
            char hex[8192]={0};
            sscanf(line, "%*s %u %u %8191s", &eng, &mode, hex);
            unsigned n = unhex(hex, in, sizeof in);
            unsigned olen=0;
            for (unsigned i=0;i<n;++i) {
                unsigned char e[2]; unsigned m;
                if (eng==0) m = tel_iac_escape(in[i], e);
                else m = td_escape(in[i], e, (int)mode);
                for (unsigned k=0;k<m && olen<sizeof outb;++k) outb[olen++]=e[k];
            }
            printf("X "); hexout(outb, olen); printf("\n");
        } else if (!strcmp(op,"I")) {
            unsigned char initb[8]; unsigned n = td_initial(initb);
            printf("N "); hexout(initb, n); printf("\n");
        }
        fflush(stdout);
    }
    return 0;
}
"##;

fn build_dir(mode: TioMut) -> PathBuf {
    crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-tio-build-{}-{}", std::process::id(), mode.tag())))
}

fn build_exe(mode: TioMut) -> Result<PathBuf, String> {
    let tree = tio_tree()?;
    let dir = build_dir(mode);
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let cpath = tree.join("apps/maux/telnet_iac.h");
    let spath = tree.join("apps/maux/telnetd_iac.h");
    let mut client = std::fs::read_to_string(&cpath).map_err(|e| format!("read {}: {e}", cpath.display()))?;
    let mut server = std::fs::read_to_string(&spath).map_err(|e| format!("read {}: {e}", spath.display()))?;
    match mode {
        TioMut::Clean => {}
        TioMut::ClientWillRefuse => {
            client = patch(&client, "        if (c == TEL_OPT_SGA || c == TEL_OPT_ECHO) {", "        if (0) { /* A2-1275 mutation */", "ClientWillRefuse")?;
        }
        TioMut::ClientWontAnswers => {
            client = patch(&client, "    case TELST_WONT:\n        s->state = TELST_DATA;\n        if (c == TEL_OPT_ECHO)\n            s->remote_echo = 0;\n        return;                             /* never answer WONT (loop guard) */",
                "    case TELST_WONT:\n        s->state = TELST_DATA;\n        if (c == TEL_OPT_ECHO)\n            s->remote_echo = 0;\n        rpy[0] = TEL_IAC; rpy[1] = TEL_DONT; rpy[2] = c; *rpy_len = 3; /* A2-1275 mutation */\n        return;", "ClientWontAnswers")?;
        }
        TioMut::ServerDoRepeats => {
            server = patch(&server, "            if ((c == TD_OPT_SGA && !s->sga) || (c == TD_OPT_ECHO && !s->echo)) {", "            if (c == TD_OPT_SGA || c == TD_OPT_ECHO) { /* A2-1275 mutation */", "ServerDoRepeats")?;
        }
        TioMut::SbEndsEarly => {
            client = patch(&client, "        s->state = (c == TEL_SE) ? TELST_DATA : TELST_SB;", "        s->state = TELST_DATA; /* A2-1275 mutation */", "SbEndsEarly")?;
        }
        TioMut::ClientCrNulLf => {
            client = patch(&client, "        if (c == 0) {                       /* CR NUL -> CR */\n            out[0] = '\\r';", "        if (c == 0) {                       /* CR NUL -> CR */\n            out[0] = '\\n'; /* A2-1275 mutation */", "ClientCrNulLf")?;
        }
        TioMut::ServerEscapeFF => {
            server = patch(&server, "    if (c == TD_IAC) {\n        out[0] = TD_IAC;\n        out[1] = TD_IAC;\n        return 2;\n    }", "    if (c == TD_IAC) {\n        out[0] = TD_IAC;\n        return 1; /* A2-1275 mutation */\n    }", "ServerEscapeFF")?;
        }
    }
    std::fs::write(dir.join("telnet_iac.h"), &client).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("telnetd_iac.h"), &server).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("driver.c"), DRIVER_C).map_err(|e| e.to_string())?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("tio_driver");
    let st = Command::new(&gcc)
        .args(["-std=c99", "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter", "-no-pie"])
        .arg("-I").arg(&dir)
        .arg(dir.join("driver.c"))
        .arg("-o").arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!("gcc telnet_iac_codec ({}) failed: {}", mode.tag(), String::from_utf8_lossy(&st.stderr)));
    }
    Ok(exe)
}

fn exe(mode: TioMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; 7] = [OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new()];
    S[mode.index()].get_or_init(|| build_exe(mode)).as_ref().map_err(|e| e.clone())
}

// ---- independent Rust reference models ----

const IAC: u8 = 255;
const SE: u8 = 240;
const BRK: u8 = 243;
const IP: u8 = 244;
const SB: u8 = 250;
const WILL: u8 = 251;
const WONT: u8 = 252;
const DO: u8 = 253;
const DONT: u8 = 254;
const OPT_ECHO: u8 = 1;
const OPT_SGA: u8 = 3;

// client states: DATA0 IAC1 WILL2 WONT3 DO4 DONT5 SB6 SB_IAC7 CR8
// server states: DATA0 IAC1 DO2 WILL3 WONT4 DONT5 SB6 SB_IAC7 CR8

#[derive(Clone, Debug, Default, PartialEq)]
struct FeedOut {
    out: Vec<u8>,
    rpy: Vec<u8>,
    state: u32,
    f1: u32,
    f2: u32,
}

#[derive(Clone, Debug)]
struct ClientModel {
    state: u32,
    remote_echo: bool,
}

impl ClientModel {
    fn new() -> Self {
        ClientModel { state: 0, remote_echo: false }
    }
    fn feed(&mut self, stream: &[u8]) -> FeedOut {
        let mut res = FeedOut::default();
        for &c in stream {
            self.step(c, &mut res.out, &mut res.rpy);
        }
        res.state = self.state;
        res.f1 = self.remote_echo as u32;
        res
    }
    fn step(&mut self, c: u8, out: &mut Vec<u8>, rpy: &mut Vec<u8>) {
        match self.state {
            0 => {
                if c == IAC {
                    self.state = 1;
                } else if c == b'\r' {
                    self.state = 8;
                } else {
                    out.push(c);
                }
            }
            8 => {
                self.state = 0;
                if c == 0 {
                    out.push(b'\r');
                } else if c == b'\n' {
                    out.push(b'\n');
                } else {
                    out.push(b'\r');
                    self.step(c, out, rpy);
                }
            }
            1 => {
                match c {
                    IAC => {
                        out.push(IAC);
                        self.state = 0;
                    }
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
                    rpy.extend([IAC, DO, c]);
                    if c == OPT_ECHO {
                        self.remote_echo = true;
                    }
                } else {
                    rpy.extend([IAC, DONT, c]);
                }
            }
            3 => {
                self.state = 0;
                if c == OPT_ECHO {
                    self.remote_echo = false;
                }
            }
            4 => {
                self.state = 0;
                rpy.extend([IAC, WONT, c]);
            }
            5 => {
                self.state = 0;
            }
            6 => {
                if c == IAC {
                    self.state = 7;
                }
            }
            7 => {
                self.state = if c == SE { 0 } else { 6 };
            }
            _ => unreachable!(),
        }
    }
}

#[derive(Clone, Debug)]
struct ServerModel {
    state: u32,
    sga: bool,
    echo: bool,
}

impl ServerModel {
    fn new() -> Self {
        ServerModel { state: 0, sga: false, echo: false }
    }
    fn feed(&mut self, stream: &[u8]) -> FeedOut {
        let mut res = FeedOut::default();
        for &c in stream {
            self.step(c, &mut res.out, &mut res.rpy);
        }
        res.state = self.state;
        res.f1 = self.sga as u32;
        res.f2 = self.echo as u32;
        res
    }
    fn step(&mut self, c: u8, out: &mut Vec<u8>, rpy: &mut Vec<u8>) {
        match self.state {
            0 => {
                if c == IAC {
                    self.state = 1;
                } else if c == b'\r' {
                    self.state = 8;
                } else {
                    out.push(c);
                }
            }
            8 => {
                self.state = 0;
                if c == 0 || c == b'\n' {
                    out.push(b'\n');
                } else {
                    out.push(b'\n');
                    self.step(c, out, rpy);
                }
            }
            1 => {
                match c {
                    IAC => {
                        out.push(IAC);
                        self.state = 0;
                    }
                    DO => self.state = 2,
                    WILL => self.state = 3,
                    WONT => self.state = 4,
                    DONT => self.state = 5,
                    SB => self.state = 6,
                    BRK | IP => {
                        out.push(0x03);
                        self.state = 0;
                    }
                    _ => self.state = 0,
                }
            }
            2 => {
                self.state = 0;
                if c == OPT_SGA || c == OPT_ECHO {
                    let first = if c == OPT_SGA { !self.sga } else { !self.echo };
                    if first {
                        rpy.extend([IAC, WILL, c]);
                        if c == OPT_SGA {
                            self.sga = true;
                        } else {
                            self.echo = true;
                        }
                    }
                } else {
                    rpy.extend([IAC, WONT, c]);
                }
            }
            3 => {
                self.state = 0;
                rpy.extend([IAC, DONT, c]);
            }
            4 | 5 => {
                self.state = 0;
            }
            6 => {
                if c == IAC {
                    self.state = 7;
                }
            }
            7 => {
                self.state = if c == SE { 0 } else { 6 };
            }
            _ => unreachable!(),
        }
    }
}

fn model_feed(engine: u8, stream: &[u8]) -> FeedOut {
    if engine == 0 {
        ClientModel::new().feed(stream)
    } else {
        ServerModel::new().feed(stream)
    }
}

fn model_escape(engine: u8, mode: u8, stream: &[u8]) -> Vec<u8> {
    let mut out = Vec::new();
    for &c in stream {
        if engine == 0 {
            if c == IAC {
                out.extend([IAC, IAC]);
            } else {
                out.push(c);
            }
        } else if mode == 0 {
            out.push(c);
        } else if c == IAC {
            out.extend([IAC, IAC]);
        } else if c == b'\n' {
            out.extend([b'\r', b'\n']);
        } else {
            out.push(c);
        }
    }
    out
}

fn fnv(bytes: &[u8]) -> u32 {
    let mut h: u32 = 2166136261;
    for &b in bytes {
        h ^= b as u32;
        h = h.wrapping_mul(16777619);
    }
    h
}

fn hex(bytes: &[u8]) -> String {
    let mut s = String::with_capacity(bytes.len() * 2);
    for b in bytes {
        s.push_str(&format!("{b:02x}"));
    }
    if s.is_empty() {
        s.push('-');
    }
    s
}

// ---- scenario streams ----

fn cr_stream(engine: u8, pattern: u8) -> Vec<u8> {
    let _ = engine;
    match pattern {
        0 => b"x\r\x00y\r\nz\rq\r\r\n".to_vec(),
        1 => b"\r\x00\r\n\rA\r\r".to_vec(),
        2 => b"a\r\xffb\r\x00c\r\xff\xff".to_vec(),
        _ => b"\r\r\x00\n\r\xff\xfd\x03".to_vec(),
    }
}

fn client_neg_stream(pattern: u8) -> Vec<u8> {
    match pattern {
        0 => vec![IAC, WILL, OPT_SGA, IAC, WILL, OPT_ECHO, IAC, WILL, 24, IAC, DO, 5, IAC, WONT, OPT_ECHO, IAC, DONT, OPT_ECHO],
        1 => vec![IAC, WILL, OPT_ECHO, IAC, WILL, OPT_ECHO, IAC, WONT, 24, 0xFF, 0xFF, b'a', IAC, 241, IAC, 240, b'b'],
        2 => vec![IAC, DO, OPT_SGA, IAC, DO, OPT_SGA, IAC, WILL, 0, IAC, WILL, 255],
        _ => vec![b'x', IAC, WILL, OPT_SGA, IAC, WONT, OPT_ECHO, IAC, WILL, OPT_ECHO, IAC, WONT, OPT_ECHO],
    }
}

fn server_neg_stream(pattern: u8) -> Vec<u8> {
    match pattern {
        0 => vec![IAC, DO, OPT_SGA, IAC, DO, OPT_SGA, IAC, DO, OPT_ECHO, IAC, DO, 24, IAC, WILL, 24, IAC, WONT, 1, IAC, DONT, 1],
        1 => vec![IAC, WILL, OPT_SGA, IAC, BRK, IAC, IP, IAC, 241, IAC, IAC, b'z'],
        2 => vec![IAC, DO, OPT_ECHO, IAC, DO, 0, IAC, DO, 3, IAC, DO, 1, IAC, DO, 3],
        _ => vec![IAC, DO, 24, IAC, DO, 24, IAC, SE, b'q'],
    }
}

fn sb_stream(engine: u8, pattern: u8) -> Vec<u8> {
    let _ = engine;
    match pattern {
        0 => {
            // Embedded IAC IAC and IAC<non-SE> inside SB must not end it.
            let mut v = vec![b'a', IAC, SB, 1, IAC, IAC, 2, IAC, WILL, 3, IAC, SE, b'b'];
            v
        }
        1 => {
            // Truncated SB: no SE before end of stream.
            vec![b'a', IAC, SB, 9, 9, IAC, IAC, 9]
        }
        2 => {
            // Truncated SB_IAC at end.
            vec![b'a', IAC, SB, 9, IAC]
        }
        _ => {
            // Long SB payload (400 bytes): pinned unbounded/skip-only.
            let mut v = vec![IAC, SB, 1];
            for i in 0..400u32 {
                v.push((i % 251) as u8);
                if i == 199 {
                    v.extend([IAC, IAC]);
                }
            }
            v.extend([IAC, SE, b'e', b'n', b'd']);
            v
        }
    }
}

fn random_stream(engine: u8, b: u8, c: u8, d: u8) -> Vec<u8> {
    let mut state: u64 = 0xA2_1275 ^ ((engine as u64) << 56) ^ ((b as u64) << 32) ^ ((c as u64) << 16) ^ d as u64;
    let mut next = move || {
        state = state.wrapping_mul(6364136223846793005).wrapping_add(1442695040888963407);
        (state >> 33) as u32
    };
    let len = 16 + (b as usize % 48);
    let alphabet: [u8; 20] = [IAC, IAC, IAC, WILL, WONT, DO, DONT, SB, SE, BRK, IP, 0, b'\r', b'\n', OPT_ECHO, OPT_SGA, 24, b'a', b'Z', 0x7F];
    (0..len).map(|_| alphabet[(next() % alphabet.len() as u32) as usize]).collect()
}

fn escape_stream(pattern: u8) -> Vec<u8> {
    match pattern {
        0 => vec![0xFF, b'A', b'\n', b'\r', 0xFF, 0x00],
        1 => vec![b'\n', b'\n', 0xFF, b'x'],
        _ => (0u32..=255).map(|i| i as u8).collect(),
    }
}

fn scenario_stream(input: &TioInput) -> Option<Vec<u8>> {
    match input.kind {
        0 => Some(cr_stream(input.a, input.b)),
        1 => Some(client_neg_stream(input.b)),
        2 => Some(server_neg_stream(input.b)),
        3 => Some(sb_stream(input.a, input.b)),
        4 => Some(random_stream(input.a, input.b, input.c, input.d)),
        _ => None, // kind 5 is outbound-only
    }
}

fn group_of(kind: u8, engine: u8) -> &'static str {
    match kind {
        0 => if engine == 0 { "client_cr" } else { "server_cr" },
        1 => "client_neg",
        2 => "server_neg",
        3 => "sb",
        4 => if engine == 0 { "client_rand" } else { "server_rand" },
        _ => "escape",
    }
}

fn signature_for(group: &str) -> &'static str {
    match group {
        "client_neg" | "client_rand" => "tio:client_neg",
        "client_cr" => "tio:client_cr",
        "server_neg" | "server_rand" => "tio:server_neg",
        "server_cr" => "tio:server_cr",
        "sb" => "tio:sb",
        "escape" => "tio:escape",
        _ => "tio:mismatch",
    }
}

/// Chunk sizes every inbound stream is fed at; transcripts must agree.
const CHUNKS: [u32; 6] = [0, 1, 2, 3, 7, 9999];

/// Public run result for the campaign harness.
#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct TioRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn run_case(case: &TioCase, mode: TioMut) -> Result<TioRun, String> {
    if !pins_ok() {
        return Ok(TioRun { passed: false, failure_signature: Some("tio:pin".into()), transcript_sha: String::new() });
    }
    let exe_path = exe(mode)?;
    let mut input = String::new();
    let mut expected: Vec<String> = Vec::new();
    let mut line_group: Vec<&'static str> = Vec::new();
    for inp in &case.inputs {
        if inp.kind == 5 {
            let stream = escape_stream(inp.c);
            input.push_str(&format!("E {} {} {}\n", inp.a, inp.b, hex(&stream).replace('-', "")));
            expected.push(format!("X {}", hex(&model_escape(inp.a, inp.b, &stream))));
            line_group.push("escape");
            continue;
        }
        let stream = scenario_stream(inp).expect("inbound kind");
        let group = group_of(inp.kind, inp.a);
        let want = model_feed(inp.a, &stream);
        let want_line = format!("R {} {} {} {} {}", hex(&want.out), hex(&want.rpy), want.state, want.f1, want.f2);
        let hexs = hex(&stream);
        let hexs = if hexs == "-" { String::new() } else { hexs };
        for &chunk in &CHUNKS {
            input.push_str(&format!("F {} {} {}\n", inp.a, chunk, hexs));
            expected.push(want_line.clone());
            line_group.push(group);
        }
    }
    // Server initial negotiation pinned every run.
    input.push_str("I\n");
    expected.push(format!("N {}", hex(&[IAC, WILL, OPT_SGA, IAC, WILL, OPT_ECHO])));
    line_group.push("server_neg");

    static CTR: AtomicU64 = AtomicU64::new(0);
    let sp = std::process::id() as u64 * 1_000_000 + CTR.fetch_add(1, Ordering::Relaxed);
    let in_path = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-tio-{sp}.in")));
    std::fs::write(&in_path, &input).map_err(|e| e.to_string())?;
    let fin = std::fs::File::open(&in_path).map_err(|e| e.to_string())?;
    let out = Command::new(exe_path).stdin(Stdio::from(fin)).output().map_err(|e| format!("spawn driver: {e}"))?;
    let _ = std::fs::remove_file(&in_path);
    if !out.status.success() {
        return Ok(TioRun { passed: false, failure_signature: Some("tio:driver_crash".into()), transcript_sha: String::new() });
    }
    let stdout = String::from_utf8_lossy(&out.stdout);
    let actual: Vec<&str> = stdout.lines().collect();
    let mut failure: Option<String> = None;
    for i in 0..expected.len().max(actual.len()) {
        let e = expected.get(i).map(|s| s.as_str()).unwrap_or("");
        let a = actual.get(i).copied().unwrap_or("");
        if e != a {
            if std::env::var_os("A2_TIO_DEBUG").is_some() {
                eprintln!("TIO MISMATCH line {i}: expected {e:?} actual {a:?}");
            }
            let group = line_group.get(i).copied().unwrap_or("mismatch");
            failure = Some(signature_for(group).to_string());
            break;
        }
    }
    let sha = format!("{:x}", fnv(stdout.as_bytes()));
    Ok(TioRun { passed: failure.is_none(), failure_signature: failure, transcript_sha: sha })
}

pub fn run_tio(case: &TioCase, mode: TioMut) -> Result<TioRun, String> {
    run_case(case, mode)
}

pub fn run_tio_clean(case: &TioCase, _mutate: bool) -> Result<TioRun, String> {
    run_case(case, TioMut::Clean)
}

pub fn tio_witness_case() -> TioCase {
    TioCase {
        inputs: vec![
            TioInput { kind: 0, a: 0, b: 0, c: 0, d: 0 },
            TioInput { kind: 1, a: 0, b: 0, c: 0, d: 0 },
            TioInput { kind: 2, a: 1, b: 0, c: 0, d: 0 },
            TioInput { kind: 3, a: 0, b: 0, c: 0, d: 0 },
            TioInput { kind: 3, a: 1, b: 3, c: 0, d: 0 },
            TioInput { kind: 0, a: 1, b: 0, c: 0, d: 0 },
            TioInput { kind: 5, a: 1, b: 1, c: 0, d: 0 },
            TioInput { kind: 4, a: 1, b: 7, c: 3, d: 9 },
        ],
    }
}

pub const TIO_MAX: usize = TIO_MAX_INPUTS;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = tio_witness_case();
        assert!(case.in_support());
        let r = run_tio(&case, TioMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = tio_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in TIO_MUTATIONS {
            let r = run_tio(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            let sig = r.failure_signature.expect("signature");
            sigs.insert(sig);
        }
        assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
    }
}

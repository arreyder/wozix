//! ROCK Slice 44 `rc_conf_parse` (A2-1278): pin the production boot
//! configuration parser (`apps/maux/rc_conf.h`, read-only a2-1263
//! `4773466`) HOST-side by host-compiling the real header unchanged
//! and driving `rc_conf_parse`, `rc_parse_boot_runlevel`,
//! `rc_getty_should_boot`, `rc_service_lookup`/`rc_name_ok`,
//! `rc_conf_set_enable` and `rc_parse_pid` over a hex op protocol.
//! Independent Rust reference models predict exact fields/results.
//!
//! Pinned contracts: defaults (vidmode 80, runlevel 2, getty AUTO
//! candidate, `9600 8n1`, `/mnt/MINIX`); `KEY=VAL` with whitespace
//! trimming, `#` truncation anywhere, matching-quote stripping,
//! CRLF tolerated via trailing trim, last-value-wins, unknown keys
//! ignored, malformed lines/bad bools/bad vidmode/bad runlevel and
//! lines >= 160 bytes fail-closed with `-1`; runlevel presets
//! (dmesg >=2, getty always, others >=3) overridden by explicit
//! `ENABLE_*`; bools `yes/1/true/on` vs `no/0/false/off`;
//! `ENABLE_INETD=AUTO` clears the explicit override and
//! `ENABLE_GETTY=AUTO` is tri-state (`getty_auto`=1); 64-byte host
//! string bounds; boot-cmdline `single`/`runlevel=` words.

use crate::case::{RcpCase, RcpInput, RCP_MAX_INPUTS};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::OnceLock;

const RCP_MARKERS: [(&str, &str); 2] = [
    ("apps/maux/rc_conf.h", "static int rc_conf_parse(const char *text, struct rc_conf *c)"),
    ("apps/maux/rc_conf.h", "static int rc_conf_set_enable(const char *text, const char *name, int yes,"),
];
/// Exact SHA-256 of the pinned header at a2-1263 `4773466`.
const RCP_SHA: &str = "aefddaa6c064c78b83cdb6424b9ed96682c07572c7a5662a3a19abf8e8ae0088";

/// Resolve the pinned tree (`$A2_RC_CONF_TREE`, sibling `a2-1263`, then root).
pub fn rcp_tree() -> Result<PathBuf, String> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_RC_CONF_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1263"));
    }
    cands.push(root);
    let mut tried = Vec::new();
    for p in cands {
        if RCP_MARKERS.iter().all(|(f, needle)| {
            std::fs::read_to_string(p.join(f)).map(|t| t.contains(needle)).unwrap_or(false)
        }) {
            return Ok(p);
        }
        tried.push(p.display().to_string());
    }
    Err(format!("no pinned rc_conf tree ({}); set A2_RC_CONF_TREE", tried.join(", ")))
}

/// Fail-closed source pins against the pinned header.
pub fn rcp_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let b = std::fs::read(tree.join("apps/maux/rc_conf.h")).unwrap_or_default();
    let t = String::from_utf8_lossy(&b).into_owned();
    vec![
        ("sha", crate::sha256::sha256_hex(&b) == RCP_SHA),
        ("line_max", t.contains("#define RC_LINE_MAX    160")),
        ("host_max", t.contains("#define RC_HOST_MAX    64")),
        ("inetd_auto", t.contains("keep exp = -1 so")),
        ("getty_auto", t.contains("c->exp_getty = -1;")),
        ("boot_runlevel", t.contains("static int rc_parse_boot_runlevel(")),
        ("set_enable", t.contains("static int rc_conf_set_enable(")),
        ("pid_max_target", t.contains("#define RC_PID_MAX    32767L")),
        ("registry", t.contains("{ \"getty\",    \"/bin/getty\",    1, 0 }")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| rcp_tree().map(|t| rcp_pins(&t).iter().all(|(_, ok)| *ok)).unwrap_or(false))
}

/// One mutation of the pinned header (temp copy only).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum RcpMut {
    Clean,
    BoolYes,
    Preset3,
    InetdAuto,
    GettyAuto,
    QuoteStrip,
    SetEnableSwap,
    NameMax,
    BootLevel,
}

pub const RCP_MUTATIONS: [RcpMut; 8] = [
    RcpMut::BoolYes,
    RcpMut::Preset3,
    RcpMut::InetdAuto,
    RcpMut::GettyAuto,
    RcpMut::QuoteStrip,
    RcpMut::SetEnableSwap,
    RcpMut::NameMax,
    RcpMut::BootLevel,
];

impl RcpMut {
    fn tag(self) -> &'static str {
        match self {
            RcpMut::Clean => "clean",
            RcpMut::BoolYes => "bool-yes",
            RcpMut::Preset3 => "preset3",
            RcpMut::InetdAuto => "inetd-auto",
            RcpMut::GettyAuto => "getty-auto",
            RcpMut::QuoteStrip => "quote-strip",
            RcpMut::SetEnableSwap => "set-enable-swap",
            RcpMut::NameMax => "name-max",
            RcpMut::BootLevel => "boot-level",
        }
    }
    fn index(self) -> usize {
        match self {
            RcpMut::Clean => 0,
            RcpMut::BoolYes => 1,
            RcpMut::Preset3 => 2,
            RcpMut::InetdAuto => 3,
            RcpMut::GettyAuto => 4,
            RcpMut::QuoteStrip => 5,
            RcpMut::SetEnableSwap => 6,
            RcpMut::NameMax => 7,
            RcpMut::BootLevel => 8,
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
/* a2-ephyra rc_conf_parse driver: host-compiles the real rc_conf.h
 * and executes hex lines from stdin:
 *   P <hex>                 -> R <ret> <vidmode> <en...8> <getty_auto>
 *                              <runlevel> <fsckd> <fsckr> <img> <tshost>
 *                              <syslog> <gettyargs> <exp...8>   (strs hex)
 *   B <hex>                 -> R <ret> <level>
 *   G <hex> <banks> <ssc>   -> R <ret> <should>
 *   L <hexname>             -> R <ret> <daemon> <oneshot> <pathhex>
 *   N <hexname>             -> R <ok>
 *   D <hex>                 -> R <ret> <pid>
 *   E <hexname> <yes> <cap> <hex> -> R <ret> <outhex>
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rc_conf.h"
static void hexout(const char *s){
    const unsigned char *p=(const unsigned char*)s;
    if (!*p) { printf("-"); return; }
    while (*p) printf("%02x", *p++);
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
    out[n]=0;
    return n;
}
static void dump(const struct rc_conf *c){
    printf(" %d %d %d %d %d %d %d %d %d %d %d %d",
        c->enable_dmesg,c->enable_timesync,c->enable_inetd,c->enable_crond,
        c->enable_netd,c->enable_httpd,c->enable_gopherd,c->enable_getty,
        c->getty_auto,c->default_runlevel,c->fsck_on_dirty,c->fsck_auto_repair);
    printf(" "); hexout(c->fsck_image);
    printf(" "); hexout(c->timesync_host);
    printf(" "); hexout(c->syslog_host);
    printf(" "); hexout(c->getty_args);
    printf(" %d %d %d %d %d %d %d %d\n",
        c->exp_dmesg,c->exp_timesync,c->exp_inetd,c->exp_crond,
        c->exp_netd,c->exp_httpd,c->exp_gopherd,c->exp_getty);
}
int main(void){
    static char line[16384];
    static unsigned char buf[8192]; static char outb[8192];
    while (fgets(line, sizeof line, stdin)) {
        char op[8]={0};
        if (sscanf(line, "%7s", op) != 1) continue;
        if (!strcmp(op,"P")) {
            char hex[16384]={0};
            sscanf(line, "%*s %16383s", hex);
            unhex(hex, buf, sizeof buf - 1);
            struct rc_conf c; int r = rc_conf_parse((const char*)buf, &c);
            printf("R %d ", r); hexout(c.vidmode); dump(&c);
        } else if (!strcmp(op,"B")) {
            char hex[16384]={0};
            sscanf(line, "%*s %16383s", hex);
            unhex(hex, buf, sizeof buf - 1);
            int lvl = 9; int r = rc_parse_boot_runlevel((const char*)buf, &lvl);
            printf("R %d %d\n", r, lvl);
        } else if (!strcmp(op,"G")) {
            char hex[16384]={0}; unsigned banks=0, ssc=0;
            sscanf(line, "%*s %16383s %u %u", hex, &banks, &ssc);
            unhex(hex, buf, sizeof buf - 1);
            struct rc_conf c; int r = rc_conf_parse((const char*)buf, &c);
            int should = (r==0) ? rc_getty_should_boot(&c, (int)banks, (int)ssc) : -99;
            printf("R %d %d\n", r, should);
        } else if (!strcmp(op,"L")) {
            char hex[4096]={0};
            sscanf(line, "%*s %4095s", hex);
            unhex(hex, buf, sizeof buf - 1);
            const struct rc_service *s = rc_service_lookup((const char*)buf);
            if (!s) printf("R -1 0 0 -\n");
            else { printf("R 0 %d %d ", s->daemon, s->one_shot); hexout(s->path); printf("\n"); }
        } else if (!strcmp(op,"N")) {
            char hex[4096]={0};
            sscanf(line, "%*s %4095s", hex);
            unhex(hex, buf, sizeof buf - 1);
            printf("R %d\n", rc_name_ok((const char*)buf));
        } else if (!strcmp(op,"D")) {
            char hex[4096]={0};
            sscanf(line, "%*s %4095s", hex);
            unhex(hex, buf, sizeof buf - 1);
            int pid = -7; int r = rc_parse_pid((const char*)buf, &pid);
            printf("R %d %d\n", r, r==0 ? pid : -7);
        } else if (!strcmp(op,"E")) {
            char nhex[4096]={0}, thex[16384]={0}; unsigned yes=0, cap=0;
            sscanf(line, "%*s %4095s %u %u %16383s", nhex, &yes, &cap, thex);
            static unsigned char nb[256], tb[8192];
            unhex(nhex, nb, sizeof nb - 1);
            unhex(thex, tb, sizeof tb - 1);
            if (cap > sizeof outb) cap = sizeof outb;
            int r = rc_conf_set_enable((const char*)tb, (const char*)nb, (int)yes, outb, cap);
            printf("R %d ", r);
            if (r >= 0) hexout(outb); else printf("-");
            printf("\n");
        }
        fflush(stdout);
    }
    return 0;
}
"##;

fn build_exe(mode: RcpMut) -> Result<PathBuf, String> {
    let tree = rcp_tree()?;
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-rcp-build-{}-{}", std::process::id(), mode.tag())));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let hpath = tree.join("apps/maux/rc_conf.h");
    let mut h = std::fs::read_to_string(&hpath).map_err(|e| format!("read {}: {e}", hpath.display()))?;
    match mode {
        RcpMut::Clean => {}
        RcpMut::BoolYes => {
            h = patch(&h, "rc_ieq(v, \"yes\")", "rc_ieq(v, \"yezz\")", "BoolYes")?;
        }
        RcpMut::Preset3 => {
            h = patch(&h, "    return level >= 3;", "    return level >= 2; /* A2-1278 mutation */", "Preset3")?;
        }
        RcpMut::InetdAuto => {
            h = patch(&h, "if (b < 0 && !rc_ieq(val, \"AUTO\"))", "if (b < 0) /* A2-1278 mutation */", "InetdAuto")?;
        }
        RcpMut::GettyAuto => {
            h = patch(&h, "if (rc_ieq(val, \"auto\")) {\n                c->exp_getty = -1;", "if (rc_ieq(val, \"auto\")) {\n                c->exp_getty = 1; /* A2-1278 mutation */", "GettyAuto")?;
        }
        RcpMut::QuoteStrip => {
            h = patch(&h, "if (vl >= 2 &&", "if (vl > 2 && /* A2-1278 mutation */", "QuoteStrip")?;
        }
        RcpMut::SetEnableSwap => {
            h = patch(&h, "const char *val = yes ? \"YES\" : \"NO\";", "const char *val = yes ? \"NO\" : \"YES\"; /* A2-1278 mutation */", "SetEnableSwap")?;
        }
        RcpMut::NameMax => {
            h = patch(&h, "return i >= 1 && i <= 10;", "return i >= 1 && i <= 9; /* A2-1278 mutation */", "NameMax")?;
        }
        RcpMut::BootLevel => {
            h = patch(&h, "if (n != 10)", "if (n != 11) /* A2-1278 mutation */", "BootLevel")?;
        }
    }
    std::fs::write(dir.join("rc_conf.h"), &h).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("driver.c"), DRIVER_C).map_err(|e| e.to_string())?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("rcp_driver");
    let st = Command::new(&gcc)
        .args(["-std=c99", "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-unused-function", "-no-pie"])
        .arg("-I").arg(&dir)
        .arg(dir.join("driver.c"))
        .arg("-o").arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!("gcc rc_conf_parse ({}) failed: {}", mode.tag(), String::from_utf8_lossy(&st.stderr)));
    }
    Ok(exe)
}

fn exe(mode: RcpMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; 9] = [OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new()];
    S[mode.index()].get_or_init(|| build_exe(mode)).as_ref().map_err(|e| e.clone())
}

// ---- independent Rust reference model ----

fn ieq(a: &[u8], b: &str) -> bool {
    a.len() == b.len() && a.iter().zip(b.bytes()).all(|(&x, y)| {
        let x = if x.is_ascii_uppercase() { x + 32 } else { x };
        x == y.to_ascii_lowercase()
    })
}

fn trim(s: &[u8]) -> &[u8] {
    let mut a = 0;
    while a < s.len() && (s[a] == b' ' || s[a] == b'\t') {
        a += 1;
    }
    let mut e = s.len();
    while e > a && matches!(s[e - 1], b' ' | b'\t' | b'\r' | b'\n') {
        e -= 1;
    }
    &s[a..e]
}

fn rc_bool(v: &[u8]) -> i32 {
    if [b"yes".as_slice(), b"1", b"true", b"on"].iter().any(|w| ieq(v, std::str::from_utf8(w).unwrap())) {
        1
    } else if [b"no".as_slice(), b"0", b"false", b"off"].iter().any(|w| ieq(v, std::str::from_utf8(w).unwrap())) {
        0
    } else {
        -1
    }
}

fn runlevel_value(v: &[u8]) -> Option<i32> {
    if v.len() == 1 && (b'1'..=b'3').contains(&v[0]) {
        Some((v[0] - b'0') as i32)
    } else {
        None
    }
}

#[derive(Clone, Debug)]
struct Conf {
    vidmode: Vec<u8>,
    en: [i32; 8], // dmesg timesync inetd crond netd httpd gopherd getty
    exp: [i32; 8],
    getty_auto: i32,
    runlevel: i32,
    fsck_dirty: i32,
    fsck_repair: i32,
    fsck_image: Vec<u8>,
    ts_host: Vec<u8>,
    syslog_host: Vec<u8>,
    getty_args: Vec<u8>,
}

const NAMES: [&str; 8] = ["dmesg", "timesync", "inetd", "crond", "netd", "httpd", "gopherd", "getty"];

fn preset(level: i32, name: &str) -> i32 {
    if name == "dmesg" {
        (level >= 2) as i32
    } else if name == "getty" {
        1
    } else {
        (level >= 3) as i32
    }
}

impl Conf {
    fn defaults() -> Self {
        let mut c = Conf {
            vidmode: b"80".to_vec(),
            en: [0; 8],
            exp: [-1; 8],
            getty_auto: 1,
            runlevel: 2,
            fsck_dirty: 0,
            fsck_repair: 0,
            fsck_image: b"/mnt/MINIX".to_vec(),
            ts_host: Vec::new(),
            syslog_host: Vec::new(),
            getty_args: b"9600 8n1".to_vec(),
        };
        c.resolve();
        c
    }
    fn resolve(&mut self) {
        for i in 0..8 {
            self.en[i] = if self.exp[i] >= 0 { self.exp[i] } else { preset(self.runlevel, NAMES[i]) };
        }
    }
    fn set_host(&mut self, which: u8, val: &[u8]) -> Result<(), ()> {
        if val.len() >= 64 {
            return Err(());
        }
        match which {
            0 => self.getty_args = val.to_vec(),
            1 => self.ts_host = val.to_vec(),
            2 => self.syslog_host = val.to_vec(),
            _ => self.fsck_image = val.to_vec(),
        }
        Ok(())
    }
}

/// Returns (conf, ret). On error conf is the pre-resolve partial state.
fn model_parse(text: &[u8]) -> (Conf, i32) {
    let mut c = Conf::defaults();
    let mut p = 0usize;
    while p < text.len() {
        let nl = text[p..].iter().position(|&x| x == b'\n').map(|i| p + i);
        let len = nl.map(|i| i - p).unwrap_or(text.len() - p);
        let next = nl.map(|i| i + 1).unwrap_or(p + len);
        if len >= 160 {
            return (c, -1);
        }
        let mut line = text[p..p + len].to_vec();
        p = next;
        if let Some(h) = line.iter().position(|&x| x == b'#') {
            line.truncate(h);
        }
        let key0 = trim(&line).to_vec();
        if key0.is_empty() {
            continue;
        }
        let eq = match key0.iter().position(|&x| x == b'=') {
            Some(e) => e,
            None => return (c, -1),
        };
        let key = trim(&key0[..eq]).to_vec();
        let mut val = trim(&key0[eq + 1..]).to_vec();
        if val.len() >= 2
            && ((val[0] == b'"' && val[val.len() - 1] == b'"') || (val[0] == b'\'' && val[val.len() - 1] == b'\''))
        {
            val = val[1..val.len() - 1].to_vec();
        }
        macro_rules! bool_to {
            ($idx:expr) => {{
                let b = rc_bool(&val);
                if b < 0 {
                    return (c, -1);
                }
                c.exp[$idx] = b;
            }};
        }
        if ieq(&key, "VIDMODE") {
            if !val.is_empty() && val != b"40" && val != b"80" {
                return (c, -1);
            }
            c.vidmode = val;
        } else if ieq(&key, "DEFAULT_RUNLEVEL") || ieq(&key, "RUNLEVEL") {
            match runlevel_value(&val) {
                Some(l) => c.runlevel = l,
                None => return (c, -1),
            }
        } else if ieq(&key, "ENABLE_DMESG") {
            bool_to!(0);
        } else if ieq(&key, "ENABLE_TIMESYNC") {
            bool_to!(1);
        } else if ieq(&key, "ENABLE_INETD") {
            let b = rc_bool(&val);
            if b < 0 && !ieq(&val, "AUTO") {
                return (c, -1);
            }
            c.exp[2] = b;
        } else if ieq(&key, "ENABLE_CROND") {
            bool_to!(3);
        } else if ieq(&key, "ENABLE_NETD") {
            bool_to!(4);
        } else if ieq(&key, "ENABLE_HTTPD") {
            bool_to!(5);
        } else if ieq(&key, "ENABLE_GOPHERD") {
            bool_to!(6);
        } else if ieq(&key, "ENABLE_GETTY") {
            if ieq(&val, "auto") {
                c.exp[7] = -1;
                c.getty_auto = 1;
            } else {
                let b = rc_bool(&val);
                if b < 0 {
                    return (c, -1);
                }
                c.exp[7] = b;
                c.getty_auto = 0;
            }
        } else if ieq(&key, "GETTY_ARGS") {
            if c.set_host(0, &val).is_err() { return (c, -1); }
        } else if ieq(&key, "TIMESYNC_HOST") {
            if c.set_host(1, &val).is_err() { return (c, -1); }
        } else if ieq(&key, "SYSLOG_HOST") {
            if c.set_host(2, &val).is_err() { return (c, -1); }
        } else if ieq(&key, "FSCK_ON_DIRTY") {
            let b = rc_bool(&val);
            if b < 0 { return (c, -1); }
            c.fsck_dirty = b;
        } else if ieq(&key, "FSCK_AUTO_REPAIR") {
            let b = rc_bool(&val);
            if b < 0 { return (c, -1); }
            c.fsck_repair = b;
        } else if ieq(&key, "FSCK_IMAGE") {
            if c.set_host(3, &val).is_err() { return (c, -1); }
        }
        // else: unknown key, ignore
    }
    c.resolve();
    (c, 0)
}

fn model_boot(text: &[u8]) -> (i32, i32) {
    let mut level: i32 = 9;
    let mut found = false;
    let mut i = 0usize;
    while i < text.len() {
        while i < text.len() && text[i] <= b' ' {
            i += 1;
        }
        let w = i;
        while i < text.len() && text[i] > b' ' {
            i += 1;
        }
        let word = &text[w..i];
        if word.is_empty() {
            break;
        }
        if word == b"single" {
            level = 1;
            found = true;
        } else if word.len() >= 9 && &word[..9] == b"runlevel=" {
            if word.len() != 10 {
                return (-1, level);
            }
            match runlevel_value(&word[9..]) {
                Some(l) => {
                    level = l;
                    found = true;
                }
                None => return (-1, level),
            }
        }
    }
    (if found { 0 } else { 1 }, level)
}

fn model_getty_boot(c: &Conf, banks: i32, ssc: i32) -> i32 {
    if c.en[7] == 0 || ssc == 0 || c.en[4] != 0 {
        return 0;
    }
    if c.getty_auto != 0 {
        (banks >= 8) as i32
    } else {
        1
    }
}

fn model_name_ok(name: &[u8]) -> bool {
    !name.is_empty()
        && name.len() <= 10
        && name.iter().all(|&ch| ch.is_ascii_alphanumeric())
}

const REGISTRY: [(&str, &str, i32, i32); 9] = [
    ("inetd", "/bin/inetd", 1, 0),
    ("dmesg", "/bin/dmesg", 0, 1),
    ("timesync", "/bin/timesync", 0, 1),
    ("vidmode", "/bin/vidmode", 0, 1),
    ("crond", "/bin/crond", 1, 0),
    ("netd", "/bin/netd", 1, 0),
    ("httpd", "/bin/httpd", 1, 0),
    ("gopherd", "/bin/gopherd", 1, 0),
    ("getty", "/bin/getty", 1, 0),
];

fn model_lookup(name: &[u8]) -> Option<(&'static str, i32, i32)> {
    if !model_name_ok(name) {
        return None;
    }
    REGISTRY.iter().find(|(n, _, _, _)| n.as_bytes() == name).map(|(n, p, d, o)| (*n, *d, *o)).map(|(n, d, o)| {
        let path = REGISTRY.iter().find(|(rn, _, _, _)| *rn == n).unwrap().1;
        (path, d, o)
    })
}

fn model_pid(s: &[u8]) -> (i32, i32) {
    let mut i = 0usize;
    while i < s.len() && matches!(s[i], b' ' | b'\t' | b'\n' | 0x0b | 0x0c | b'\r') {
        i += 1;
    }
    let mut neg = false;
    if i < s.len() && (s[i] == b'+' || s[i] == b'-') {
        neg = s[i] == b'-';
        i += 1;
    }
    let start = i;
    let mut v: i64 = 0;
    let mut overflow = false;
    while i < s.len() && s[i].is_ascii_digit() {
        let d = (s[i] - b'0') as i64;
        if !overflow {
            v = v.saturating_mul(10).saturating_add(d);
            if v > 9_223_372_036_854_775_807i64 {
                overflow = true;
            }
        }
        i += 1;
    }
    if i == start {
        return (-1, -7);
    }
    if overflow {
        v = if neg { i64::MIN } else { i64::MAX };
    } else if neg {
        v = -v;
    }
    while i < s.len() && matches!(s[i], b' ' | b'\t' | b'\n' | b'\r') {
        i += 1;
    }
    if i != s.len() || v <= 0 || v > 32767 {
        (-1, -7)
    } else {
        (0, v as i32)
    }
}

fn model_set_enable(text: &[u8], name: &[u8], yes: i32, cap: usize) -> (i32, Vec<u8>) {
    if !model_name_ok(name) {
        return (-1, Vec::new());
    }
    let mut key: Vec<u8> = b"ENABLE_".to_vec();
    for &ch in name {
        key.push(if ch.is_ascii_lowercase() { ch - 32 } else { ch });
    }
    let kl = key.len();
    let val: &[u8] = if yes != 0 { b"YES" } else { b"NO" };
    let mut out: Vec<u8> = Vec::new();
    let mut matched = false;
    let mut p = 0usize;
    while p < text.len() {
        let nl = text[p..].iter().position(|&x| x == b'\n').map(|i| p + i);
        let len = nl.map(|i| i - p).unwrap_or(text.len() - p);
        let eol = p + len;
        let mut k = p;
        while k < eol && (text[k] == b' ' || text[k] == b'\t') {
            k += 1;
        }
        let mut eq = k;
        while eq < eol && text[eq] != b'=' && text[eq] != b' ' && text[eq] != b'\t' {
            eq += 1;
        }
        let mut is_key = false;
        if (eq - k) == kl {
            is_key = (0..kl).all(|j| {
                let a = text[k + j];
                let a = if a.is_ascii_lowercase() { a - 32 } else { a };
                a == key[j]
            });
        }
        if is_key {
            let hash = (p..eol).find(|&i| text[i] == b'#');
            let need = (k - p) + kl + 1 + val.len() + hash.map(|h| (eol - h) + 1).unwrap_or(0) + 2;
            if out.len() + need > cap {
                return (-1, Vec::new());
            }
            out.extend_from_slice(&text[p..k]);
            out.extend_from_slice(&key);
            out.push(b'=');
            out.extend_from_slice(val);
            if let Some(h) = hash {
                out.push(b' ');
                out.extend_from_slice(&text[h..eol]);
            }
            out.push(b'\n');
            matched = true;
        } else {
            if out.len() + len + 1 >= cap {
                return (-1, Vec::new());
            }
            out.extend_from_slice(&text[p..eol]);
            out.push(b'\n');
        }
        p = nl.map(|i| i + 1).unwrap_or(eol);
    }
    if !matched {
        if !out.is_empty() && out[out.len() - 1] != b'\n' {
            if out.len() + 1 >= cap {
                return (-1, Vec::new());
            }
            out.push(b'\n');
        }
        if out.len() + kl + 1 + val.len() + 1 >= cap {
            return (-1, Vec::new());
        }
        out.extend_from_slice(&key);
        out.push(b'=');
        out.extend_from_slice(val);
        out.push(b'\n');
    }
    if out.len() >= cap {
        return (-1, Vec::new());
    }
    let n = out.len() as i32;
    (n, out)
}

fn hexs(bytes: &[u8]) -> String {
    if bytes.is_empty() {
        return "-".to_string();
    }
    let mut s = String::with_capacity(bytes.len() * 2);
    for b in bytes {
        s.push_str(&format!("{b:02x}"));
    }
    s
}

fn fnv(bytes: &[u8]) -> u32 {
    let mut h: u32 = 2166136261;
    for &b in bytes {
        h ^= b as u32;
        h = h.wrapping_mul(16777619);
    }
    h
}

// ---- scenario corpus ----

fn parse_text(pattern: u8) -> Vec<u8> {
    match pattern {
        0 => b"".to_vec(),
        1 => b"# c\n\n  \t\nVIDMODE=40\r\n #x\nENABLE_DMESG=no # inline\nUNKNOWN_KEY=whatever\n".to_vec(),
        2 => b"vidmode=\"40\"\nEnable_Httpd='YES'\ngetty_args=\"9600 8n1\"\nSYSLOG_HOST='log.local'\n".to_vec(),
        3 => b"ENABLE_DMESG=on\nENABLE_TIMESYNC=true\nENABLE_CROND=1\nENABLE_NETD=off\nENABLE_GOPHERD=No\n".to_vec(),
        4 => b"DEFAULT_RUNLEVEL=1\nENABLE_HTTPD=YES\nENABLE_DMESG=NO\n".to_vec(),
        5 => b"ENABLE_GETTY=YES\nENABLE_GETTY=AUTO\n".to_vec(),
        6 => b"ENABLE_INETD=YES\nENABLE_INETD=AUTO\nENABLE_CROND=YES\n".to_vec(),
        7 => b"ENABLE_DMESG=maybe\n".to_vec(),
        8 => b"VIDMODE=41\n".to_vec(),
        9 => b"JUSTALINE\n".to_vec(),
        10 => {
            let mut v = b"X=".to_vec();
            v.extend(std::iter::repeat(b'x').take(158));
            v.push(b'\n');
            v
        }
        11 => {
            let mut v = b"X=".to_vec();
            v.extend(std::iter::repeat(b'x').take(157));
            v.push(b'\n');
            v
        }
        12 => {
            let mut v = b"TIMESYNC_HOST=".to_vec();
            v.extend(std::iter::repeat(b'h').take(63));
            v.push(b'\n');
            v
        }
        13 => {
            let mut v = b"TIMESYNC_HOST=".to_vec();
            v.extend(std::iter::repeat(b'h').take(64));
            v.push(b'\n');
            v
        }
        14 => b"FSCK_ON_DIRTY=YES\nFSCK_AUTO_REPAIR=on\nFSCK_IMAGE=\"\"\nVIDMODE=\"\"\n".to_vec(),
        15 => b"  ENABLE_NETD \t = \t yes \t \nDEFAULT_RUNLEVEL = 3\n".to_vec(),
        16 => b"GETTY_ARGS=\"9600#x\"\n".to_vec(),
        17 => b"RUNLEVEL=3\nRUNLEVEL=1\nSYSLOG_HOST=a.local\nSYSLOG_HOST=b.local\n".to_vec(),
        18 => b"ENABLE_GETTY=AUTO\nENABLE_GETTY=NO\n".to_vec(),
        19 => b"ENABLE_INETD=auto\nRUNLEVEL=3\n".to_vec(),
        _ => b"enable_getty=YeS\nVIDMODE=80\n".to_vec(),
    }
}

fn boot_text(pattern: u8) -> Vec<u8> {
    match pattern {
        0 => b"single".to_vec(),
        1 => b"runlevel=3 foo single".to_vec(),
        2 => b"runlevel=9".to_vec(),
        3 => b"single runlevel=2x".to_vec(),
        4 => b"quiet runlevel=1".to_vec(),
        5 => b"runlevel=".to_vec(),
        6 => b"".to_vec(),
        _ => b"  \t runlevel=3\nquiet".to_vec(),
    }
}

fn getty_text(pattern: u8) -> Vec<u8> {
    match pattern {
        0 => b"".to_vec(),
        1 => b"ENABLE_GETTY=YES\nENABLE_NETD=YES\n".to_vec(),
        2 => b"RUNLEVEL=3\n".to_vec(),
        3 => b"ENABLE_GETTY=NO\n".to_vec(),
        _ => b"ENABLE_GETTY=AUTO\nENABLE_NETD=NO\nRUNLEVEL=3\n".to_vec(),
    }
}

fn name_text(pattern: u8) -> Vec<u8> {
    match pattern {
        0 => b"inetd".to_vec(),
        1 => b"dmesg".to_vec(),
        2 => b"timesync".to_vec(),
        3 => b"vidmode".to_vec(),
        4 => b"crond".to_vec(),
        5 => b"netd".to_vec(),
        6 => b"httpd".to_vec(),
        7 => b"gopherd".to_vec(),
        8 => b"getty".to_vec(),
        9 => b"".to_vec(),
        10 => b"a/b".to_vec(),
        11 => b"abcdefghijk".to_vec(),
        12 => b"abcdefghij".to_vec(),
        13 => b"Inetd".to_vec(),
        14 => b"httpd1".to_vec(),
        15 => b"../x".to_vec(),
        _ => b"a..b".to_vec(),
    }
}

fn pid_text(pattern: u8) -> Vec<u8> {
    match pattern {
        0 => b"123".to_vec(),
        1 => b" 42 \n".to_vec(),
        2 => b"0".to_vec(),
        3 => b"-5".to_vec(),
        4 => b"32767".to_vec(),
        5 => b"32768".to_vec(),
        6 => b"12x".to_vec(),
        7 => b"".to_vec(),
        8 => b"+7".to_vec(),
        9 => b"99999999999999999999".to_vec(),
        10 => b"3.5".to_vec(),
        _ => b"  \t9\r\n".to_vec(),
    }
}

fn set_enable_case(pattern: u8) -> (Vec<u8>, Vec<u8>, i32, usize) {
    // (name, text, yes, cap)
    match pattern {
        0 => (b"httpd".to_vec(), b"ENABLE_HTTPD=NO # old\nVIDMODE=80\n".to_vec(), 1, 512),
        1 => (b"getty".to_vec(), b"VIDMODE=80".to_vec(), 0, 512),
        2 => (b"crond".to_vec(), b"  enable_crond = no\n".to_vec(), 1, 512),
        3 => (b"netd".to_vec(), b"ENABLE_NETD=NO\nenable_netd=yes\n".to_vec(), 0, 512),
        4 => (b"httpd".to_vec(), b"ENABLE_HTTPD=NO\nVIDMODE=80\nSYSLOG_HOST=some.host\n".to_vec(), 1, 10),
        5 => (b"a/b".to_vec(), b"VIDMODE=80\n".to_vec(), 1, 512),
        6 => (b"abcdefghij".to_vec(), b"".to_vec(), 1, 512),
        7 => (b"dmesg".to_vec(), b"VIDMODE=80\r\nENABLE_DMESG=NO\r\n".to_vec(), 1, 512),
        8 => (b"gopherd".to_vec(), b"ENABLE_GOPHERD=NO".to_vec(), 1, 512),
        9 => (b"inetd".to_vec(), b"ENABLE_INETD=NO#keepme\n".to_vec(), 1, 512),
        _ => (b"getty".to_vec(), b"".to_vec(), 1, 512),
    }
}

fn random_parse_text(b: u8, c: u8, d: u8) -> Vec<u8> {
    let mut state: u64 = 0xA2_1278 ^ ((b as u64) << 32) ^ ((c as u64) << 16) ^ d as u64;
    let mut next = move || {
        state = state.wrapping_mul(6364136223846793005).wrapping_add(1442695040888963407);
        (state >> 33) as u32
    };
    let frags: [&[u8]; 14] = [
        b"ENABLE_HTTPD=yes", b"ENABLE_DMESG=NO", b"RUNLEVEL=3", b"RUNLEVEL=1",
        b"VIDMODE=40", b"VIDMODE=99", b"# comment", b"", b"ENABLE_GETTY=AUTO",
        b"ENABLE_GETTY=NO", b"ENABLE_INETD=YES", b"UNKNOWN=zzz", b"BROKENLINE",
        b"GETTY_ARGS=\"9600 8n1\"",
    ];
    let n = 1 + (next() % 5) as usize;
    let mut out = Vec::new();
    for _ in 0..n {
        out.extend_from_slice(frags[(next() % frags.len() as u32) as usize]);
        out.push(b'\n');
    }
    out
}

fn signature_for(group: &str) -> &'static str {
    match group {
        "bool" => "rcp:bool",
        "preset" => "rcp:preset",
        "inetd_auto" => "rcp:inetd_auto",
        "getty_auto" => "rcp:getty_auto",
        "quote" => "rcp:quote",
        "set_enable" => "rcp:set_enable",
        "name" => "rcp:name",
        "boot" => "rcp:boot",
        "parse" => "rcp:parse",
        _ => "rcp:mismatch",
    }
}

fn parse_group(pattern: u8) -> &'static str {
    match pattern {
        3 | 20 => "bool",
        0 | 4 | 17 => "preset",
        6 | 19 => "inetd_auto",
        5 | 18 => "getty_auto",
        2 | 14 => "quote",
        _ => "parse",
    }
}

fn dump_line(c: &Conf, ret: i32) -> String {
    let mut s = format!("R {ret} ");
    s.push_str(&hexs(&c.vidmode));
    for v in c.en {
        s.push_str(&format!(" {v}"));
    }
    s.push_str(&format!(" {} {} {} {}", c.getty_auto, c.runlevel, c.fsck_dirty, c.fsck_repair));
    s.push_str(&format!(" {} {} {} {}", hexs(&c.fsck_image), hexs(&c.ts_host), hexs(&c.syslog_host), hexs(&c.getty_args)));
    for v in c.exp {
        s.push_str(&format!(" {v}"));
    }
    s
}

/// Public run result for the campaign harness.
#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct RcpRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn run_case(case: &RcpCase, mode: RcpMut) -> Result<RcpRun, String> {
    if !pins_ok() {
        return Ok(RcpRun { passed: false, failure_signature: Some("rcp:pin".into()), transcript_sha: String::new() });
    }
    let exe_path = exe(mode)?;
    let mut input = String::new();
    let mut expected: Vec<String> = Vec::new();
    let mut line_group: Vec<&'static str> = Vec::new();
    let hexof = |b: &[u8]| -> String { hexs(b) };
    for inp in &case.inputs {
        match inp.kind {
            0 => {
                let text = parse_text(inp.a);
                let (c, r) = model_parse(&text);
                input.push_str(&format!("P {}\n", hexof(&text)));
                expected.push(dump_line(&c, r));
                line_group.push(parse_group(inp.a));
            }
            1 => {
                let text = boot_text(inp.a);
                let (r, lvl) = model_boot(&text);
                input.push_str(&format!("B {}\n", hexof(&text)));
                expected.push(format!("R {r} {lvl}"));
                line_group.push("boot");
            }
            2 => {
                let text = getty_text(inp.a);
                let banks = [0i32, 7, 8, 64][(inp.b % 4) as usize];
                let (c, r) = model_parse(&text);
                let should = if r == 0 { model_getty_boot(&c, banks, inp.c as i32) } else { -99 };
                input.push_str(&format!("G {} {banks} {}\n", hexof(&text), inp.c));
                expected.push(format!("R {r} {should}"));
                line_group.push("getty_auto");
            }
            3 => {
                let name = name_text(inp.a);
                input.push_str(&format!("L {}\n", hexof(&name)));
                expected.push(match model_lookup(&name) {
                    Some((path, d, o)) => format!("R 0 {d} {o} {}", hexs(path.as_bytes())),
                    None => "R -1 0 0 -".to_string(),
                });
                line_group.push("name");
            }
            4 => {
                let (name, text, yes, cap) = set_enable_case(inp.a);
                let (r, out) = model_set_enable(&text, &name, yes, cap);
                input.push_str(&format!("E {} {yes} {cap} {}\n", hexof(&name), hexof(&text)));
                expected.push(format!("R {r} {}", if r >= 0 { hexs(&out) } else { "-".to_string() }));
                line_group.push(if inp.a == 6 { "name" } else { "set_enable" });
            }
            5 => {
                let text = pid_text(inp.a);
                let (r, pid) = model_pid(&text);
                input.push_str(&format!("D {}\n", hexof(&text)));
                expected.push(format!("R {r} {pid}"));
                line_group.push("parse");
            }
            6 => {
                let name = name_text(inp.a);
                input.push_str(&format!("N {}\n", hexof(&name)));
                expected.push(format!("R {}", model_name_ok(&name) as i32));
                line_group.push("name");
            }
            _ => {
                let text = random_parse_text(inp.b, inp.c, inp.d);
                let (c, r) = model_parse(&text);
                input.push_str(&format!("P {}\n", hexof(&text)));
                expected.push(dump_line(&c, r));
                line_group.push("parse");
            }
        }
    }
    static CTR: AtomicU64 = AtomicU64::new(0);
    let sp = std::process::id() as u64 * 1_000_000 + CTR.fetch_add(1, Ordering::Relaxed);
    let in_path = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-rcp-{sp}.in")));
    std::fs::write(&in_path, &input).map_err(|e| e.to_string())?;
    let fin = std::fs::File::open(&in_path).map_err(|e| e.to_string())?;
    let out = Command::new(exe_path).stdin(Stdio::from(fin)).output().map_err(|e| format!("spawn driver: {e}"))?;
    let _ = std::fs::remove_file(&in_path);
    if !out.status.success() {
        return Ok(RcpRun { passed: false, failure_signature: Some("rcp:driver_crash".into()), transcript_sha: String::new() });
    }
    let stdout = String::from_utf8_lossy(&out.stdout);
    let actual: Vec<&str> = stdout.lines().collect();
    let mut failure: Option<String> = None;
    for i in 0..expected.len().max(actual.len()) {
        let e = expected.get(i).map(|s| s.as_str()).unwrap_or("");
        let a = actual.get(i).copied().unwrap_or("");
        if e != a {
            if std::env::var_os("A2_RCP_DEBUG").is_some() {
                eprintln!("RCP MISMATCH line {i}: expected {e:?} actual {a:?}");
            }
            let group = line_group.get(i).copied().unwrap_or("mismatch");
            failure = Some(signature_for(group).to_string());
            break;
        }
    }
    let sha = format!("{:x}", fnv(stdout.as_bytes()));
    Ok(RcpRun { passed: failure.is_none(), failure_signature: failure, transcript_sha: sha })
}

pub fn run_rcp(case: &RcpCase, mode: RcpMut) -> Result<RcpRun, String> {
    run_case(case, mode)
}

pub fn run_rcp_clean(case: &RcpCase, _mutate: bool) -> Result<RcpRun, String> {
    run_case(case, RcpMut::Clean)
}

pub fn rcp_witness_case() -> RcpCase {
    RcpCase {
        inputs: vec![
            RcpInput { kind: 0, a: 0, b: 0, c: 0, d: 0 },
            RcpInput { kind: 0, a: 3, b: 0, c: 0, d: 0 },
            RcpInput { kind: 0, a: 6, b: 0, c: 0, d: 0 },
            RcpInput { kind: 0, a: 5, b: 0, c: 0, d: 0 },
            RcpInput { kind: 0, a: 14, b: 0, c: 0, d: 0 },
            RcpInput { kind: 4, a: 0, b: 0, c: 0, d: 0 },
            RcpInput { kind: 4, a: 6, b: 0, c: 0, d: 0 },
            RcpInput { kind: 1, a: 1, b: 0, c: 0, d: 0 },
        ],
    }
}

pub const RCP_MAX: usize = RCP_MAX_INPUTS;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = rcp_witness_case();
        assert!(case.in_support());
        let r = run_rcp(&case, RcpMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = rcp_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in RCP_MUTATIONS {
            let r = run_rcp(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            let sig = r.failure_signature.expect("signature");
            sigs.insert(sig);
        }
        assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
    }
}






//! ROCK Slice 76 `pty_a2xterm_poll` (A2-1405, ROCK-76): pin the A2-1399
//! (`4d6c3552`) a2xterm-over-PTY bug fix HOST-side:
//!   - `net_poll_fd()` (`sdk/maux/common/net.c`): returns the kernel fd
//!     behind the current chip connection (`NET_FD(conn)`), and `-1`
//!     when closed/unopened or not a chip connection — never conflating
//!     net handle `0` (closed) with kernel fd `0` (a live chip socket);
//!   - the target-arm loop head in `apps/maux/a2xterm.c`: polls both the
//!     child PTY master fd and `net_poll_fd()` with deadline `0` (a
//!     deadline-bearing SYS_POLL answers ERR_NOSYS on a tickless //e),
//!     guarded by `nfd>=0 && nfd<8`;
//!   - the loop-exit decisions after that poll (poll error, PTY EOF,
//!     disconnect, event-read failure, none-event continue, exit event);
//!   - PTY semantics (`scripts/check-direct-pty.py`): a slave write makes
//!     the master POLLIN-ready before any read, plus the
//!     `stamp_input "kernel-island"` pin in the image builder.
//!
//! The `net_poll_fd` body and the a2xterm loop head are extracted
//! brace-verbatim from temp copies of the pinned sources at build time
//! (the same objects the guest compiles), and `net.h` macros compile
//! from the pinned header copy. Mutations are needle-derived: each
//! needle is located across the pinned candidate files and must hit
//! exactly once, so a patch can never land in the wrong file.

use crate::case::{
    PtCase, PtInput, PT_AVAILS, PT_EVENTS, PT_FROM_FDS, PT_READS, PT_READY,
};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::OnceLock;

pub const PT_NET_C_SHA: &str = "f164d0f3d464486f0113d8bf95bb4ad5d7ca42040aa05cae7d56dc7aee1edccb";
pub const PT_NET_H_SHA: &str = "8a01b29f59a485da7df342a0122f731c2649100f23796a6ffd549e70ba77db65";
pub const PT_XTERM_SHA: &str = "6c89660c6ab712957c4472ee8acd2ae5a72b3e6bd96af1be4e5477c82989aea0";
pub const PT_CHECK_SHA: &str = "a3534b1c70b6157bec2e424ad7563d14fdf8d24be9f2f9b9c3e2a167d7cbe979";
pub const PT_BUILD_SHA: &str = "0229a023f16b8164e1818fbfa81f875f752cbaecc97b51fad4040141962a257c";

const REL_NET_C: &str = "sdk/maux/common/net.c";
const REL_NET_H: &str = "sdk/maux/include/net.h";
const REL_XTERM: &str = "apps/maux/a2xterm.c";
const REL_CHECK: &str = "scripts/check-direct-pty.py";
const REL_BUILD: &str = "scripts/build-direct-minix-image.sh";

/// Resolve the pinned A2-1399 tree (`$A2_PTY_XTERM_TREE`, sibling
/// `a2-1399`, then root) by the `net.c` pin.
pub fn pt_tree() -> Result<PathBuf, String> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_PTY_XTERM_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1399"));
    }
    cands.push(root.clone());
    let mut tried = Vec::new();
    for p in cands {
        let bytes = std::fs::read(p.join(REL_NET_C)).unwrap_or_default();
        if crate::sha256::sha256_hex(&bytes) == PT_NET_C_SHA {
            return Ok(p);
        }
        tried.push(p.display().to_string());
    }
    // Sibling worktrees are removed once their branch folds, so fall
    // back to the pinned commit object in the shared git store and
    // materialize the pinned files under a temp dir.
    const PINNED_REV: &str = "4d6c3552b18e3b4e5fc6bc1848f0cab656362e2b";
    let git_blob = |repo: &Path, rel: &str| -> Option<Vec<u8>> {
        let out = Command::new("git")
            .args(["-C", &repo.to_string_lossy(), "cat-file", "-p", &format!("{PINNED_REV}:{rel}")])
            .output()
            .ok()?;
        if out.status.success() {
            Some(out.stdout)
        } else {
            None
        }
    };
    for repo in [root.clone()] {
        if let Some(bytes) = git_blob(&repo, REL_NET_C) {
            if crate::sha256::sha256_hex(&bytes) == PT_NET_C_SHA {
                let dir = std::env::temp_dir().join(format!("a2-pinned-1399-{}", &PINNED_REV[..8]));
                let mut ok = true;
                for rel in [REL_NET_C, REL_NET_H, REL_XTERM, REL_CHECK, REL_BUILD] {
                    let content = if rel == REL_NET_C {
                        bytes.clone()
                    } else {
                        match git_blob(&repo, rel) {
                            Some(b) => b,
                            None => {
                                ok = false;
                                Vec::new()
                            }
                        }
                    };
                    let dest = dir.join(rel);
                    if let Some(parent) = dest.parent() {
                        let _ = std::fs::create_dir_all(parent);
                    }
                    ok = ok && std::fs::write(&dest, content).is_ok();
                }
                if ok {
                    return Ok(dir);
                }
            }
        }
    }
    Err(format!(
        "no pinned a2-1399 tree ({}); set A2_PTY_XTERM_TREE",
        tried.join(", ")
    ))
}

/// Fail-closed source pins against the pinned A2-1399 bytes.
pub fn pt_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let nc = String::from_utf8_lossy(&rd(REL_NET_C)).into_owned();
    let nh = String::from_utf8_lossy(&rd(REL_NET_H)).into_owned();
    let x = String::from_utf8_lossy(&rd(REL_XTERM)).into_owned();
    let c = String::from_utf8_lossy(&rd(REL_CHECK)).into_owned();
    let b = String::from_utf8_lossy(&rd(REL_BUILD)).into_owned();
    vec![
        ("net.c sha", crate::sha256::sha256_hex(&rd(REL_NET_C)) == PT_NET_C_SHA),
        ("net.h sha", crate::sha256::sha256_hex(&rd(REL_NET_H)) == PT_NET_H_SHA),
        ("a2xterm.c sha", crate::sha256::sha256_hex(&rd(REL_XTERM)) == PT_XTERM_SHA),
        ("check-direct-pty.py sha", crate::sha256::sha256_hex(&rd(REL_CHECK)) == PT_CHECK_SHA),
        ("build-direct-minix-image.sh sha", crate::sha256::sha256_hex(&rd(REL_BUILD)) == PT_BUILD_SHA),
        ("net_poll_fd body", nc.contains("return (conn && NET_IS_CHIP(conn)) ? NET_FD(conn) : -1;")),
        ("net fd macros", nh.contains("#define NET_FD_BASE 0x100")
            && nh.contains("#define NET_FD(id) (NET_FD_BASE ^ (int)(id))")
            && nh.contains("#define NET_IS_CHIP(id) (((unsigned)(id) & ~7u) == NET_FD_BASE)")),
        ("net_poll_fd decl", nh.contains("int net_poll_fd(void);")),
        ("loop head deadline 0", x.contains("ready=maux_poll(wmask,0);")),
        ("loop head guard", x.contains("if(nfd>=0 && nfd<8) wmask|=(unsigned char)MAUX_POLL_FD(nfd);")),
        ("loop head wmask init", x.contains("wmask=(unsigned char)MAUX_POLL_FD(from[0])")),
        ("tickless rationale", x.contains("ERR_NOSYS")),
        ("pty fixture poll init", c.contains("'PRC_POLL', 'POLL_INIT'") && c.contains("jsr POLL_INIT")),
        ("pty fixture poll call", c.contains("jsr PRC_POLL") && c.contains("bytes([2, 0, 0, 0, 0])")),
        ("pty fixture master pollin check", c.contains("res[42] == 2 and res[43] == 0")),
        ("kernel island stamp", b.contains("stamp_input \"kernel-island\"")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match pt_tree() {
        Ok(t) => pt_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

const DRIVER_C: &str = r##"/* Host driver: pinned A2-1399 net_poll_fd (extracted from net.c) and
 * a2xterm loop head (extracted from a2xterm.c) over stub conn/poll. */
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "net.h"
#ifndef MAUX_POLL_FD
#define MAUX_POLL_FD(fd) ((unsigned char)(1u << (fd)))
#endif

static unsigned conn; /* stub for net.c's static connection handle */
#include "net_poll_fd.inc"

static int stub_ready;
static unsigned char stub_mask;
static unsigned long stub_dl;
static int maux_poll(unsigned char mask, unsigned long dl) {
    stub_mask = mask;
    stub_dl = dl;
    return stub_ready;
}

static int loop_head(int from0, unsigned char *wm_out, unsigned long *dl_out, int *nfd_out) {
    int from[1];
    from[0] = from0;
#include "loop_head.inc"
    *wm_out = wmask;
    *dl_out = stub_dl;
    *nfd_out = nfd;
    return ready;
}

static uint32_t fnv(const unsigned char *p, unsigned n) {
    uint32_t h = 0x811c9dc5u;
    for (unsigned i = 0; i < n; i++) { h ^= p[i]; h *= 0x01000193u; }
    return h;
}

static unsigned conn_of(unsigned idx) {
    switch (idx) {
    case 0: return 0;
    case 1: return (unsigned)NET_FD(0);
    case 2: return (unsigned)NET_FD(5);
    case 3: return 3;
    case 4: return 0x108;
    default: return (unsigned)NET_FD(7);
    }
}

static const int TAB_READY[] = {-1, 0, 1};
static const int TAB_READS[] = {-1, 0, 3};
static const unsigned TAB_AVAIL[] = {0, 1, 31, 32, 100};
static const int TAB_EV[] = {-1, 0, 1, 2};
static const int TAB_FROM[] = {0, 1, 5, 7};

static void line_n(unsigned p0) {
    conn = conn_of(p0);
    printf("R N %d %d %d %d\n", net_poll_fd(), NET_FD(5), NET_FD(0),
        NET_IS_CHIP(conn) ? 1 : 0);
}

static void line_l(unsigned p0, unsigned p1, unsigned p2) {
    conn = conn_of(p1);
    stub_ready = TAB_READY[p2];
    unsigned char wm = 0;
    unsigned long dl = 999;
    int nfd = -99;
    int ready = loop_head(TAB_FROM[p0], &wm, &dl, &nfd);
    printf("R L %d %u %lu %d\n", ready, wm, dl, nfd);
}

/* Loop-exit decision mirror of a2xterm.c's post-poll handling. */
static void line_e(unsigned p0,unsigned p1,unsigned p2,unsigned p3,unsigned p4,unsigned p5,unsigned p6) {
    int ready = TAB_READY[p0];
    int ex = 0, fed = 0, dirty = 0, has = 0;
    if (ready < 0) {
        ex = 1;
    } else {
        if (ready > 0) {
            int rn = TAB_READS[p1];
            if (rn <= 0) ex = 2;
            else { fed = rn; dirty = 1; }
        }
        if (!ex) {
            if (p2 || !p3) {
                ex = 3;
            } else {
                unsigned avail = TAB_AVAIL[p4];
                has = (avail >= 32) || (avail && NET_IS_CHIP(conn_of(p5)));
                if (has) {
                    int ev = TAB_EV[p6];
                    if (ev < 0) ex = 4;
                    else if (ev == 0) ex = 5;
                    else if (ev == 1) ex = 6;
                }
            }
        }
    }
    printf("R E %d %d %d %d\n", ex, fed, has, dirty);
}

static void line_p(unsigned p0) {
    int fds[2];
    if (pipe(fds) != 0) { printf("R P -1 -1 -1 0\n"); return; }
    if (p0 == 1) {
        ssize_t w = write(fds[1], "out!", 4);
        (void)w;
    }
    struct pollfd pfd;
    unsigned char buf[16];
    memset(buf, 0, sizeof buf);
    pfd.fd = fds[0]; pfd.events = POLLIN; pfd.revents = 0;
    int r1 = (poll(&pfd, 1, 0) > 0 && (pfd.revents & POLLIN)) ? 1 : 0;
    int n = 0;
    if (r1) {
        ssize_t r = read(fds[0], buf, sizeof buf);
        n = r > 0 ? (int)r : 0;
    }
    pfd.revents = 0;
    int r2 = (poll(&pfd, 1, 0) > 0 && (pfd.revents & POLLIN)) ? 1 : 0;
    printf("R P %d %d %d %u\n", r1, r2, n, fnv(buf, (unsigned)n));
    close(fds[0]);
    close(fds[1]);
}

int main(void) {
    char ln[256];
    while (fgets(ln, sizeof ln, stdin)) {
        unsigned a,b,c,d,e,f,g;
        if (sscanf(ln, "N %u", &a) == 1) line_n(a);
        else if (sscanf(ln, "L %u %u %u", &a,&b,&c) == 3) line_l(a,b,c);
        else if (sscanf(ln, "E %u %u %u %u %u %u %u", &a,&b,&c,&d,&e,&f,&g) == 7) line_e(a,b,c,d,e,f,g);
        else if (sscanf(ln, "P %u", &a) == 1) line_p(a);
    }
    return 0;
}
"##;

// ---- mutations (needle-derived across the pinned candidate files) ----

/// Targeted mutations; each needle must occur exactly once across all
/// pinned candidate files, so the patch provably lands in one file.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum PtMut {
    Clean,
    PollFdReturnConn,
    PollFdDropChip,
    PollFdClosedZero,
    NetFdBase,
    NetIsChipMask,
    NetFdXorToOr,
    NetIsChipNegate,
    LoopDeadline,
    LoopGuard,
    LoopBound,
    LoopWmaskInit,
}

pub const PT_MUTATIONS: [PtMut; 11] = [
    PtMut::PollFdReturnConn,
    PtMut::PollFdDropChip,
    PtMut::PollFdClosedZero,
    PtMut::NetFdBase,
    PtMut::NetIsChipMask,
    PtMut::NetFdXorToOr,
    PtMut::NetIsChipNegate,
    PtMut::LoopDeadline,
    PtMut::LoopGuard,
    PtMut::LoopBound,
    PtMut::LoopWmaskInit,
];

impl PtMut {
    fn tag(self) -> &'static str {
        match self {
            PtMut::Clean => "clean",
            PtMut::PollFdReturnConn => "pollfd-return-conn",
            PtMut::PollFdDropChip => "pollfd-drop-chip",
            PtMut::PollFdClosedZero => "pollfd-closed-zero",
            PtMut::NetFdBase => "netfd-base",
            PtMut::NetIsChipMask => "netischip-mask",
            PtMut::NetFdXorToOr => "netfd-xor-or",
            PtMut::NetIsChipNegate => "netischip-negate",
            PtMut::LoopDeadline => "loop-deadline",
            PtMut::LoopGuard => "loop-guard",
            PtMut::LoopBound => "loop-bound",
            PtMut::LoopWmaskInit => "loop-wmask-init",
        }
    }
    fn index(self) -> usize {
        match self {
            PtMut::Clean => 0,
            PtMut::PollFdReturnConn => 1,
            PtMut::PollFdDropChip => 2,
            PtMut::PollFdClosedZero => 3,
            PtMut::NetFdBase => 4,
            PtMut::NetIsChipMask => 5,
            PtMut::NetFdXorToOr => 6,
            PtMut::NetIsChipNegate => 7,
            PtMut::LoopDeadline => 8,
            PtMut::LoopGuard => 9,
            PtMut::LoopBound => 10,
            PtMut::LoopWmaskInit => 11,
        }
    }
    fn needle(self) -> (&'static str, &'static str) {
        // (needle, replacement); located across all candidate files.
        match self {
            PtMut::PollFdReturnConn => (
                "return (conn && NET_IS_CHIP(conn)) ? NET_FD(conn) : -1;",
                "return (conn && NET_IS_CHIP(conn)) ? (int)conn : -1; /* A2-1405 mutation */",
            ),
            PtMut::PollFdDropChip => (
                "return (conn && NET_IS_CHIP(conn)) ? NET_FD(conn) : -1;",
                "return conn ? NET_FD(conn) : -1; /* A2-1405 mutation */",
            ),
            PtMut::PollFdClosedZero => (
                "return (conn && NET_IS_CHIP(conn)) ? NET_FD(conn) : -1;",
                "return (conn && NET_IS_CHIP(conn)) ? NET_FD(conn) : 0; /* A2-1405 mutation */",
            ),
            PtMut::NetFdBase => (
                "#define NET_FD_BASE 0x100",
                "#define NET_FD_BASE 0x80 /* A2-1405 mutation */",
            ),
            PtMut::NetIsChipMask => (
                "#define NET_IS_CHIP(id) (((unsigned)(id) & ~7u) == NET_FD_BASE)",
                "#define NET_IS_CHIP(id) (((unsigned)(id) & ~15u) == NET_FD_BASE) /* A2-1405 mutation */",
            ),
            PtMut::NetFdXorToOr => (
                "#define NET_FD(id) (NET_FD_BASE ^ (int)(id))",
                "#define NET_FD(id) (NET_FD_BASE | (int)(id)) /* A2-1405 mutation */",
            ),
            PtMut::NetIsChipNegate => (
                "((unsigned)(id) & ~7u) == NET_FD_BASE",
                "((unsigned)(id) & ~7u) != NET_FD_BASE /* A2-1405 mutation */",
            ),
            PtMut::LoopDeadline => (
                "ready=maux_poll(wmask,0);",
                "ready=maux_poll(wmask,6); /* A2-1405 mutation */",
            ),
            PtMut::LoopGuard => (
                "if(nfd>=0 && nfd<8)",
                "if(nfd>0 && nfd<8) /* A2-1405 mutation */",
            ),
            PtMut::LoopBound => (
                "if(nfd>=0 && nfd<8)",
                "if(nfd>=0 && nfd<7) /* A2-1405 mutation */",
            ),
            PtMut::LoopWmaskInit => (
                "wmask=(unsigned char)MAUX_POLL_FD(from[0])",
                "wmask=(unsigned char)MAUX_POLL_FD(from[0]+1) /* A2-1405 mutation */",
            ),
            PtMut::Clean => ("", ""),
        }
    }
}

const MUT_SLOTS: usize = 12;

/// Candidate pinned files the needle search runs across, in order.
const CANDIDATES: [(&str, &str); 5] = [
    ("net.c", REL_NET_C),
    ("net.h", REL_NET_H),
    ("a2xterm.c", REL_XTERM),
    ("check-direct-pty.py", REL_CHECK),
    ("build-direct-minix-image.sh", REL_BUILD),
];

fn extract_fn(src: &str, sig: &str) -> Result<String, String> {
    let start = src.find(sig).ok_or_else(|| format!("signature {sig:?} not found"))?;
    let brace = src[start..].find('{').ok_or("no opening brace")? + start;
    let mut depth = 0i32;
    for (i, ch) in src[brace..].char_indices() {
        match ch {
            '{' => depth += 1,
            '}' => {
                depth -= 1;
                if depth == 0 {
                    return Ok(src[start..brace + i + 1].to_string());
                }
            }
            _ => {}
        }
    }
    Err("unterminated function".into())
}

fn extract_loop_head(src: &str) -> Result<String, String> {
    let start = src
        .find("unsigned char wmask=")
        .ok_or("loop head wmask init not found")?;
    let call = src[start..]
        .find("maux_poll(wmask,")
        .ok_or("loop head maux_poll call not found")?
        + start;
    let semi = src[call..].find(';').ok_or("loop head semicolon not found")? + call;
    Ok(src[start..=semi].to_string())
}

fn build_exe(mode: PtMut) -> Result<PathBuf, String> {
    let tree = pt_tree()?;
    let dir = std::env::temp_dir().join(format!(
        "a2-ephyra-pt-build-{}-{}",
        std::process::id(),
        mode.tag()
    ));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let mut files: Vec<(String, String)> = Vec::new();
    for (name, rel) in CANDIDATES {
        let content = String::from_utf8_lossy(
            &std::fs::read(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"))?,
        )
        .into_owned();
        files.push((name.to_string(), content));
    }
    if mode != PtMut::Clean {
        let (needle, repl) = mode.needle();
        let mut hits: Vec<usize> = Vec::new();
        let mut total = 0usize;
        for (idx, (_, content)) in files.iter().enumerate() {
            let n = content.matches(needle).count();
            total += n;
            if n > 0 {
                hits.push(idx);
            }
        }
        if total != 1 || hits.len() != 1 {
            return Err(format!(
                "{} needle not unique across candidates ({} hits in {:?})",
                mode.tag(),
                total,
                hits.iter().map(|&i| files[i].0.as_str()).collect::<Vec<_>>()
            ));
        }
        let idx = hits[0];
        files[idx].1 = files[idx].1.replace(needle, repl);
    }
    let get = |name: &str| -> String {
        files.iter().find(|(n, _)| n == name).unwrap().1.clone()
    };
    let net_c = get("net.c");
    let xterm = get("a2xterm.c");
    let poll_fn = extract_fn(&net_c, "int net_poll_fd(void)")?;
    let loop_head = extract_loop_head(&xterm)?;
    std::fs::write(dir.join("net.h"), get("net.h")).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("net_poll_fd.inc"), poll_fn).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("loop_head.inc"), loop_head).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("driver.c"), DRIVER_C).map_err(|e| e.to_string())?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("pt_driver");
    let inc = format!("-I{}", dir.display());
    let st = Command::new(&gcc)
        .args(["-std=gnu99", "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-unused-function", "-Wno-unused-variable", "-no-pie"])
        .arg(&inc)
        .arg(dir.join("driver.c"))
        .arg("-o")
        .arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!(
            "gcc pty_a2xterm_poll ({}) failed: {}",
            mode.tag(),
            String::from_utf8_lossy(&st.stderr)
        ));
    }
    Ok(exe)
}

fn exe(mode: PtMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; MUT_SLOTS] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(),
    ];
    S[mode.index()].get_or_init(|| build_exe(mode)).as_ref().map_err(|e| e.clone())
}

// ---- independent Rust models ----------------------------------------------

fn fnv32(bytes: &[u8]) -> u32 {
    let mut h: u32 = 0x811c9dc5;
    for &b in bytes {
        h ^= b as u32;
        h = h.wrapping_mul(0x01000193);
    }
    h
}

fn conn_of(idx: u32) -> u32 {
    match idx {
        0 => 0,
        1 => 0x100,
        2 => 0x100 ^ 5,
        3 => 3,
        4 => 0x108,
        _ => 0x100 ^ 7,
    }
}

fn is_chip(conn: u32) -> bool {
    (conn & !7u32) == 0x100
}

fn net_fd(id: u32) -> i32 {
    (0x100u32 ^ id) as i32
}

fn poll_fd_of(conn: u32) -> i32 {
    if conn != 0 && is_chip(conn) {
        net_fd(conn)
    } else {
        -1
    }
}

fn m_n(i: &PtInput) -> String {
    let conn = conn_of(i.p0);
    format!(
        "R N {} {} {} {}",
        poll_fd_of(conn),
        net_fd(5),
        net_fd(0),
        u8::from(is_chip(conn))
    )
}

fn m_l(i: &PtInput) -> String {
    let from = PT_FROM_FDS[i.p0 as usize];
    let nfd = poll_fd_of(conn_of(i.p1));
    let mut wmask: u32 = 1u32 << from;
    if nfd >= 0 && nfd < 8 {
        wmask |= 1u32 << nfd;
    }
    format!(
        "R L {} {} 0 {}",
        PT_READY[i.p2 as usize],
        wmask as u8,
        nfd
    )
}

fn m_e(i: &PtInput) -> String {
    let ready = PT_READY[i.p0 as usize];
    let (mut ex, mut fed, mut has, mut dirty) = (0i32, 0i32, 0i32, 0i32);
    if ready < 0 {
        ex = 1;
    } else {
        if ready > 0 {
            let rn = PT_READS[i.p1 as usize];
            if rn <= 0 {
                ex = 2;
            } else {
                fed = rn;
                dirty = 1;
            }
        }
        if ex == 0 {
            if i.p2 != 0 || i.p3 == 0 {
                ex = 3;
            } else {
                let avail = PT_AVAILS[i.p4 as usize];
                has = u8::from(avail >= 32 || (avail != 0 && is_chip(conn_of(i.p5)))) as i32;
                if has != 0 {
                    ex = match PT_EVENTS[i.p6 as usize] {
                        -1 => 4,
                        0 => 5,
                        1 => 6,
                        _ => 0,
                    };
                }
            }
        }
    }
    format!("R E {} {} {} {}", ex, fed, has, dirty)
}

fn m_p(i: &PtInput) -> String {
    if i.p0 == 1 {
        format!("R P 1 0 4 {}", fnv32(b"out!"))
    } else {
        format!("R P 0 0 0 {}", fnv32(&[]))
    }
}

fn pt_expected(inp: &PtInput) -> String {
    match inp.kind {
        0 => m_n(inp),
        1 => m_l(inp),
        2 => m_e(inp),
        _ => m_p(inp),
    }
}

fn pt_input_line(inp: &PtInput) -> String {
    match inp.kind {
        0 => format!("N {}", inp.p0),
        1 => format!("L {} {} {}", inp.p0, inp.p1, inp.p2),
        2 => format!("E {} {} {} {} {} {} {}", inp.p0, inp.p1, inp.p2, inp.p3, inp.p4, inp.p5, inp.p6),
        _ => format!("P {}", inp.p0),
    }
}

fn signature_for(inp: &PtInput) -> &'static str {
    match inp.kind {
        0 => "pt:net_poll_fd",
        1 => "pt:loop_head",
        2 => "pt:loop_exit",
        _ => "pt:pty_pipe",
    }
}

// ---- per-case run ----

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct PtRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn run_case(case: &PtCase, mode: PtMut) -> Result<PtRun, String> {
    if !pins_ok() {
        return Ok(PtRun {
            passed: false,
            failure_signature: Some("pt:pin".into()),
            transcript_sha: String::new(),
        });
    }
    let exe_path = exe(mode)?;
    let mut input = String::new();
    let mut expected: Vec<String> = Vec::new();
    for inp in &case.inputs {
        input.push_str(&pt_input_line(inp));
        input.push('\n');
        expected.push(pt_expected(inp));
    }
    static CTR: AtomicU64 = AtomicU64::new(0);
    let sp = std::process::id() as u64 * 1_000_000 + CTR.fetch_add(1, Ordering::Relaxed);
    let in_path = std::env::temp_dir().join(format!("a2-ephyra-pt-{sp}.in"));
    std::fs::write(&in_path, &input).map_err(|e| e.to_string())?;
    let fin = std::fs::File::open(&in_path).map_err(|e| e.to_string())?;
    let out = Command::new(exe_path)
        .stdin(Stdio::from(fin))
        .output()
        .map_err(|e| format!("spawn driver: {e}"))?;
    let _ = std::fs::remove_file(&in_path);
    if !out.status.success() {
        return Ok(PtRun {
            passed: false,
            failure_signature: Some("pt:driver_crash".into()),
            transcript_sha: String::new(),
        });
    }
    let stdout = String::from_utf8_lossy(&out.stdout);
    let actual: Vec<&str> = stdout.lines().collect();
    let mut failure: Option<String> = None;
    for i in 0..expected.len().max(actual.len()) {
        let e = expected.get(i).map(|s| s.as_str()).unwrap_or("");
        let a = actual.get(i).copied().unwrap_or("");
        if e != a {
            if std::env::var_os("A2_PT_DEBUG").is_some() {
                let inp_txt = input.lines().nth(i).unwrap_or("");
                eprintln!("PT MISMATCH line {i} ({inp_txt}): expected {e:?} actual {a:?}");
            }
            let inp = &case.inputs[i.min(case.inputs.len().saturating_sub(1))];
            failure = Some(signature_for(inp).to_string());
            break;
        }
    }
    if failure.is_none() && actual.len() != expected.len() {
        failure = Some("pt:frame".into());
    }
    Ok(PtRun {
        passed: failure.is_none(),
        failure_signature: failure,
        transcript_sha: format!("{:08x}", fnv32(stdout.as_bytes())),
    })
}

pub fn run_pt(case: &PtCase, mode: PtMut) -> Result<PtRun, String> {
    run_case(case, mode)
}

pub fn run_pt_clean(case: &PtCase, _mutate: bool) -> Result<PtRun, String> {
    run_case(case, PtMut::Clean)
}

/// One tripwire per mutation family in `PT_MUTATIONS`.
pub fn pt_witness_case() -> PtCase {
    PtCase {
        inputs: crate::case::pt_witness_inputs(),
    }
}

pub const PT_MAX: usize = crate::case::PT_MAX_INPUTS;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = pt_witness_case();
        assert!(case.in_support());
        let r = run_pt(&case, PtMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = pt_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in PT_MUTATIONS {
            let r = run_pt(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            sigs.insert(r.failure_signature.expect("signature"));
        }
        assert!(sigs.len() >= 2, "distinct signatures: {sigs:?}");
    }
}

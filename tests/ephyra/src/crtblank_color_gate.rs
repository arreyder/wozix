//! ROCK Slice 91 `crtblank_color_gate` (A2-1487): pin the
//! `775a9090` fold of A2-1468 `/bin/crtblank` and A2-1470
//! `color_gate.h`. One host C driver includes both pinned pure
//! headers; every observable is compared with an independent
//! Rust model:
//!
//!   saver loop: the `crtblank.c` state machine driven by scripted
//!   tick/key/signal events -- idle wait until `now + timeout*60`
//!   (key wakes with nothing drawn, signal sets the stop flag),
//!   then the saver (clear-only when no flags; otherwise draw,
//!   `next = now + CB_FRAME_TICKS`, timeout step + redraw, key
//!   wake), the drew-gated clear+home restore and the immediate
//!   "awake" message, and the exit-code rule
//!   (`cb_stop ? 0 : rc < 0 ? 1 : 0`);
//!   color gate: `color_gate_on` (auto = tty + ANSI/VT100/xterm
//!   TERM + NO_COLOR unset; always wins; never off) and
//!   `color_gate_parse` spellings (invalid -> -1);
//!   sequences: clear/glyph/move/clock bytes with small-buffer
//!   refusal. The `maux_poll` wait, frame cadence, idle deadline
//!   and restore block in `crtblank.c` are anchor-checked on
//!   every build copy.
//!
//! Eight targeted mutations must all be killed.

use crate::case::{CBG_PARSE_VALUES, CBG_SCRIPTS, CBG_TERMS, CbgCase};
use serde::{Deserialize, Serialize};
use std::io::Write;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::OnceLock;

pub const CBG_CORE_SHA: &str =
    "0bfd590276aaabf86bd8c36f72878f5d9a9f9cf018193584ef3e748c268ec7cb";
pub const CBG_C_SHA: &str =
    "3a89a4d9aaf6a0166bd2c3f9c5f54e3d0a848b90494cdb40b1fe91a65e330d39";
pub const CBG_TEST_SHA: &str =
    "9cb256727aee7516c4d2e93c3179ad413305fe2f2b892376bfff658e33bd629b";
pub const CBG_GATE_SHA: &str =
    "dc6e96e3f535d1f0381793e140020c9757bb2c96babe8355c7fe8c3afe5e03bb";
pub const CBG_REV: &str = "775a909082eaa7d49cabab82389849aaa8d8ff72";

const REL_CORE: &str = "apps/maux/crtblank_core.h";
const REL_C: &str = "apps/maux/crtblank.c";
const REL_TEST: &str = "apps/maux/crtblank_host_test.c";
const REL_GATE: &str = "apps/maux/color_gate.h";

fn cbg_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_CORE, sha: CBG_CORE_SHA },
        PinFile { rel: REL_C, sha: CBG_C_SHA },
        PinFile { rel: REL_TEST, sha: CBG_TEST_SHA },
        PinFile { rel: REL_GATE, sha: CBG_GATE_SHA },
    ]
}

/// Resolve the pinned `775a9090` tree via `pin_tree` (env, sibling
/// `a2-1480`, root, then git objects).
pub fn cbg_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&cbg_candidates(), CBG_REV, &cbg_files())
}

fn cbg_candidates() -> Vec<PathBuf> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_CRTBLANK_COLOR_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1480"));
        cands.push(parent.join("a2-1468"));
    }
    cands.push(root);
    cands
}

pub fn cbg_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let (core, c, gate) = (txt(REL_CORE), txt(REL_C), txt(REL_GATE));
    vec![
        ("crtblank_core.h sha", crate::sha256::sha256_hex(&rd(REL_CORE)) == CBG_CORE_SHA),
        ("crtblank.c sha", crate::sha256::sha256_hex(&rd(REL_C)) == CBG_C_SHA),
        ("crtblank_host_test.c sha", crate::sha256::sha256_hex(&rd(REL_TEST)) == CBG_TEST_SHA),
        ("color_gate.h sha", crate::sha256::sha256_hex(&rd(REL_GATE)) == CBG_GATE_SHA),
        ("poll wait", c.contains("r = maux_poll(MAUX_POLL_FD(CB_STDIN), deadline);")),
        ("frame ticks", c.contains("next = next ? next + CB_FRAME_TICKS : 0UL;")),
        ("idle deadline", c.contains("deadline += cfg.timeout * 60UL;")),
        ("restore clear", c.contains("if (drew) {\n        n = cb_s_clear(seq, sizeof seq);")),
        ("awake msg", c.contains("cb_write_str(CB_STDOUT, \"crtblank: awake\\r\");")),
        ("exit rule", c.contains("return cb_stop ? 0 : (rc < 0 ? 1 : 0);")),
        ("glyph binary", c.contains("maux_set_binary(CB_STDOUT, 1)")),
        ("glyph pair", core.contains("cb_put(buf, n, \"\\100\\101\", CB_GLYPH_LEN)")),
        ("clock fmt", core.contains("tmp[2] = ':';")),
        ("mover bound", core.contains("m->width >= cols ? 0 : (unsigned char)(cols - m->width)")),
        ("gate auto", gate.contains("return tty && !no_color && color_gate_term_ansi(term);")),
        ("gate xterm", gate.contains("\"xterm\"")),
        ("gate parse invalid", gate.contains("    return -1;\n")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match cbg_tree() {
        Ok(t) => cbg_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

// ---- mutations -----------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum CbgMut {
    Clean,
    CbgGlyphBroken,
    CbgClockBroken,
    CbgMoverOob,
    CbgNoColorIgnored,
    CbgTermPatternBroken,
    CbgParseBogusAuto,
    CbgPollAnchorBroken,
    CbgFrameAnchorBroken,
}

pub const CBG_MUTATIONS: [CbgMut; 8] = [
    CbgMut::CbgGlyphBroken,
    CbgMut::CbgClockBroken,
    CbgMut::CbgMoverOob,
    CbgMut::CbgNoColorIgnored,
    CbgMut::CbgTermPatternBroken,
    CbgMut::CbgParseBogusAuto,
    CbgMut::CbgPollAnchorBroken,
    CbgMut::CbgFrameAnchorBroken,
];

impl CbgMut {
    fn tag(self) -> &'static str {
        match self {
            CbgMut::Clean => "clean",
            CbgMut::CbgGlyphBroken => "CbgGlyphBroken",
            CbgMut::CbgClockBroken => "CbgClockBroken",
            CbgMut::CbgMoverOob => "CbgMoverOob",
            CbgMut::CbgNoColorIgnored => "CbgNoColorIgnored",
            CbgMut::CbgTermPatternBroken => "CbgTermPatternBroken",
            CbgMut::CbgParseBogusAuto => "CbgParseBogusAuto",
            CbgMut::CbgPollAnchorBroken => "CbgPollAnchorBroken",
            CbgMut::CbgFrameAnchorBroken => "CbgFrameAnchorBroken",
        }
    }
    fn index(self) -> usize {
        if self == CbgMut::Clean {
            return 0;
        }
        CBG_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("patch anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}

fn patched_core(src: &str, mode: CbgMut) -> Result<String, String> {
    match mode {
        CbgMut::CbgGlyphBroken => one(src,
            "cb_put(buf, n, \"\\100\\101\", CB_GLYPH_LEN)",
            "cb_put(buf, n, \"\\101\\100\", CB_GLYPH_LEN)"),
        CbgMut::CbgClockBroken => one(src,
            "    tmp[2] = ':';",
            "    tmp[2] = '.';"),
        CbgMut::CbgMoverOob => one(src,
            "unsigned char maxx = m->width >= cols ? 0 : (unsigned char)(cols - m->width);",
            "unsigned char maxx = m->width >= cols ? 0 : (unsigned char)(cols - m->width + 1);"),
        _ => Ok(src.to_string()),
    }
}

fn patched_gate(src: &str, mode: CbgMut) -> Result<String, String> {
    match mode {
        CbgMut::CbgNoColorIgnored => one(src,
            "return tty && !no_color && color_gate_term_ansi(term);",
            "return tty && color_gate_term_ansi(term);"),
        CbgMut::CbgTermPatternBroken => one(src,
            "\"linux\", \"cygwin\"",
            "\"dumb\", \"cygwin\""),
        CbgMut::CbgParseBogusAuto => one(src,
            "    return -1;\n",
            "    return COLOR_AUTO;\n"),
        _ => Ok(src.to_string()),
    }
}

fn patched_c(src: &str, mode: CbgMut) -> Result<String, String> {
    match mode {
        CbgMut::CbgPollAnchorBroken => one(src,
            "r = maux_poll(MAUX_POLL_FD(CB_STDIN), deadline);",
            "r = maux_poll(MAUX_POLL_FD(CB_STDIN), 0);"),
        CbgMut::CbgFrameAnchorBroken => one(src,
            "next = next ? next + CB_FRAME_TICKS : 0UL;",
            "next = next ? next + CB_FRAME_TICKS + CB_FRAME_TICKS : 0UL;"),
        _ => Ok(src.to_string()),
    }
}

// ---- driver ----------------------------------------------------------------

const CBG_DRIVER: &str = r##"#include <stdio.h>
#include <string.h>
#include "crtblank_core.h"
#include "color_gate.h"
static const char *terms[16] = {
    "", "xterm", "xterm-256color", "vt100", "vt220", "ansi", "screen",
    "tmux-3a", "linux", "dumb", "unknown-xyz", "st-25", "rxvt-unicode",
    "alacritty", "kitty", "cygwin"};
static const char *vals[11] = {
    0, "", "auto", "always", "yes", "force", "never", "no", "none",
    "bogus", "ALWAYS"};
static const unsigned scripts[10][4][2] = {
    {{10,0},{10,0},{80,0},{0,0}},
    {{30,1},{0,0},{0,0},{0,0}},
    {{0,0},{130,0},{10,1},{0,0}},
    {{50,0},{5,1},{0,0},{0,0}},
    {{70,0},{20,1},{0,0},{0,0}},
    {{10,2},{0,0},{0,0},{0,0}},
    {{0,0},{119,0},{1,0},{5,1}},
    {{200,0},{0,0},{0,0},{0,0}},
    {{61,0},{0,2},{0,0},{0,0}},
    {{130,0},{130,0},{130,0},{130,0}},
};
static const unsigned script_len[10] = {3,1,3,2,2,1,4,1,2,4};
static void run_saver(unsigned flags, unsigned immediate, unsigned cols,
                      unsigned rows, unsigned timeout, unsigned script) {
    unsigned long now = 1000;
    unsigned long deadline = now + (unsigned long)timeout * 60UL;
    unsigned long next = 0;
    struct cb_mover m;
    unsigned char width = 0;
    unsigned frames = 0;
    int drew = 0, rc = 2, stop = 0, saver = immediate ? 1 : 0;
    unsigned i;
    memset(&m, 0, sizeof m);
    if (flags & CB_GLYPH)
        width = (flags & CB_CLOCK) ? CB_GLYPH_CLOCK_LEN : CB_GLYPH_LEN;
    else if (flags & CB_CLOCK)
        width = CB_CLOCK_LEN;
    cb_mover_init(&m, width, (unsigned char)cols);
    if (saver) {
        frames = 1;
        drew = 1;
        if (flags != 0) next = now + CB_FRAME_TICKS;
    }
    for (i = 0; i < script_len[script]; i++) {
        unsigned adv = scripts[script][i][0];
        unsigned kind = scripts[script][i][1];
        now += adv;
        if (!saver) {
            if (now >= deadline) {
                saver = 1;
                frames = 1;
                drew = 1;
                if (flags != 0) next = now + CB_FRAME_TICKS;
                continue;
            }
            if (kind == 1) { rc = 1; break; }
            if (kind == 2) { rc = -1; stop = 1; break; }
            continue;
        }
        if (kind == 1) { rc = 1; break; }
        if (kind == 2) { rc = -1; stop = 1; break; }
        if (flags != 0 && now >= next) {
            cb_mover_step(&m, (unsigned char)cols, (unsigned char)rows);
            frames++;
            next = now + CB_FRAME_TICKS;
        }
    }
    printf("0 %d %d %u %u %u %u %d %d\n", rc, drew, frames, m.x, m.y, m.width,
           (drew && immediate && rc > 0) ? 1 : 0, stop ? 0 : (rc < 0 ? 1 : 0));
}
int main(void) {
    char line[512];
    while (fgets(line, sizeof line, stdin)) {
        unsigned kind, p0, p1, p2, p3, p4, p5, p6, p7;
        if (sscanf(line, "%u %u %u %u %u %u %u %u %u",
                   &kind, &p0, &p1, &p2, &p3, &p4, &p5, &p6, &p7) != 9)
            continue;
        if (kind == 0) {
            run_saver(p0, p1, p2, p3, p4, p5);
        } else if (kind == 1) {
            const char *term = p2 == 16 ? (const char *)0 : terms[p2];
            printf("1 %d\n", color_gate_on((int)p0, (int)p1, term, (int)p3));
        } else if (kind == 2) {
            printf("2 %d\n", color_gate_parse(vals[p0]));
        } else if (kind == 3) {
            char buf[32];
            int rc = -9, j;
            memset(buf, 0, sizeof buf);
            if (p0 == 0) rc = cb_s_clear(buf, p3);
            else if (p0 == 1) rc = cb_s_glyph(buf, p3);
            else if (p0 == 2) rc = cb_s_move(buf, p3, p1, p2);
            else rc = cb_fmt_clock(buf, p3, (unsigned long)p1);
            printf("3 %d ", rc);
            if (rc >= 0) {
                for (j = 0; j < rc; j++) printf("%02x", (unsigned char)buf[j]);
            }
            printf("\n");
        }
        fflush(stdout);
    }
    return 0;
}
"##;

struct CbgBuild {
    c_src: PathBuf,
    c_bin: PathBuf,
}

fn build_check(mode: CbgMut) -> Result<CbgBuild, String> {
    let tree = cbg_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel))
        .map_err(|e| format!("read {rel}: {e}"));
    let core = patched_core(&rd(REL_CORE)?, mode)?;
    let gate = patched_gate(&rd(REL_GATE)?, mode)?;
    let csrc = patched_c(&rd(REL_C)?, mode)?;
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!(
        "a2-ephyra-cbg-build-{}-{}",
        std::process::id(),
        mode.tag()
    )));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    std::fs::write(dir.join("crtblank_core.h"), &core).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("color_gate.h"), &gate).map_err(|e| e.to_string())?;
    let c_src = dir.join("crtblank.c");
    std::fs::write(&c_src, &csrc).map_err(|e| e.to_string())?;
    let driver_src = dir.join("driver.c");
    std::fs::write(&driver_src, CBG_DRIVER).map_err(|e| e.to_string())?;
    let cc = std::env::var("CC").unwrap_or_else(|_| "cc".to_string());
    let c_bin = dir.join("driver");
    let out = Command::new(&cc)
        .args(["-std=c99", "-O1", "-I"])
        .arg(&dir)
        .arg(&driver_src)
        .arg("-o")
        .arg(&c_bin)
        .env("CCACHE_DISABLE", "1")
        .output()
        .map_err(|e| format!("spawn {cc}: {e}"))?;
    if !out.status.success() {
        return Err(format!("cc driver: {}", String::from_utf8_lossy(&out.stderr)));
    }
    Ok(CbgBuild { c_src, c_bin })
}

fn build_dir(mode: CbgMut) -> Result<&'static CbgBuild, String> {
    static S: [OnceLock<Result<CbgBuild, String>>; 9] = [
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

fn model_gate(inp: &crate::case::CbgInput) -> i32 {
    if inp.p0 == 2 {
        return 0;
    }
    if inp.p0 == 1 {
        return 1;
    }
    let term = if inp.p2 == 16 { None } else { Some(CBG_TERMS[inp.p2 as usize]) };
    let pats = [
        "ansi", "vt100", "vt102", "vt220", "vt320", "vt52", "xterm", "screen",
        "tmux", "linux", "cygwin", "rxvt", "st-", "alacritty", "kitty",
    ];
    let ansi = term.map(|t| !t.is_empty() && pats.iter().any(|p| t.contains(p))).unwrap_or(false);
    (inp.p1 == 1 && inp.p3 == 0 && ansi) as i32
}

fn model_gate_parse(inp: &crate::case::CbgInput) -> i32 {
    if inp.p0 == 0 {
        return 0;
    }
    match CBG_PARSE_VALUES[inp.p0 as usize] {
        "" | "auto" => 0,
        "always" | "yes" | "force" => 1,
        "never" | "no" | "none" => 2,
        _ => -1,
    }
}

fn put_num(v_in: u32) -> Vec<u8> {
    let mut v = v_in.min(999);
    let mut out = Vec::new();
    if v >= 100 {
        out.push(b'0' + (v / 100) as u8);
        v %= 100;
        out.push(b'0' + (v / 10) as u8);
        out.push(b'0' + (v % 10) as u8);
        return out;
    }
    if v >= 10 {
        out.push(b'0' + (v / 10) as u8);
        out.push(b'0' + (v % 10) as u8);
        return out;
    }
    out.push(b'0' + v as u8);
    out
}

fn model_seq(inp: &crate::case::CbgInput) -> (i32, Vec<u8>) {
    let bytes: Vec<u8> = match inp.p0 {
        0 => vec![0x1B, b'[', b'2', b'J', 0x1B, b'[', b'H'],
        1 => vec![0x40, 0x41],
        2 => {
            let mut b = vec![0x1B, b'['];
            b.extend(put_num(inp.p1.max(1)));
            b.push(b';');
            b.extend(put_num(inp.p2.max(1)));
            b.push(b'H');
            b
        }
        _ => {
            let secs = (inp.p1 as u64) % 86400;
            let h = secs / 3600;
            let m = (secs % 3600) / 60;
            vec![
                b'0' + ((h / 10) % 10) as u8,
                b'0' + (h % 10) as u8,
                b':',
                b'0' + ((m / 10) % 10) as u8,
                b'0' + (m % 10) as u8,
            ]
        }
    };
    if inp.p3 < bytes.len() as u32 + 1 {
        (-1, Vec::new())
    } else {
        (bytes.len() as i32, bytes)
    }
}

fn model_saver(inp: &crate::case::CbgInput) -> (i32, i32, u32, u32, u32, u32, i32, i32) {
    let flags = inp.p0;
    let immediate = inp.p1 == 1;
    let (cols, rows) = (inp.p2 & 0xFF, inp.p3 & 0xFF);
    let mut width: u32 = if flags & 1 != 0 {
        if flags & 2 != 0 { 8 } else { 2 }
    } else if flags & 2 != 0 {
        5
    } else {
        0
    };
    if width < 1 {
        width = 1;
    }
    if width > cols {
        width = cols;
    }
    let final_width = width;
    let mut now: u64 = 1000;
    let deadline = now + inp.p4 as u64 * 60;
    let mut saver = immediate;
    let (mut drew, mut frames) = (0i32, 0u32);
    let mut next: u64 = 0;
    let (mut x, mut y) = (0u32, 0u32);
    if saver {
        frames = 1;
        drew = 1;
        if flags != 0 {
            next = now + 120;
        }
    }
    let mut rc: i32 = 2;
    let mut stop = false;
    for &(adv, kind) in CBG_SCRIPTS[inp.p5 as usize] {
        now += adv as u64;
        if !saver {
            if now >= deadline {
                saver = true;
                frames = 1;
                drew = 1;
                if flags != 0 {
                    next = now + 120;
                }
                continue;
            }
            if kind == 1 {
                rc = 1;
                break;
            }
            if kind == 2 {
                rc = -1;
                stop = true;
                break;
            }
            continue;
        }
        if kind == 1 {
            rc = 1;
            break;
        }
        if kind == 2 {
            rc = -1;
            stop = true;
            break;
        }
        if flags != 0 && now >= next {
            let maxx = if final_width >= cols { 0 } else { cols - final_width };
            if x >= maxx {
                x = 0;
                y += 1;
                if y >= rows {
                    y = 0;
                }
            } else {
                x += 1;
            }
            frames += 1;
            next = now + 120;
        }
    }
    let awake = (drew == 1 && immediate && rc > 0) as i32;
    let exit = if stop { 0 } else if rc < 0 { 1 } else { 0 };
    (rc, drew, frames, x, y, final_width, awake, exit)
}

// ---- the run ---------------------------------------------------------------

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct CbgRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

pub fn run_cbg(case: &CbgCase, mode: CbgMut) -> Result<CbgRun, String> {
    if !pins_ok() {
        return Err("crtblank_color_gate: source pins do not hold".into());
    }
    run_case(case, mode)
}

pub fn run_cbg_clean(case: &CbgCase, _mutate: bool) -> Result<CbgRun, String> {
    run_case(case, CbgMut::Clean)
}

fn fmt_inp(inp: &crate::case::CbgInput) -> String {
    format!("{} {} {} {} {} {} {} {} {}", inp.kind, inp.p0, inp.p1, inp.p2, inp.p3, inp.p4, inp.p5, inp.p6, inp.p7)
}

fn run_case(case: &CbgCase, mode: CbgMut) -> Result<CbgRun, String> {
    if !case.in_support() {
        return Err("crtblank_color_gate: case out of support".into());
    }
    let build = build_dir(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let mut transcript = String::new();
    let csrc = std::fs::read_to_string(&build.c_src).unwrap_or_default();
    for anchor in [
        "r = maux_poll(MAUX_POLL_FD(CB_STDIN), deadline);",
        "next = next ? next + CB_FRAME_TICKS : 0UL;",
        "deadline += cfg.timeout * 60UL;",
        "if (drew) {\n        n = cb_s_clear(seq, sizeof seq);",
        "cb_write_str(CB_STDOUT, \"crtblank: awake\\r\");",
        "return cb_stop ? 0 : (rc < 0 ? 1 : 0);",
    ] {
        if !csrc.contains(anchor) {
            failures.push(format!("cbg:crtblank_c:anchor_missing:{anchor:.40}"));
            transcript.push_str(&format!("crtblank.c anchor {anchor:.40} FAIL\n"));
        }
    }
    if failures.is_empty() {
        transcript.push_str("crtblank.c anchors ok\n");
    }
    let lines: Vec<String> = case.inputs.iter().map(fmt_inp).collect();
    let mut child = Command::new(&build.c_bin)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| format!("spawn driver: {e}"))?;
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
            "crtblank_color_gate: driver returned {} lines for {} inputs",
            got_lines.len(),
            case.inputs.len()
        ));
    }
    for (inp, line) in case.inputs.iter().zip(got_lines.iter()) {
        let (ok, exp_desc) = match inp.kind {
            0 => {
                let (rc, drew, frames, x, y, w, awake, exit) = model_saver(inp);
                let e = format!("0 {rc} {drew} {frames} {x} {y} {w} {awake} {exit}");
                (*line == e, e)
            }
            1 => {
                let e = format!("1 {}", model_gate(inp));
                (*line == e, e)
            }
            2 => {
                let e = format!("2 {}", model_gate_parse(inp));
                (*line == e, e)
            }
            _ => {
                let (erc, bytes) = model_seq(inp);
                let e = if erc >= 0 {
                    format!("3 {erc} {}", hexbytes(&bytes))
                } else {
                    "3 -1".to_string()
                };
                (line.trim_end() == e.as_str(), e)
            }
        };
        transcript.push_str(&format!(
            "kind{} p0={} p1={} p2={} p3={} exp={} got={} {}\n",
            inp.kind, inp.p0, inp.p1, inp.p2, inp.p3, exp_desc, line,
            if ok { "ok" } else { "FAIL" }
        ));
        if !ok {
            failures.push(format!(
                "cbg:kind{}:p0={}:p1={}:p2={}:p3={}:exp={}:got={}",
                inp.kind, inp.p0, inp.p1, inp.p2, inp.p3, exp_desc, line
            ));
        }
    }
    Ok(CbgRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}

/// One tripwire per mutation family in `CBG_MUTATIONS`.
pub fn cbg_witness_case() -> CbgCase {
    CbgCase { inputs: crate::case::cbg_witness_inputs() }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = cbg_witness_case();
        assert!(case.in_support());
        let r = run_cbg(&case, CbgMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = cbg_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in CBG_MUTATIONS {
            let r = run_cbg(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            sigs.insert(r.failure_signature.expect("signature"));
        }
        assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
    }
}

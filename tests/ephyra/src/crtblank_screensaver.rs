//! ROCK Slice 89 `crtblank_screensaver` (A2-1479): pin the shipped
//! A2-1468 (`a1af1576`) `/bin/crtblank` tick-slept blanker. The
//! pinned `crtblank_core.h` runs in a host-compiled C driver and
//! every observable is compared with an independent Rust model:
//!
//!   parsing: `cb_parse_seconds` (digits only, 1..86400, overflow
//!   guard, leading zeros) and `cb_parse` argv handling (`-h`/
//!   `--help` -> -2, `-n`, `-m`/`--mousetext`, `-c`/`--clock`,
//!   `-t`/`--timeout` with value, `--timeout=N`, unknown -> -1,
//!   defaults timeout 300);
//!   mover: bounded anchor walk (width clamped to cols, x wraps at
//!   cols-width, y wraps at rows) over 80x24, 40x24 and degenerate
//!   geometries incl. full cycles;
//!   sequences: clear (`ESC[2J ESC[H`), MouseText glyph (`$40 $41`
//!   raw pair), cursor move (`ESC[r;cH` 1-based, clamped, 999 cap)
//!   and `HH:MM` clock (wraps at 24 h), each with small-buffer
//!   refusal (-1 when the buffer cannot hold len+1);
//!   idle deadline: `now + timeout*60` ticks, zero now blocks (0).
//!   The tick-slept `maux_poll` wait and the clear+home restore in
//!   `crtblank.c` are anchor-checked on every build copy.
//!
//! Eight targeted mutations must all be killed.

use crate::case::{CRT_ARGV, CRT_SECS, CRT_TOKENS, CrtCase};
use serde::{Deserialize, Serialize};
use std::io::Write;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::OnceLock;

pub const CRT_C_SHA: &str =
    "3a89a4d9aaf6a0166bd2c3f9c5f54e3d0a848b90494cdb40b1fe91a65e330d39";
pub const CRT_CORE_SHA: &str =
    "0bfd590276aaabf86bd8c36f72878f5d9a9f9cf018193584ef3e748c268ec7cb";
pub const CRT_TEST_SHA: &str =
    "9cb256727aee7516c4d2e93c3179ad413305fe2f2b892376bfff658e33bd629b";
pub const CRT_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";

const REL_C: &str = "apps/maux/crtblank.c";
const REL_CORE: &str = "apps/maux/crtblank_core.h";
const REL_TEST: &str = "apps/maux/crtblank_host_test.c";

fn crt_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_C, sha: CRT_C_SHA },
        PinFile { rel: REL_CORE, sha: CRT_CORE_SHA },
        PinFile { rel: REL_TEST, sha: CRT_TEST_SHA },
    ]
}

/// Resolve the pinned A2-1468 tree via `pin_tree` (env, sibling
/// `a2-1468`, root, then git objects).
pub fn crt_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&crt_candidates(), CRT_REV, &crt_files())
}

fn crt_candidates() -> Vec<PathBuf> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_CRTBLANK_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1468"));
    }
    cands.push(root);
    cands
}

pub fn crt_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let (c, core) = (txt(REL_C), txt(REL_CORE));
    vec![
        ("crtblank.c sha", crate::sha256::sha256_hex(&rd(REL_C)) == CRT_C_SHA),
        ("crtblank_core.h sha", crate::sha256::sha256_hex(&rd(REL_CORE)) == CRT_CORE_SHA),
        ("crtblank_host_test.c sha", crate::sha256::sha256_hex(&rd(REL_TEST)) == CRT_TEST_SHA),
        ("poll wait", c.contains("r = maux_poll(MAUX_POLL_FD(CB_STDIN), deadline);")),
        ("frame ticks", c.contains("next + CB_FRAME_TICKS")),
        ("idle deadline", c.contains("deadline += cfg.timeout * 60UL;")),
        ("restore clear", c.contains("if (drew) {\n        n = cb_s_clear(seq, sizeof seq);")),
        ("restore termios", c.contains("tcsetattr(CB_STDIN, TCSANOW, &orig)")),
        ("restore binary", c.contains("maux_set_binary(CB_STDOUT, prev_bin)")),
        ("glyph binary", c.contains("maux_set_binary(CB_STDOUT, 1)")),
        ("default timeout", core.contains("#define CB_DEFAULT_TIMEOUT 300UL")),
        ("max timeout", core.contains("#define CB_MAX_TIMEOUT     86400UL")),
        ("frame ticks def", core.contains("#define CB_FRAME_TICKS     120UL")),
        ("glyph pair", core.contains("cb_put(buf, n, \"\\100\\101\", CB_GLYPH_LEN)")),
        ("clear seq", core.contains("cb_put(buf, n, \"\\033[2J\\033[H\", 7)")),
        ("parse guard", core.contains("if (v > 8640UL || (v == 8640UL && d > 0UL))")),
        ("mover bound", core.contains("m->width >= cols ? 0 : (unsigned char)(cols - m->width)")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match crt_tree() {
        Ok(t) => crt_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

// ---- mutations -----------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum CrtMut {
    Clean,
    CrtGlyphBroken,
    CrtClockBroken,
    CrtMoverOob,
    CrtTimeoutClampBroken,
    CrtParseFlagBroken,
    CrtClearSeqBroken,
    CrtPollAnchorBroken,
    CrtRestoreBroken,
}

pub const CRT_MUTATIONS: [CrtMut; 8] = [
    CrtMut::CrtGlyphBroken,
    CrtMut::CrtClockBroken,
    CrtMut::CrtMoverOob,
    CrtMut::CrtTimeoutClampBroken,
    CrtMut::CrtParseFlagBroken,
    CrtMut::CrtClearSeqBroken,
    CrtMut::CrtPollAnchorBroken,
    CrtMut::CrtRestoreBroken,
];

impl CrtMut {
    fn tag(self) -> &'static str {
        match self {
            CrtMut::Clean => "clean",
            CrtMut::CrtGlyphBroken => "CrtGlyphBroken",
            CrtMut::CrtClockBroken => "CrtClockBroken",
            CrtMut::CrtMoverOob => "CrtMoverOob",
            CrtMut::CrtTimeoutClampBroken => "CrtTimeoutClampBroken",
            CrtMut::CrtParseFlagBroken => "CrtParseFlagBroken",
            CrtMut::CrtClearSeqBroken => "CrtClearSeqBroken",
            CrtMut::CrtPollAnchorBroken => "CrtPollAnchorBroken",
            CrtMut::CrtRestoreBroken => "CrtRestoreBroken",
        }
    }
    fn index(self) -> usize {
        if self == CrtMut::Clean {
            return 0;
        }
        CRT_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("patch anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}

fn patched_core(src: &str, mode: CrtMut) -> Result<String, String> {
    match mode {
        CrtMut::CrtGlyphBroken => one(src,
            "cb_put(buf, n, \"\\100\\101\", CB_GLYPH_LEN)",
            "cb_put(buf, n, \"\\101\\100\", CB_GLYPH_LEN)"),
        CrtMut::CrtClockBroken => one(src,
            "    tmp[2] = ':';",
            "    tmp[2] = '.';"),
        CrtMut::CrtMoverOob => one(src,
            "unsigned char maxx = m->width >= cols ? 0 : (unsigned char)(cols - m->width);",
            "unsigned char maxx = m->width >= cols ? 0 : (unsigned char)(cols - m->width + 1);"),
        CrtMut::CrtTimeoutClampBroken => one(src,
            "if (v > 8640UL || (v == 8640UL && d > 0UL))",
            "if (v > 99999UL)"),
        CrtMut::CrtParseFlagBroken => one(src,
            "if (strcmp(a, \"-m\") == 0 || strcmp(a, \"--mousetext\") == 0) {\n            cfg->flags |= CB_GLYPH;",
            "if (strcmp(a, \"-m\") == 0 || strcmp(a, \"--mousetext\") == 0) {\n            cfg->flags |= CB_CLOCK;"),
        CrtMut::CrtClearSeqBroken => one(src,
            "cb_put(buf, n, \"\\033[2J\\033[H\", 7)",
            "cb_put(buf, n, \"\\033[2J\\033[H\", 6)"),
        _ => Ok(src.to_string()),
    }
}

fn patched_c(src: &str, mode: CrtMut) -> Result<String, String> {
    match mode {
        CrtMut::CrtPollAnchorBroken => one(src,
            "r = maux_poll(MAUX_POLL_FD(CB_STDIN), deadline);",
            "r = maux_poll(MAUX_POLL_FD(CB_STDIN), 0);"),
        CrtMut::CrtRestoreBroken => one(src,
            "if (drew) {\n        n = cb_s_clear(seq, sizeof seq);",
            "if (drew) {\n        n = -1;"),
        _ => Ok(src.to_string()),
    }
}

// ---- driver ----------------------------------------------------------------

const CRT_DRIVER: &str = r##"#include <stdio.h>
#include <string.h>
#include "crtblank_core.h"
static const char *secs_tab[16] = {
    "", "0", "1", "007", "59", "300", "86400", "86401",
    "99999", "9999999999999999999999", "12a", " 12", "12 ", "-5", "8640", "00086400"};
static const char *tok_tab[16] = {
    "-h", "--help", "-n", "-m", "--mousetext", "-c", "--clock", "-t",
    "--timeout", "--timeout=60", "--timeout=0", "--timeout=86400",
    "--timeout=abc", "bogus", "59", "--timeout="};
static const unsigned char argv_tab[16][4] = {
    {0,0,0,0}, {1,0,0,0}, {1,1,0,0}, {1,2,0,0}, {2,3,5,0}, {2,4,6,0},
    {2,7,14,0}, {2,8,14,0}, {1,7,0,0}, {1,9,0,0}, {1,10,0,0}, {3,11,2,3},
    {1,13,0,0}, {2,7,12,0}, {1,15,0,0}, {3,5,7,11}};
int main(void) {
    char line[512];
    while (fgets(line, sizeof line, stdin)) {
        unsigned kind, p0, p1, p2, p3, p4, p5, p6, p7;
        if (sscanf(line, "%u %u %u %u %u %u %u %u %u",
                   &kind, &p0, &p1, &p2, &p3, &p4, &p5, &p6, &p7) != 9)
            continue;
        if (kind == 0) {
            unsigned long out = 424242UL;
            int rc = cb_parse_seconds(secs_tab[p0], &out);
            printf("0 %d %lu\n", rc, out);
        } else if (kind == 1) {
            char *argv[8];
            struct cb_cfg cfg;
            unsigned n = argv_tab[p0][0], i;
            int rc;
            argv[0] = (char *)"crtblank";
            for (i = 0; i < n; i++) argv[1 + i] = (char *)tok_tab[argv_tab[p0][1 + i]];
            rc = cb_parse((int)(n + 1), argv, &cfg);
            printf("1 %d %lu %d %d\n", rc, cfg.timeout, cfg.immediate, cfg.flags);
        } else if (kind == 2) {
            struct cb_mover m;
            unsigned s;
            cb_mover_init(&m, (unsigned char)p0, (unsigned char)p1);
            for (s = 0; s < p3; s++)
                cb_mover_step(&m, (unsigned char)p1, (unsigned char)p2);
            printf("2 %u %u %u\n", (unsigned)m.x, (unsigned)m.y, (unsigned)m.width);
        } else if (kind == 3) {
            char buf[32];
            int rc = -9, i;
            memset(buf, 0, sizeof buf);
            if (p0 == 0) rc = cb_s_clear(buf, p3);
            else if (p0 == 1) rc = cb_s_glyph(buf, p3);
            else if (p0 == 2) rc = cb_s_move(buf, p3, p1, p2);
            else rc = cb_fmt_clock(buf, p3, (unsigned long)p1);
            printf("3 %d ", rc);
            if (rc >= 0) {
                for (i = 0; i < rc; i++) printf("%02x", (unsigned char)buf[i]);
            }
            printf("\n");
        } else if (kind == 4) {
            unsigned long deadline = (unsigned long)p0;
            if (deadline) deadline += (unsigned long)p1 * 60UL;
            printf("4 %lu\n", deadline);
        }
        fflush(stdout);
    }
    return 0;
}
"##;

struct CrtBuild {
    core_src: PathBuf,
    c_src: PathBuf,
    c_bin: PathBuf,
}

fn build_check(mode: CrtMut) -> Result<CrtBuild, String> {
    let tree = crt_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel))
        .map_err(|e| format!("read {rel}: {e}"));
    let core = patched_core(&rd(REL_CORE)?, mode)?;
    let csrc = patched_c(&rd(REL_C)?, mode)?;
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!(
        "a2-ephyra-crt-build-{}-{}",
        std::process::id(),
        mode.tag()
    )));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let core_src = dir.join("crtblank_core.h");
    std::fs::write(&core_src, &core).map_err(|e| e.to_string())?;
    let c_src = dir.join("crtblank.c");
    std::fs::write(&c_src, &csrc).map_err(|e| e.to_string())?;
    let driver_src = dir.join("driver.c");
    std::fs::write(&driver_src, CRT_DRIVER).map_err(|e| e.to_string())?;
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
    Ok(CrtBuild { core_src, c_src, c_bin })
}

fn build_dir(mode: CrtMut) -> Result<&'static CrtBuild, String> {
    static S: [OnceLock<Result<CrtBuild, String>>; 9] = [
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

fn model_seconds(s: &str) -> (i32, u64) {
    if s.is_empty() || !s.bytes().all(|b| b.is_ascii_digit()) {
        return (0, 424242);
    }
    let mut v: u64 = 0;
    for b in s.bytes() {
        let d = (b - b'0') as u64;
        if v > 8640 || (v == 8640 && d > 0) {
            return (0, 424242);
        }
        v = v * 10 + d;
    }
    if v < 1 {
        return (0, 424242);
    }
    (1, v)
}

fn model_parse(idx: u32) -> (i32, u64, i32, i32) {
    let toks: Vec<&str> = CRT_ARGV[idx as usize].iter().map(|c| CRT_TOKENS[*c as usize]).collect();
    let (mut timeout, mut immediate, mut flags) = (300u64, 0i32, 0i32);
    let mut i = 0;
    while i < toks.len() {
        let a = toks[i];
        match a {
            "-h" | "--help" => return (-2, timeout, immediate, flags),
            "-n" => immediate = 1,
            "-m" | "--mousetext" => flags |= 1,
            "-c" | "--clock" => flags |= 2,
            "-t" | "--timeout" => {
                i += 1;
                if i >= toks.len() || model_seconds(toks[i]).0 == 0 {
                    return (-1, timeout, immediate, flags);
                }
                timeout = model_seconds(toks[i]).1;
            }
            _ if a.starts_with("--timeout=") => {
                let (rc, v) = model_seconds(&a[10..]);
                if rc == 0 {
                    return (-1, timeout, immediate, flags);
                }
                timeout = v;
            }
            _ => return (-1, timeout, immediate, flags),
        }
        i += 1;
    }
    (0, timeout, immediate, flags)
}

fn model_mover(inp: &crate::case::CrtInput) -> (u32, u32, u32) {
    let cols = inp.p1 & 0xFF;
    let rows = inp.p2 & 0xFF;
    let mut width = inp.p0 & 0xFF;
    if width < 1 {
        width = 1;
    }
    if width > cols {
        width = cols;
    }
    let (mut x, mut y) = (0u32, 0u32);
    for _ in 0..inp.p3 {
        let maxx = if width >= cols { 0 } else { cols - width };
        if x >= maxx {
            x = 0;
            y += 1;
            if y >= rows {
                y = 0;
            }
        } else {
            x += 1;
        }
    }
    (x, y, width)
}

fn put_num(v_in: u32) -> Vec<u8> {
    let mut v = v_in.min(999);
    let mut out = Vec::new();
    if v >= 100 {
        out.push(b'0' + (v / 100) as u8);
        v %= 100;
    }
    if v >= 10 || !out.is_empty() {
        out.push(b'0' + (v / 10) as u8);
        out.push(b'0' + (v % 10) as u8);
        return out;
    }
    out.push(b'0' + v as u8);
    out
}

fn model_seq(inp: &crate::case::CrtInput) -> (i32, Vec<u8>) {
    let n = inp.p3;
    let (bytes,): (Vec<u8>,) = match inp.p0 {
        0 => (vec![0x1B, b'[', b'2', b'J', 0x1B, b'[', b'H'],),
        1 => (vec![0x40, 0x41],),
        2 => {
            let row = inp.p1.max(1);
            let col = inp.p2.max(1);
            let mut b = vec![0x1B, b'['];
            b.extend(put_num(row));
            b.push(b';');
            b.extend(put_num(col));
            b.push(b'H');
            (b,)
        }
        _ => {
            let secs = (inp.p1 as u64) % 86400;
            let h = secs / 3600;
            let m = (secs % 3600) / 60;
            (
                vec![
                    b'0' + ((h / 10) % 10) as u8,
                    b'0' + (h % 10) as u8,
                    b':',
                    b'0' + ((m / 10) % 10) as u8,
                    b'0' + (m % 10) as u8,
                ],
            )
        }
    };
    if n < bytes.len() as u32 + 1 {
        (-1, Vec::new())
    } else {
        (bytes.len() as i32, bytes)
    }
}

fn model_deadline(inp: &crate::case::CrtInput) -> u64 {
    if inp.p0 == 0 {
        0
    } else {
        inp.p0 as u64 + inp.p1 as u64 * 60
    }
}

// ---- the run ---------------------------------------------------------------

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct CrtRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

pub fn run_crt(case: &CrtCase, mode: CrtMut) -> Result<CrtRun, String> {
    if !pins_ok() {
        return Err("crtblank_screensaver: source pins do not hold".into());
    }
    run_case(case, mode)
}

pub fn run_crt_clean(case: &CrtCase, _mutate: bool) -> Result<CrtRun, String> {
    run_case(case, CrtMut::Clean)
}

fn fmt_inp(inp: &crate::case::CrtInput) -> String {
    format!("{} {} {} {} {} {} {} {} {}", inp.kind, inp.p0, inp.p1, inp.p2, inp.p3, inp.p4, inp.p5, inp.p6, inp.p7)
}

fn run_case(case: &CrtCase, mode: CrtMut) -> Result<CrtRun, String> {
    if !case.in_support() {
        return Err("crtblank_screensaver: case out of support".into());
    }
    let build = build_dir(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let mut transcript = String::new();
    // Tick-slept poll + restore anchors checked on the build copy of
    // crtblank.c (the guest main loop is not host-compiled).
    let csrc = std::fs::read_to_string(&build.c_src).unwrap_or_default();
    for anchor in [
        "r = maux_poll(MAUX_POLL_FD(CB_STDIN), deadline);",
        "next + CB_FRAME_TICKS",
        "deadline += cfg.timeout * 60UL;",
        "if (drew) {\n        n = cb_s_clear(seq, sizeof seq);",
        "tcsetattr(CB_STDIN, TCSANOW, &orig)",
        "maux_set_binary(CB_STDOUT, prev_bin)",
    ] {
        if !csrc.contains(anchor) {
            failures.push(format!("crt:crtblank_c:anchor_missing:{anchor:.40}"));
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
            "crtblank_screensaver: driver returned {} lines for {} inputs",
            got_lines.len(),
            case.inputs.len()
        ));
    }
    for (inp, line) in case.inputs.iter().zip(got_lines.iter()) {
        let (ok, exp_desc) = match inp.kind {
            0 => {
                let (erc, ev) = model_seconds(CRT_SECS[inp.p0 as usize]);
                let e = format!("0 {erc} {ev}");
                (*line == e, e)
            }
            1 => {
                let (erc, et, ei, ef) = model_parse(inp.p0);
                let e = format!("1 {erc} {et} {ei} {ef}");
                (*line == e, e)
            }
            2 => {
                let (ex, ey, ew) = model_mover(inp);
                let e = format!("2 {ex} {ey} {ew}");
                (*line == e, e)
            }
            3 => {
                let (erc, bytes) = model_seq(inp);
                let e = if erc >= 0 {
                    format!("3 {erc} {}", hexbytes(&bytes))
                } else {
                    "3 -1".to_string()
                };
                (line.trim_end() == e.as_str(), e)
            }
            _ => {
                let e = format!("4 {}", model_deadline(inp));
                (*line == e, e)
            }
        };
        transcript.push_str(&format!(
            "kind{} p0={} p1={} p2={} p3={} exp={} got={} {}\n",
            inp.kind, inp.p0, inp.p1, inp.p2, inp.p3, exp_desc, line,
            if ok { "ok" } else { "FAIL" }
        ));
        if !ok {
            failures.push(format!(
                "crt:kind{}:p0={}:p1={}:p2={}:p3={}:exp={}:got={}",
                inp.kind, inp.p0, inp.p1, inp.p2, inp.p3, exp_desc, line
            ));
        }
    }
    Ok(CrtRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}

/// One tripwire per mutation family in `CRT_MUTATIONS`.
pub fn crt_witness_case() -> CrtCase {
    CrtCase { inputs: crate::case::crt_witness_inputs() }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = crt_witness_case();
        assert!(case.in_support());
        let r = run_crt(&case, CrtMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = crt_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in CRT_MUTATIONS {
            let r = run_crt(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            sigs.insert(r.failure_signature.expect("signature"));
        }
        assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
    }
}

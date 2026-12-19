//! ROCK Slice 92 `a2xterm_sgr_lc_overlay` (A2-1491): pin the
//! A2-1488 (`47e8e463`) LC-overlay a2xterm and the A2-1485
//! (`f4ae5bf9`) heap-limit wrap guard. Three drivers run the
//! pinned code on the host against an independent Rust model:
//!
//!   SGR driver: the pinned `a2xterm_core.h` `xt_feed`/`xt_sgr`
//!   (host-compiled; `XT_LC` is section-attribute only) fed SGR
//!   code lists -- 0 reset, 1/22 bold, 30..37/39 fg, 40..47/49 bg,
//!   7/27 and other unknown codes consumed with no pen change --
//!   checked per cell via `xt_cell` plus the raw packed nibble
//!   byte (`fg+1` low, `bg+1` high, default 0);
//!   malformed CSI driver: raw byte strings through `xt_feed`
//!   (empty params = 0, `;;` zero slots, >8 params truncated at
//!   the 9th, param saturation at 255, unknown final bytes end
//!   the sequence, leading zeros);
//!   heap-guard driver: the pinned `check-tool-stack.py`
//!   `heap_limit`/`heap_gate` run under `python3 -I -B`
//!   (16-bit limit, wrap iff `stack - 0x800 - heap_start < 0`,
//!   allocating tools hard-fail, non-allocating stay inert,
//!   comment-only mentions do not count).
//!   The `.lc.text` overlay define and the AllocColor `*257u`
//!   palette call are full-line anchor-checked on build copies.
//!
//! Eight targeted mutations must all be killed.

use crate::case::{ASL_ALLOC_TEXT, ASL_RAW, AslCase};
use serde::{Deserialize, Serialize};
use std::io::Write;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::OnceLock;

pub const ASL_CORE_SHA: &str =
    "6382095178f6081e4385cd896f73f4e77d315e602b42bb06119181eb3fa7821c";
pub const ASL_C_SHA: &str =
    "e3613ebc6b571cfb871c4002c23aeb883ce3c115f19d9f2a10d204932e0f2017";
pub const ASL_TEST_SHA: &str =
    "37177a5884ecad70c55706d46d488128356e6d0f38eb04ecbe6bbeee00877d69";
pub const ASL_STACK_SHA: &str =
    "e46f5c4db60c86844b7852fbda2bc6c799a0e9e0d80514ea2f592e2f85e93e56";
pub const ASL_REV: &str = "47e8e463b2b4b8a051a275f19bb7ff352df1e3ae";

const REL_CORE: &str = "apps/maux/a2xterm_core.h";
const REL_C: &str = "apps/maux/a2xterm.c";
const REL_TEST: &str = "apps/maux/a2xterm_core_test.c";
const REL_STACK: &str = "scripts/check-tool-stack.py";

fn asl_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_CORE, sha: ASL_CORE_SHA },
        PinFile { rel: REL_C, sha: ASL_C_SHA },
        PinFile { rel: REL_TEST, sha: ASL_TEST_SHA },
        PinFile { rel: REL_STACK, sha: ASL_STACK_SHA },
    ]
}

/// Resolve the pinned A2-1488 tree via `pin_tree` (env, sibling
/// `a2-1488`, root, then git objects).
pub fn asl_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&asl_candidates(), ASL_REV, &asl_files())
}

fn asl_candidates() -> Vec<PathBuf> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_A2XTERM_LC_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1488"));
        cands.push(parent.join("a2-1485"));
    }
    cands.push(root);
    cands
}

pub fn asl_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let (core, c, stack) = (txt(REL_CORE), txt(REL_C), txt(REL_STACK));
    vec![
        ("a2xterm_core.h sha", crate::sha256::sha256_hex(&rd(REL_CORE)) == ASL_CORE_SHA),
        ("a2xterm.c sha", crate::sha256::sha256_hex(&rd(REL_C)) == ASL_C_SHA),
        ("a2xterm_core_test.c sha", crate::sha256::sha256_hex(&rd(REL_TEST)) == ASL_TEST_SHA),
        ("check-tool-stack.py sha", crate::sha256::sha256_hex(&rd(REL_STACK)) == ASL_STACK_SHA),
        ("lc define", core.contains("#define XT_LC __attribute__((noinline, section(\".lc.text\")))")),
        ("lc gate", core.contains("#if defined(A2XTERM_USE_LC) && !defined(A2XTERM_HOST)")),
        ("static history", core.contains("char history[XT_ROWS][XT_COLS];")),
        ("sgr fg", core.contains("else if(code>=30 && code<=37) g->cur_fg=(signed char)(code-30);")),
        ("sgr reset", core.contains("if(code==0) {g->cur_fg=g->cur_bg=-1;g->cur_attr=0;}")),
        ("pack fg low", core.contains("(unsigned char)((g->cur_fg+1)&15) |")),
        ("pack bg high", core.contains("(unsigned char)(((g->cur_bg+1)&15)<<4);")),
        ("alloc palette", c.contains("uint32_t px=x11_alloc_color(c,(unsigned)rgb[i][0]*257u,")),
        ("heap wrap expr", stack.contains("return raw & 0xFFFF, raw < 0")),
        ("heap reserve", stack.contains("stack - STACK_RESERVE - heap_start")),
        ("alloc regex", stack.contains("ALLOC_CALL = re.compile")),
        ("gate inert", stack.contains("the tool's own source never allocates, so the wrap is inert")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match asl_tree() {
        Ok(t) => asl_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

// ---- mutations -----------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum AslMut {
    Clean,
    AslResetBroken,
    AslFgBgSwap,
    AslDefaultRestoreBroken,
    AslBold22Broken,
    AslPackBroken,
    AslLcAnchorBroken,
    AslAllocColorAnchorBroken,
    AslHeapWrapBroken,
}

pub const ASL_MUTATIONS: [AslMut; 8] = [
    AslMut::AslResetBroken,
    AslMut::AslFgBgSwap,
    AslMut::AslDefaultRestoreBroken,
    AslMut::AslBold22Broken,
    AslMut::AslPackBroken,
    AslMut::AslLcAnchorBroken,
    AslMut::AslAllocColorAnchorBroken,
    AslMut::AslHeapWrapBroken,
];

impl AslMut {
    fn tag(self) -> &'static str {
        match self {
            AslMut::Clean => "clean",
            AslMut::AslResetBroken => "AslResetBroken",
            AslMut::AslFgBgSwap => "AslFgBgSwap",
            AslMut::AslDefaultRestoreBroken => "AslDefaultRestoreBroken",
            AslMut::AslBold22Broken => "AslBold22Broken",
            AslMut::AslPackBroken => "AslPackBroken",
            AslMut::AslLcAnchorBroken => "AslLcAnchorBroken",
            AslMut::AslAllocColorAnchorBroken => "AslAllocColorAnchorBroken",
            AslMut::AslHeapWrapBroken => "AslHeapWrapBroken",
        }
    }
    fn index(self) -> usize {
        if self == AslMut::Clean {
            return 0;
        }
        ASL_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("patch anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}

fn patched_core(src: &str, mode: AslMut) -> Result<String, String> {
    match mode {
        AslMut::AslResetBroken => one(src,
            "if(code==0) {g->cur_fg=g->cur_bg=-1;g->cur_attr=0;}",
            "if(code==0) {}"),
        AslMut::AslFgBgSwap => one(src,
            "else if(code>=30 && code<=37) g->cur_fg=(signed char)(code-30);",
            "else if(code>=30 && code<=37) g->cur_bg=(signed char)(code-30);"),
        AslMut::AslDefaultRestoreBroken => one(src,
            "else if(code==39) g->cur_fg=-1;",
            "else if(code==39) g->cur_fg=0;"),
        AslMut::AslBold22Broken => one(src,
            "else if(code==22) g->cur_attr&=(unsigned char)~XT_ATTR_BOLD;",
            "else if(code==22) {}"),
        AslMut::AslPackBroken => one(src,
            "(unsigned char)(((g->cur_bg+1)&15)<<4);",
            "(unsigned char)(((g->cur_fg+1)&15)<<4);"),
        AslMut::AslLcAnchorBroken => one(src,
            "#define XT_LC __attribute__((noinline, section(\".lc.text\")))",
            "#define XT_LC __attribute__((noinline, section(\".lc.data\")))"),
        _ => Ok(src.to_string()),
    }
}

fn patched_c(src: &str, mode: AslMut) -> Result<String, String> {
    match mode {
        AslMut::AslAllocColorAnchorBroken => one(src,
            "uint32_t px=x11_alloc_color(c,(unsigned)rgb[i][0]*257u,",
            "uint32_t px=x11_alloc_color(c,(unsigned)rgb[i][0]*255u,"),
        _ => Ok(src.to_string()),
    }
}

fn patched_stack(src: &str, mode: AslMut) -> Result<String, String> {
    match mode {
        AslMut::AslHeapWrapBroken => one(src,
            "return raw & 0xFFFF, raw < 0",
            "return raw & 0xFFFF, raw <= 0"),
        _ => Ok(src.to_string()),
    }
}

// ---- drivers ---------------------------------------------------------------

const ASL_C_DRIVER: &str = r##"#include <stdio.h>
#include <string.h>
#include "a2xterm_core.h"
static const char *raw_tab[10] = {
    "\033[1;;32mA", "\033[999mA", "\033[;mA",
    "\033[1;2;3;4;31;44;1;32;35mA", "\033[mA", "\033[38;5;196mA",
    "\033[01mA", "\033[1xA", "\033[31mAB", "\033[7;27mA"};
static struct xt_grid g;
static void feed_sgr(const unsigned *codes, unsigned n) {
    char buf[64];
    int len = 0, i;
    buf[len++] = 27; buf[len++] = '[';
    for (i = 0; i < (int)n; i++) {
        if (i) buf[len++] = ';';
        len += sprintf(buf + len, "%u", codes[i]);
    }
    buf[len++] = 'm';
    for (i = 0; i < len; i++) xt_feed(&g, (unsigned char)buf[i]);
}
static void feed_ch(char c) { xt_feed(&g, (unsigned char)c); }
static void cell_out(const char *tag) {
    signed char fg0, bg0, fg1, bg1;
    unsigned char at0, at1;
    xt_cell(&g, 0, 0, &fg0, &bg0, &at0);
    xt_cell(&g, 1, 0, &fg1, &bg1, &at1);
    printf("%s %d %d %u %d %d %u %02x %02x\n", tag,
           (int)fg0, (int)bg0, at0, (int)fg1, (int)bg1, at1,
           g.cell_packed[g.top][0], g.cell_packed[g.top][1]);
}
int main(void) {
    char line[256];
    while (fgets(line, sizeof line, stdin)) {
        unsigned kind, p0, p1, p2, p3, p4, p5, p6, p7;
        if (sscanf(line, "%u %u %u %u %u %u %u %u %u",
                   &kind, &p0, &p1, &p2, &p3, &p4, &p5, &p6, &p7) != 9)
            continue;
        if (kind == 0) {
            unsigned codes[4] = {p1, p2, p3, p4};
            xt_init(&g);
            feed_sgr(codes, p0);
            feed_ch('A');
            if (p5 == 1) { feed_sgr(codes, 0); feed_ch('B'); }
            else if (p5 == 2) { unsigned z = 0; feed_sgr(&z, 1); feed_ch('B'); }
            else if (p5 == 3) { feed_sgr(&p6, 1); feed_ch('B'); }
            cell_out("0");
        } else if (kind == 1) {
            const char *s = raw_tab[p0];
            unsigned i;
            xt_init(&g);
            for (i = 0; s[i]; i++) xt_feed(&g, (unsigned char)s[i]);
            cell_out("1");
        }
        fflush(stdout);
    }
    return 0;
}
"##;

const ASL_PY_DRIVER: &str = r##"import importlib.util, sys

spec = importlib.util.spec_from_file_location("check_tool_stack", sys.argv[1])
mod = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mod)

ALLOC_TEXTS = ["", "p = malloc(n);\n", "/* malloc( is only mentioned */\n",
               "q = strdup(s); r = calloc(1, 2);\n"]

for line in sys.stdin:
    parts = line.split()
    if not parts:
        continue
    hs = int(parts[1]); st = int(parts[2]); at = int(parts[3])
    limit, wrapped = mod.heap_limit(hs, st)
    ok, msg = mod.heap_gate("a2xterm", hs, st, ALLOC_TEXTS[at])
    hits = ",".join(mod.alloc_calls(ALLOC_TEXTS[at]))
    print("2 %04x %d %d %s" % (limit, 1 if wrapped else 0, 1 if ok else 0, hits.encode().hex()))
"##;

struct AslBuild {
    core_src: PathBuf,
    c_src: PathBuf,
    c_bin: PathBuf,
    py_dir: PathBuf,
}

fn build_check(mode: AslMut) -> Result<AslBuild, String> {
    let tree = asl_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel))
        .map_err(|e| format!("read {rel}: {e}"));
    let core = patched_core(&rd(REL_CORE)?, mode)?;
    let csrc = patched_c(&rd(REL_C)?, mode)?;
    let stack = patched_stack(&rd(REL_STACK)?, mode)?;
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!(
        "a2-ephyra-asl-build-{}-{}",
        std::process::id(),
        mode.tag()
    )));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let core_src = dir.join("a2xterm_core.h");
    std::fs::write(&core_src, &core).map_err(|e| e.to_string())?;
    let c_src = dir.join("a2xterm.c");
    std::fs::write(&c_src, &csrc).map_err(|e| e.to_string())?;
    let driver_src = dir.join("driver.c");
    std::fs::write(&driver_src, ASL_C_DRIVER).map_err(|e| e.to_string())?;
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
    let py_dir = dir.join("py");
    std::fs::create_dir_all(&py_dir).map_err(|e| e.to_string())?;
    std::fs::write(py_dir.join("check-tool-stack.py"), &stack).map_err(|e| e.to_string())?;
    std::fs::write(py_dir.join("driver.py"), ASL_PY_DRIVER).map_err(|e| e.to_string())?;
    Ok(AslBuild { core_src, c_src, c_bin, py_dir })
}

fn build_dir(mode: AslMut) -> Result<&'static AslBuild, String> {
    static S: [OnceLock<Result<AslBuild, String>>; 9] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(),
    ];
    S[mode.index()].get_or_init(|| build_check(mode)).as_ref().map_err(|e| e.clone())
}

// ---- the Rust model --------------------------------------------------------

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
struct Pen {
    fg: i32,
    bg: i32,
    bold: bool,
}

fn apply_code(pen: &mut Pen, code: u32) {
    match code {
        0 => {
            pen.fg = -1;
            pen.bg = -1;
            pen.bold = false;
        }
        1 => pen.bold = true,
        22 => pen.bold = false,
        30..=37 => pen.fg = code as i32 - 30,
        39 => pen.fg = -1,
        40..=47 => pen.bg = code as i32 - 40,
        49 => pen.bg = -1,
        _ => {}
    }
}

fn pack(pen: &Pen) -> u32 {
    ((pen.fg + 1) & 15) as u32 | (((pen.bg + 1) & 15) << 4) as u32
}

fn model_sgr(inp: &crate::case::AslInput) -> (i32, i32, u32, i32, i32, u32, u32, u32) {
    let mut pen = Pen { fg: -1, bg: -1, bold: false };
    let codes = [inp.p1, inp.p2, inp.p3, inp.p4];
    let n = inp.p0.min(4) as usize;
    if n == 0 {
        apply_code(&mut pen, 0);
    } else {
        for c in &codes[..n] {
            apply_code(&mut pen, *c);
        }
    }
    let c0 = (pen.fg, pen.bg, pen.bold as u32, pack(&pen));
    let c1 = match inp.p5 {
        1 | 2 => {
            apply_code(&mut pen, 0);
            (pen.fg, pen.bg, pen.bold as u32, pack(&pen))
        }
        3 => {
            apply_code(&mut pen, inp.p6);
            (pen.fg, pen.bg, pen.bold as u32, pack(&pen))
        }
        _ => (-1, -1, 0, 0),
    };
    (c0.0, c0.1, c0.2, c1.0, c1.1, c1.2, c0.3, c1.3)
}

fn unescape(s: &str) -> Vec<u8> {
    // ASL_RAW uses \e for ESC; everything else literal ASCII.
    s.replace("\\e", "\u{1b}").into_bytes()
}

fn model_raw(idx: u32) -> (i32, i32, u32, i32, i32, u32, u32, u32) {
    let data = unescape(ASL_RAW[idx as usize]);
    let mut pen = Pen { fg: -1, bg: -1, bold: false };
    let mut cells: Vec<Pen> = Vec::new();
    let mut state = 0u8;
    let mut params = [0u32; 8];
    let mut nparam = 1usize;
    let mut which = 0usize;
    // params beyond slot 7 accumulate into slot 7 (which stays 7).
    for &c in &data {
        if state == 1 {
            state = if c == b'[' { 2 } else { 0 };
            params = [0; 8];
            nparam = 1;
            which = 0;
            continue;
        }
        if state == 2 {
            if c.is_ascii_digit() {
                let v = params[which] * 10 + (c - b'0') as u32;
                params[which] = v.min(255);
                continue;
            }
            if c == b';' {
                if nparam < 8 {
                    nparam += 1;
                }
                which = nparam - 1;
                continue;
            }
            if c == b'm' {
                for p in params[..nparam].iter() {
                    // param slot holds saturated value; but xt_sgr sees
                    // the full param byte (already saturated at 255).
                    apply_code(&mut pen, *p);
                }
            }
            state = 0;
            continue;
        }
        if c == 27 {
            state = 1;
            continue;
        }
        if (32..127).contains(&c) {
            cells.push(pen);
        }
    }
    let c0 = cells.first().copied().unwrap_or(Pen { fg: -1, bg: -1, bold: false });
    let c1 = cells.get(1).copied().unwrap_or(Pen { fg: -1, bg: -1, bold: false });
    // packed for unwritten second cell is 0 in the grid (memset 0).
    let p1 = if cells.len() > 1 { pack(&c1) } else { 0 };
    (c0.fg, c0.bg, c0.bold as u32, c1.fg, c1.bg, c1.bold as u32, pack(&c0), p1)
}

fn model_heap(inp: &crate::case::AslInput) -> (u32, bool, bool, String) {
    let raw = inp.p1 as i32 - 0x800 - inp.p0 as i32;
    let limit = (raw as u32) & 0xFFFF;
    let wrapped = raw < 0;
    let text = ASL_ALLOC_TEXT[inp.p2 as usize];
    let stripped = strip_comments(text);
    let names = ["malloc", "calloc", "realloc", "strdup", "strndup", "getline", "getdelim", "asprintf", "vasprintf"];
    let mut hits: Vec<&str> = Vec::new();
    for n in names {
        // word-boundary call search: name followed by optional space+'('
        let mut idx = 0;
        while let Some(pos) = stripped[idx..].find(n) {
            let at = idx + pos;
            let before_ok = at == 0 || !stripped.as_bytes()[at - 1].is_ascii_alphanumeric() && stripped.as_bytes()[at - 1] != b'_';
            let mut j = at + n.len();
            while j < stripped.len() && stripped.as_bytes()[j] == b' ' {
                j += 1;
            }
            if before_ok && stripped.as_bytes().get(j) == Some(&b'(') && !hits.contains(&n) {
                hits.push(n);
            }
            idx = at + n.len();
        }
    }
    hits.sort();
    let ok = !wrapped || hits.is_empty();
    (limit, wrapped, ok, hits.join(","))
}

fn strip_comments(text: &str) -> String {
    let mut out = String::new();
    let b = text.as_bytes();
    let mut i = 0;
    while i < b.len() {
        if i + 1 < b.len() && b[i] == b'/' && b[i + 1] == b'*' {
            while i + 1 < b.len() && !(b[i] == b'*' && b[i + 1] == b'/') {
                i += 1;
            }
            i += 2;
            out.push(' ');
        } else if i + 1 < b.len() && b[i] == b'/' && b[i + 1] == b'/' {
            while i < b.len() && b[i] != b'\n' {
                i += 1;
            }
        } else {
            out.push(b[i] as char);
            i += 1;
        }
    }
    out
}

// ---- the run ---------------------------------------------------------------

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct AslRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

pub fn run_asl(case: &AslCase, mode: AslMut) -> Result<AslRun, String> {
    if !pins_ok() {
        return Err("a2xterm_sgr_lc_overlay: source pins do not hold".into());
    }
    run_case(case, mode)
}

pub fn run_asl_clean(case: &AslCase, _mutate: bool) -> Result<AslRun, String> {
    run_case(case, AslMut::Clean)
}

fn fmt_inp(inp: &crate::case::AslInput) -> String {
    format!("{} {} {} {} {} {} {} {} {}", inp.kind, inp.p0, inp.p1, inp.p2, inp.p3, inp.p4, inp.p5, inp.p6, inp.p7)
}

fn run_driver(cmd: &str, args: &[std::ffi::OsString], lines: &[String]) -> Result<Vec<String>, String> {
    let mut child = Command::new(cmd)
        .args(args)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| format!("spawn {cmd}: {e}"))?;
    {
        let stdin = child.stdin.as_mut().ok_or("driver stdin")?;
        for l in lines {
            writeln!(stdin, "{l}").map_err(|e| format!("write driver stdin: {e}"))?;
        }
    }
    let out = child.wait_with_output().map_err(|e| format!("driver wait: {e}"))?;
    if !out.status.success() {
        return Err(format!(
            "driver {cmd} exit {:?}: {}",
            out.status.code(),
            String::from_utf8_lossy(&out.stderr)
        ));
    }
    Ok(String::from_utf8_lossy(&out.stdout).lines().map(|s| s.to_string()).collect())
}

fn run_case(case: &AslCase, mode: AslMut) -> Result<AslRun, String> {
    if !case.in_support() {
        return Err("a2xterm_sgr_lc_overlay: case out of support".into());
    }
    let build = build_dir(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let mut transcript = String::new();
    let core_src = std::fs::read_to_string(&build.core_src).unwrap_or_default();
    let c_src = std::fs::read_to_string(&build.c_src).unwrap_or_default();
    for (src, anchor) in [
        (&core_src, "#define XT_LC __attribute__((noinline, section(\".lc.text\")))"),
        (&core_src, "#if defined(A2XTERM_USE_LC) && !defined(A2XTERM_HOST)"),
        (&c_src, "uint32_t px=x11_alloc_color(c,(unsigned)rgb[i][0]*257u,"),
    ] {
        if !src.contains(anchor) {
            failures.push(format!("asl:anchor_missing:{anchor:.50}"));
            transcript.push_str(&format!("anchor {anchor:.50} FAIL\n"));
        }
    }
    if failures.is_empty() {
        transcript.push_str("lc/alloccolor anchors ok\n");
    }
    let c_inputs: Vec<&crate::case::AslInput> = case.inputs.iter().filter(|i| i.kind != 2).collect();
    let py_inputs: Vec<&crate::case::AslInput> = case.inputs.iter().filter(|i| i.kind == 2).collect();
    let c_lines: Vec<String> = c_inputs.iter().map(|i| fmt_inp(i)).collect();
    let c_out = if c_lines.is_empty() {
        Vec::new()
    } else {
        run_driver(&build.c_bin.to_string_lossy(), &[], &c_lines)?
    };
    let py = std::env::var("A2_PYTHON").unwrap_or_else(|_| "python3".to_string());
    let py_out = if py_inputs.is_empty() {
        Vec::new()
    } else {
        let lines: Vec<String> = py_inputs.iter().map(|i| fmt_inp(i)).collect();
        run_driver(&py, &[
            std::ffi::OsString::from("-I"),
            std::ffi::OsString::from("-B"),
            build.py_dir.join("driver.py").into_os_string(),
            build.py_dir.join("check-tool-stack.py").into_os_string(),
        ], &lines)?
    };
    if c_out.len() != c_lines.len() || py_out.len() != py_inputs.len() {
        return Err(format!(
            "a2xterm_sgr_lc_overlay: drivers returned {}+{} lines",
            c_out.len(), py_out.len()
        ));
    }
    let (mut ci, mut pi) = (0usize, 0usize);
    for inp in &case.inputs {
        let line = if inp.kind == 2 {
            let l = py_out[pi].clone();
            pi += 1;
            l
        } else {
            let l = c_out[ci].clone();
            ci += 1;
            l
        };
        let (ok, exp_desc) = match inp.kind {
            0 => {
                let (f0, b0, a0, f1, b1, a1, p0v, p1v) = model_sgr(inp);
                let e = format!("0 {f0} {b0} {a0} {f1} {b1} {a1} {p0v:02x} {p1v:02x}");
                (line == e, e)
            }
            1 => {
                let (f0, b0, a0, f1, b1, a1, p0v, p1v) = model_raw(inp.p0);
                let e = format!("1 {f0} {b0} {a0} {f1} {b1} {a1} {p0v:02x} {p1v:02x}");
                (line == e, e)
            }
            _ => {
                let (limit, wrapped, ok_gate, hits) = model_heap(inp);
                let e = format!("2 {limit:04x} {} {} {}", wrapped as u32, ok_gate as u32, hits.as_bytes().iter().map(|b| format!("{b:02x}")).collect::<String>());
                (line == e, e)
            }
        };
        transcript.push_str(&format!(
            "kind{} p0={} p1={} p2={} exp={} got={} {}\n",
            inp.kind, inp.p0, inp.p1, inp.p2, exp_desc, line,
            if ok { "ok" } else { "FAIL" }
        ));
        if !ok {
            failures.push(format!(
                "asl:kind{}:p0={}:p1={}:p2={}:exp={}:got={}",
                inp.kind, inp.p0, inp.p1, inp.p2, exp_desc, line
            ));
        }
    }
    Ok(AslRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}

/// One tripwire per mutation family in `ASL_MUTATIONS`.
pub fn asl_witness_case() -> AslCase {
    AslCase { inputs: crate::case::asl_witness_inputs() }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = asl_witness_case();
        assert!(case.in_support());
        let r = run_asl(&case, AslMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = asl_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in ASL_MUTATIONS {
            let r = run_asl(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            sigs.insert(r.failure_signature.expect("signature"));
        }
        assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
    }
}

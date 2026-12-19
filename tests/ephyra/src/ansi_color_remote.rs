//! ROCK Slice 86 `ansi_color_remote` (A2-1472): pin the shipped
//! A2-1470 (`1cc69b53`) `P2-ANSI-COLOR-REMOTE` contract from three
//! sides, all HOST-side against an independent Rust model:
//!
//!   a2xterm SGR: the pinned `a2xterm_core.h` `xt_feed`/`xt_sgr` run in
//!   a host-compiled C driver fed `ESC[<codes>m` + cells; codes 0
//!   (reset), 1/22 (bold), 30..37/39 (fg), 40..47/49 (bg), combined
//!   `1;32`, empty `ESC[m`, and unknown codes are checked per cell
//!   (packed fg/bg nibbles + bold bitset via `xt_cell`), with the
//!   default pen untouched when no SGR is active;
//!   color gate: the pinned `color_gate.h` pure helpers resolve
//!   `--color[=auto|always|never]` (auto = tty + ANSI/VT100/xterm TERM
//!   + NO_COLOR unset; `always` wins; `never` off; invalid exits are
//!   the callers' `-1` parse result);
//!   AllocColor: the pinned mock X11 server answers opcode 84 with
//!   the 32-byte reply (pixel at offset 8), matching the
//!   `x11_alloc_color` contract in `x11_client.{c,h}`.
//!
//! Eight targeted mutations must all be killed.

use crate::case::{ANC_PARSE_VALUES, ANC_TERMS, AncCase};
use serde::{Deserialize, Serialize};
use std::io::Write;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::OnceLock;

pub const ANC_CORE_SHA: &str =
    "28252599f09f3a5a5291c89d9918c7f6d96ce30b31df3f66d083a3c028a7979a";
pub const ANC_GATE_SHA: &str =
    "dc6e96e3f535d1f0381793e140020c9757bb2c96babe8355c7fe8c3afe5e03bb";
pub const ANC_TERM_SHA: &str =
    "4c83c516ebfb5e963063cb3555fdf49cfcb5712fd128cb66224a4544503d20a8";
pub const ANC_X11C_SHA: &str =
    "c5cbdd5bdc2a08942950e32701f3147daa54422e8b292eeb10494742108a237b";
pub const ANC_X11H_SHA: &str =
    "5e8304d7d3e9f68d1570fb1dba16551173f780473ebe9a4f380e269e1fc1a6a0";
pub const ANC_PROTO_SHA: &str =
    "33010568bf234d1d503186ef3b4d591b9bdec21325219c8e90522eee22e17d08";
pub const ANC_MOCK_SHA: &str =
    "de65e48572a8e882b4f90495181c2eeb656159db06561cb3ec0af2be28230c53";
pub const ANC_LSX_SHA: &str =
    "0daf46af1594932d15bbdf14fb715c98d88a6782a9378405f60bcfd3f4cb9c0d";
pub const ANC_LSXCORE_SHA: &str =
    "e5288e02ecaaca43551c962b5cdef9d73dca487e48ed90506dc8c15df5b7b9e2";
pub const ANC_RGREP_SHA: &str =
    "99a29779fb5f100f465503624e2dc6de809d988eba1b0cfe8498c28b3c94c6ed";
pub const ANC_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";

const REL_CORE: &str = "apps/maux/a2xterm_core.h";
const REL_GATE: &str = "apps/maux/color_gate.h";
const REL_TERM: &str = "apps/maux/a2xterm.c";
const REL_X11C: &str = "os/maux/x11/x11_client.c";
const REL_X11H: &str = "os/maux/x11/x11_client.h";
const REL_PROTO: &str = "os/maux/x11/x11_proto.h";
const REL_MOCK: &str = "scripts/a2xterm-mock-x11.py";
const REL_LSX: &str = "apps/maux/lsx.c";
const REL_LSXCORE: &str = "apps/maux/lsx_core.h";
const REL_RGREP: &str = "apps/maux/rgrep.c";

fn anc_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_CORE, sha: ANC_CORE_SHA },
        PinFile { rel: REL_GATE, sha: ANC_GATE_SHA },
        PinFile { rel: REL_TERM, sha: ANC_TERM_SHA },
        PinFile { rel: REL_X11C, sha: ANC_X11C_SHA },
        PinFile { rel: REL_X11H, sha: ANC_X11H_SHA },
        PinFile { rel: REL_PROTO, sha: ANC_PROTO_SHA },
        PinFile { rel: REL_MOCK, sha: ANC_MOCK_SHA },
        PinFile { rel: REL_LSX, sha: ANC_LSX_SHA },
        PinFile { rel: REL_LSXCORE, sha: ANC_LSXCORE_SHA },
        PinFile { rel: REL_RGREP, sha: ANC_RGREP_SHA },
    ]
}

/// Resolve the pinned A2-1470 tree via `pin_tree` (env, sibling
/// `a2-1470`, root, then git objects).
pub fn anc_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(
        &anc_candidates(),
        ANC_REV,
        &anc_files(),
    )
}

fn anc_candidates() -> Vec<PathBuf> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_ANSI_COLOR_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1470"));
    }
    cands.push(root);
    cands
}

pub fn anc_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let (core, gate, term, x11c, proto, mock, lsx, lsxcore, rgrep) = (
        txt(REL_CORE), txt(REL_GATE), txt(REL_TERM), txt(REL_X11C),
        txt(REL_PROTO), txt(REL_MOCK), txt(REL_LSX), txt(REL_LSXCORE), txt(REL_RGREP),
    );
    vec![
        ("a2xterm_core.h sha", crate::sha256::sha256_hex(&rd(REL_CORE)) == ANC_CORE_SHA),
        ("color_gate.h sha", crate::sha256::sha256_hex(&rd(REL_GATE)) == ANC_GATE_SHA),
        ("a2xterm.c sha", crate::sha256::sha256_hex(&rd(REL_TERM)) == ANC_TERM_SHA),
        ("x11_client.c sha", crate::sha256::sha256_hex(&rd(REL_X11C)) == ANC_X11C_SHA),
        ("x11_client.h sha", crate::sha256::sha256_hex(&rd(REL_X11H)) == ANC_X11H_SHA),
        ("x11_proto.h sha", crate::sha256::sha256_hex(&rd(REL_PROTO)) == ANC_PROTO_SHA),
        ("a2xterm-mock-x11.py sha", crate::sha256::sha256_hex(&rd(REL_MOCK)) == ANC_MOCK_SHA),
        ("lsx.c sha", crate::sha256::sha256_hex(&rd(REL_LSX)) == ANC_LSX_SHA),
        ("lsx_core.h sha", crate::sha256::sha256_hex(&rd(REL_LSXCORE)) == ANC_LSXCORE_SHA),
        ("rgrep.c sha", crate::sha256::sha256_hex(&rd(REL_RGREP)) == ANC_RGREP_SHA),
        ("sgr fg range", core.contains("else if(code>=30 && code<=37) g->cur_fg=")),
        ("sgr bg range", core.contains("else if(code>=40 && code<=47) g->cur_bg=")),
        ("sgr reset", core.contains("if(code==0) {g->cur_fg=g->cur_bg=-1;g->cur_attr=0;}")),
        ("packed cell attrs", core.contains("unsigned char cell_packed[XT_ROWS][XT_COLS];")),
        ("bold bitset", core.contains("unsigned char cell_bold[XT_BITSET_BYTES];")),
        ("gate xterm term", gate.contains("\"xterm\"")),
        ("gate auto tty", gate.contains("return tty && !no_color && color_gate_term_ansi(term);")),
        ("alloc palette", term.contains("x11_alloc_color(c,(unsigned)rgb[i][0]*257u,")),
        ("alloc opcode", proto.contains("#define X11_AllocColor      84")),
        ("alloc colormap", x11c.contains("x11_put32(q + 4, c->setup.default_colormap);")),
        ("mock alloc84", mock.contains("elif op == 84:")),
        ("lsx gate call", lsx.contains("color_gate_on(opts.color_mode, isatty(1), getenv(\"TERM\"),")),
        ("lsx dir escape", lsxcore.contains("return \"\\033[1;34m\";")),
        ("rgrep gate call", rgrep.contains("color_gate_on(cmode, isatty(1), getenv(\"TERM\"),")),
        ("rgrep match escape", rgrep.contains("out(\"\\033[01;31m\", 8);")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match anc_tree() {
        Ok(t) => anc_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

// ---- mutations -----------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum AncMut {
    Clean,
    AncSgrResetDropped,
    AncSgrFgShifted,
    AncSgrBold22Dropped,
    AncSgrBgDropped,
    AncGateNoColorIgnored,
    AncGateTtyIgnored,
    AncGateParseBogusAuto,
    AncAllocPixelShifted,
}

pub const ANC_MUTATIONS: [AncMut; 8] = [
    AncMut::AncSgrResetDropped,
    AncMut::AncSgrFgShifted,
    AncMut::AncSgrBold22Dropped,
    AncMut::AncSgrBgDropped,
    AncMut::AncGateNoColorIgnored,
    AncMut::AncGateTtyIgnored,
    AncMut::AncGateParseBogusAuto,
    AncMut::AncAllocPixelShifted,
];

impl AncMut {
    fn tag(self) -> &'static str {
        match self {
            AncMut::Clean => "clean",
            AncMut::AncSgrResetDropped => "AncSgrResetDropped",
            AncMut::AncSgrFgShifted => "AncSgrFgShifted",
            AncMut::AncSgrBold22Dropped => "AncSgrBold22Dropped",
            AncMut::AncSgrBgDropped => "AncSgrBgDropped",
            AncMut::AncGateNoColorIgnored => "AncGateNoColorIgnored",
            AncMut::AncGateTtyIgnored => "AncGateTtyIgnored",
            AncMut::AncGateParseBogusAuto => "AncGateParseBogusAuto",
            AncMut::AncAllocPixelShifted => "AncAllocPixelShifted",
        }
    }
    fn index(self) -> usize {
        if self == AncMut::Clean {
            return 0;
        }
        ANC_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("patch anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}

fn patched_core(src: &str, mode: AncMut) -> Result<String, String> {
    match mode {
        AncMut::AncSgrResetDropped => one(src,
            "if(code==0) {g->cur_fg=g->cur_bg=-1;g->cur_attr=0;}",
            "if(code==0) {}"),
        AncMut::AncSgrFgShifted => one(src,
            "else if(code>=30 && code<=37) g->cur_fg=(signed char)(code-30);",
            "else if(code>=30 && code<=37) g->cur_fg=(signed char)(code-29);"),
        AncMut::AncSgrBold22Dropped => one(src,
            "else if(code==22) g->cur_attr&=(unsigned char)~XT_ATTR_BOLD;",
            "else if(code==22) {}"),
        AncMut::AncSgrBgDropped => one(src,
            "else if(code>=40 && code<=47) g->cur_bg=(signed char)(code-40);",
            "else if(code>=40 && code<=47) {}"),
        _ => Ok(src.to_string()),
    }
}

fn patched_gate(src: &str, mode: AncMut) -> Result<String, String> {
    match mode {
        AncMut::AncGateNoColorIgnored => one(src,
            "return tty && !no_color && color_gate_term_ansi(term);",
            "return tty && color_gate_term_ansi(term);"),
        AncMut::AncGateTtyIgnored => one(src,
            "return tty && !no_color && color_gate_term_ansi(term);",
            "return !no_color && color_gate_term_ansi(term);"),
        AncMut::AncGateParseBogusAuto => one(src,
            "    return -1;\n",
            "    return COLOR_AUTO;\n"),
        _ => Ok(src.to_string()),
    }
}

fn patched_mock(src: &str, mode: AncMut) -> Result<String, String> {
    match mode {
        AncMut::AncAllocPixelShifted => one(src,
            "pixel = ((r >> 8) << 16) | ((g >> 8) << 8) | (b >> 8)",
            "pixel = ((r >> 8) << 16) | ((g >> 8) << 4) | (b >> 8)"),
        _ => Ok(src.to_string()),
    }
}

// ---- drivers -------------------------------------------------------------

const ANC_C_DRIVER: &str = r##"#include <stdio.h>
#include "a2xterm_core.h"
#include "color_gate.h"
static const char *terms[16] = {
    "", "xterm", "xterm-256color", "vt100", "vt220", "ansi", "screen",
    "tmux-3a", "linux", "dumb", "unknown-xyz", "st-25", "rxvt-unicode",
    "alacritty", "kitty", "cygwin"};
static const char *vals[11] = {
    0, "", "auto", "always", "yes", "force", "never", "no", "none",
    "bogus", "ALWAYS"};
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
int main(void) {
    char line[256];
    while (fgets(line, sizeof line, stdin)) {
        unsigned kind, p0, p1, p2, p3, p4, p5, p6, p7;
        if (sscanf(line, "%u %u %u %u %u %u %u %u %u",
                   &kind, &p0, &p1, &p2, &p3, &p4, &p5, &p6, &p7) != 9)
            continue;
        if (kind == 0) {
            unsigned codes[4] = {p1, p2, p3, p4};
            signed char fg0, bg0, fg1, bg1;
            unsigned char at0, at1;
            xt_init(&g);
            feed_sgr(codes, p0);
            feed_ch('A');
            if (p5 == 1) { feed_sgr(codes, 0); feed_ch('B'); }
            else if (p5 == 2) { unsigned z = 0; feed_sgr(&z, 1); feed_ch('B'); }
            else if (p5 == 3) { feed_sgr(&p6, 1); feed_ch('B'); }
            xt_cell(&g, 0, 0, &fg0, &bg0, &at0);
            xt_cell(&g, 1, 0, &fg1, &bg1, &at1);
            printf("0 %d %d %u %d %d %u\n", (int)fg0, (int)bg0, at0,
                   (int)fg1, (int)bg1, at1);
        } else if (kind == 1) {
            const char *term = p2 == 16 ? (const char *)0 : terms[p2];
            printf("1 %d\n", color_gate_on((int)p0, (int)p1, term, (int)p3));
        } else if (kind == 2) {
            printf("2 %d\n", color_gate_parse(vals[p1]));
        }
        fflush(stdout);
    }
    return 0;
}
"##;

const ANC_PY_DRIVER: &str = r##"import importlib.util, struct, sys, types

spec = importlib.util.spec_from_file_location("a2xterm_mock", sys.argv[1])
mod = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mod)

def args_ns():
    return types.SimpleNamespace(
        type0="", type1="", expect="!!", max_keycode=25,
        first_frame_rows=25, max_burst=6, win_w=640, win_h=312,
        cell_h=13, key_gap=0.0, timeout=1.0, need_ops=[76])

def pkt(op, body=b""):
    total = 4 + len(body)
    words = (total + 3) // 4
    buf = bytearray(words * 4)
    buf[0] = op
    struct.pack_into("<H", buf, 2, words)
    buf[4:4 + len(body)] = body
    return bytes(buf)

class FakeConn:
    def __init__(self, data):
        self.data = data
        self.pos = 0
        self.sent = b""
    def recv(self, n):
        if self.pos >= len(self.data):
            return b""
        c = self.data[self.pos:self.pos + n]
        self.pos += len(c)
        return c
    def sendall(self, b):
        self.sent += bytes(b)
    def settimeout(self, t):
        pass
    def close(self):
        pass

for line in sys.stdin:
    parts = line.split()
    if not parts:
        continue
    r, g, b = (int(x) for x in parts[1:4])
    body = struct.pack("<IHHH", 0, r * 257, g * 257, b * 257)
    m = mod.Mock(args_ns())
    conn = FakeConn(pkt(84, body))
    m.serve(conn, b"\x6c" + b"\x00" * 11)
    skip = len(mod.setup_reply(8, 25))
    rep = conn.sent[skip:skip + 32]
    if len(rep) < 32:
        print("3 0 00000000 0 0 0")
        continue
    pixel = struct.unpack_from("<I", rep, 8)[0]
    er, eg, eb = struct.unpack_from("<HHH", rep, 12)
    print("3 %d %08x %d %d %d" % (rep[0], pixel, er, eg, eb))
"##;

struct AncBuild {
    dir: PathBuf,
    c_bin: PathBuf,
    py_dir: PathBuf,
}

fn build_check(mode: AncMut) -> Result<AncBuild, String> {
    let tree = anc_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel))
        .map_err(|e| format!("read {rel}: {e}"));
    let core = patched_core(&rd(REL_CORE)?, mode)?;
    let gate = patched_gate(&rd(REL_GATE)?, mode)?;
    let mock = patched_mock(&rd(REL_MOCK)?, mode)?;
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!(
        "a2-ephyra-anc-build-{}-{}",
        std::process::id(),
        mode.tag()
    )));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    std::fs::write(dir.join("a2xterm_core.h"), &core).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("color_gate.h"), &gate).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("driver.c"), ANC_C_DRIVER).map_err(|e| e.to_string())?;
    let cc = std::env::var("CC").unwrap_or_else(|_| "cc".to_string());
    let bin = dir.join("driver");
    let out = Command::new(&cc)
        .args(["-std=c99", "-O1", "-I"])
        .arg(&dir)
        .arg(dir.join("driver.c"))
        .arg("-o")
        .arg(&bin)
        .env("CCACHE_DISABLE", "1")
        .output()
        .map_err(|e| format!("spawn {cc}: {e}"))?;
    if !out.status.success() {
        return Err(format!("cc driver: {}", String::from_utf8_lossy(&out.stderr)));
    }
    let py_dir = dir.join("py");
    std::fs::create_dir_all(&py_dir).map_err(|e| e.to_string())?;
    std::fs::write(py_dir.join("a2xterm-mock-x11.py"), &mock).map_err(|e| e.to_string())?;
    std::fs::write(py_dir.join("driver.py"), ANC_PY_DRIVER).map_err(|e| e.to_string())?;
    Ok(AncBuild { dir, c_bin: bin, py_dir })
}

fn build_dir(mode: AncMut) -> Result<&'static AncBuild, String> {
    static S: [OnceLock<Result<AncBuild, String>>; 9] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(),
    ];
    S[mode.index()].get_or_init(|| build_check(mode)).as_ref().map_err(|e| e.clone())
}

// ---- the Rust model ------------------------------------------------------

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

fn anc_model_sgr(inp: &crate::case::AncInput) -> (i32, i32, u32, i32, i32, u32) {
    let mut pen = Pen { fg: -1, bg: -1, bold: false };
    let codes = [inp.p1, inp.p2, inp.p3, inp.p4];
    let n = inp.p0.min(4) as usize;
    if n == 0 {
        apply_code(&mut pen, 0); // ESC[m == ESC[0m
    } else {
        for c in &codes[..n] {
            apply_code(&mut pen, *c);
        }
    }
    let cell0 = (pen.fg, pen.bg, pen.bold as u32);
    let cell1 = match inp.p5 {
        1 => {
            apply_code(&mut pen, 0);
            (pen.fg, pen.bg, pen.bold as u32)
        }
        2 => {
            apply_code(&mut pen, 0);
            (pen.fg, pen.bg, pen.bold as u32)
        }
        3 => {
            apply_code(&mut pen, inp.p6);
            (pen.fg, pen.bg, pen.bold as u32)
        }
        _ => (-1, -1, 0),
    };
    (cell0.0, cell0.1, cell0.2, cell1.0, cell1.1, cell1.2)
}

fn anc_model_gate(inp: &crate::case::AncInput) -> i32 {
    if inp.p0 == 2 {
        return 0;
    }
    if inp.p0 == 1 {
        return 1;
    }
    let term = if inp.p2 == 16 { None } else { Some(ANC_TERMS[inp.p2 as usize]) };
    let pats = [
        "ansi", "vt100", "vt102", "vt220", "vt320", "vt52", "xterm", "screen",
        "tmux", "linux", "cygwin", "rxvt", "st-", "alacritty", "kitty",
    ];
    let ansi = term.map(|t| !t.is_empty() && pats.iter().any(|p| t.contains(p)))
        .unwrap_or(false);
    (inp.p1 == 1 && inp.p3 == 0 && ansi) as i32
}

fn anc_model_parse(inp: &crate::case::AncInput) -> i32 {
    if inp.p1 == 0 {
        return 0;
    }
    match ANC_PARSE_VALUES[inp.p1 as usize] {
        "" | "auto" => 0,
        "always" | "yes" | "force" => 1,
        "never" | "no" | "none" => 2,
        _ => -1,
    }
}

fn anc_model_alloc(inp: &crate::case::AncInput) -> (u32, u32, u32, u32) {
    let (r, g, b) = (inp.p0, inp.p1, inp.p2);
    let pixel = (r << 16) | (g << 8) | b;
    (pixel, r * 257, g * 257, b * 257)
}

// ---- the run -------------------------------------------------------------

fn run_lines(cmd: &str, args: &[std::ffi::OsString], lines: &[String]) -> Result<Vec<String>, String> {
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

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct AncRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

pub fn run_anc(case: &AncCase, mode: AncMut) -> Result<AncRun, String> {
    if !pins_ok() {
        return Err("ansi_color_remote: source pins do not hold".into());
    }
    run_case(case, mode)
}

pub fn run_anc_clean(case: &AncCase, _mutate: bool) -> Result<AncRun, String> {
    run_case(case, AncMut::Clean)
}

fn fmt_inp(inp: &crate::case::AncInput) -> String {
    format!("{} {} {} {} {} {} {} {} {}", inp.kind, inp.p0, inp.p1, inp.p2, inp.p3, inp.p4, inp.p5, inp.p6, inp.p7)
}

fn run_case(case: &AncCase, mode: AncMut) -> Result<AncRun, String> {
    if !case.in_support() {
        return Err("ansi_color_remote: case out of support".into());
    }
    let build = build_dir(mode)?;
    let c_inputs: Vec<&crate::case::AncInput> = case.inputs.iter().filter(|i| i.kind != 3).collect();
    let py_inputs: Vec<&crate::case::AncInput> = case.inputs.iter().filter(|i| i.kind == 3).collect();
    let c_lines: Vec<String> = c_inputs.iter().map(|i| fmt_inp(i)).collect();
    let c_out = if c_lines.is_empty() {
        Vec::new()
    } else {
        run_lines(&build.c_bin.to_string_lossy(), &[], &c_lines)?
    };
    let py = std::env::var("A2_PYTHON").unwrap_or_else(|_| "python3".to_string());
    let py_out = if py_inputs.is_empty() {
        Vec::new()
    } else {
        let lines: Vec<String> = py_inputs.iter().map(|i| fmt_inp(i)).collect();
        run_lines(&py, &[
            std::ffi::OsString::from("-I"),
            std::ffi::OsString::from("-B"),
            build.py_dir.join("driver.py").into_os_string(),
            build.py_dir.join("a2xterm-mock-x11.py").into_os_string(),
        ], &lines)?
    };
    if c_out.len() != c_lines.len() || py_out.len() != py_inputs.len() {
        return Err(format!(
            "ansi_color_remote: drivers returned {}+{} lines",
            c_out.len(), py_out.len()
        ));
    }
    let mut failures = Vec::new();
    let mut transcript = String::new();
    let (mut ci, mut pi) = (0usize, 0usize);
    for inp in &case.inputs {
        match inp.kind {
            0 => {
                let got: Vec<&str> = c_out[ci].split_whitespace().collect();
                ci += 1;
                if got.len() != 7 || got[0] != "0" {
                    return Err(format!("ansi_color_remote: bad C line {:?}", c_out[ci - 1]));
                }
                let exp = anc_model_sgr(inp);
                let g: Vec<i64> = got[1..].iter().map(|s| s.parse().unwrap_or(999)).collect();
                let ok = g == vec![exp.0 as i64, exp.1 as i64, exp.2 as i64, exp.3 as i64, exp.4 as i64, exp.5 as i64];
                transcript.push_str(&format!(
                    "sgr codes=({},{},{},{}) n={} suf={} extra={} exp={exp:?} got={g:?} {}\n",
                    inp.p1, inp.p2, inp.p3, inp.p4, inp.p0, inp.p5, inp.p6,
                    if ok { "ok" } else { "FAIL" }
                ));
                if !ok {
                    failures.push(format!(
                        "anc:sgr:n={}:codes={},{},{},{}:suf={}:exp={exp:?}:got={g:?}",
                        inp.p0, inp.p1, inp.p2, inp.p3, inp.p4, inp.p5
                    ));
                }
            }
            1 | 2 => {
                let got: Vec<&str> = c_out[ci].split_whitespace().collect();
                ci += 1;
                if got.len() != 2 {
                    return Err(format!("ansi_color_remote: bad C line {:?}", c_out[ci - 1]));
                }
                let exp = if inp.kind == 1 { anc_model_gate(inp) } else { anc_model_parse(inp) };
                let gv: i64 = got[1].parse().unwrap_or(999);
                let ok = gv == exp as i64;
                transcript.push_str(&format!(
                    "gate{} p0={} p1={} p2={} p3={} exp={exp} got={gv} {}\n",
                    inp.kind, inp.p0, inp.p1, inp.p2, inp.p3,
                    if ok { "ok" } else { "FAIL" }
                ));
                if !ok {
                    failures.push(format!(
                        "anc:gate{}:p0={}:p1={}:p2={}:p3={}:exp={exp}:got={gv}",
                        inp.kind, inp.p0, inp.p1, inp.p2, inp.p3
                    ));
                }
            }
            _ => {
                let got: Vec<&str> = py_out[pi].split_whitespace().collect();
                pi += 1;
                if got.len() != 6 || got[0] != "3" {
                    return Err(format!("ansi_color_remote: bad py line {:?}", py_out[pi - 1]));
                }
                let (pix, er, eg, eb) = anc_model_alloc(inp);
                let exp_pix = format!("{pix:08x}");
                let ok = got[1] == "1" && got[2] == exp_pix
                    && got[3].parse::<u32>() == Ok(er)
                    && got[4].parse::<u32>() == Ok(eg)
                    && got[5].parse::<u32>() == Ok(eb);
                transcript.push_str(&format!(
                    "alloc rgb=({},{},{}) exp=({exp_pix},{er},{eg},{eb}) got=({},{},{},{},{}) {}\n",
                    inp.p0, inp.p1, inp.p2, got[1], got[2], got[3], got[4], got[5],
                    if ok { "ok" } else { "FAIL" }
                ));
                if !ok {
                    failures.push(format!(
                        "anc:alloc:rgb={},{},{}:exp=({exp_pix},{er},{eg},{eb}):got=({},{},{},{},{})",
                        inp.p0, inp.p1, inp.p2, got[1], got[2], got[3], got[4], got[5]
                    ));
                }
            }
        }
    }
    Ok(AncRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}

/// One tripwire per mutation family in `ANC_MUTATIONS`.
pub fn anc_witness_case() -> AncCase {
    AncCase { inputs: crate::case::anc_witness_inputs() }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = anc_witness_case();
        assert!(case.in_support());
        let r = run_anc(&case, AncMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = anc_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in ANC_MUTATIONS {
            let r = run_anc(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            sigs.insert(r.failure_signature.expect("signature"));
        }
        assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
    }
}

//! ROCK Slice 84 `verbose_boot_rc_conf` (A2-1462): pin the shipped A2-1385
//! (`15ffc8d0`) verbose-boot contract HOST-side. The pinned
//! `apps/maux/rc_conf.h` parser is compiled into a host driver and fed
//! crafted `/etc/rc.conf` texts, and the `publish_root_line()` body is
//! extracted brace-verbatim from the pinned `os/maux/direct/pdos.c` with
//! host stubs, then checked against an independent Rust model:
//!
//!   `BOOT_VERBOSE` / `boot_verbose`: YES/NO/1/0/true/false/on/off
//!   (case-insensitive), whitespace and tab forms, quoted values,
//!   inline and full-line comments, unknown keys, missing '=', malformed
//!   bools, unbalanced quotes, CRLF, last-key-wins, the 160-byte line
//!   limit, and the off-by-default field;
//!   `PD_MOUNT` metadata: parms+6 gets s_ninodes u16 LE, parms+8 gets
//!   arg[4]/arg[5] (VFS/tmpfs banks) and parms+10 the clean flag.
//!
//! Twelve targeted mutations (`Rc*` on rc_conf.h, `Svc*` on pdos.c) must
//! all be killed.

use crate::case::VbCase;
use serde::{Deserialize, Serialize};
use std::io::Write;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::OnceLock;

pub const VBRC_RC_CONF_SHA: &str =
    "cd2c7de904413a71b056350effe6c7de162cdb2ccaadc73c6ba695f859249003";
pub const VBRC_PDOS_SHA: &str =
    "23cb5726c1e8a83441e9b2e6d15fc25756cb2d6a5634fdfcaa23b4f67fa82dac";
pub const VBRC_PDOS_H_SHA: &str =
    "b58d1b5b5f2bd659f2cd63895769222c34974ca8984b337a719654db92467776";
pub const VBRC_REV: &str = "15ffc8d0a3675639a525f614b0dc2578b1f0ebcf";

const REL_RC_CONF: &str = "apps/maux/rc_conf.h";
const REL_PDOS: &str = "os/maux/direct/pdos.c";
const REL_PDOS_H: &str = "os/maux/direct/pdos.h";

/// The `/etc/rc.conf` texts the driver parses (index = `VbInput.p0`).
pub fn vb_rc_texts() -> Vec<String> {
    let mut v: Vec<String> = Vec::new();
    v.push(String::new());                                  // 0 empty
    v.push("BOOT_VERBOSE=YES\n".into());                    // 1
    v.push("boot_verbose=yes\n".into());                    // 2 lower-case key
    v.push("BOOT_VERBOSE=no\n".into());                     // 3
    v.push("BOOT_VERBOSE = 1\n".into());                    // 4 whitespace
    v.push("BOOT_VERBOSE=\"true\"\n".into());               // 5 double quotes
    v.push("BOOT_VERBOSE='off'\n".into());                  // 6 single quotes
    v.push("BOOT_VERBOSE=YES # comment\n".into());          // 7 inline comment
    v.push("BOOT_VERBOSE=YES#x\n".into());                  // 8 hash without space
    v.push("# BOOT_VERBOSE=YES\n".into());                  // 9 full-line comment
    v.push("BOOT_VERBOSE=2\n".into());                      // 10 bad bool
    v.push("BOOT_VERBOSE\n".into());                        // 11 no '='
    v.push("BOOT_VERBOSE=\tYES\r\n".into());                // 12 tab + CRLF
    v.push("VIDMODE=40\nBOOT_VERBOSE=on\n".into());         // 13
    v.push("RUNLEVEL=3\nBOOT_VERBOSE=no\n".into());         // 14
    v.push("RUNLEVEL=9\n".into());                          // 15 bad runlevel
    v.push("FOO=bar\n".into());                             // 16 unknown key
    v.push("BOOT_VERBOSE=YES\nBOOT_VERBOSE=NO\n".into());   // 17 last wins
    v.push("BOOT_VERBOSE=\"unterminated\n".into());         // 18 unbalanced
    v.push("  BOOT_VERBOSE\t=  yes  \n".into());            // 19 tabs around
    v.push("BOOT_VERBOSE=\"YES'\n".into());                 // 20 mixed quotes
    v.push(format!("#{}\n", "x".repeat(155)));              // 21 156-byte line
    v.push("   \n\n  \n".into());                           // 22 blank/space lines
    v.push(format!("#{}\n", "x".repeat(159)));              // 23 160-byte line: -1
    v
}

/// Resolve the pinned A2-1385 tree via `pin_tree` (env, sibling
/// `a2-1385`, root, then git objects -- no `A2_*_TREE` needed).
pub fn vb_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(
        &vb_candidates(),
        VBRC_REV,
        &[
            crate::pin_tree::PinFile { rel: REL_RC_CONF, sha: VBRC_RC_CONF_SHA },
            crate::pin_tree::PinFile { rel: REL_PDOS, sha: VBRC_PDOS_SHA },
            crate::pin_tree::PinFile { rel: REL_PDOS_H, sha: VBRC_PDOS_H_SHA },
        ],
    )
}

fn vb_candidates() -> Vec<PathBuf> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_VERBOSE_BOOT_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1385"));
    }
    cands.push(root);
    cands
}

pub fn vb_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let rc = String::from_utf8_lossy(&rd(REL_RC_CONF)).into_owned();
    let pd = String::from_utf8_lossy(&rd(REL_PDOS)).into_owned();
    let ph = String::from_utf8_lossy(&rd(REL_PDOS_H)).into_owned();
    vec![
        ("rc_conf.h sha", crate::sha256::sha256_hex(&rd(REL_RC_CONF)) == VBRC_RC_CONF_SHA),
        ("pdos.c sha", crate::sha256::sha256_hex(&rd(REL_PDOS)) == VBRC_PDOS_SHA),
        ("pdos.h sha", crate::sha256::sha256_hex(&rd(REL_PDOS_H)) == VBRC_PDOS_H_SHA),
        ("BOOT_VERBOSE branch", rc.contains("rc_ieq(key, \"BOOT_VERBOSE\")")),
        ("boot_verbose default off", rc.contains("c->boot_verbose = 0;")),
        ("publish_root_line", pd.contains("static NOINLINE void publish_root_line(uint8_t clean)")),
        ("metadata offsets", pd.contains("pd_cout(parms + 6, &pd.fs.s_ninodes, 2)") && pd.contains("pd_cout(parms + 10, &clean, 1)")),
        ("PD_MOUNT doc", ph.contains("PD_MOUNT 0xF0") && ph.contains("parms+6..10 get the boot log facts")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match vb_tree() {
        Ok(t) => vb_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

// ---- mutations -----------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum VbMut {
    Clean,
    RcBootVerboseIgnored,
    RcBootVerboseInverted,
    RcBadBoolAccepted,
    RcKeyCaseSensitive,
    RcDefaultOn,
    RcQuoteNoStrip,
    RcInlineCommentIgnored,
    RcTrimTrailingOff,
    SvcInodesOffset,
    SvcInodesLength1,
    SvcBanksShift,
    SvcCleanOffset,
}

pub const VB_MUTATIONS: [VbMut; 12] = [
    VbMut::RcBootVerboseIgnored,
    VbMut::RcBootVerboseInverted,
    VbMut::RcBadBoolAccepted,
    VbMut::RcKeyCaseSensitive,
    VbMut::RcDefaultOn,
    VbMut::RcQuoteNoStrip,
    VbMut::RcInlineCommentIgnored,
    VbMut::RcTrimTrailingOff,
    VbMut::SvcInodesOffset,
    VbMut::SvcInodesLength1,
    VbMut::SvcBanksShift,
    VbMut::SvcCleanOffset,
];

impl VbMut {
    fn tag(self) -> &'static str {
        match self {
            VbMut::Clean => "clean",
            VbMut::RcBootVerboseIgnored => "RcBootVerboseIgnored",
            VbMut::RcBootVerboseInverted => "RcBootVerboseInverted",
            VbMut::RcBadBoolAccepted => "RcBadBoolAccepted",
            VbMut::RcKeyCaseSensitive => "RcKeyCaseSensitive",
            VbMut::RcDefaultOn => "RcDefaultOn",
            VbMut::RcQuoteNoStrip => "RcQuoteNoStrip",
            VbMut::RcInlineCommentIgnored => "RcInlineCommentIgnored",
            VbMut::RcTrimTrailingOff => "RcTrimTrailingOff",
            VbMut::SvcInodesOffset => "SvcInodesOffset",
            VbMut::SvcInodesLength1 => "SvcInodesLength1",
            VbMut::SvcBanksShift => "SvcBanksShift",
            VbMut::SvcCleanOffset => "SvcCleanOffset",
        }
    }
    fn index(self) -> usize {
        if self == VbMut::Clean {
            return 0;
        }
        VB_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

const RC_BRANCH: &str = "        } else if (rc_ieq(key, \"BOOT_VERBOSE\")) {\n            int b = rc_bool(val);\n            if (b < 0)\n                return -1;\n            c->boot_verbose = b;\n        }\n";
const RC_BRANCH_OFF: &str = "        } else if (0) {\n            ;\n        }\n";
const RC_ASSIGN: &str = "            c->boot_verbose = b;";
const RC_BAD_BOOL: &str = "            if (b < 0)\n                return -1;\n            c->boot_verbose = b;";
const RC_KEY: &str = "rc_ieq(key, \"BOOT_VERBOSE\")";
const RC_DEFAULT: &str = "    c->boot_verbose = 0;";
const RC_QUOTE_IF: &str = "            if (vl >= 2 &&";
const RC_HASH: &str = "        hash = strchr(line, '#');";
const RC_TRIM_CR: &str = " || e[-1] == '\\r'";
const SVC_NINODES: &str = "    (void)pd_cout(parms + 6, &pd.fs.s_ninodes, 2);";
const SVC_BANKS: &str = "    (void)pd_cout(parms + 8, &arg[4], 2);";
const SVC_CLEAN: &str = "    (void)pd_cout(parms + 10, &clean, 1);";

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("patch anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}

struct VbSources {
    rc: String,
    pdos: String,
}

fn vb_read(tree: &Path) -> Result<VbSources, String> {
    let rd = |rel: &str| -> Result<String, String> {
        std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"))
    };
    Ok(VbSources { rc: rd(REL_RC_CONF)?, pdos: rd(REL_PDOS)? })
}

fn vb_patched(mut s: VbSources, mode: VbMut) -> Result<VbSources, String> {
    s.rc = match mode {
        VbMut::RcBootVerboseIgnored => one(&s.rc, RC_BRANCH, RC_BRANCH_OFF)?,
        VbMut::RcBootVerboseInverted => one(&s.rc, RC_ASSIGN, "            c->boot_verbose = !b;")?,
        VbMut::RcBadBoolAccepted => {
            one(&s.rc, RC_BAD_BOOL, "            if (b < 0)\n                b = 0;\n            c->boot_verbose = b;")?
        }
        VbMut::RcKeyCaseSensitive => one(&s.rc, RC_KEY, "strcmp(key, \"BOOT_VERBOSE\") == 0")?,
        VbMut::RcDefaultOn => one(&s.rc, RC_DEFAULT, "    c->boot_verbose = 1;")?,
        VbMut::RcQuoteNoStrip => one(&s.rc, RC_QUOTE_IF, "            if (0 && vl >= 2 &&")?,
        VbMut::RcInlineCommentIgnored => one(&s.rc, RC_HASH, "        hash = NULL;")?,
        VbMut::RcTrimTrailingOff => one(&s.rc, RC_TRIM_CR, "")?,
        _ => s.rc,
    };
    s.pdos = match mode {
        VbMut::SvcInodesOffset => one(&s.pdos, SVC_NINODES, "    (void)pd_cout(parms + 5, &pd.fs.s_ninodes, 2);")?,
        VbMut::SvcInodesLength1 => one(&s.pdos, SVC_NINODES, "    (void)pd_cout(parms + 6, &pd.fs.s_ninodes, 1);")?,
        VbMut::SvcBanksShift => one(&s.pdos, SVC_BANKS, "    (void)pd_cout(parms + 8, &arg[5], 2);")?,
        VbMut::SvcCleanOffset => one(&s.pdos, SVC_CLEAN, "    (void)pd_cout(parms + 9, &clean, 1);")?,
        _ => s.pdos,
    };
    Ok(s)
}

// ---- the C driver --------------------------------------------------------

/// Extract `publish_root_line` brace-verbatim from the pinned `pdos.c`.
fn extract_publish_root_line(src: &str) -> Result<String, String> {
    let sig = "static NOINLINE void publish_root_line(uint8_t clean)";
    let start = src.find(sig).ok_or_else(|| "publish_root_line not in the pinned pdos.c".to_string())?;
    let open = src[start..].find('{').ok_or_else(|| "publish_root_line has no body".to_string())? + start;
    let mut depth: i32 = 0;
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
    Err("publish_root_line body is unbalanced".to_string())
}

const DRIVER_TEMPLATE: &str = r#"/* Verbose-boot contract differential driver (A2-1462). The pinned
 * rc_conf.h supplies the real parser; publish_root_line() below was
 * extracted brace-verbatim from the pinned pdos.c with host stubs.
 * stdin:
 *   "0 <hex-config-text>"              -> "0 <rc> <boot_verbose> <vidmode|-> <runlevel>"
 *   "1 <ninodes> <vfs> <tmpfs> <clean>" -> "1 <parms[6..10] hex>"
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rc_conf.h"

#define NOINLINE

static uint8_t arg[18];
static uint8_t parms[16];
static struct { struct { uint16_t s_ninodes; } fs; } pd;

static int pd_cout(uint8_t *dst, const void *src, unsigned n)
{
    memcpy(dst, src, n);
    return 0;
}

/* @@PUBLISH_ROOT_LINE@@ */

static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int unhex(const char *s, char *out, size_t cap)
{
    size_t n = 0;
    while (s[0] && s[1]) {
        int hi = hexval((unsigned char)s[0]);
        int lo = hexval((unsigned char)s[1]);
        if (hi < 0 || lo < 0 || n >= cap)
            return -1;
        out[n++] = (char)((hi << 4) | lo);
        s += 2;
    }
    if (s[0])
        return -1;
    out[n] = 0;
    return (int)n;
}

int main(void)
{
    static char line[4096];
    while (fgets(line, sizeof line, stdin)) {
        char *s = line;
        char *nl;
        while (*s == ' ' || *s == '\t')
            ++s;
        nl = strchr(s, '\n');
        if (nl)
            *nl = 0;
        if (s[0] == '0' && (s[1] == ' ' || s[1] == 0)) {
            static char text[1200];
            struct rc_conf c;
            const char *hex = s + 1;
            int rc, n;
            while (*hex == ' ')
                ++hex;
            n = unhex(hex, text, sizeof text - 1);
            if (n < 0) {
                printf("0 bad\n");
                continue;
            }
            rc = rc_conf_parse(text, &c);
            printf("0 %d %d %s %d\n", rc, c.boot_verbose,
                   c.vidmode[0] ? c.vidmode : "-", c.default_runlevel);
            continue;
        }
        if (s[0] == '1') {
            unsigned nino, vfs, tmp, clean;
            int k;
            if (sscanf(s, "1 %u %u %u %u", &nino, &vfs, &tmp, &clean) != 4) {
                printf("1 bad\n");
                continue;
            }
            memset(parms, 0, sizeof parms);
            arg[4] = (uint8_t)vfs;
            arg[5] = (uint8_t)tmp;
            pd.fs.s_ninodes = (uint16_t)nino;
            publish_root_line((uint8_t)clean);
            printf("1 ");
            for (k = 6; k <= 10; ++k)
                printf("%02x", parms[k]);
            printf("\n");
            continue;
        }
        printf("bad\n");
    }
    return 0;
}
"#;

fn build_exe(mode: VbMut) -> Result<PathBuf, String> {
    let tree = vb_tree()?;
    let srcs = vb_read(&tree)?;
    let srcs = if mode == VbMut::Clean { srcs } else { vb_patched(srcs, mode)? };
    let fn_text = extract_publish_root_line(&srcs.pdos)?;
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!(
        "a2-ephyra-vb-build-{}-{}",
        std::process::id(),
        mode.tag()
    )));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    std::fs::write(dir.join("rc_conf.h"), &srcs.rc).map_err(|e| e.to_string())?;
    let driver = DRIVER_TEMPLATE.replace("/* @@PUBLISH_ROOT_LINE@@ */", &fn_text);
    std::fs::write(dir.join("driver.c"), &driver).map_err(|e| e.to_string())?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("vb_driver");
    let st = Command::new(&gcc)
        .args([
            "-std=gnu99", "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter",
            "-Wno-unused-function", "-no-pie",
        ])
        .arg(format!("-I{}", dir.display()))
        .arg(dir.join("driver.c"))
        .arg("-o")
        .arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!(
            "gcc verbose_boot_rc_conf ({}) failed: {}",
            mode.tag(),
            String::from_utf8_lossy(&st.stderr)
        ));
    }
    Ok(exe)
}

fn exe(mode: VbMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; 13] = [
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
    ];
    S[mode.index()].get_or_init(|| build_exe(mode)).as_ref().map_err(|e| e.clone())
}

// ---- the Rust model ------------------------------------------------------

fn vb_trim(s: &str) -> &str {
    let t = s.trim_start_matches([' ', '\t']);
    t.trim_end_matches([' ', '\t', '\r', '\n'])
}

fn vb_ieq(a: &str, b: &str) -> bool {
    a.len() == b.len()
        && a.bytes().zip(b.bytes()).all(|(x, y)| x.eq_ignore_ascii_case(&y))
}

fn vb_bool(v: &str) -> Option<i32> {
    for (s, b) in [
        ("yes", 1), ("1", 1), ("true", 1), ("on", 1),
        ("no", 0), ("0", 0), ("false", 0), ("off", 0),
    ] {
        if vb_ieq(v, s) {
            return Some(b);
        }
    }
    None
}

/// The independent model of `rc_conf_parse` for the parsed fields:
/// `(rc, boot_verbose, vidmode, default_runlevel)`.
fn vb_model_rc(text: &str) -> (i32, i32, String, i32) {
    let mut boot_verbose = 0i32;
    let mut vidmode = String::from("80");
    let mut runlevel = 2i32;
    let mut rest = text;
    while !rest.is_empty() {
        let (line, next) = match rest.find('\n') {
            Some(i) => (&rest[..i], &rest[i + 1..]),
            None => (rest, ""),
        };
        rest = next;
        if line.len() >= 160 {
            return (-1, boot_verbose, vidmode, runlevel);
        }
        let mut l = line;
        if let Some(h) = l.find('#') {
            l = &l[..h];
        }
        let key_full = vb_trim(l);
        if key_full.is_empty() {
            continue;
        }
        let eq = match key_full.find('=') {
            Some(e) => e,
            None => return (-1, boot_verbose, vidmode, runlevel),
        };
        let key = vb_trim(&key_full[..eq]);
        let mut val = vb_trim(&key_full[eq + 1..]);
        let vb = val.as_bytes();
        if vb.len() >= 2
            && ((vb[0] == b'"' && vb[vb.len() - 1] == b'"')
                || (vb[0] == b'\'' && vb[vb.len() - 1] == b'\''))
        {
            val = &val[1..val.len() - 1];
        }
        if vb_ieq(key, "VIDMODE") {
            if !val.is_empty() && val != "40" && val != "80" {
                return (-1, boot_verbose, vidmode, runlevel);
            }
            vidmode = val.to_string();
        } else if vb_ieq(key, "DEFAULT_RUNLEVEL") || vb_ieq(key, "RUNLEVEL") {
            if val.len() != 1 || !('1'..='3').contains(&val.chars().next().unwrap()) {
                return (-1, boot_verbose, vidmode, runlevel);
            }
            runlevel = val.parse().unwrap_or(2);
        } else if vb_ieq(key, "BOOT_VERBOSE") {
            match vb_bool(val) {
                Some(b) => boot_verbose = b,
                None => return (-1, boot_verbose, vidmode, runlevel),
            }
        }
    }
    (0, boot_verbose, vidmode, runlevel)
}

/// The model of `publish_root_line`: five bytes hex at parms[6..=10].
fn vb_model_metadata(ninodes: u32, vfs: u32, tmpfs: u32, clean: u32) -> String {
    format!(
        "{:02x}{:02x}{:02x}{:02x}{:02x}",
        ninodes & 0xFF,
        (ninodes >> 8) & 0xFF,
        vfs & 0xFF,
        tmpfs & 0xFF,
        clean & 0xFF
    )
}

fn run_driver(exe: &Path, case: &VbCase) -> Result<String, String> {
    let texts = vb_rc_texts();
    let mut child = Command::new(exe)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| format!("spawn driver: {e}"))?;
    {
        let stdin = child.stdin.as_mut().ok_or("driver stdin")?;
        for inp in &case.inputs {
            match inp.kind {
                0 => {
                    let text = texts
                        .get(inp.p0 as usize)
                        .ok_or_else(|| format!("rc case {} out of table", inp.p0))?;
                    let hex: String = text.bytes().map(|b| format!("{b:02x}")).collect();
                    writeln!(stdin, "0 {hex}").map_err(|e| e.to_string())?;
                }
                _ => writeln!(stdin, "1 {} {} {} {}", inp.p0, inp.p1, inp.p2, inp.p3)
                    .map_err(|e| e.to_string())?,
            }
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
    Ok(String::from_utf8_lossy(&out.stdout).into_owned())
}

// ---- the run -------------------------------------------------------------

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct VbRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

pub fn run_vb(case: &VbCase, mode: VbMut) -> Result<VbRun, String> {
    if !pins_ok() {
        return Err("verbose_boot_rc_conf: source pins do not hold".into());
    }
    run_case(case, mode)
}

pub fn run_vb_clean(case: &VbCase, _mutate: bool) -> Result<VbRun, String> {
    run_case(case, VbMut::Clean)
}

fn run_case(case: &VbCase, mode: VbMut) -> Result<VbRun, String> {
    if !case.in_support() {
        return Err("verbose_boot_rc_conf: case out of support".into());
    }
    let exe = exe(mode)?;
    let stdout = run_driver(exe, case)?;
    let lines: Vec<&str> = stdout.lines().collect();
    if lines.len() != case.inputs.len() {
        return Err(format!(
            "verbose_boot_rc_conf: driver returned {} lines for {} inputs",
            lines.len(),
            case.inputs.len()
        ));
    }
    let texts = vb_rc_texts();
    let mut failures = Vec::new();
    let mut transcript = String::new();
    for (inp, line) in case.inputs.iter().zip(lines.iter()) {
        if inp.kind == 0 {
            let (rc, bv, vm, rl) = vb_model_rc(&texts[inp.p0 as usize]);
            let got: Vec<&str> = line.split_whitespace().collect();
            if got.len() != 5 || got[0] != "0" {
                return Err(format!("verbose_boot_rc_conf: bad driver line {line:?}"));
            }
            let g_rc: i32 = got[1].parse().unwrap_or(i32::MIN);
            let g_bv: i32 = got[2].parse().unwrap_or(i32::MIN);
            let g_rl: i32 = got[4].parse().unwrap_or(i32::MIN);
            let ok = g_rc == rc && g_bv == bv && got[3] == vm && g_rl == rl;
            transcript.push_str(&format!(
                "case={} exp=({rc},{bv},{vm},{rl}) got=({g_rc},{g_bv},{},{g_rl}) {}\n",
                inp.p0, got[3], if ok { "ok" } else { "FAIL" }
            ));
            if !ok {
                failures.push(format!(
                    "vb:case{}:exp=({rc},{bv},{vm},{rl}):got=({g_rc},{g_bv},{},{g_rl})",
                    inp.p0, got[3]
                ));
            }
            ok
        } else {
            let exp = vb_model_metadata(inp.p0, inp.p1, inp.p2, inp.p3);
            let got: Vec<&str> = line.split_whitespace().collect();
            if got.len() != 2 || got[0] != "1" {
                return Err(format!("verbose_boot_rc_conf: bad driver line {line:?}"));
            }
            let ok = got[1] == exp;
            transcript.push_str(&format!(
                "pm nino={} vfs={} tmp={} clean={} exp={exp} got={} {}\n",
                inp.p0, inp.p1, inp.p2, inp.p3, got[1], if ok { "ok" } else { "FAIL" }
            ));
            if !ok {
                failures.push(format!(
                    "vb:pm:nino={}:vfs={}:tmp={}:clean={}:exp={exp}:got={}",
                    inp.p0, inp.p1, inp.p2, inp.p3, got[1]
                ));
            }
            ok
        };
    }
    Ok(VbRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}

/// One tripwire per mutation family in `VB_MUTATIONS`.
pub fn vb_witness_case() -> VbCase {
    VbCase { inputs: crate::case::vb_witness_inputs() }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn rc_text_table_matches_the_case_count() {
        assert_eq!(vb_rc_texts().len(), crate::case::VB_RC_CASE_COUNT);
    }

    #[test]
    fn clean_witness_passes() {
        let case = vb_witness_case();
        assert!(case.in_support());
        let r = run_vb(&case, VbMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = vb_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in VB_MUTATIONS {
            let r = run_vb(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            sigs.insert(r.failure_signature.expect("signature"));
        }
        assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
    }
}

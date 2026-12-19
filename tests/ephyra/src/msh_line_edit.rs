//! ROCK Slice 58 `msh_line_edit` (A2-1332): pin the msh
//! interactive line editor and TAB completion from the
//! read-only a2-1314 tree (`317ed85b`, sibling default for
//! `$A2_MSH_TREE`): `apps/maux/msh.c` lines 1791+ (the editor
//! has no host regression hook; `msh_host_test.c` covers only
//! redirection fdacts, pinned by slice `msh_redir`). The
//! invariants: `0 <= cursor <= len <= 254` (`MAX_LINE` 255,
//! printable insert guarded by `ed_len < MAX_LINE - 1`), mid-line
//! insert shifts the tail including the NUL, backspace and
//! forward-delete are no-ops at their bounds, ^A/^E/^U move and
//! kill within bounds, ^K is the //e Up arrow (history up, there
//! is no kill-to-end), and TAB completes only at end-of-line on
//! lines of at most 120 bytes: unique match appends its suffix,
//! multi-match appends only the longest common prefix extension,
//! zero-match and truncated (`MAX_ARGS`) match lists complete
//! nothing, and `ed_type` refuses a suffix that would reach
//! `MAX_LINE`. The driver host-transcribes `read_line_ed`'s
//! editing operations and `tab_complete` from the pinned source;
//! independent Rust models predict them.

use crate::case::{MleCase, MleInput, MLE_MAX_INPUTS};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::OnceLock;

const MSH_C_SHA: &str = "3bb6a812f91bf5266bcc4fb2b22156cfaf6bb299c7aaa1aa2fff1d7206fb59d9";
const MSH_HOST_TEST_SHA: &str = "a841ab8995a448b66f82c7417ff585a25e3070357be013eaf9ddcb82165d260a";
const MSH_MD_SHA: &str = "629c95566f2d968abfa4938511a96834357671a924563d50f390676018470c34";

/// Resolve the pinned a2-1314 tree (`$A2_MSH_TREE`, sibling
/// `a2-1314`, then root) by the `msh.c` pin.
pub fn mle_tree() -> Result<PathBuf, String> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_MSH_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1314"));
    }
    cands.push(root);
    let mut tried = Vec::new();
    for p in cands {
        if crate::sha256::sha256_hex(&std::fs::read(p.join("apps/maux/msh.c")).unwrap_or_default()) == MSH_C_SHA {
            return Ok(p);
        }
        tried.push(p.display().to_string());
    }
    Err(format!("no pinned msh tree ({}); set A2_MSH_TREE", tried.join(", ")))
}

/// Fail-closed source pins against the pinned a2-1314 bytes.
pub fn mle_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let (mc, ht, md) = (
        rd("apps/maux/msh.c"),
        rd("apps/maux/msh_host_test.c"),
        rd("docs/msh.md"),
    );
    let ms = String::from_utf8_lossy(&mc).into_owned();
    vec![
        ("msh_c_sha", crate::sha256::sha256_hex(&mc) == MSH_C_SHA),
        ("msh_host_test_sha", crate::sha256::sha256_hex(&ht) == MSH_HOST_TEST_SHA),
        ("msh_md_sha", crate::sha256::sha256_hex(&md) == MSH_MD_SHA),
        ("max_line_255", ms.contains("#define MAX_LINE  255")),
        ("max_args_24", ms.contains("#define MAX_ARGS  24")),
        ("ed_type_guard", ms.contains("if (ed_len + n >= MAX_LINE) return;")),
        ("tab_120_guard", ms.contains("if (ed_len > 120) return;")),
        ("tab_at_end_only", ms.contains("if (ed_pos == ed_len) tab_complete();")),
        ("tab_truncated_none", ms.contains("tabc < MAX_ARGS")),
        ("tab_bin_prefix", ms.contains("strcpy(fbuf, \"/bin/\"); n = 5;")),
        ("bs_guard", ms.contains("if (ed_pos) { ed_go((u8)(ed_pos - 1)); ed_del(); }")),
        ("insert_guard", ms.contains("ed_len < MAX_LINE - 1")),
        ("del_guard", ms.contains("s2 == 'd' && ed_pos < ed_len")),
        ("ctrl_u_clear", ms.contains("else if (c == 21) ed_set(\"\");")),
        ("no_kill_to_end", ms.contains("there is no kill-to-end")),
        ("ctrl_k_is_up", ms.contains("the //e's Up arrow, so there is no kill-to-end")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| mle_tree().map(|t| mle_pins(&t).iter().all(|(_, ok)| *ok)).unwrap_or(false))
}

/// One mutation of the host driver transcription (temp copy only).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum MleMut {
    Clean,
    InsertBound,
    InsertNoShift,
    BsZero,
    DelEnd,
    CtrlUNoClear,
    CtrlKillsToEnd,
    TabMidCursor,
    TabOver120,
    TabTruncated,
    TabZeroTypes,
    EdTypePartial,
}

pub const MLE_MUTATIONS: [MleMut; 11] = [
    MleMut::InsertBound,
    MleMut::InsertNoShift,
    MleMut::BsZero,
    MleMut::DelEnd,
    MleMut::CtrlUNoClear,
    MleMut::CtrlKillsToEnd,
    MleMut::TabMidCursor,
    MleMut::TabOver120,
    MleMut::TabTruncated,
    MleMut::TabZeroTypes,
    MleMut::EdTypePartial,
];

impl MleMut {
    fn tag(self) -> &'static str {
        match self {
            MleMut::Clean => "clean",
            MleMut::InsertBound => "insert-bound",
            MleMut::InsertNoShift => "insert-no-shift",
            MleMut::BsZero => "bs-zero",
            MleMut::DelEnd => "del-end",
            MleMut::CtrlUNoClear => "ctrl-u-no-clear",
            MleMut::CtrlKillsToEnd => "ctrl-k-kills-to-end",
            MleMut::TabMidCursor => "tab-mid-cursor",
            MleMut::TabOver120 => "tab-over120",
            MleMut::TabTruncated => "tab-truncated",
            MleMut::TabZeroTypes => "tab-zero-types",
            MleMut::EdTypePartial => "ed-type-partial",
        }
    }
    fn index(self) -> usize {
        match self {
            MleMut::Clean => 0,
            MleMut::InsertBound => 1,
            MleMut::InsertNoShift => 2,
            MleMut::BsZero => 3,
            MleMut::DelEnd => 4,
            MleMut::CtrlUNoClear => 5,
            MleMut::CtrlKillsToEnd => 6,
            MleMut::TabMidCursor => 7,
            MleMut::TabOver120 => 8,
            MleMut::TabTruncated => 9,
            MleMut::TabZeroTypes => 10,
            MleMut::EdTypePartial => 11,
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

/// Host transcription of read_line_ed's editing ops and
/// tab_complete. Initial line is the pattern 'a','b',... Ops:
///   E <op> <len> <pos>   op 0 ins 'x', 1 backspace, 2 fwd-del,
///                        3 ^A, 4 ^E, 5 ^U -> R <len> <pos> <hash>
///   K <hi> <len> <pos>   ^K/$0B history-up over fixed history
///                        ["zero","one","two"] -> R <hi> <len> <pos> <hash>
///   T <at_end> <len> <count> <ext> <self_only>
///                        -> R <len_after> <appended>
const DRIVER_C: &str = r##"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define MAX_LINE 255
#define MAX_ARGS 24
static unsigned char buf[300];
static int ed_len, ed_pos;
static void init_line(int len, int pos){
    for (int i = 0; i < len; i++) buf[i] = (unsigned char)('a' + (i % 26));
    buf[len] = 0; ed_len = len; ed_pos = pos;
}
static unsigned h32(void){
    unsigned h = 2166136261u;
    for (int i = 0; i < ed_len; i++) { h ^= buf[i]; h *= 16777619u; }
    return h;
}
static void ed_del_at(void){ /* mle-del-body */
    for (int i = ed_pos; i < ed_len; i++) buf[i] = buf[i + 1];
    ed_len--;
}
static void op_edit(int op, int len, int pos){
    init_line(len, pos);
    if (op == 0) { /* printable insert */
        if (ed_len < MAX_LINE - 1) {     /* mle-insert-guard */
            for (int i = ed_len + 1; i > ed_pos; i--) buf[i] = buf[i - 1]; /* mle-insert-shift */
            buf[ed_pos] = 'x'; ed_len++; ed_pos++;
        }
    } else if (op == 1) { /* backspace */
        if (ed_pos) { ed_pos--; ed_del_at(); } /* mle-bs-guard */
    } else if (op == 2) { /* forward delete */
        if (ed_pos < ed_len) ed_del_at();      /* mle-del-guard */
    } else if (op == 3) { ed_pos = 0; }
    else if (op == 4) { ed_pos = ed_len; }
    else if (op == 5) { ed_len = 0; ed_pos = 0; buf[0] = 0; } /* mle-ctrl-u */
    printf("R %d %d %u\n", ed_len, ed_pos, h32());
}
static const char *HIST[3] = {"zero", "one", "two"};
static void op_hist(int hi, int len, int pos){
    init_line(len, pos);
    if (hi > 0) {                        /* mle-hist-up */
        hi--;
        int n = (int)strlen(HIST[hi]);
        memcpy(buf, HIST[hi], n); buf[n] = 0; ed_len = n; ed_pos = n;
    }                                  /* mle-hist-slot */
    printf("R %d %d %d %u\n", hi, ed_len, ed_pos, h32());
}
static void op_tab(int at_end, int len, int count, int ext, int self_only){
    init_line(len, len);
    int appended = 0;
    if (at_end) {                        /* mle-tab-at-end */
        if (len <= 120) {                /* mle-tab-120 */
            if (count < MAX_ARGS && !self_only) {  /* mle-tab-cases */
                if (len + ext < MAX_LINE) { appended = ext; ed_len += ext; ed_pos = ed_len; } /* mle-ed-type */
            }
        }
    }
    printf("R %d %d\n", ed_len, appended);
}
int main(void){
    static char linebuf[4096];
    while (fgets(linebuf, sizeof linebuf, stdin)) {
        char op[8]={0};
        if (sscanf(linebuf, "%7s", op) != 1) continue;
        if (!strcmp(op,"E")) {
            int a=0,b=0,c=0; sscanf(linebuf, "%*s %d %d %d", &a,&b,&c); op_edit(a,b,c);
        } else if (!strcmp(op,"K")) {
            int a=0,b=0,c=0; sscanf(linebuf, "%*s %d %d %d", &a,&b,&c); op_hist(a,b,c);
        } else if (!strcmp(op,"T")) {
            int a=0,b=0,c=0,d=0,e=0; sscanf(linebuf, "%*s %d %d %d %d %d", &a,&b,&c,&d,&e); op_tab(a,b,c,d,e);
        }
        fflush(stdout);
    }
    return 0;
}
"##;

fn build_exe(mode: MleMut) -> Result<PathBuf, String> {
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-mle-build-{}-{}", std::process::id(), mode.tag())));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let mut src = DRIVER_C.to_string();
    match mode {
        MleMut::Clean => {}
        MleMut::InsertBound => src = patch(&src, "        if (ed_len < MAX_LINE - 1) {     /* mle-insert-guard */",
            "        if (ed_len < MAX_LINE) { /* A2-1332 mutation */", "InsertBound")?,
        MleMut::InsertNoShift => src = patch(&src, "            for (int i = ed_len + 1; i > ed_pos; i--) buf[i] = buf[i - 1]; /* mle-insert-shift */",
            "            /* A2-1332 mutation: no tail shift */", "InsertNoShift")?,
        MleMut::BsZero => src = patch(&src, "        if (ed_pos) { ed_pos--; ed_del_at(); } /* mle-bs-guard */",
            "        { if (ed_pos > 0) ed_pos--; ed_del_at(); } /* A2-1332 mutation */", "BsZero")?,
        MleMut::DelEnd => src = patch(&src, "        if (ed_pos < ed_len) ed_del_at();      /* mle-del-guard */",
            "        ed_del_at(); /* A2-1332 mutation */", "DelEnd")?,
        MleMut::CtrlUNoClear => src = patch(&src, "    else if (op == 5) { ed_len = 0; ed_pos = 0; buf[0] = 0; } /* mle-ctrl-u */",
            "    else if (op == 5) { ed_pos = 0; } /* A2-1332 mutation */", "CtrlUNoClear")?,
        MleMut::CtrlKillsToEnd => src = patch(&src, "    if (hi > 0) {                        /* mle-hist-up */",
            "    ed_pos = ed_len; /* A2-1332 mutation: ^K kills to end instead */ if (hi > 999) { (void)hi; /* mle-hist-up */", "CtrlKillsToEnd")?,
        MleMut::TabMidCursor => src = patch(&src, "    if (at_end) {                        /* mle-tab-at-end */",
            "    if (1) { /* A2-1332 mutation */", "TabMidCursor")?,
        MleMut::TabOver120 => src = patch(&src, "        if (len <= 120) {                /* mle-tab-120 */",
            "        if (1) { /* A2-1332 mutation */", "TabOver120")?,
        MleMut::TabTruncated => src = patch(&src, "            if (count < MAX_ARGS && !self_only) {  /* mle-tab-cases */",
            "            if (!self_only) { /* A2-1332 mutation */", "TabTruncated")?,
        MleMut::TabZeroTypes => src = patch(&src, "            if (count < MAX_ARGS && !self_only) {  /* mle-tab-cases */",
            "            if (count < MAX_ARGS) { /* A2-1332 mutation */", "TabZeroTypes")?,
        MleMut::EdTypePartial => src = patch(&src, "                if (len + ext < MAX_LINE) { appended = ext; ed_len += ext; ed_pos = ed_len; } /* mle-ed-type */",
            "                { int room = MAX_LINE - 1 - len; appended = ext < room ? ext : room; if (appended < 0) appended = 0; ed_len += appended; ed_pos = ed_len; } /* A2-1332 mutation */", "EdTypePartial")?,
    }
    std::fs::write(dir.join("driver.c"), &src).map_err(|e| e.to_string())?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("mle_driver");
    let st = Command::new(&gcc)
        .args(["-std=gnu99", "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-unused-function", "-no-pie"])
        .arg(dir.join("driver.c"))
        .arg("-o").arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!("gcc msh_line_edit ({}) failed: {}", mode.tag(), String::from_utf8_lossy(&st.stderr)));
    }
    Ok(exe)
}

fn exe(mode: MleMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; 12] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(),
    ];
    S[mode.index()].get_or_init(|| build_exe(mode)).as_ref().map_err(|e| e.clone())
}

// ---- independent Rust reference models (from the a2-1314 spec) ----

fn fnv(bytes: &[u8]) -> u32 {
    let mut h: u32 = 0x811c9dc5;
    for &b in bytes {
        h ^= b as u32;
        h = h.wrapping_mul(0x01000193);
    }
    h
}

fn pattern(len: usize) -> Vec<u8> {
    (0..len).map(|i| b'a' + (i % 26) as u8).collect()
}

/// (op, len, pos) per kind-0 edit variant; op 0 ins, 1 bs, 2 del.
pub const EDIT_VARIANTS: [(u8, u16, u16); 8] = [
    (0, 10, 4),
    (0, 10, 10),
    (0, 254, 254),
    (0, 253, 253),
    (1, 5, 0),
    (1, 5, 3),
    (2, 5, 5),
    (2, 5, 2),
];

fn edit_model(v: &(u8, u16, u16)) -> String {
    let (op, len, pos) = (v.0, v.1 as usize, v.2 as usize);
    let mut buf = pattern(len);
    let mut ed_len = len;
    let mut ed_pos = pos;
    match op {
        0 => {
            if ed_len < 254 {
                buf.insert(ed_pos, b'x');
                ed_len += 1;
                ed_pos += 1;
            }
        }
        1 => {
            if ed_pos > 0 {
                ed_pos -= 1;
                buf.remove(ed_pos);
                ed_len -= 1;
            }
        }
        2 => {
            if ed_pos < ed_len {
                buf.remove(ed_pos);
                ed_len -= 1;
            }
        }
        _ => unreachable!(),
    }
    format!("R {ed_len} {ed_pos} {}", fnv(&buf[..ed_len]))
}

/// (op, len, pos) per kind-1 ctrl variant; op 3 ^A, 4 ^E, 5 ^U.
pub const CTRL_VARIANTS: [(u8, u16, u16); 8] = [
    (3, 10, 7),
    (4, 10, 3),
    (5, 10, 7),
    (3, 5, 0),
    (4, 5, 5),
    (5, 0, 0),
    (4, 0, 0),
    (3, 0, 0),
];

fn ctrl_model(v: &(u8, u16, u16)) -> String {
    let (op, len, pos) = (v.0, v.1 as usize, v.2 as usize);
    let (mut ed_len, mut ed_pos) = (len, pos);
    match op {
        3 => ed_pos = 0,
        4 => ed_pos = ed_len,
        5 => {
            ed_len = 0;
            ed_pos = 0;
        }
        _ => unreachable!(),
    }
    let bytes = if ed_len == 0 { Vec::new() } else { pattern(len)[..ed_len].to_vec() };
    format!("R {ed_len} {ed_pos} {}", fnv(&bytes))
}

/// (hi, len, pos) per kind-2 history-up (^K) variant.
pub const HIST_VARIANTS: [(u16, u16, u16); 8] = [
    (2, 10, 10),
    (0, 10, 10),
    (1, 3, 3),
    (3, 0, 0),
    (2, 0, 0),
    (0, 0, 0),
    (1, 10, 5),
    (3, 5, 5),
];

const HIST: [&[u8]; 3] = [b"zero", b"one", b"two"];

fn hist_model(v: &(u16, u16, u16)) -> String {
    let (hi0, len, pos) = (v.0, v.1 as usize, v.2 as usize);
    let (mut hi, mut ed_len, mut ed_pos) = (hi0 as usize, len, pos);
    let mut buf = pattern(len);
    if hi > 0 {
        hi -= 1;
        buf = HIST[hi].to_vec();
        ed_len = buf.len();
        ed_pos = ed_len;
    }
    format!("R {hi} {ed_len} {ed_pos} {}", fnv(&buf[..ed_len]))
}

/// (at_end, len, match_count, lcp_ext, self_only) per kind-3 variant.
pub const TAB_VARIANTS: [(u8, u16, u16, u16, u8); 8] = [
    (1, 2, 1, 2, 0),
    (1, 1, 3, 1, 0),
    (1, 1, 2, 0, 0),
    (1, 3, 0, 3, 1),
    (1, 1, 24, 5, 0),
    (0, 5, 1, 3, 0),
    (1, 121, 1, 3, 0),
    (1, 120, 1, 200, 0),
];

fn tab_model(v: &(u8, u16, u16, u16, u8)) -> String {
    let (at_end, len, count, ext, self_only) = *v;
    let mut appended = 0u16;
    if at_end == 1 && len <= 120 && count < 24 && self_only == 0 && len + ext < 255 {
        appended = ext;
    }
    format!("R {} {appended}", len + appended)
}

fn tok(s: &str, i: usize) -> &str {
    s.split_whitespace().nth(i).unwrap_or("")
}

fn signature_for(inp: &MleInput, expected: &str, actual: &str) -> &'static str {
    match inp.kind {
        0 => match inp.a {
            2 => "mle:insert-bound",
            4 => "mle:bs-zero",
            6 => "mle:del-end",
            _ => "mle:insert-shift",
        },
        1 => "mle:ctrl-u",
        2 => "mle:ctrl-k",
        _ => match inp.a {
            5 => "mle:tab-cursor",
            6 => "mle:tab-120",
            4 => "mle:tab-truncated",
            3 => "mle:tab-zero",
            7 => "mle:tab-overflow",
            _ => "mle:tab-extend",
        },
    }
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct MleRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn run_case(case: &MleCase, mode: MleMut) -> Result<MleRun, String> {
    if !pins_ok() {
        return Ok(MleRun { passed: false, failure_signature: Some("mle:pin".into()), transcript_sha: String::new() });
    }
    let exe_path = exe(mode)?;
    let mut input = String::new();
    let mut expected: Vec<String> = Vec::new();
    for inp in &case.inputs {
        match inp.kind {
            0 => {
                let v = EDIT_VARIANTS[(inp.a % 8) as usize];
                input.push_str(&format!("E {} {} {}\n", v.0, v.1, v.2));
                expected.push(edit_model(&v));
            }
            1 => {
                let v = CTRL_VARIANTS[(inp.a % 8) as usize];
                input.push_str(&format!("E {} {} {}\n", v.0, v.1, v.2));
                expected.push(ctrl_model(&v));
            }
            2 => {
                let v = HIST_VARIANTS[(inp.a % 8) as usize];
                input.push_str(&format!("K {} {} {}\n", v.0, v.1, v.2));
                expected.push(hist_model(&v));
            }
            _ => {
                let v = TAB_VARIANTS[(inp.a % 8) as usize];
                input.push_str(&format!("T {} {} {} {} {}\n", v.0, v.1, v.2, v.3, v.4));
                expected.push(tab_model(&v));
            }
        }
    }
    static CTR: AtomicU64 = AtomicU64::new(0);
    let sp = std::process::id() as u64 * 1_000_000 + CTR.fetch_add(1, Ordering::Relaxed);
    let in_path = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-mle-{sp}.in")));
    std::fs::write(&in_path, &input).map_err(|e| e.to_string())?;
    let fin = std::fs::File::open(&in_path).map_err(|e| e.to_string())?;
    let out = Command::new(exe_path).stdin(Stdio::from(fin)).output().map_err(|e| format!("spawn driver: {e}"))?;
    let _ = std::fs::remove_file(&in_path);
    if !out.status.success() {
        return Ok(MleRun { passed: false, failure_signature: Some("mle:driver_crash".into()), transcript_sha: String::new() });
    }
    let stdout = String::from_utf8_lossy(&out.stdout);
    let actual: Vec<&str> = stdout.lines().collect();
    let mut failure: Option<String> = None;
    for i in 0..expected.len().max(actual.len()) {
        let e = expected.get(i).map(|s| s.as_str()).unwrap_or("");
        let a = actual.get(i).copied().unwrap_or("");
        if e != a {
            if std::env::var_os("A2_MLE_DEBUG").is_some() {
                let inp_txt = input.lines().nth(i).unwrap_or("");
                eprintln!("MLE MISMATCH line {i} ({inp_txt}): expected {e:?} actual {a:?}");
            }
            let inp = &case.inputs[i.min(case.inputs.len().saturating_sub(1))];
            failure = Some(signature_for(inp, e, a).to_string());
            break;
        }
    }
    let sha = format!("{:x}", fnv(stdout.as_bytes()));
    if failure.is_none() && actual.len() != expected.len() {
        failure = Some("mle:insert-shift".into());
    }
    Ok(MleRun { passed: failure.is_none(), failure_signature: failure, transcript_sha: sha })
}

pub fn run_mle(case: &MleCase, mode: MleMut) -> Result<MleRun, String> {
    run_case(case, mode)
}

pub fn run_mle_clean(case: &MleCase, _mutate: bool) -> Result<MleRun, String> {
    run_case(case, MleMut::Clean)
}

pub fn mle_witness_case() -> MleCase {
    let raw: &[(u8, u8, u8, u8, u8)] = &[
        (0, 0, 0, 0, 0),
        (0, 2, 0, 0, 0),
        (0, 4, 0, 0, 0),
        (0, 6, 0, 0, 0),
        (1, 2, 0, 0, 0),
        (2, 0, 0, 0, 0),
        (3, 0, 0, 0, 0),
        (3, 5, 0, 0, 0),
        (3, 6, 0, 0, 0),
        (3, 4, 0, 0, 0),
        (3, 7, 0, 0, 0),
        (3, 3, 0, 0, 0),
    ];
    MleCase {
        inputs: raw.iter().map(|&(kind, a, b, c, d)| MleInput { kind, a, b, c, d }).collect(),
    }
}

pub const MLE_MAX: usize = MLE_MAX_INPUTS;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = mle_witness_case();
        assert!(case.in_support());
        let r = run_mle(&case, MleMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = mle_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in MLE_MUTATIONS {
            let r = run_mle(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            sigs.insert(r.failure_signature.expect("signature"));
        }
        assert!(sigs.len() >= 8, "distinct signatures: {sigs:?}");
    }
}


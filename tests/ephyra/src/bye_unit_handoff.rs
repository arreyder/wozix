//! ROCK Slice 50 `bye_unit_handoff` (A2-1306): pin the A2-1294
//! (`5b7bfcf0`, read-only sibling `a2-1294`) `bye -u <1..8>`
//! chain-boot contract HOST-side: `src/bin/bye.s` CLI parsing
//! (`-u` unit rides `PROCPARM+0`, bare/path forms write 0, every
//! other spelling is usage exit 2 with no `SYS_BYE`), kernel
//! `PRC_BYE_UNIT` range gate (0..8, `ERR_INVAL` above 8) and
//! `K_BYE_FINISH` default (`K_COLD`) vs chain (`K_BYE_CHAIN`),
//! the `$03E0-$03E2` handoff (`$42 $59` + unit 1..8, stage1
//! consume-and-clear on every entry, fallback to unit 1), and
//! the chain writer leaving no stale magic after a failed read.
//! The guest sources are 6502 asm + a C header, so the driver
//! host-compiles a faithful C transcription (sha-pinned sources
//! checked separately) and independent Rust models predict it.

use crate::case::{BuhCase, BuhInput, BUH_MAX_INPUTS};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::OnceLock;

const HANDOFF_H_SHA: &str = "44c7a1ae4da9757e0fdc3f63f0a92a590520ca79fc25157028ab36f5201e120d";
const STAGE1_SHA: &str = "1cc6bd111aca82561e1e53e01803a8ed1564331579247947012304c2b90d6f90";
const PATCH_SHA: &str = "b36248ce97da31b9f9de356cdd03f47be701c4104571b06483bc3cbb991f3cf9";

/// Resolve the pinned A2-1294 tree (`$A2_BYE_UNIT_TREE`, sibling
/// `a2-1294`, then root).
pub fn buh_tree() -> Result<PathBuf, String> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_BYE_UNIT_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1294"));
    }
    cands.push(root);
    let mut tried = Vec::new();
    for p in cands {
        if crate::sha256::sha256_hex(&std::fs::read(p.join("os/maux/a2boot/handoff.h")).unwrap_or_default()) == HANDOFF_H_SHA {
            return Ok(p);
        }
        tried.push(p.display().to_string());
    }
    Err(format!("no pinned bye-unit tree ({}); set A2_BYE_UNIT_TREE", tried.join(", ")))
}

/// Fail-closed source pins against the pinned A2-1294 bytes.
pub fn buh_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let (h, s, p) = (
        rd("os/maux/a2boot/handoff.h"),
        rd("os/maux/a2boot/stage1.S"),
        rd("os/maux/direct/kernel/0035-A2-1294-bye-unit-chainboot.patch"),
    );
    let (hs, ss, ps) = (
        String::from_utf8_lossy(&h).into_owned(),
        String::from_utf8_lossy(&s).into_owned(),
        String::from_utf8_lossy(&p).into_owned(),
    );
    vec![
        ("handoff_h_sha", crate::sha256::sha256_hex(&h) == HANDOFF_H_SHA),
        ("stage1_sha", crate::sha256::sha256_hex(&s) == STAGE1_SHA),
        ("patch_sha", crate::sha256::sha256_hex(&p) == PATCH_SHA),
        ("handoff_addr", hs.contains("#define BYE_HANDOFF       0x03E0")),
        ("handoff_magic", hs.contains("BYE_HANDOFF_M0    0x42") && hs.contains("BYE_HANDOFF_M1    0x59")),
        ("handoff_max8", hs.contains("#define BYE_HANDOFF_MAX   8")),
        ("stage1_magic0", ss.contains("cmp     #BYE_HANDOFF_M0")),
        ("stage1_magic1", ss.contains("cmp     #BYE_HANDOFF_M1")),
        ("stage1_range", ss.contains("cmp     #BYE_HANDOFF_MAX+1")),
        ("stage1_default1", ss.contains(".byte   1               ; the boot volume is unit 1")),
        ("stage1_clear", ss.contains("sta     BYE_HANDOFF+1")),
        ("patch_gate9", ps.contains("cmp   #9") && ps.contains("ERR_INVAL")),
        ("patch_finish_cold", ps.contains("K_BYE_FINISH da    K_COLD")),
        ("patch_cli_digit", ps.contains("sbc   #'1'")),
        ("patch_writes_handoff", ps.contains("sta   HANDOFF+2") && ps.contains("#HANDOFF_0") && ps.contains("#HANDOFF_1")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| buh_tree().map(|t| buh_pins(&t).iter().all(|(_, ok)| *ok)).unwrap_or(false))
}

/// One mutation of the host driver transcription (temp copy only).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum BuhMut {
    Clean,
    CliBase,
    CliRange,
    CliSecond,
    CliPathArity,
    GateRange,
    GateFinishDefault,
    GateStore,
    MagicByte,
    FallbackUnit,
    HandoffClear,
    ChainStale,
}

pub const BUH_MUTATIONS: [BuhMut; 11] = [
    BuhMut::CliBase,
    BuhMut::CliRange,
    BuhMut::CliSecond,
    BuhMut::CliPathArity,
    BuhMut::GateRange,
    BuhMut::GateFinishDefault,
    BuhMut::GateStore,
    BuhMut::MagicByte,
    BuhMut::FallbackUnit,
    BuhMut::HandoffClear,
    BuhMut::ChainStale,
];

impl BuhMut {
    fn tag(self) -> &'static str {
        match self {
            BuhMut::Clean => "clean",
            BuhMut::CliBase => "cli-base",
            BuhMut::CliRange => "cli-range",
            BuhMut::CliSecond => "cli-second",
            BuhMut::CliPathArity => "cli-path-arity",
            BuhMut::GateRange => "gate-range",
            BuhMut::GateFinishDefault => "gate-finish-default",
            BuhMut::GateStore => "gate-store",
            BuhMut::MagicByte => "magic-byte",
            BuhMut::FallbackUnit => "fallback-unit",
            BuhMut::HandoffClear => "handoff-clear",
            BuhMut::ChainStale => "chain-stale",
        }
    }
    fn index(self) -> usize {
        match self {
            BuhMut::Clean => 0,
            BuhMut::CliBase => 1,
            BuhMut::CliRange => 2,
            BuhMut::CliSecond => 3,
            BuhMut::CliPathArity => 4,
            BuhMut::GateRange => 5,
            BuhMut::GateFinishDefault => 6,
            BuhMut::GateStore => 7,
            BuhMut::MagicByte => 8,
            BuhMut::FallbackUnit => 9,
            BuhMut::HandoffClear => 10,
            BuhMut::ChainStale => 11,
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

/// Host transcription of bye.s UNITARG/PRC_BYE_UNIT/stage1/chain
/// logic. Ops on stdin:
///   C <argc> <argv1hex|-> ...      -> R <bye|exit> <unit> <path>
///   G <unit>                       -> R <ok|inval> <cold|chain> <stored>
///   H <m0> <m1> <unit>             -> R <selected> <m0after> <m1after>
///   W <unit> <readok>              -> R <m0> <m1> <ubyte> <cold|enter>
const DRIVER_C: &str = r##"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static unsigned unhex(const char *s, unsigned char *out, unsigned cap){
    unsigned n=0;
    if (!strcmp(s,"-")) { out[0]=0; return 0; }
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
/* bye.s: bare -> unit0; "-u" exact -> UNITARG; else path form. */
static void op_cli(int argc, unsigned char **av){
    if (argc == 1) { printf("R bye 0 0\n"); return; }
    unsigned char *a1 = av[0];
    int is_u = ((a1[0]&0x7F)=='-' && (a1[1]&0x7F)=='u' && (a1[2]&0x7F)==0);
    if (is_u) {
        if (argc != 3) { printf("R exit 2 0\n"); return; }
        unsigned char *a2 = av[1];
        int d0 = (a2[0]&0x7F) - '1';
        if (d0 < 0) { printf("R exit 2 0\n"); return; }
        if (d0 > 7) { printf("R exit 2 0\n"); return; }
        int unit = d0 + 1;
        if ((a2[1]&0x7F) != 0) { printf("R exit 2 0\n"); return; }
        printf("R bye %d 0\n", unit);
        return;
    }
    if (argc != 2) { printf("R exit 2 0\n"); return; }
    printf("R bye 0 1\n");
}
/* byeunit.s PRC_BYE_UNIT: 0 plain, 1..8 chain, >8 ERR_INVAL. */
static void op_gate(int unit){
    int finish_chain = 0; /* buh-finish-init */
    int stored = 0;
    if (unit == 0) { printf("R ok %s %d\n", finish_chain?"chain":"cold", stored); return; }
    if (unit >= 9) { printf("R inval cold 0\n"); return; }
    stored = unit;
    printf("R ok chain %d\n", stored);
}
/* stage1.S entry: valid magic+unit selects it, else unit 1;
 * magic bytes cleared on every entry. */
static void op_stage1(int m0, int m1, int unit){
    int sel = 1;
    if (m0 == 0x42 && m1 == 0x59 && unit >= 1 && unit <= 8) sel = unit;
    int m0a = 0;
    int m1a = 0;
    printf("R %d %d %d\n", sel, m0a, m1a);
}
/* K_BYE_CHAIN tail: handoff written only after a good read. */
static void op_chain(int unit, int readok){
    if (readok) { printf("R 66 89 %d enter\n", unit); return; }
    printf("R 0 0 0 cold\n");
}
int main(void){
    static char line[8192];
    while (fgets(line, sizeof line, stdin)) {
        char op[8]={0};
        if (sscanf(line, "%7s", op) != 1) continue;
        if (!strcmp(op,"C")) {
            int argc=1; char *save=0;
            char *ln = line + strlen(op);
            /* first token is argc */
            char *tk = strtok_r(ln, " \t\n", &save);
            if (tk) argc = atoi(tk);
            static unsigned char bufs[8][256];
            unsigned char *av[8];
            for (int i=0;i<8;i++) av[i]=bufs[i];
            int narg=0;
            while (narg < 7 && (tk = strtok_r(0, " \t\n", &save)) != 0) {
                unhex(tk, bufs[narg], 255); narg++;
            }
            op_cli(argc, av);
        } else if (!strcmp(op,"G")) {
            int u=0; sscanf(line, "%*s %d", &u); op_gate(u);
        } else if (!strcmp(op,"H")) {
            int a=0,b=0,c=0; sscanf(line, "%*s %d %d %d", &a,&b,&c); op_stage1(a,b,c);
        } else if (!strcmp(op,"W")) {
            int a=0,b=0; sscanf(line, "%*s %d %d", &a,&b); op_chain(a,b);
        }
        fflush(stdout);
    }
    return 0;
}
"##;

fn build_exe(mode: BuhMut) -> Result<PathBuf, String> {
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-buh-build-{}-{}", std::process::id(), mode.tag())));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let mut src = DRIVER_C.to_string();
    match mode {
        BuhMut::Clean => {}
        BuhMut::CliBase => src = patch(&src, "(a2[0]&0x7F) - '1'", "(a2[0]&0x7F) - '0'", "CliBase")?,
        BuhMut::CliRange => src = patch(&src, "if (d0 > 7)", "if (d0 > 8) /* A2-1306 mutation */", "CliRange")?,
        BuhMut::CliSecond => src = patch(&src, "if ((a2[1]&0x7F) != 0)", "if (0)", "CliSecond")?,
        BuhMut::CliPathArity => src = patch(&src, "if (argc != 2)", "if (argc != 3) /* A2-1306 mutation */", "CliPathArity")?,
        BuhMut::GateRange => src = patch(&src, "if (unit >= 9)", "if (unit >= 10) /* A2-1306 mutation */", "GateRange")?,
        BuhMut::GateFinishDefault => src = patch(&src, "int finish_chain = 0;", "int finish_chain = 1; /* A2-1306 mutation */", "GateFinishDefault")?,
        BuhMut::GateStore => src = patch(&src, "stored = unit;", "stored = 0; /* A2-1306 mutation */", "GateStore")?,
        BuhMut::MagicByte => src = patch(&src, "m1 == 0x59", "m1 == 0x58 /* A2-1306 mutation */", "MagicByte")?,
        BuhMut::FallbackUnit => src = patch(&src, "int sel = 1;", "int sel = 2; /* A2-1306 mutation */", "FallbackUnit")?,
        BuhMut::HandoffClear => src = patch(&src, "int m1a = 0;", "int m1a = m1; /* A2-1306 mutation */", "HandoffClear")?,
        BuhMut::ChainStale => src = patch(&src, "if (readok) {", "if (1) { /* A2-1306 mutation */", "ChainStale")?,
    }
    std::fs::write(dir.join("driver.c"), &src).map_err(|e| e.to_string())?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("buh_driver");
    let st = Command::new(&gcc)
        .args(["-std=gnu99", "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-unused-function", "-no-pie"])
        .arg(dir.join("driver.c"))
        .arg("-o").arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!("gcc bye_unit_handoff ({}) failed: {}", mode.tag(), String::from_utf8_lossy(&st.stderr)));
    }
    Ok(exe)
}

fn exe(mode: BuhMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; 12] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(),
    ];
    S[mode.index()].get_or_init(|| build_exe(mode)).as_ref().map_err(|e| e.clone())
}

// ---- independent Rust reference models (from the A2-1294 spec) ----

fn hexs(bytes: &[u8]) -> String {
    if bytes.is_empty() { "-".to_string() } else { bytes.iter().map(|b| format!("{b:02x}")).collect() }
}

fn fnv(bytes: &[u8]) -> u32 {
    let mut h: u32 = 0x811c9dc5;
    for &b in bytes {
        h ^= b as u32;
        h = h.wrapping_mul(0x01000193);
    }
    h
}

/// argv variants (after prog name); index = `a` for kind 0.
pub const ARGV_VARIANTS: [&[&[u8]]; 18] = [
    &[],
    &[b"-u", b"1"],
    &[b"-u", b"8"],
    &[b"-u", b"0"],
    &[b"-u", b"9"],
    &[b"-u", b"a"],
    &[b"-u", b"12"],
    &[b"-u"],
    &[b"-u", b"2", b"x"],
    &[b"-U", b"2"],
    &[b"-u", b"-1"],
    &[b"FOO.SYSTEM"],
    &[b"-x"],
    &[b"-u", b""],
    &[b"-u", b"5"],
    &[b"-"],
    &[b"-ux", b"2"],
    &[&[0xAD, 0xF5], &[0xB3]], // high-bit "-u", "3" (masked & 0x7F by bye.s)
];

fn cli_model(argv: &[&[u8]]) -> String {
    let argc = argv.len() + 1;
    if argc == 1 {
        return "R bye 0 0".into();
    }
    let masked = |s: &[u8], i: usize| -> u8 { s.get(i).map(|b| b & 0x7F).unwrap_or(0) };
    let a1 = argv[0];
    let is_u = masked(a1, 0) == b'-' && masked(a1, 1) == b'u' && masked(a1, 2) == 0;
    if is_u {
        if argc != 3 {
            return "R exit 2 0".into();
        }
        let a2 = argv[1];
        let d0 = masked(a2, 0) as i16 - b'1' as i16;
        if d0 < 0 || d0 > 7 {
            return "R exit 2 0".into();
        }
        if masked(a2, 1) != 0 {
            return "R exit 2 0".into();
        }
        return format!("R bye {} 0", d0 + 1);
    }
    if argc != 2 {
        return "R exit 2 0".into();
    }
    "R bye 0 1".into()
}

pub const GATE_UNITS: [u16; 8] = [0, 1, 8, 9, 255, 2, 7, 3];

fn gate_model(unit: u16) -> String {
    if unit == 0 {
        "R ok cold 0".into()
    } else if unit > 8 {
        "R inval cold 0".into()
    } else {
        format!("R ok chain {unit}")
    }
}

/// (m0, m1, unit) per kind-2 variant index.
pub const HANDOFF_VARIANTS: [(u16, u16, u16); 6] = [
    (0x42, 0x59, 5),
    (0x00, 0x59, 5),
    (0x42, 0x59, 9),
    (0x42, 0x59, 0),
    (0x42, 0x00, 5),
    (0x42, 0x59, 8),
];

fn stage1_model(m0: u16, m1: u16, unit: u16) -> String {
    let sel = if m0 == 0x42 && m1 == 0x59 && (1..=8).contains(&unit) { unit } else { 1 };
    format!("R {sel} 0 0")
}

fn chain_model(unit: u16, readok: bool) -> String {
    if readok {
        format!("R 66 89 {unit} enter")
    } else {
        "R 0 0 0 cold".into()
    }
}

fn signature_for(inp: &BuhInput, expected: &str, actual: &str) -> &'static str {
    match inp.kind {
        0 => match inp.a {
            1 | 2 | 14 | 17 => "buh:cli-unit",
            3 | 4 | 5 | 10 | 13 => "buh:cli-range",
            6 => "buh:cli-second",
            7 | 8 | 16 => "buh:cli-arity",
            9 => "buh:cli-case",
            _ => "buh:cli-path",
        },
        1 => {
            let unit = GATE_UNITS[(inp.a % 8) as usize];
            if unit > 8 {
                "buh:gate-inval"
            } else if unit == 0 {
                "buh:finish-default"
            } else if actual.split_whitespace().nth(3) != expected.split_whitespace().nth(3) {
                "buh:gate-store"
            } else {
                "buh:gate-chain"
            }
        }
        2 => {
            let esel = expected.split_whitespace().nth(1).unwrap_or("");
            let asel = actual.split_whitespace().nth(1).unwrap_or("");
            if esel != asel {
                if esel == "1" { "buh:fallback" } else { "buh:magic" }
            } else {
                "buh:handoff-clear"
            }
        }
        _ => {
            if inp.b == 0 { "buh:stale" } else { "buh:chain-write" }
        }
    }
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct BuhRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn run_case(case: &BuhCase, mode: BuhMut) -> Result<BuhRun, String> {
    if !pins_ok() {
        return Ok(BuhRun { passed: false, failure_signature: Some("buh:pin".into()), transcript_sha: String::new() });
    }
    let exe_path = exe(mode)?;
    let mut input = String::new();
    let mut expected: Vec<String> = Vec::new();
    for inp in &case.inputs {
        match inp.kind {
            0 => {
                let argv = ARGV_VARIANTS[(inp.a % 18) as usize];
                let toks: Vec<String> = argv.iter().map(|a| hexs(a)).collect();
                input.push_str(&format!("C {} {}\n", argv.len() + 1, toks.join(" ")));
                expected.push(cli_model(argv));
            }
            1 => {
                let unit = GATE_UNITS[(inp.a % 8) as usize];
                input.push_str(&format!("G {unit}\n"));
                expected.push(gate_model(unit));
            }
            2 => {
                let (m0, m1, unit) = HANDOFF_VARIANTS[(inp.a % 6) as usize];
                input.push_str(&format!("H {m0} {m1} {unit}\n"));
                expected.push(stage1_model(m0, m1, unit));
            }
            _ => {
                let unit = inp.a as u16 % 8 + 1;
                let ok = inp.b != 0;
                input.push_str(&format!("W {unit} {}\n", ok as u32));
                expected.push(chain_model(unit, ok));
            }
        }
    }
    static CTR: AtomicU64 = AtomicU64::new(0);
    let sp = std::process::id() as u64 * 1_000_000 + CTR.fetch_add(1, Ordering::Relaxed);
    let in_path = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-buh-{sp}.in")));
    std::fs::write(&in_path, &input).map_err(|e| e.to_string())?;
    let fin = std::fs::File::open(&in_path).map_err(|e| e.to_string())?;
    let out = Command::new(exe_path).stdin(Stdio::from(fin)).output().map_err(|e| format!("spawn driver: {e}"))?;
    let _ = std::fs::remove_file(&in_path);
    if !out.status.success() {
        return Ok(BuhRun { passed: false, failure_signature: Some("buh:driver_crash".into()), transcript_sha: String::new() });
    }
    let stdout = String::from_utf8_lossy(&out.stdout);
    let actual: Vec<&str> = stdout.lines().collect();
    let mut failure: Option<String> = None;
    for i in 0..expected.len().max(actual.len()) {
        let e = expected.get(i).map(|s| s.as_str()).unwrap_or("");
        let a = actual.get(i).copied().unwrap_or("");
        if e != a {
            if std::env::var_os("A2_BUH_DEBUG").is_some() {
                let inp_txt = input.lines().nth(i).unwrap_or("");
                eprintln!("BUH MISMATCH line {i} ({inp_txt}): expected {e:?} actual {a:?}");
            }
            let inp = &case.inputs[i.min(case.inputs.len().saturating_sub(1))];
            failure = Some(signature_for(inp, e, a).to_string());
            break;
        }
    }
    let sha = format!("{:x}", fnv(stdout.as_bytes()));
    if failure.is_none() && actual.len() != expected.len() {
        failure = Some("buh:cli-path".into());
    }
    Ok(BuhRun { passed: failure.is_none(), failure_signature: failure, transcript_sha: sha })
}

pub fn run_buh(case: &BuhCase, mode: BuhMut) -> Result<BuhRun, String> {
    run_case(case, mode)
}

pub fn run_buh_clean(case: &BuhCase, _mutate: bool) -> Result<BuhRun, String> {
    run_case(case, BuhMut::Clean)
}

pub fn buh_witness_case() -> BuhCase {
    let raw: &[(u8, u8, u8, u8, u8)] = &[
        (0, 1, 0, 0, 0),
        (0, 4, 0, 0, 0),
        (0, 6, 0, 0, 0),
        (0, 9, 0, 0, 0),
        (0, 0, 0, 0, 0),
        (1, 0, 0, 0, 0),
        (1, 3, 0, 0, 0),
        (1, 1, 0, 0, 0),
        (2, 0, 0, 0, 0),
        (2, 1, 0, 0, 0),
        (2, 2, 0, 0, 0),
        (3, 2, 0, 0, 0),
        (3, 2, 1, 0, 0),
        (0, 14, 0, 0, 0),
    ];
    BuhCase {
        inputs: raw.iter().map(|&(kind, a, b, c, d)| BuhInput { kind, a, b, c, d }).collect(),
    }
}

pub const BUH_MAX: usize = BUH_MAX_INPUTS;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = buh_witness_case();
        assert!(case.in_support());
        let r = run_buh(&case, BuhMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = buh_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in BUH_MUTATIONS {
            let r = run_buh(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            sigs.insert(r.failure_signature.expect("signature"));
        }
        assert!(sigs.len() >= 8, "distinct signatures: {sigs:?}");
    }
}




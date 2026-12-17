//! ROCK Slice 64 `bye_unit_chainboot` (A2-1352): pin the
//! A2-1294 `bye -u <unit>` chain-boot trampoline, CLI
//! validation, and `$03E0-$03E2` handoff invariants from
//! MAME-qualified a2-1343 (`187b6248`) HOST-side by source
//! analysis + simulation.
//!
//! Pinned artifacts (SHA-256, `$A2_BYE_CHAINBOOT_TREE` override,
//! legacy `$A2_BYE_UNIT_TREE` fallback, sibling `a2-1343` default):
//! `os/maux/direct/kernel/0036-A2-1294-bye-unit-chainboot.patch`,
//! `scripts/check-bye-unit.py`, `scripts/check-bye-args.py`,
//! plus `os/maux/a2boot/handoff.h` (the header the checker
//! cross-checks against the applied kernel module).
//!
//! Contracts: `bye.s` accepts exactly `-u` + one digit 1..8
//! (anything else is the exit-2 usage error; bare/path forms
//! carry unit 0); `PRC_BYE_UNIT` validates 1..8 and points
//! `K_BYE_FINISH` at `K_BYE_CHAIN`; the trampoline re-asserts
//! boot softswitches, reads block 0 of the unit into `$0800`
//! through the card dispatch (with CXROM guard and one
//! re-issue), and only after a successful read writes
//! `$42 $59 <unit>` to `$03E0-$03E2` before entering `$0801`
//! with `X = slot*16` — a failed read stages nothing and
//! falls back to the cold start. Mutations patch only temp
//! copies.

use crate::case::{BucCase, BucInput, BUC_MAX_INPUTS};
use serde::{Deserialize, Serialize};
use std::path::Path;
use std::sync::OnceLock;

const PATCH_SHA: &str = "b36248ce97da31b9f9de356cdd03f47be701c4104571b06483bc3cbb991f3cf9";
const CHECK_UNIT_SHA: &str = "c1e4af6355ea8246710081ebb2cea90a14cf35d7c1a144aa7d0e7def1cc2d300";
const CHECK_ARGS_SHA: &str = "a735c48c6b639e99d8993aedb6fe17181198a775c9d867fdee0fea6bbfe60e39";
const HANDOFF_H_SHA: &str = "2849cbff93ff17b62537615b4fa19f48f5038d5719a7b188839333103b2229d7";

const REL_PATCH: &str = "os/maux/direct/kernel/0036-A2-1294-bye-unit-chainboot.patch";
const REL_UNIT: &str = "scripts/check-bye-unit.py";
const REL_ARGS: &str = "scripts/check-bye-args.py";
const REL_HDR: &str = "os/maux/a2boot/handoff.h";

/// Candidate trees for this slice, in precedence order: the dedicated
/// `$A2_BYE_CHAINBOOT_TREE` override, the legacy `$A2_BYE_UNIT_TREE`
/// fallback (`bye_unit_handoff` keeps owning that name), the sibling
/// `a2-1343`, then the repo root.
pub fn buc_candidate_trees(
    chainboot: Option<&str>,
    unit: Option<&str>,
    root: &Path,
) -> Vec<std::path::PathBuf> {
    let mut cands: Vec<std::path::PathBuf> = Vec::new();
    if let Some(p) = chainboot {
        cands.push(std::path::PathBuf::from(p));
    }
    if let Some(p) = unit {
        cands.push(std::path::PathBuf::from(p));
    }
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1343"));
    }
    cands.push(root.to_path_buf());
    cands
}

/// Resolve the pinned a2-1343 tree (`$A2_BYE_CHAINBOOT_TREE`,
/// then legacy `$A2_BYE_UNIT_TREE`, sibling `a2-1343`, then root)
/// by the 0036 patch pin.
pub fn buc_tree() -> Result<std::path::PathBuf, String> {
    let chainboot = std::env::var("A2_BYE_CHAINBOOT_TREE").ok();
    let unit = std::env::var("A2_BYE_UNIT_TREE").ok();
    let root = crate::driver::root();
    let mut tried = Vec::new();
    for p in buc_candidate_trees(chainboot.as_deref(), unit.as_deref(), &root) {
        if crate::sha256::sha256_hex(&std::fs::read(p.join(REL_PATCH)).unwrap_or_default()) == PATCH_SHA {
            return Ok(p);
        }
        tried.push(p.display().to_string());
    }
    Err(format!(
        "no pinned bye-unit tree ({}); set A2_BYE_CHAINBOOT_TREE (A2_BYE_UNIT_TREE is a fallback)",
        tried.join(", ")
    ))
}

/// Fail-closed source pins against the pinned a2-1343 bytes.
pub fn buc_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let (pt, cu, ca, hh) = (rd(REL_PATCH), rd(REL_UNIT), rd(REL_ARGS), rd(REL_HDR));
    let p = String::from_utf8_lossy(&pt).into_owned();
    let u = String::from_utf8_lossy(&cu).into_owned();
    let a = String::from_utf8_lossy(&ca).into_owned();
    let h = String::from_utf8_lossy(&hh).into_owned();
    vec![
        ("patch0036_sha", crate::sha256::sha256_hex(&pt) == PATCH_SHA),
        ("check_bye_unit_sha", crate::sha256::sha256_hex(&cu) == CHECK_UNIT_SHA),
        ("check_bye_args_sha", crate::sha256::sha256_hex(&ca) == CHECK_ARGS_SHA),
        ("handoff_h_sha", crate::sha256::sha256_hex(&hh) == HANDOFF_H_SHA),
        ("patch_handoff_addr", p.contains("HANDOFF      equ   $03E0")),
        ("patch_handoff_m0", p.contains("HANDOFF_0    equ   $42")),
        ("patch_handoff_m1", p.contains("HANDOFF_1    equ   $59")),
        ("patch_sta_unit", p.contains("sta   HANDOFF+2")),
        ("patch_kernel_bound9", p.contains("cmp   #9") && p.contains("bcs   :bad")),
        ("patch_cli_bound8", p.contains("cmp   #8")),
        ("patch_jmp0801", p.contains("jmp   $0801")),
        ("patch_cxrom_guard", p.contains("bit   RDCXROM") && p.contains("sta   SETSLOTCXROM")),
        ("hdr_addr", h.contains("#define BYE_HANDOFF       0x03E0")),
        ("hdr_magic", h.contains("#define BYE_HANDOFF_M0    0x42") && h.contains("#define BYE_HANDOFF_M1    0x59")),
        ("hdr_max8", h.contains("#define BYE_HANDOFF_MAX   8")),
        ("unit_checker_handoff", u.contains("bytes([0x42, 0x59, 1])")),
        ("unit_checker_consumed", u.contains("handoff(dump) == b'\\x00\\x00'")),
        ("unit_checker_agree", u.contains("the handoff: handoff.h and the applied kernel module agree")),
        ("args_valid_units", a.contains("for unit in (1, 8):")),
        ("args_invalid_list", a.contains("['bye', '-u', '9']") && a.contains("['bye', '-u', '-1']")),
        ("args_exit2", a.contains("sys_exit_status(argv) == 2")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| buc_tree().map(|t| buc_pins(&t).iter().all(|(_, ok)| *ok)).unwrap_or(false))
}

/// One mutation (temp copies of the pinned sources).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum BucMut {
    Clean,
    Magic0Wrong,
    Magic1Wrong,
    HandoffAddrWrong,
    StageOrderSwap,
    KernelBound10,
    CliBound9,
    CliSecondDigitDrop,
    JmpTarget0800,
    Hygiene80StoreDrop,
    CheckerHandoffUnit2,
    ArgsInvalidDrop9,
    HeaderMax7,
}

pub const BUC_MUTATIONS: [BucMut; 12] = [
    BucMut::Magic0Wrong,
    BucMut::Magic1Wrong,
    BucMut::HandoffAddrWrong,
    BucMut::StageOrderSwap,
    BucMut::KernelBound10,
    BucMut::CliBound9,
    BucMut::CliSecondDigitDrop,
    BucMut::JmpTarget0800,
    BucMut::Hygiene80StoreDrop,
    BucMut::CheckerHandoffUnit2,
    BucMut::ArgsInvalidDrop9,
    BucMut::HeaderMax7,
];

impl BucMut {
    fn tag(self) -> &'static str {
        match self {
            BucMut::Clean => "clean",
            BucMut::Magic0Wrong => "magic0-wrong",
            BucMut::Magic1Wrong => "magic1-wrong",
            BucMut::HandoffAddrWrong => "handoff-addr-wrong",
            BucMut::StageOrderSwap => "stage-order-swap",
            BucMut::KernelBound10 => "kernel-bound10",
            BucMut::CliBound9 => "cli-bound9",
            BucMut::CliSecondDigitDrop => "cli-second-digit-drop",
            BucMut::JmpTarget0800 => "jmp-target0800",
            BucMut::Hygiene80StoreDrop => "hygiene-80store-drop",
            BucMut::CheckerHandoffUnit2 => "checker-handoff-unit2",
            BucMut::ArgsInvalidDrop9 => "args-invalid-drop9",
            BucMut::HeaderMax7 => "header-max7",
        }
    }
    fn index(self) -> usize {
        match self {
            BucMut::Clean => 0,
            BucMut::Magic0Wrong => 1,
            BucMut::Magic1Wrong => 2,
            BucMut::HandoffAddrWrong => 3,
            BucMut::StageOrderSwap => 4,
            BucMut::KernelBound10 => 5,
            BucMut::CliBound9 => 6,
            BucMut::CliSecondDigitDrop => 7,
            BucMut::JmpTarget0800 => 8,
            BucMut::Hygiene80StoreDrop => 9,
            BucMut::CheckerHandoffUnit2 => 10,
            BucMut::ArgsInvalidDrop9 => 11,
            BucMut::HeaderMax7 => 12,
        }
    }
}

fn patch_n(text: &str, needle: &str, repl: &str, want: usize, what: &str) -> Result<String, String> {
    let hits = text.matches(needle).count();
    if hits != want {
        return Err(format!("{what} mutation site count {hits} != {want}"));
    }
    Ok(text.replace(needle, repl))
}

struct Sources {
    patch: String,
    unit_py: String,
    args_py: String,
    hdr: String,
}

fn sources(mode: BucMut) -> Result<Sources, String> {
    let tree = buc_tree()?;
    let rd = |rel: &str| -> Result<String, String> {
        Ok(String::from_utf8_lossy(&std::fs::read(tree.join(rel)).map_err(|e| e.to_string())?).into_owned())
    };
    let (mut patch, mut unit_py, mut args_py, mut hdr) = (
        rd(REL_PATCH)?, rd(REL_UNIT)?, rd(REL_ARGS)?, rd(REL_HDR)?,
    );
    match mode {
        BucMut::Magic0Wrong => patch = patch_n(&patch, "HANDOFF_0    equ   $42", "HANDOFF_0    equ   $43", 1, "Magic0Wrong")?,
        BucMut::Magic1Wrong => patch = patch_n(&patch, "HANDOFF_1    equ   $59", "HANDOFF_1    equ   $58", 1, "Magic1Wrong")?,
        BucMut::HandoffAddrWrong => patch = patch_n(&patch, "HANDOFF      equ   $03E0", "HANDOFF      equ   $03E4", 1, "HandoffAddrWrong")?,
        BucMut::StageOrderSwap => patch = patch_n(&patch,
            "lda   #HANDOFF_0\n+             sta   HANDOFF\n+             lda   #HANDOFF_1\n+             sta   HANDOFF+1",
            "lda   #HANDOFF_1\n+             sta   HANDOFF+1\n+             lda   #HANDOFF_0\n+             sta   HANDOFF /* A2-1352 mutation */", 1, "StageOrderSwap")?,
        BucMut::KernelBound10 => patch = patch_n(&patch,
            "cmp   #9\n+             bcs   :bad",
            "cmp   #10 /* A2-1352 mutation */\n+             bcs   :bad", 1, "KernelBound10")?,
        BucMut::CliBound9 => patch = patch_n(&patch,
            "cmp   #8                ;'9' and above: not 1..8",
            "cmp   #9                ; A2-1352 mutation", 1, "CliBound9")?,
        BucMut::CliSecondDigitDrop => patch = patch_n(&patch,
            "bne   :usage            ;one digit only",
            "nop             ; A2-1352 mutation", 1, "CliSecondDigitDrop")?,
        BucMut::JmpTarget0800 => patch = patch_n(&patch, "jmp   $0801", "jmp   $0800", 1, "JmpTarget0800")?,
        BucMut::Hygiene80StoreDrop => patch = patch_n(&patch,
            "stz   $C000            ;80STORE off",
            "nop             ; A2-1352 mutation", 1, "Hygiene80StoreDrop")?,
        BucMut::CheckerHandoffUnit2 => unit_py = patch_n(&unit_py,
            "bytes([0x42, 0x59, 1])", "bytes([0x42, 0x59, 2])", 1, "CheckerHandoffUnit2")?,
        BucMut::ArgsInvalidDrop9 => args_py = patch_n(&args_py,
            "['bye', '-u', '9'], ", "", 1, "ArgsInvalidDrop9")?,
        BucMut::HeaderMax7 => hdr = patch_n(&hdr,
            "#define BYE_HANDOFF_MAX   8", "#define BYE_HANDOFF_MAX   7", 1, "HeaderMax7")?,
        BucMut::Clean => {}
    }
    Ok(Sources { patch, unit_py, args_py, hdr })
}

// ---- analyzers + simulations (independent spec models) ----

fn fnv(bytes: &[u8]) -> u32 {
    let mut h: u32 = 0x811c9dc5;
    for &b in bytes {
        h ^= b as u32;
        h = h.wrapping_mul(0x01000193);
    }
    h
}

fn flags_tokens(flags: &[bool]) -> String {
    let parts: Vec<String> = flags.iter().map(|f| u8::from(*f).to_string()).collect();
    format!("R {}", parts.join(" "))
}

fn flags_row(flags: &[bool]) -> String {
    let mut b = Vec::new();
    for f in flags {
        b.push(u8::from(*f));
    }
    format!("R {} {}", flags.iter().filter(|x| **x).count(), fnv(&b))
}

/// Added-line view of the patch (diff '+' stripped).
fn added_lines(patch: &str) -> Vec<String> {
    patch
        .lines()
        .filter_map(|l| l.strip_prefix('+').map(str::to_string))
        .collect()
}

fn equ_val(lines: &[String], name: &str) -> Option<u32> {
    for l in lines {
        let t = l.trim();
        if let Some(rest) = t.strip_prefix(name) {
            let rest = rest.trim();
            if let Some(hex) = rest.strip_prefix("equ") {
                return u32::from_str_radix(hex.trim().trim_start_matches('$').split_whitespace().next().unwrap_or(""), 16).ok();
            }
        }
    }
    None
}

fn int_after_cmp_near(lines: &[String], anchor_needle: &str) -> Option<i64> {
    let at = lines.iter().position(|l| l.contains(anchor_needle))?;
    for i in (at.saturating_sub(6)..at).rev() {
        if let Some(pos) = lines[i].rfind("cmp") {
            let tok: String = lines[i][pos..].chars().skip_while(|c| *c != '#').skip(1).take_while(|c| c.is_ascii_digit()).collect();
            if !tok.is_empty() {
                if let Ok(v) = tok.parse() {
                    return Some(v);
                }
            }
        }
    }
    None
}

#[derive(Clone, Debug)]
struct PatchFacts {
    handoff_addr: u32,
    m0: u32,
    m1: u32,
    stage_order: Vec<u32>, // HANDOFF offsets in sta order within :read
    kernel_bound: i64,     // cmp #N before bcs :bad in PRC_BYE_UNIT
    cli_bound: i64,        // cmp #N after sbc #'1' in UNITARG
    cli_argc: i64,         // cmp #N in UNITARG header
    digit_base: u32,       // sbc #'1' = $31
    second_digit_checked: bool,
    jmp_target: String,
    hygiene_ok: bool,
    cxrom_guard_ok: bool,
    finish_default_cold: bool,
}

fn extract_patch(patch: &str) -> PatchFacts {
    let lines = added_lines(patch);
    let text = lines.join("\n");
    // staging order: sta HANDOFF.. lines after the :read label
    let read_at = lines.iter().position(|l| l.trim() == ":read").unwrap_or(0);
    let mut stage_order = Vec::new();
    for l in &lines[read_at..] {
        let t = l.trim();
        if let Some(rest) = t.strip_prefix("sta") {
            let operand = rest.trim();
            if operand == "HANDOFF" {
                stage_order.push(0);
            } else if operand == "HANDOFF+1" {
                stage_order.push(1);
            } else if operand == "HANDOFF+2" {
                stage_order.push(2);
            }
        }
        if t.starts_with("jmp") {
            break;
        }
    }
    let kernel_bound = int_after_cmp_near(&lines, "bcs   :bad").unwrap_or(-1);
    let unitarg_at = lines.iter().position(|l| l.trim().starts_with("UNITARG"));
    let cli_bound = int_after_cmp_near(&lines, "bcs   :usage").unwrap_or(-1);
    let cli_argc = unitarg_at
        .and_then(|at| lines[at..at + 4].iter().find_map(|l| {
            l.rfind("cmp").and_then(|pos| {
                let tok: String = l[pos..].chars().skip_while(|c| *c != '#').skip(1).take_while(|c| c.is_ascii_digit()).collect();
                tok.parse().ok()
            })
        }))
        .unwrap_or(-1);
    let digit_base = text
        .split("sbc").nth(1)
        .and_then(|r| r.trim().strip_prefix("#'").and_then(|r2| r2.chars().next()).map(|c| c as u32))
        .unwrap_or(0);
    let hygiene_ok = ["sei", "cld", "stz   BANKSEL", "stz   $C008", "stz   $C002", "stz   $C004", "stz   $C000", "bit   $C082"]
        .iter()
        .all(|n| text.contains(n));
    let cxrom_guard_ok = text.contains("bit   RDCXROM") && text.contains("bpl   :cxok") && text.contains("sta   SETSLOTCXROM");
    let jmp_target = lines
        .iter()
        .find(|l| l.trim().starts_with("jmp   $08"))
        .map(|l| l.trim().split_whitespace().nth(1).unwrap_or("").to_string())
        .unwrap_or_default();
    PatchFacts {
        handoff_addr: equ_val(&lines, "HANDOFF").unwrap_or(u32::MAX),
        m0: equ_val(&lines, "HANDOFF_0").unwrap_or(u32::MAX),
        m1: equ_val(&lines, "HANDOFF_1").unwrap_or(u32::MAX),
        stage_order,
        kernel_bound,
        cli_bound,
        cli_argc,
        digit_base,
        second_digit_checked: text.contains(";one digit only"),
        jmp_target,
        hygiene_ok,
        cxrom_guard_ok,
        finish_default_cold: text.contains("K_BYE_FINISH da    K_COLD"),
    }
}

fn patch_flags(f: &PatchFacts) -> [bool; 9] {
    [
        f.handoff_addr == 0x03E0 && f.m0 == 0x42 && f.m1 == 0x59,
        f.stage_order == vec![2, 0, 1],
        f.kernel_bound == 9,
        f.finish_default_cold && f.jmp_target == "$0801",
        f.hygiene_ok,
        f.cxrom_guard_ok,
        f.cli_bound == 8 && f.cli_argc == 3 && f.digit_base == 0x31,
        f.second_digit_checked,
        f.stage_order.len() == 3,
    ]
}

fn unit_flags(u: &str) -> [bool; 7] {
    let agree = u.contains("the handoff: handoff.h and the applied kernel module agree")
        && u.contains("BYE_HANDOFF_M0") && u.contains("HANDOFF_0");
    [
        agree,
        u.contains("end.group(1) == 'HALT_PC'") && u.contains("== 0x0801"),
        u.contains("bytes([0x42, 0x59, 1])"),
        u.contains("x.group(1) == '70'") && u.contains("int(p, 16) & 4"),
        u.contains("handoff(dump) == b'\\x00\\x00'"),
        u.contains("bi[10] == 7 and bi[11] == 2") && u.contains("st['rebooted'] == '0'"),
        u.contains("'S=2' in sc and 'T=2' in sc") && u.contains("bi[11] == 1"),
    ]
}

fn args_flags(a: &str) -> [bool; 4] {
    let invalid_cases = [
        "['bye', '-u', '9']", "['bye', '-u', '0']", "['bye', '-u', 'a']",
        "['bye', '-u', '12']", "['bye', '-u']", "['bye', '-u', '2', 'x']",
        "['bye', '-u', '2', '']", "['bye', '-U', '2']", "['bye', '-u', '-1']",
    ];
    [
        a.contains("for unit in (1, 8):") && a.contains("sys_bye_unit(['bye', '-u', str(unit)])") ,
        a.contains("sys_bye_unit(['bye']) == 0"),
        invalid_cases.iter().all(|c| a.contains(c)),
        a.contains("sys_exit_status(argv) == 2"),
    ]
}

fn hdr_flags(h: &str, f: &PatchFacts) -> [bool; 5] {
    let maxv: i64 = h
        .lines()
        .find_map(|l| l.split("BYE_HANDOFF_MAX").nth(1).and_then(|r| r.trim().split_whitespace().next()).and_then(|t| t.parse().ok()))
        .unwrap_or(-1);
    [
        h.contains("#define BYE_HANDOFF       0x03E0"),
        h.contains("#define BYE_HANDOFF_M0    0x42") && h.contains("#define BYE_HANDOFF_M1    0x59"),
        h.contains("#define BYE_HANDOFF_UNIT  0x03E2"),
        maxv == 8,
        maxv == f.kernel_bound - 1 && maxv == f.cli_bound,
    ]
}

/// Mirror of bye.s CLI parsing under extracted constants.
/// Returns (kind, unit): kind 0 = bare/path (SYS_BYE unit 0),
/// 1 = -u unit, 2 = usage error.
fn simulate_cli(f: &PatchFacts, argv: &[&str]) -> (i32, i32) {
    if argv.is_empty() {
        return (0, 0);
    }
    if argv[0] == "-u" {
        if argv.len() as i64 + 1 != f.cli_argc { // ARGC includes the program name
            return (2, 0);
        }
        let arg = argv[1].as_bytes();
        let d0 = arg.first().copied().unwrap_or(0) & 0x7F;
        let d = d0.wrapping_sub(f.digit_base as u8);
        if d0 < f.digit_base as u8 {
            return (2, 0);
        }
        if (d as i64) >= f.cli_bound {
            return (2, 0);
        }
        if f.second_digit_checked && arg.len() > 1 && (arg[1] & 0x7F) != 0 {
            return (2, 0);
        }
        (1, d as i32 + 1)
    } else {
        // path form (includes -U): unit 0
        (0, 0)
    }
}

/// Mirror of PRC_BYE_UNIT validation under the extracted bound.
fn simulate_kernel(f: &PatchFacts, parm: u8) -> i32 {
    if parm == 0 {
        0 // :plain -> ordinary reboot
    } else if (parm as i64) < f.kernel_bound {
        1 // chain
    } else {
        2 // ERR_INVAL
    }
}

const CLI_VARIANTS: [&[&str]; 8] = [
    &[],
    &["-u", "1"],
    &["-u", "8"],
    &["-u", "9"],
    &["-u", "0"],
    &["-u", "12"],
    &["-u"],
    &["path"],
];

fn cli_expected(idx: usize) -> (i32, i32) {
    match idx % 8 {
        0 => (0, 0),
        1 => (1, 1),
        2 => (1, 8),
        3 | 4 | 5 | 6 => (2, 0),
        _ => (0, 0),
    }
}

fn signature_for(inp: &BucInput, expected: &str, actual: &str) -> &'static str {
    let et: Vec<&str> = expected.split_whitespace().collect();
    let at: Vec<&str> = actual.split_whitespace().collect();
    match inp.kind {
        0 => {
            // tokens: [R, f0 constants, f1 order, f2 kernel-bound, f3 jmp/finish,
            //           f4 hygiene, f5 cxrom, f6 cli-consts, f7 second-digit, f8 count]
            if et.get(1) != at.get(1) {
                "buc:header-constants"
            } else if et.get(2) != at.get(2) {
                "buc:handoff-order"
            } else if et.get(3) != at.get(3) {
                "buc:kernel-bound"
            } else if et.get(4) != at.get(4) {
                "buc:jmp-finish"
            } else if et.get(5) != at.get(5) {
                "buc:hygiene"
            } else if et.get(6) != at.get(6) {
                "buc:cxrom-guard"
            } else if et.get(7) != at.get(7) {
                "buc:cli-consts"
            } else {
                "buc:cli-second-digit"
            }
        }
        1 => {
            if et.get(4) != at.get(4) || et.get(5) != at.get(5) {
                "buc:header-max"
            } else {
                "buc:header-constants"
            }
        }
        2 => "buc:checker-unit",
        3 => "buc:checker-args",
        4 => match inp.a {
            3 => "buc:cli-bound",
            5 => "buc:cli-second-digit",
            _ => "buc:cli-parse",
        },
        _ => "buc:kernel-sim",
    }
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct BucRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn run_case(case: &BucCase, mode: BucMut) -> Result<BucRun, String> {
    if !pins_ok() {
        return Ok(BucRun { passed: false, failure_signature: Some("buc:pin".into()), transcript_sha: String::new() });
    }
    let src = sources(mode)?;
    let f = extract_patch(&src.patch);
    let mut expected: Vec<String> = Vec::new();
    let mut actual: Vec<String> = Vec::new();
    for inp in &case.inputs {
        match inp.kind {
            0 => {
                expected.push(flags_tokens(&[true; 9]));
                actual.push(flags_tokens(&patch_flags(&f)));
            }
            1 => {
                expected.push(flags_tokens(&[true; 5]));
                actual.push(flags_tokens(&hdr_flags(&src.hdr, &f)));
            }
            2 => {
                expected.push(flags_row(&[true; 7]));
                actual.push(flags_row(&unit_flags(&src.unit_py)));
            }
            3 => {
                expected.push(flags_row(&[true; 4]));
                actual.push(flags_row(&args_flags(&src.args_py)));
            }
            4 => {
                let (ek, eu) = cli_expected(inp.a as usize);
                let (ak, au) = simulate_cli(&f, CLI_VARIANTS[(inp.a % 8) as usize]);
                expected.push(format!("R {ek} {eu}"));
                actual.push(format!("R {ak} {au}"));
            }
            _ => {
                let parm = inp.a;
                let spec_bound: i64 = 9;
                let exp = if parm == 0 { 0 } else if (parm as i64) < spec_bound { 1 } else { 2 };
                expected.push(format!("R {exp}"));
                actual.push(format!("R {}", simulate_kernel(&f, parm)));
            }
        }
    }
    let mut failure: Option<String> = None;
    for i in 0..expected.len() {
        if expected[i] != actual[i] {
            if std::env::var_os("A2_BUC_DEBUG").is_some() {
                eprintln!("BUC MISMATCH line {i}: expected {:?} actual {:?}", expected[i], actual[i]);
            }
            failure = Some(signature_for(&case.inputs[i.min(case.inputs.len() - 1)], &expected[i], &actual[i]).to_string());
            break;
        }
    }
    Ok(BucRun {
        passed: failure.is_none(),
        failure_signature: failure,
        transcript_sha: format!("{:x}", fnv(actual.join("\n").as_bytes())),
    })
}

pub fn run_buc(case: &BucCase, mode: BucMut) -> Result<BucRun, String> {
    run_case(case, mode)
}

pub fn run_buc_clean(case: &BucCase, _mutate: bool) -> Result<BucRun, String> {
    run_case(case, BucMut::Clean)
}

pub fn buc_witness_case() -> BucCase {
    let raw: &[(u8, u8, u8, u8, u8)] = &[
        (0, 0, 0, 0, 0),
        (4, 2, 0, 0, 0),
        (4, 3, 0, 0, 0),
        (4, 5, 0, 0, 0),
        (5, 8, 0, 0, 0),
        (5, 9, 0, 0, 0),
        (1, 0, 0, 0, 0),
        (2, 0, 0, 0, 0),
        (3, 0, 0, 0, 0),
        (4, 6, 0, 0, 0),
    ];
    BucCase {
        inputs: raw.iter().map(|&(kind, a, b, c, d)| BucInput { kind, a, b, c, d }).collect(),
    }
}

pub const BUC_MAX: usize = BUC_MAX_INPUTS;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = buc_witness_case();
        assert!(case.in_support());
        let r = run_buc(&case, BucMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = buc_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in BUC_MUTATIONS {
            let r = run_buc(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            sigs.insert(r.failure_signature.expect("signature"));
        }
        assert!(sigs.len() >= 8, "distinct signatures: {sigs:?}");
    }

    #[test]
    fn chainboot_tree_env_overrides_unit_tree() {
        let root = Path::new("/worktrees/a2-1436");
        // The dedicated A2_BYE_CHAINBOOT_TREE wins over the legacy
        // A2_BYE_UNIT_TREE name, which bye_unit_handoff still owns.
        let c = buc_candidate_trees(Some("/trees/chainboot"), Some("/trees/unit"), root);
        assert_eq!(c[0], std::path::PathBuf::from("/trees/chainboot"));
        assert_eq!(c[1], std::path::PathBuf::from("/trees/unit"));
        // Legacy-only setups keep working through the fallback.
        let c = buc_candidate_trees(None, Some("/trees/unit"), root);
        assert_eq!(c[0], std::path::PathBuf::from("/trees/unit"));
        // Neither variable set: sibling a2-1343, then the repo root.
        let c = buc_candidate_trees(None, None, root);
        assert_eq!(
            c,
            vec![
                std::path::PathBuf::from("/worktrees/a2-1343"),
                std::path::PathBuf::from("/worktrees/a2-1436")
            ]
        );
    }
}

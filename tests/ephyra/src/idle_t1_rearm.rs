//! ROCK Slice 51 `idle_t1_rearm` (A2-1309): pin the A2-1304
//! (`0e42236d`, read-only sibling `a2-1286`) 6522 T1 IRQ-race and
//! `IDLE_PROC` re-arm workaround HOST-side. MAME's a2bus
//! `set_irq_line` forwards the LAST slot transition instead of the
//! OR of slot IRQs, so a 6551 STATUS read clearing the SSC IRQ drops
//! a still-pending Mockingboard 6522 T1 request; the 6522 only
//! asserts on an `INT_ANY` transition, so `IFR6` stays set and the
//! tick dies. The 0036 patch makes the idle process reload the T1
//! latch when `IFR6` is pending (mode `TIMER_MODE_MB` only), which
//! clears `IFR6`, restarts the counter, and lets the next underflow
//! re-raise the line. The driver host-transcribes the `sim.c
//! --irq-race` bus model and the patch's idle check; independent
//! Rust models predict both. Sha-pinned sources checked separately.

use crate::case::{ItrCase, ItrInput, ITR_MAX_INPUTS};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::OnceLock;

const SIM_C_SHA: &str = "e9c37256d47763e10494113f85d520676ed27ac9eec7f1aa96727576d6086183";
const PATCH_SHA: &str = "d9535c480b9cf595891d634f2a534adafaa2714e2a3c0f3b1fba772a29d82dc8";
const PATCH_RELS: [&str; 2] = [
    "os/maux/direct/kernel/0036-A2-1304-idle-t1-rearm.patch",
    "os/maux/patches/direct/kernel/0036-A2-1304-idle-t1-rearm.patch",
];

/// Resolve the pinned A2-1304 tree (`$A2_IDLE_T1_TREE`, sibling
/// `a2-1286` default, then root) by the `sim.c` pin.
pub fn itr_tree() -> Result<PathBuf, String> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_IDLE_T1_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1286"));
    }
    cands.push(root);
    let mut tried = Vec::new();
    for p in cands {
        if crate::sha256::sha256_hex(&std::fs::read(p.join("os/maux/a2boot/test/sim.c")).unwrap_or_default()) == SIM_C_SHA {
            return Ok(p);
        }
        tried.push(p.display().to_string());
    }
    Err(format!("no pinned idle-t1 tree ({}); set A2_IDLE_T1_TREE", tried.join(", ")))
}

fn patch_bytes(tree: &Path) -> Vec<u8> {
    for rel in PATCH_RELS {
        let b = std::fs::read(tree.join(rel)).unwrap_or_default();
        if !b.is_empty() {
            return b;
        }
    }
    Vec::new()
}

/// Fail-closed source pins against the pinned A2-1304 bytes.
pub fn itr_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let sim = std::fs::read(tree.join("os/maux/a2boot/test/sim.c")).unwrap_or_default();
    let patch = patch_bytes(tree);
    let ss = String::from_utf8_lossy(&sim).into_owned();
    let ps = String::from_utf8_lossy(&patch).into_owned();
    vec![
        ("sim_c_sha", crate::sha256::sha256_hex(&sim) == SIM_C_SHA),
        ("patch_sha", crate::sha256::sha256_hex(&patch) == PATCH_SHA),
        ("sim_irq_race_flag", ss.contains("\"--irq-race\"")),
        ("sim_irq_trace_flag", ss.contains("\"--irq-trace\"")),
        ("sim_race_via_transition", ss.contains("irq_race_via = via_now") && ss.contains("irq_race_line = via_now")),
        ("sim_race_ssc_transition", ss.contains("irq_race_ssc = ssc_now") && ss.contains("irq_race_line = ssc_now")),
        ("sim_correct_or", ss.contains("(via_now || ssc_now)")),
        ("sim_via_pending", ss.contains("(via_ifr & via_ier & 0x40)")),
        ("sim_ssc_pending", ss.contains("rx_irq && !ssc_noirq")),
        ("patch_idle_proc", ps.contains("IDLE_PROC")),
        ("patch_main_bracket", ps.contains("sta   RAMRDMAIN") && ps.contains("sta   RAMRDAUX")),
        ("patch_mode_gate", ps.contains("lda   K_TIMER_MODE") && ps.contains("cmp   #TIMER_MODE_MB")),
        ("patch_ifr6_check", ps.contains("lda   $C40D") && ps.contains("and   #$40")),
        ("patch_t1_reload", ps.contains("sta   MB_T1CL") && ps.contains("sta   MB_T1CH")),
        ("patch_boot2_signature", ps.contains("viaier=C0") && ps.contains("viaifr=C0")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| itr_tree().map(|t| itr_pins(&t).iter().all(|(_, ok)| *ok)).unwrap_or(false))
}

/// One mutation of the host driver transcription (temp copy only).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum ItrMut {
    Clean,
    RaceOr,
    OrderSwap,
    CorrectRace,
    IdleModeGate,
    IdleBit,
    IdleNoClear,
    LatchSwap,
    IdleAlwaysClear,
    IdleIerGate,
    RecoverStuckVia,
    RecoverDeadRevives,
}

pub const ITR_MUTATIONS: [ItrMut; 11] = [
    ItrMut::RaceOr,
    ItrMut::OrderSwap,
    ItrMut::CorrectRace,
    ItrMut::IdleModeGate,
    ItrMut::IdleBit,
    ItrMut::IdleNoClear,
    ItrMut::LatchSwap,
    ItrMut::IdleAlwaysClear,
    ItrMut::IdleIerGate,
    ItrMut::RecoverStuckVia,
    ItrMut::RecoverDeadRevives,
];

impl ItrMut {
    fn tag(self) -> &'static str {
        match self {
            ItrMut::Clean => "clean",
            ItrMut::RaceOr => "race-or",
            ItrMut::OrderSwap => "order-swap",
            ItrMut::CorrectRace => "correct-race",
            ItrMut::IdleModeGate => "idle-mode-gate",
            ItrMut::IdleBit => "idle-bit",
            ItrMut::IdleNoClear => "idle-no-clear",
            ItrMut::LatchSwap => "latch-swap",
            ItrMut::IdleAlwaysClear => "idle-always-clear",
            ItrMut::IdleIerGate => "idle-ier-gate",
            ItrMut::RecoverStuckVia => "recover-stuck-via",
            ItrMut::RecoverDeadRevives => "recover-dead-revives",
        }
    }
    fn index(self) -> usize {
        match self {
            ItrMut::Clean => 0,
            ItrMut::RaceOr => 1,
            ItrMut::OrderSwap => 2,
            ItrMut::CorrectRace => 3,
            ItrMut::IdleModeGate => 4,
            ItrMut::IdleBit => 5,
            ItrMut::IdleNoClear => 6,
            ItrMut::LatchSwap => 7,
            ItrMut::IdleAlwaysClear => 8,
            ItrMut::IdleIerGate => 9,
            ItrMut::RecoverStuckVia => 10,
            ItrMut::RecoverDeadRevives => 11,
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

/// Host transcription of the sim.c --irq-race bus step, the 0036
/// IDLE_PROC check, and the combined drop/re-arm/next-underflow
/// recovery. Latch bytes are timer.s MB_T1_LO=$95 / MB_T1_HI=$42
/// (period $4295+2 in sim.c via_period terms, not modelled here).
/// Ops on stdin:
///   B <race> <via_prev> <via_now> <ssc_prev> <ssc_now> <line_prev>
///     -> R <line> <via_now> <ssc_now>
///   I <mode> <ifr> <ier> -> R <rearmed> <ifr_after> <lo> <hi>
///   E <mode> <pending> <dropped> <long_run>
///     -> R <delivered> <rearmed> <pending_after> <line>
const DRIVER_C: &str = r##"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define MB_T1_LO 0x95
#define MB_T1_HI 0x42
#define TIMER_MODE_MB 2
static void op_bus(int race, int via_prev, int via_now, int ssc_prev, int ssc_now, int line_prev){
    int line = line_prev;
    if (race) {
        if (via_now != via_prev) line = via_now;   /* itr-via-trans */
        if (ssc_now != ssc_prev) line = ssc_now;   /* itr-ssc-trans */
    } else {
        line = (via_now || ssc_now) ? 1 : 0;       /* itr-correct-or */
    }
    printf("R %d %d %d\n", line, via_now, ssc_now);
}
static void op_idle(int mode, int ifr, int ier){
    (void)ier;
    int rearmed = 0;
    int lo = 0, hi = 0;
    if (mode == TIMER_MODE_MB && (ifr & 0x40)) {   /* itr-idle-gate */
        rearmed = 1;
        ifr &= ~0x40;                              /* itr-idle-clear */
        lo = MB_T1_LO; hi = MB_T1_HI;              /* itr-latch-lo */
    } else {
        /* itr-preserve-slot */
    }
    printf("R %d %d %d %d\n", rearmed, ifr, lo, hi);
}
static void op_recover(int mode, int pending, int dropped, int long_run){
    int via = pending ? 1 : 0;
    int prev_via = via;
    int line = dropped ? 0 : via;
    int rearmed = 0;
    int delivered = 0;
    if (line) {
        delivered = 1; /* IRQ taken before idle code runs */
    } else {
        if (mode == TIMER_MODE_MB && pending) {
            rearmed = 1;
            pending = 0;
            via = 0;                               /* itr-rearm-drop */
        }
        if (via != prev_via) { line = via; prev_via = via; }
        if (long_run) {
            pending = 1;
            via = 1;
            if (via != prev_via) { line = via; prev_via = via; } /* itr-underflow-edge */
        }
        delivered = line ? 1 : 0;
    }
    printf("R %d %d %d %d\n", delivered, rearmed, pending, line);
}
int main(void){
    static char linebuf[4096];
    while (fgets(linebuf, sizeof linebuf, stdin)) {
        char op[8]={0};
        if (sscanf(linebuf, "%7s", op) != 1) continue;
        if (!strcmp(op,"B")) {
            int a=0,b=0,c=0,d=0,e=0,f=0;
            sscanf(linebuf, "%*s %d %d %d %d %d %d", &a,&b,&c,&d,&e,&f);
            op_bus(a,b,c,d,e,f);
        } else if (!strcmp(op,"I")) {
            int a=0,b=0,c=0; sscanf(linebuf, "%*s %d %d %d", &a,&b,&c); op_idle(a,b,c);
        } else if (!strcmp(op,"E")) {
            int a=0,b=0,c=0,d=0; sscanf(linebuf, "%*s %d %d %d %d", &a,&b,&c,&d); op_recover(a,b,c,d);
        }
        fflush(stdout);
    }
    return 0;
}
"##;

fn build_exe(mode: ItrMut) -> Result<PathBuf, String> {
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-itr-build-{}-{}", std::process::id(), mode.tag())));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let mut src = DRIVER_C.to_string();
    match mode {
        ItrMut::Clean => {}
        ItrMut::RaceOr => src = patch(&src, "if (ssc_now != ssc_prev) line = ssc_now;   /* itr-ssc-trans */",
            "if (ssc_now != ssc_prev) line = ssc_now; line = (via_now || ssc_now) ? 1 : 0; /* A2-1309 mutation */", "RaceOr")?,
        ItrMut::OrderSwap => {
            src = patch(&src, "if (via_now != via_prev) line = via_now;   /* itr-via-trans */\n        if (ssc_now != ssc_prev) line = ssc_now;   /* itr-ssc-trans */",
                "if (ssc_now != ssc_prev) line = ssc_now;\n        if (via_now != via_prev) line = via_now; /* A2-1309 mutation */", "OrderSwap")?;
        }
        ItrMut::CorrectRace => src = patch(&src, "line = (via_now || ssc_now) ? 1 : 0;       /* itr-correct-or */",
            "if (via_now != via_prev) line = via_now; if (ssc_now != ssc_prev) line = ssc_now; /* A2-1309 mutation */", "CorrectRace")?,
        ItrMut::IdleModeGate => src = patch(&src, "if (mode == TIMER_MODE_MB && (ifr & 0x40)) {   /* itr-idle-gate */",
            "if ((ifr & 0x40)) { /* A2-1309 mutation */", "IdleModeGate")?,
        ItrMut::IdleBit => src = patch(&src, "if (mode == TIMER_MODE_MB && (ifr & 0x40)) {   /* itr-idle-gate */",
            "if (mode == TIMER_MODE_MB && (ifr & 0x80)) { /* A2-1309 mutation */", "IdleBit")?,
        ItrMut::IdleNoClear => src = patch(&src, "ifr &= ~0x40;                              /* itr-idle-clear */",
            "/* A2-1309 mutation: IFR6 not cleared */", "IdleNoClear")?,
        ItrMut::LatchSwap => src = patch(&src, "lo = MB_T1_LO; hi = MB_T1_HI;              /* itr-latch-lo */",
            "lo = MB_T1_HI; hi = MB_T1_LO; /* A2-1309 mutation */", "LatchSwap")?,
        ItrMut::IdleAlwaysClear => src = patch(&src, "        /* itr-preserve-slot */",
            "        ifr &= ~0x40; /* A2-1309 mutation */", "IdleAlwaysClear")?,
        ItrMut::IdleIerGate => src = patch(&src, "(void)ier;",
            "if (!ier) { printf(\"R 0 %d 0 0\\n\", ifr); return; } /* A2-1309 mutation */", "IdleIerGate")?,
        ItrMut::RecoverStuckVia => src = patch(&src, "            via = 0;                               /* itr-rearm-drop */",
            "            /* A2-1309 mutation: VIA level stays asserted */", "RecoverStuckVia")?,
        ItrMut::RecoverDeadRevives => src = patch(&src, "if (via != prev_via) { line = via; prev_via = via; } /* itr-underflow-edge */",
            "line = via; prev_via = via; /* A2-1309 mutation */", "RecoverDeadRevives")?,
    }
    std::fs::write(dir.join("driver.c"), &src).map_err(|e| e.to_string())?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("itr_driver");
    let st = Command::new(&gcc)
        .args(["-std=gnu99", "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-unused-function", "-no-pie"])
        .arg(dir.join("driver.c"))
        .arg("-o").arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!("gcc idle_t1_rearm ({}) failed: {}", mode.tag(), String::from_utf8_lossy(&st.stderr)));
    }
    Ok(exe)
}

fn exe(mode: ItrMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; 12] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(),
    ];
    S[mode.index()].get_or_init(|| build_exe(mode)).as_ref().map_err(|e| e.clone())
}

// ---- independent Rust reference models (from the A2-1304 spec) ----

fn fnv(bytes: &[u8]) -> u32 {
    let mut h: u32 = 0x811c9dc5;
    for &b in bytes {
        h ^= b as u32;
        h = h.wrapping_mul(0x01000193);
    }
    h
}

/// (race, via_prev, via_now, ssc_prev, ssc_now, line_prev) per kind-0 variant.
pub const BUS_VARIANTS: [(u8, u8, u8, u8, u8, u8); 8] = [
    (1, 0, 1, 1, 0, 1),
    (1, 1, 0, 0, 1, 0),
    (1, 0, 1, 0, 0, 0),
    (1, 1, 1, 0, 0, 0),
    (0, 0, 1, 1, 0, 1),
    (0, 1, 1, 0, 0, 0),
    (1, 0, 0, 1, 1, 1),
    (1, 1, 0, 1, 0, 1),
];

fn bus_model(v: &(u8, u8, u8, u8, u8, u8)) -> String {
    let (race, via_prev, via_now, ssc_prev, ssc_now, line_prev) = *v;
    let line = if race == 1 {
        let mut l = line_prev;
        if via_now != via_prev {
            l = via_now;
        }
        if ssc_now != ssc_prev {
            l = ssc_now;
        }
        l
    } else if via_now == 1 || ssc_now == 1 {
        1
    } else {
        0
    };
    format!("R {line} {via_now} {ssc_now}")
}

/// (mode, ifr, ier) per kind-1 variant; patch checks mode+IFR6 only.
pub const IDLE_VARIANTS: [(u16, u16, u16); 8] = [
    (2, 0xC0, 1),
    (2, 0x80, 1),
    (2, 0x40, 1),
    (1, 0xC0, 1),
    (0, 0xC0, 1),
    (2, 0xFF, 1),
    (2, 0xC0, 0),
    (3, 0x40, 1),
];

fn idle_model(v: &(u16, u16, u16)) -> String {
    let (mode, ifr, _ier) = *v;
    if mode == 2 && ifr & 0x40 != 0 {
        format!("R 1 {} 149 66", ifr & !0x40u16)
    } else {
        format!("R 0 {ifr} 0 0")
    }
}

/// (mode, pending, dropped, long_run) per kind-2 variant.
pub const RECOVER_VARIANTS: [(u8, u8, u8, u8); 8] = [
    (2, 1, 1, 1),
    (1, 1, 1, 1),
    (2, 1, 1, 0),
    (2, 0, 0, 1),
    (2, 1, 0, 1),
    (2, 0, 0, 0),
    (0, 1, 1, 1),
    (2, 1, 0, 0),
];

fn recover_model(v: &(u8, u8, u8, u8)) -> String {
    let (mode, pending0, dropped, long_run) = *v;
    let mut pending = pending0;
    let mut via = pending0;
    let mut prev_via = via;
    let line0 = if dropped == 1 { 0 } else { via };
    let mut rearmed = 0u8;
    let mut line = line0;
    if line0 == 1 {
        return format!("R 1 0 {pending} {line}");
    }
    if mode == 2 && pending == 1 {
        rearmed = 1;
        pending = 0;
        via = 0;
    }
    if via != prev_via {
        line = via;
        prev_via = via;
    }
    if long_run == 1 {
        pending = 1;
        via = 1;
        if via != prev_via {
            line = via;
            prev_via = via;
        }
    }
    format!("R {} {rearmed} {pending} {line}", u8::from(line == 1))
}

fn tok(s: &str, i: usize) -> &str {
    s.split_whitespace().nth(i).unwrap_or("")
}

fn signature_for(inp: &ItrInput, expected: &str, actual: &str) -> &'static str {
    match inp.kind {
        0 => match inp.a {
            0 => "itr:race-drop",
            1 => "itr:last-writer",
            4 | 5 => "itr:correct-bus",
            _ => "itr:race-level",
        },
        1 => {
            let (mode, _ifr, _ier) = IDLE_VARIANTS[(inp.a % 8) as usize];
            if inp.a == 6 {
                "itr:idle-ier"
            } else if tok(actual, 1) != tok(expected, 1) {
                if mode != 2 {
                    "itr:idle-mode"
                } else {
                    "itr:idle-bit"
                }
            } else if tok(actual, 2) != tok(expected, 2) {
                if tok(expected, 1) == "0" {
                    "itr:idle-preserve"
                } else {
                    "itr:rearm-clear"
                }
            } else {
                "itr:latch-bytes"
            }
        }
        _ => match inp.a {
            1 | 6 => "itr:dead-stays-dead",
            2 => "itr:recover-delay",
            _ => "itr:recover-tick",
        },
    }
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct ItrRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn run_case(case: &ItrCase, mode: ItrMut) -> Result<ItrRun, String> {
    if !pins_ok() {
        return Ok(ItrRun { passed: false, failure_signature: Some("itr:pin".into()), transcript_sha: String::new() });
    }
    let exe_path = exe(mode)?;
    let mut input = String::new();
    let mut expected: Vec<String> = Vec::new();
    for inp in &case.inputs {
        match inp.kind {
            0 => {
                let v = BUS_VARIANTS[(inp.a % 8) as usize];
                input.push_str(&format!("B {} {} {} {} {} {}\n", v.0, v.1, v.2, v.3, v.4, v.5));
                expected.push(bus_model(&v));
            }
            1 => {
                let v = IDLE_VARIANTS[(inp.a % 8) as usize];
                input.push_str(&format!("I {} {} {}\n", v.0, v.1, v.2));
                expected.push(idle_model(&v));
            }
            _ => {
                let v = RECOVER_VARIANTS[(inp.a % 8) as usize];
                input.push_str(&format!("E {} {} {} {}\n", v.0, v.1, v.2, v.3));
                expected.push(recover_model(&v));
            }
        }
    }
    static CTR: AtomicU64 = AtomicU64::new(0);
    let sp = std::process::id() as u64 * 1_000_000 + CTR.fetch_add(1, Ordering::Relaxed);
    let in_path = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-itr-{sp}.in")));
    std::fs::write(&in_path, &input).map_err(|e| e.to_string())?;
    let fin = std::fs::File::open(&in_path).map_err(|e| e.to_string())?;
    let out = Command::new(exe_path).stdin(Stdio::from(fin)).output().map_err(|e| format!("spawn driver: {e}"))?;
    let _ = std::fs::remove_file(&in_path);
    if !out.status.success() {
        return Ok(ItrRun { passed: false, failure_signature: Some("itr:driver_crash".into()), transcript_sha: String::new() });
    }
    let stdout = String::from_utf8_lossy(&out.stdout);
    let actual: Vec<&str> = stdout.lines().collect();
    let mut failure: Option<String> = None;
    for i in 0..expected.len().max(actual.len()) {
        let e = expected.get(i).map(|s| s.as_str()).unwrap_or("");
        let a = actual.get(i).copied().unwrap_or("");
        if e != a {
            if std::env::var_os("A2_ITR_DEBUG").is_some() {
                let inp_txt = input.lines().nth(i).unwrap_or("");
                eprintln!("ITR MISMATCH line {i} ({inp_txt}): expected {e:?} actual {a:?}");
            }
            let inp = &case.inputs[i.min(case.inputs.len().saturating_sub(1))];
            failure = Some(signature_for(inp, e, a).to_string());
            break;
        }
    }
    let sha = format!("{:x}", fnv(stdout.as_bytes()));
    if failure.is_none() && actual.len() != expected.len() {
        failure = Some("itr:race-level".into());
    }
    Ok(ItrRun { passed: failure.is_none(), failure_signature: failure, transcript_sha: sha })
}

pub fn run_itr(case: &ItrCase, mode: ItrMut) -> Result<ItrRun, String> {
    run_case(case, mode)
}

pub fn run_itr_clean(case: &ItrCase, _mutate: bool) -> Result<ItrRun, String> {
    run_case(case, ItrMut::Clean)
}

pub fn itr_witness_case() -> ItrCase {
    let raw: &[(u8, u8, u8, u8, u8)] = &[
        (0, 1, 0, 0, 0),
        (0, 0, 0, 0, 0),
        (0, 4, 0, 0, 0),
        (0, 2, 0, 0, 0),
        (1, 0, 0, 0, 0),
        (1, 1, 0, 0, 0),
        (1, 3, 0, 0, 0),
        (1, 6, 0, 0, 0),
        (1, 2, 0, 0, 0),
        (2, 0, 0, 0, 0),
        (2, 1, 0, 0, 0),
        (2, 2, 0, 0, 0),
        (2, 3, 0, 0, 0),
    ];
    ItrCase {
        inputs: raw.iter().map(|&(kind, a, b, c, d)| ItrInput { kind, a, b, c, d }).collect(),
    }
}

pub const ITR_MAX: usize = ITR_MAX_INPUTS;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = itr_witness_case();
        assert!(case.in_support());
        let r = run_itr(&case, ItrMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = itr_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in ITR_MUTATIONS {
            let r = run_itr(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            sigs.insert(r.failure_signature.expect("signature"));
        }
        assert!(sigs.len() >= 8, "distinct signatures: {sigs:?}");
    }
}


//! ROCK Slice 54 `ssc_hold_tx_dirty` (A2-1316): pin the A2-1303
//! (`34004495`, read-only sibling `a2-1303`)
//! `0037-A2-1303-ssc-hold-tx-dirty.patch` HOST-side. Before 0037,
//! `SER_HOLD` ran the A2-1290 enable-$09/drain/hold-$01 dance on
//! every hold, so in idle mode a sending peer dribbled bytes into
//! the drain at every tick/syscall door and the 32-byte blocking
//! read overran. 0037 tracks one flat-state byte, `SER_TXDIRTY`
//! (a DATA byte written, TDRE not yet seen): `SER_TXBYTE` sets it,
//! `SER_TXWAIT` clears it when the register empties, and
//! `SER_HOLD` runs the dance only while it is set -- a clean hold
//! is a bare `$01`, leaving the idle window untouched. The driver
//! host-transcribes the patched `SER_HOLD`/`SER_TXBYTE`/
//! `SER_TXWAIT`/`SER_GATE` logic from the sha-pinned patch and
//! the applied `build/direct/maux/src/kernel/ser.s`; independent
//! Rust models predict it.

use crate::case::{ShtCase, ShtInput, SHT_MAX_INPUTS};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::OnceLock;

const PATCH_SHA: &str = "2b21015a75f55e5ba54535af796240d4428dcea010427f405df65839a4ebf3ba";
const APPLIED_SER_SHA: &str = "96569cd28297774a945742837c7f2f4fd6294f490170062aa8988c1e66be36d5";
const PATCH_REL: &str = "os/maux/direct/kernel/0037-A2-1303-ssc-hold-tx-dirty.patch";
const APPLIED_SER_REL: &str = "build/direct/maux/src/kernel/ser.s";

pub const SHT_REV: &str = "340044955f3dc1edb4376cc8a78495ee2980c10d";
pub const SHT_PATCH35_SHA: &str = "2100fea8b80d81f55dcaaa79dabea8a82cf5ef5e7897f64f62cfb5cb5618dd5d";
pub const SHT_PATCH11_SHA: &str = "a36cfad775984e94aeca520ef465d54361556054ec7e6cde5cc837a245ec8e44";
const PATCH35_REL: &str = "os/maux/direct/kernel/0035-A2-1290-ssc-hold-bounded-drain.patch";
const PATCH11_REL: &str = "os/maux/direct/kernel/0011-ssc.patch";

fn sht_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: PATCH_REL, sha: PATCH_SHA },
        PinFile { rel: PATCH35_REL, sha: SHT_PATCH35_SHA },
        PinFile { rel: PATCH11_REL, sha: SHT_PATCH11_SHA },
    ]
}

/// Resolve the pinned A2-1303 tree (`$A2_SSC_HOLD_TREE`, sibling
/// `a2-1303`, then root), falling back to pin_tree git-object
/// materialization at `SHT_REV` (A2-1545). The applied `ser.s` is
/// a build artifact (not in git); `sht_pins` derives its text view
/// from the pinned patches when it is absent.
pub fn sht_tree() -> Result<PathBuf, String> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_SSC_HOLD_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1303"));
    }
    cands.push(root);
    crate::pin_tree::resolve_pinned_tree(&cands, SHT_REV, &sht_files())
}

/// Patch-of-a-patch view: added/context lines with one leading
/// diff marker stripped (never recursive-strip).
fn stripped_patch_view(text: &str) -> String {
    let mut out = String::new();
    for l in text.lines() {
        if l.starts_with('+') && !l.starts_with("+++") {
            out.push_str(&l[1..]);
            out.push('\n');
        } else if l.starts_with(' ') {
            out.push_str(&l[1..]);
            out.push('\n');
        }
    }
    out
}

/// Fail-closed source pins against the pinned A2-1303 bytes.
pub fn sht_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let patch = std::fs::read(tree.join(PATCH_REL)).unwrap_or_default();
    let ser = std::fs::read(tree.join(APPLIED_SER_REL)).unwrap_or_default();
    let ps = String::from_utf8_lossy(&patch).into_owned();
    // Applied ser.s is a build artifact: present (and SHA-pinned) in
    // sibling/root trees; absent in git-materialized trees, where the
    // ser text view is derived from the pinned 0037/0035/0011 patches.
    let ss = if ser.is_empty() {
        let rd = |rel: &str| String::from_utf8_lossy(&std::fs::read(tree.join(rel)).unwrap_or_default()).into_owned();
        format!("{}{}{}", stripped_patch_view(&ps), stripped_patch_view(&rd(PATCH35_REL)), stripped_patch_view(&rd(PATCH11_REL)))
    } else {
        String::from_utf8_lossy(&ser).into_owned()
    };
    vec![
        ("patch_sha", crate::sha256::sha256_hex(&patch) == PATCH_SHA),
        ("applied_ser_sha", (ser.is_empty() && crate::sha256::sha256_hex(&patch) == PATCH_SHA) || crate::sha256::sha256_hex(&ser) == APPLIED_SER_SHA),
        ("patch_subject", ps.contains("hold the line only for a byte actually in")),
        ("patch_dirty_gate", ps.contains("lda   SER_TXDIRTY") && ps.contains("beq   :stop")),
        ("patch_txbyte_set", ps.contains("sta   SER_TXDIRTY")),
        ("patch_txwait_clear", ps.contains("stz   SER_TXDIRTY")),
        ("patch_clean_clear", ps.contains("+:clean      stz   SER_TXDIRTY") || ps.contains(":clean      stz   SER_TXDIRTY")),
        ("patch_state_byte", ps.contains("SER_TXDIRTY ds    1")),
        ("ser_dirty_gate", ss.contains("lda   SER_TXDIRTY")),
        ("ser_txbyte_set", ss.contains("sta   SER_TXDIRTY      ;  until TDRE comes back")),
        ("ser_txwait_clear", ss.contains("stz   SER_TXDIRTY      ;A2-1303: the register is empty")),
        ("ser_clean_clear", ss.contains(":clean      stz   SER_TXDIRTY")),
        ("ser_cmd_on", ss.contains("SER_CMD_ON  equ   $09")),
        ("ser_cmd_off", ss.contains("SER_CMD_OFF equ   $01")),
        ("ser_span_bound", ss.contains("lda   #64") && ss.contains("sta   SER_SPANS")),
        ("ser_held_stop", ss.contains("sta   SER_HELD") && ss.contains("lda   #SER_CMD_OFF")),
        ("ser_state_byte", ss.contains("SER_TXDIRTY ds    1")),
        ("ser_gate_net", ss.contains("SER_GATE    lda   NET_ON")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| sht_tree().map(|t| sht_pins(&t).iter().all(|(_, ok)| *ok)).unwrap_or(false))
}

/// One mutation of the host driver transcription (temp copy only).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum ShtMut {
    Clean,
    CleanOpensLine,
    DirtySkipsDrain,
    TxbyteNoSet,
    TxwaitNoClear,
    HoldNoCleanClear,
    SpanWrong,
    GateIgnoresNet,
    HeldNotSet,
    CmdOffWrong,
    TxbyteHeldNoCmd,
}

pub const SHT_MUTATIONS: [ShtMut; 10] = [
    ShtMut::CleanOpensLine,
    ShtMut::DirtySkipsDrain,
    ShtMut::TxbyteNoSet,
    ShtMut::TxwaitNoClear,
    ShtMut::HoldNoCleanClear,
    ShtMut::SpanWrong,
    ShtMut::GateIgnoresNet,
    ShtMut::HeldNotSet,
    ShtMut::CmdOffWrong,
    ShtMut::TxbyteHeldNoCmd,
];

impl ShtMut {
    fn tag(self) -> &'static str {
        match self {
            ShtMut::Clean => "clean",
            ShtMut::CleanOpensLine => "clean-opens-line",
            ShtMut::DirtySkipsDrain => "dirty-skips-drain",
            ShtMut::TxbyteNoSet => "txbyte-no-set",
            ShtMut::TxwaitNoClear => "txwait-no-clear",
            ShtMut::HoldNoCleanClear => "hold-no-clean-clear",
            ShtMut::SpanWrong => "span-wrong",
            ShtMut::GateIgnoresNet => "gate-ignores-net",
            ShtMut::HeldNotSet => "held-not-set",
            ShtMut::CmdOffWrong => "cmd-off-wrong",
            ShtMut::TxbyteHeldNoCmd => "txbyte-held-no-cmd",
        }
    }
    fn index(self) -> usize {
        match self {
            ShtMut::Clean => 0,
            ShtMut::CleanOpensLine => 1,
            ShtMut::DirtySkipsDrain => 2,
            ShtMut::TxbyteNoSet => 3,
            ShtMut::TxwaitNoClear => 4,
            ShtMut::HoldNoCleanClear => 5,
            ShtMut::SpanWrong => 6,
            ShtMut::GateIgnoresNet => 7,
            ShtMut::HeldNotSet => 8,
            ShtMut::CmdOffWrong => 9,
            ShtMut::TxbyteHeldNoCmd => 10,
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

/// Host transcription of the patched ser.s hold/tx logic. Delay
/// codes: 0 = TDRE at first sample, 1 = after 1 more sample,
/// 3 = after 3 more, 99 = TDRE never (64-span bound expires and
/// falls through :clean like the asm). Ops on stdin:
///   H <dirty> <delay> -> R <opened09> <samples> <drained>
///                          <dirty_after> <held> <cmd_final>
///   T <prior_dirty> <held> <more> -> R <cmd09> <dirty_after> <waits>
///   G <net> <dirty> <held> <delay> -> R <opened09> <held_after>
///                          <dirty_after> <samples>
const DRIVER_C: &str = r##"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CMD_ON 9
#define CMD_OFF 1
#define SPANS 64
static void hold_core(int dirty, int delay, int *opened, int *samples, int *drained, int *dirty_after){
    *opened = 0; *samples = 0; *drained = 0; *dirty_after = dirty;
    if (!dirty) return;                    /* sht-clean-bare */
    *opened = 1;                           /* sht-open-line */
    if (delay >= 99) {
        *samples = SPANS;                  /* sht-span-wrong */
    } else {
        *samples = delay + 1;
        *drained = 1;
    }
    *dirty_after = 0;                      /* sht-clean-clear */
}
static void op_hold(int dirty, int delay){
    int opened, samples, drained, da;
    hold_core(dirty, delay, &opened, &samples, &drained, &da);
    int held = 1;                          /* sht-held-set */
    int cmd = CMD_OFF;                     /* sht-cmd-off */
    printf("R %d %d %d %d %d %d\n", opened, samples, drained, da, held, cmd);
}
static void op_txbyte(int prior, int held, int more){
    (void)prior; /* SER_TXWAIT at entry clears any prior dirty */
    int cmd09 = held ? 1 : 0;              /* sht-held-cmd */
    int waits = 1;
    int dirty = 1;                         /* sht-txbyte-set */
    if (!more) {
        waits = 2;
        dirty = 0;                         /* sht-txwait-clear */
    }
    printf("R %d %d %d\n", cmd09, dirty, waits);
}
static void op_gate(int net, int dirty, int held, int delay){
    if (!net) {                            /* sht-gate-net */
        printf("R 0 %d %d 0\n", held, dirty);
        return;
    }
    int opened, samples, drained, da;
    hold_core(dirty, delay, &opened, &samples, &drained, &da);
    printf("R %d 1 %d %d\n", opened, da, samples);
}
int main(void){
    static char linebuf[4096];
    while (fgets(linebuf, sizeof linebuf, stdin)) {
        char op[8]={0};
        if (sscanf(linebuf, "%7s", op) != 1) continue;
        if (!strcmp(op,"H")) {
            int a=0,b=0; sscanf(linebuf, "%*s %d %d", &a,&b); op_hold(a,b);
        } else if (!strcmp(op,"T")) {
            int a=0,b=0,c=0; sscanf(linebuf, "%*s %d %d %d", &a,&b,&c); op_txbyte(a,b,c);
        } else if (!strcmp(op,"G")) {
            int a=0,b=0,c=0,d=0; sscanf(linebuf, "%*s %d %d %d %d", &a,&b,&c,&d); op_gate(a,b,c,d);
        }
        fflush(stdout);
    }
    return 0;
}
"##;

fn build_exe(mode: ShtMut) -> Result<PathBuf, String> {
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-sht-build-{}-{}", std::process::id(), mode.tag())));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let mut src = DRIVER_C.to_string();
    match mode {
        ShtMut::Clean => {}
        ShtMut::CleanOpensLine => src = patch(&src, "    if (!dirty) return;                    /* sht-clean-bare */",
            "    if (!dirty) { *opened = 1; *samples = 1; *drained = 1; return; } /* A2-1316 mutation */", "CleanOpensLine")?,
        ShtMut::DirtySkipsDrain => src = patch(&src, "    *opened = 1;                           /* sht-open-line */",
            "    return; /* A2-1316 mutation: dirty hold skips the dance */", "DirtySkipsDrain")?,
        ShtMut::TxbyteNoSet => src = patch(&src, "    int dirty = 1;                         /* sht-txbyte-set */",
            "    int dirty = 0; /* A2-1316 mutation */", "TxbyteNoSet")?,
        ShtMut::TxwaitNoClear => src = patch(&src, "        dirty = 0;                         /* sht-txwait-clear */",
            "        /* A2-1316 mutation: final TXWAIT does not clear */", "TxwaitNoClear")?,
        ShtMut::HoldNoCleanClear => src = patch(&src, "    *dirty_after = 0;                      /* sht-clean-clear */",
            "    /* A2-1316 mutation: :clean does not clear */", "HoldNoCleanClear")?,
        ShtMut::SpanWrong => src = patch(&src, "        *samples = SPANS;                  /* sht-span-wrong */",
            "        *samples = 1; *drained = 1; /* A2-1316 mutation */", "SpanWrong")?,
        ShtMut::GateIgnoresNet => src = patch(&src, "    if (!net) {                            /* sht-gate-net */",
            "    if (0) { /* A2-1316 mutation */", "GateIgnoresNet")?,
        ShtMut::HeldNotSet => src = patch(&src, "    int held = 1;                          /* sht-held-set */",
            "    int held = 0; /* A2-1316 mutation */", "HeldNotSet")?,
        ShtMut::CmdOffWrong => src = patch(&src, "    int cmd = CMD_OFF;                     /* sht-cmd-off */",
            "    int cmd = CMD_ON; /* A2-1316 mutation */", "CmdOffWrong")?,
        ShtMut::TxbyteHeldNoCmd => src = patch(&src, "    int cmd09 = held ? 1 : 0;              /* sht-held-cmd */",
            "    int cmd09 = 0; /* A2-1316 mutation */", "TxbyteHeldNoCmd")?,
    }
    std::fs::write(dir.join("driver.c"), &src).map_err(|e| e.to_string())?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("sht_driver");
    let st = Command::new(&gcc)
        .args(["-std=gnu99", "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-unused-function", "-no-pie"])
        .arg(dir.join("driver.c"))
        .arg("-o").arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!("gcc ssc_hold_tx_dirty ({}) failed: {}", mode.tag(), String::from_utf8_lossy(&st.stderr)));
    }
    Ok(exe)
}

fn exe(mode: ShtMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; 11] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(),
    ];
    S[mode.index()].get_or_init(|| build_exe(mode)).as_ref().map_err(|e| e.clone())
}

// ---- independent Rust reference models (from the 0037 spec) ----

fn fnv(bytes: &[u8]) -> u32 {
    let mut h: u32 = 0x811c9dc5;
    for &b in bytes {
        h ^= b as u32;
        h = h.wrapping_mul(0x01000193);
    }
    h
}

/// (dirty, delay) per kind-0 variant; delay 99 = TDRE never.
pub const HOLD_VARIANTS: [(u8, u16); 8] = [
    (0, 0),
    (1, 0),
    (1, 3),
    (1, 99),
    (0, 3),
    (0, 99),
    (1, 1),
    (0, 1),
];

fn hold_model(v: &(u8, u16)) -> String {
    let (dirty, delay) = *v;
    if dirty == 0 {
        "R 0 0 0 0 1 1".into()
    } else if delay >= 99 {
        "R 1 64 0 0 1 1".into()
    } else {
        format!("R 1 {} 1 0 1 1", delay as u16 + 1)
    }
}

/// (prior_dirty, held, more_bytes) per kind-1 variant.
pub const TX_VARIANTS: [(u8, u8, u8); 8] = [
    (0, 0, 1),
    (1, 0, 1),
    (0, 1, 1),
    (0, 0, 0),
    (1, 1, 0),
    (0, 1, 0),
    (1, 1, 1),
    (1, 0, 0),
];

fn tx_model(v: &(u8, u8, u8)) -> String {
    let (_prior, held, more) = *v;
    let cmd09 = u8::from(held == 1);
    if more == 1 {
        format!("R {cmd09} 1 1")
    } else {
        format!("R {cmd09} 0 2")
    }
}

/// (net_on, dirty, held, delay) per kind-2 variant.
pub const GATE_VARIANTS: [(u8, u8, u8, u16); 8] = [
    (0, 1, 1, 0),
    (0, 0, 0, 0),
    (1, 0, 0, 0),
    (1, 1, 0, 0),
    (1, 1, 1, 99),
    (0, 1, 0, 0),
    (1, 0, 1, 0),
    (1, 1, 0, 1),
];

fn gate_model(v: &(u8, u8, u8, u16)) -> String {
    let (net, dirty, held, delay) = *v;
    if net == 0 {
        format!("R 0 {held} {dirty} 0")
    } else if dirty == 0 {
        "R 0 1 0 0".into()
    } else if delay >= 99 {
        "R 1 1 0 64".into()
    } else {
        format!("R 1 1 0 {}", delay + 1)
    }
}

fn tok(s: &str, i: usize) -> &str {
    s.split_whitespace().nth(i).unwrap_or("")
}

fn signature_for(inp: &ShtInput, expected: &str, actual: &str) -> &'static str {
    match inp.kind {
        0 => {
            let (dirty, _delay) = HOLD_VARIANTS[(inp.a % 8) as usize];
            if tok(expected, 2) == "64" && tok(actual, 2) != "64" {
                "sht:span-bound"
            } else if dirty == 0 && tok(actual, 1) != tok(expected, 1) {
                "sht:clean-open"
            } else if dirty == 1 && tok(expected, 3) == "1" && tok(actual, 1) == "0" {
                "sht:dirty-drain"
            } else if tok(actual, 4) != tok(expected, 4) {
                "sht:clean-clear"
            } else if tok(actual, 5) != tok(expected, 5) {
                "sht:held-set"
            } else if tok(actual, 6) != tok(expected, 6) {
                "sht:cmd-off"
            } else {
                "sht:clean-open"
            }
        }
        1 => {
            if tok(actual, 1) != tok(expected, 1) && tok(actual, 2) == tok(expected, 2) {
                "sht:txbyte-cmd"
            } else if tok(expected, 2) == "1" {
                "sht:txbyte-set"
            } else {
                "sht:txwait-clear"
            }
        }
        _ => {
            let (net, _d, _h, _dl) = GATE_VARIANTS[(inp.a % 8) as usize];
            if net == 0 {
                "sht:gate-net"
            } else {
                "sht:gate-hold"
            }
        }
    }
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct ShtRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn run_case(case: &ShtCase, mode: ShtMut) -> Result<ShtRun, String> {
    if !pins_ok() {
        return Ok(ShtRun { passed: false, failure_signature: Some("sht:pin".into()), transcript_sha: String::new() });
    }
    let exe_path = exe(mode)?;
    let mut input = String::new();
    let mut expected: Vec<String> = Vec::new();
    for inp in &case.inputs {
        match inp.kind {
            0 => {
                let v = HOLD_VARIANTS[(inp.a % 8) as usize];
                input.push_str(&format!("H {} {}\n", v.0, v.1));
                expected.push(hold_model(&v));
            }
            1 => {
                let v = TX_VARIANTS[(inp.a % 8) as usize];
                input.push_str(&format!("T {} {} {}\n", v.0, v.1, v.2));
                expected.push(tx_model(&v));
            }
            _ => {
                let v = GATE_VARIANTS[(inp.a % 8) as usize];
                input.push_str(&format!("G {} {} {} {}\n", v.0, v.1, v.2, v.3));
                expected.push(gate_model(&v));
            }
        }
    }
    static CTR: AtomicU64 = AtomicU64::new(0);
    let sp = std::process::id() as u64 * 1_000_000 + CTR.fetch_add(1, Ordering::Relaxed);
    let in_path = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-sht-{sp}.in")));
    std::fs::write(&in_path, &input).map_err(|e| e.to_string())?;
    let fin = std::fs::File::open(&in_path).map_err(|e| e.to_string())?;
    let out = Command::new(exe_path).stdin(Stdio::from(fin)).output().map_err(|e| format!("spawn driver: {e}"))?;
    let _ = std::fs::remove_file(&in_path);
    if !out.status.success() {
        return Ok(ShtRun { passed: false, failure_signature: Some("sht:driver_crash".into()), transcript_sha: String::new() });
    }
    let stdout = String::from_utf8_lossy(&out.stdout);
    let actual: Vec<&str> = stdout.lines().collect();
    let mut failure: Option<String> = None;
    for i in 0..expected.len().max(actual.len()) {
        let e = expected.get(i).map(|s| s.as_str()).unwrap_or("");
        let a = actual.get(i).copied().unwrap_or("");
        if e != a {
            if std::env::var_os("A2_SHT_DEBUG").is_some() {
                let inp_txt = input.lines().nth(i).unwrap_or("");
                eprintln!("SHT MISMATCH line {i} ({inp_txt}): expected {e:?} actual {a:?}");
            }
            let inp = &case.inputs[i.min(case.inputs.len().saturating_sub(1))];
            failure = Some(signature_for(inp, e, a).to_string());
            break;
        }
    }
    let sha = format!("{:x}", fnv(stdout.as_bytes()));
    if failure.is_none() && actual.len() != expected.len() {
        failure = Some("sht:clean-open".into());
    }
    Ok(ShtRun { passed: failure.is_none(), failure_signature: failure, transcript_sha: sha })
}

pub fn run_sht(case: &ShtCase, mode: ShtMut) -> Result<ShtRun, String> {
    run_case(case, mode)
}

pub fn run_sht_clean(case: &ShtCase, _mutate: bool) -> Result<ShtRun, String> {
    run_case(case, ShtMut::Clean)
}

pub fn sht_witness_case() -> ShtCase {
    let raw: &[(u8, u8, u8, u8, u8)] = &[
        (0, 0, 0, 0, 0),
        (0, 1, 0, 0, 0),
        (1, 0, 0, 0, 0),
        (1, 2, 0, 0, 0),
        (1, 3, 0, 0, 0),
        (0, 3, 0, 0, 0),
        (2, 0, 0, 0, 0),
        (2, 3, 0, 0, 0),
        (0, 2, 0, 0, 0),
        (1, 4, 0, 0, 0),
        (2, 5, 0, 0, 0),
        (0, 4, 0, 0, 0),
    ];
    ShtCase {
        inputs: raw.iter().map(|&(kind, a, b, c, d)| ShtInput { kind, a, b, c, d }).collect(),
    }
}

pub const SHT_MAX: usize = SHT_MAX_INPUTS;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = sht_witness_case();
        assert!(case.in_support());
        let r = run_sht(&case, ShtMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = sht_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in SHT_MUTATIONS {
            let r = run_sht(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            sigs.insert(r.failure_signature.expect("signature"));
        }
        assert!(sigs.len() >= 8, "distinct signatures: {sigs:?}");
    }
}


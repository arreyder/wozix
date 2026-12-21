//! ROCK Slice 40 `getty_ssc_irq` (A2-1271): the A2-1252 SSC ownership and
//! 6551 interrupt-mode contracts, differential against an independent Rust
//! reference model and the read-only `a2-1263` tree.
//!
//! Four contracts, one harness:
//!
//! * **`ssc_net_holder()`** (`ssc_slot.h`): ownership of the line is a live
//!   `netd`/`pppnetd` process found by a pgrep-style `SYS_PSTAT` scan. The
//!   function is **extracted verbatim** from the pinned header at build time
//!   (brace-matched, anchored, hash-guarded) and run over a scripted process
//!   table with the real `pg_name()`; the self pid is skipped and an UNUSED
//!   slot or an unreadable command never matches. The 6551 RX-IRQ bit is not
//!   an owner: the kernel ttyS0 driver sets it on a free line.
//! * **`getty.c` main line**: the argument loop, the 7-bit floor, the slot
//!   resolution (`-s` must name a present card), the `-F`/self-holder gate
//!   (`!force && holder && holder != getpid`) and the programming call
//!   `ssc_write(slot, ssc_control(&line, code), ssc_command(&line,
//!   SSC_CMD_IRQ_ON))` -- RX interrupt mode, never polled.
//! * **`stty.c` main line**: `stty_parse()` over the argv pool, the `-F`
//!   gate, the 6551 command/control read-modify-write (`stty_registers()`
//!   keeps the current low bits but clears `SSC_CMD_IRD`, and a
//!   never-programmed card gets exactly `$09`), and the report path that
//!   never touches the registers without a baud/framing request.
//! * **the never-`$0B` invariant**: no programmed command register, on any
//!   path, has the receive-interrupt-disable bit (`$02`) set.
//!
//! The harness host-compiles the pinned `ssc_core.h`, `stty_core.h` and
//! `pgrep_core.h` verbatim, shims only `<kstat.h>` and the I/O/asm parts of
//! `ssc_slot.h`, and transcribes the two `main()` prefixes (anchor-checked
//! against the pinned sources at build time). A re-pin fails loudly until
//! the sha256 pins, anchors and the transcription move together.
//!
//! Checks: `parse` (the full `stty_parse` state), `getty` (the gate decision
//! and the exact programmed bytes), `stty` (the read-modify-write decision
//! and bytes), `holder` (the extracted scan over every row kind), `irq` (the
//! `$09` constant and the never-`$0B` invariant over every programmed
//! record), `pin` (the source pins) and `replay` (two byte-identical runs).

use crate::case::{GirCase, GIR_CMD_POOL, GIR_GETTY_POOL, GIR_MAX_INPUTS, GIR_PARSE_POOL};
use serde::{Deserialize, Serialize};
use std::io::Write as _;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::OnceLock;

/// The A2-1252 pinned constants.
pub const GIR_IRQ_ON: u8 = 0x09;
pub const GIR_IRD: u8 = 0x02;
/// The harness's `getpid()`: row 4 of the scripted process table.
pub const GIR_SELF_PID: u32 = 104;
pub const GIR_MAX: usize = GIR_MAX_INPUTS;

/// The pinned A2-1263 (`4773466`) source hashes: a stale tree must never pass.
pub const GIR_SSC_CORE_SHA256: &str =
    "76c5325dee864d89f3df070734fc3ce67263d833b96b31a6413558fc96635e48";
pub const GIR_STTY_CORE_SHA256: &str =
    "ecbfd4592aad679d2b329b4b84dbfb7e3a9daa1714120d39ed8f993ba665c997";
pub const GIR_SSC_SLOT_SHA256: &str =
    "12752873717e31fc2a6a9cd9bcb9ae77621450204a6d1b756e6d55651dc7bc39";
pub const GIR_GETTY_C_SHA256: &str =
    "3fadcea792228bb3f9f7a0ccca72c277da7af60dc9155b9af9289b4d8b3ac061";
pub const GIR_STTY_C_SHA256: &str =
    "a2b7b4f94ab539a52dce857657b2d569c5479be27ed23fb2c6883215d2226bec";
pub const GIR_PGREP_CORE_SHA256: &str =
    "11616fa82e78638f618d5a0296523fbe8bd84eb65d5471d47cb374f6940ca38f";

/// The revision markers: a stale tree must never pass.
const GIR_MARKERS: [(&str, &str); 5] = [
    ("apps/maux/ssc_core.h", "SSC_CMD_IRQ_ON"),
    ("apps/maux/ssc_slot.h", "ssc_net_holder"),
    ("apps/maux/getty.c", "ssc_command(&line, SSC_CMD_IRQ_ON)"),
    ("apps/maux/stty.c", "-F changes it"),
    ("apps/maux/stty_core.h", "& ~SSC_CMD_IRD"),
];

/// The transcribed statements: each must appear exactly once in the pinned
/// source **and** exactly once in this harness's transcription.
const GIR_GETTY_ANCHORS: [&str; 6] = [
    "if (i < argc || line.bits < 7) {",
    "code = ssc_baud_code(\"9600\");",
    "slot = slot ? (ssc_present(slot) ? slot : 0) : ssc_find();",
    "if (!force && holder && holder != (int)getpid()) {",
    "ssc_write(slot, ssc_control(&line, (unsigned char)code),",
    "ssc_command(&line, SSC_CMD_IRQ_ON));",
];
const GIR_STTY_ANCHORS: [&str; 7] = [
    "line_change = r.have_code || r.have_frame;",
    "slot = r.slot ? (ssc_present(r.slot) ? r.slot : 0) : ssc_find();",
    "command = reg[SSC_REG_COMMAND];",
    "control = reg[SSC_REG_CONTROL];",
    "if (!r.force && ssc_net_holder())",
    "stty_registers(&r, command, control, &nc, &nt);",
    "ssc_write(slot, nt, nc);",
];
const GIR_HOLDER_ANCHORS: [&str; 5] = [
    "maux_pstat((unsigned char)i, &st)",
    "st.state == MAUX_PCB_UNUSED",
    "(int)st.pid == me",
    "pg_name(cmd, name, sizeof name)",
    "return st.pid;",
];

const GIR_HARNESS: &str = include_str!("getty_ssc_irq/harness.c");
const GIR_KSTAT_SHIM: &str = include_str!("getty_ssc_irq/kstat_shim.h");

/// Resolve the read-only A2-1263 tree (`$A2_GSI_TREE`, the sibling
/// `a2-1263` worktree, then this repo once merged).
pub fn gir_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_per_file(Some("A2_GSI_TREE"), &["a2-1263"], &[crate::pin_tree::PinFile { rel: "apps/maux/ssc_core.h", sha: GIR_SSC_CORE_SHA256 }, crate::pin_tree::PinFile { rel: "apps/maux/stty_core.h", sha: GIR_STTY_CORE_SHA256 }, crate::pin_tree::PinFile { rel: "apps/maux/ssc_slot.h", sha: GIR_SSC_SLOT_SHA256 }, crate::pin_tree::PinFile { rel: "apps/maux/getty.c", sha: GIR_GETTY_C_SHA256 }, crate::pin_tree::PinFile { rel: "apps/maux/stty.c", sha: GIR_STTY_C_SHA256 }, crate::pin_tree::PinFile { rel: "apps/maux/pgrep_core.h", sha: GIR_PGREP_CORE_SHA256 }])
}

fn gir_markers_ok(p: &Path) -> bool {
    GIR_MARKERS.iter().all(|(f, needle)| {
        std::fs::read_to_string(p.join(f))
            .map(|t| t.contains(needle))
            .unwrap_or(false)
    })
}

/// The source pins: the markers, the transcribed statements, the extracted
/// function and the A2-1263 hashes must all still hold.
pub fn gir_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let read = |rel: &str| std::fs::read_to_string(tree.join(rel)).unwrap_or_default();
    let ssc = read("apps/maux/ssc_core.h");
    let stty_core = read("apps/maux/stty_core.h");
    let slot = read("apps/maux/ssc_slot.h");
    let getty = read("apps/maux/getty.c");
    let stty = read("apps/maux/stty.c");
    let pgrep = read("apps/maux/pgrep_core.h");
    let anchors = |text: &str, list: &[&str]| list.iter().all(|a| text.matches(a).count() == 1);
    let hashes = crate::sha256::sha256_hex(ssc.as_bytes()) == GIR_SSC_CORE_SHA256
        && crate::sha256::sha256_hex(stty_core.as_bytes()) == GIR_STTY_CORE_SHA256
        && crate::sha256::sha256_hex(slot.as_bytes()) == GIR_SSC_SLOT_SHA256
        && crate::sha256::sha256_hex(getty.as_bytes()) == GIR_GETTY_C_SHA256
        && crate::sha256::sha256_hex(stty.as_bytes()) == GIR_STTY_C_SHA256
        && crate::sha256::sha256_hex(pgrep.as_bytes()) == GIR_PGREP_CORE_SHA256;
    vec![
        ("markers", gir_markers_ok(tree)),
        (
            "anchors",
            anchors(&getty, &GIR_GETTY_ANCHORS)
                && anchors(&stty, &GIR_STTY_ANCHORS)
                && anchors(&slot, &["static int ssc_net_holder(void)"]),
        ),
        (
            "holder",
            slot.contains("pg_name(cmd, name, sizeof name)")
                && slot.contains("strcmp(name, \"netd\")")
                && slot.contains("strcmp(name, \"pppnetd\")"),
        ),
        ("hashes", hashes),
        (
            "irq",
            ssc.contains("#define SSC_CMD_IRQ_ON  0x09")
                && !ssc.contains("SSC_CMD_POLLED")
                && stty_core.contains("& ~SSC_CMD_IRD")
                && stty_core.contains("SSC_CMD_IRQ_ON"),
        ),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| {
        gir_tree()
            .map(|t| gir_pins(&t).iter().all(|(_, ok)| *ok))
            .unwrap_or(false)
    })
}

/// The `stty` argv pool, mirrored by the harness (`A S` dump, checked).
pub fn stty_pool() -> &'static [&'static [&'static str]] {
    &[
        &["stty"],
        &["stty", "raw"],
        &["stty", "cooked"],
        &["stty", "echo"],
        &["stty", "-echo"],
        &["stty", "opost"],
        &["stty", "-opost"],
        &["stty", "sane"],
        &["stty", "9600"],
        &["stty", "19200", "8n1"],
        &["stty", "-f", "/dev/ttya0"],
        &["stty", "-f", "/dev/ttya0", "19200", "7e1"],
        &["stty", "-f", "/dev/ttya0", "raw"],
        &["stty", "-f", "/dev/ttya0", "raw", "echo"],
        &["stty", "-F", "9600"],
        &["stty", "-s", "2", "9600", "8n1"],
        &["stty", "-s", "0", "9600"],
        &["stty", "-s", "9", "9600"],
        &["stty", "110", "7o2"],
        &["stty", "135", "5s1"],
        &["stty", "115200", "8n1"],
        &["stty", "9600x"],
        &["stty", "8n3"],
        &["stty", "unknown"],
        &["stty", "-s"],
        &["stty", "-f"],
        &["stty", "-f", "/dev/ttya1"],
        &["stty", "--", "9600"],
        &["stty", "9600", "7e1", "8n1"],
        &["stty", "-F", "-s", "2", "300", "8N1"],
        &["stty", "-raw"],
        &["stty", "sane", "-echo", "opost"],
    ]
}

/// The `getty` argv pool, mirrored by the harness (`A G` dump, checked).
pub fn getty_pool() -> &'static [&'static [&'static str]] {
    &[
        &["getty"],
        &["getty", "9600", "8n1"],
        &["getty", "-1"],
        &["getty", "-F"],
        &["getty", "-l"],
        &["getty", "-h"],
        &["getty", "-s", "2"],
        &["getty", "-s", "5", "19200", "7e1"],
        &["getty", "-s", "9"],
        &["getty", "2400"],
        &["getty", "300", "7o2"],
        &["getty", "-F", "-1", "-l", "-h", "-s", "2", "1200", "7e1"],
        &["getty", "9600", "7n1", "8n1"],
        &["getty", "-x"],
        &["getty", "50", "5n1"],
        &["getty", "-s"],
        &["getty", "8n1"],
        &["getty", "115200", "8n1"],
        &["getty", "-F", "9600", "8n1"],
        &["getty", "9600", "8n1"],
        &["getty", "9600", "8n1", "extra"],
        &["getty", "50", "8n1"],
        &["getty", "-F", "-s", "5"],
        &["getty", "19200", "7e2"],
    ]
}

/// The process-command pool (shared with `getty_service_irq`'s harness).
pub use crate::getty_service_irq::cmd_pool;

/// One mutation of the device under test.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum GirMut {
    Clean,
    /// `SSC_CMD_IRQ_ON` becomes the old polled `$0B` (receive IRQ disabled).
    IrqOnPolled,
    /// `stty_registers` keeps the incoming RX-IRQ-disable bit.
    SttyKeepsIrd,
    /// The never-programmed default becomes 0 instead of `$09`.
    SttyDefaultZero,
    /// The `raw` verb sets ICANON instead of clearing it.
    ParseVerbRaw,
    /// The `/dev/ttya0 is always raw` rule is dropped.
    ParseSerialRaw,
    /// `110` stops aliasing `109`.
    ParseBaud110,
    /// Framing stops folding upper case (`8N1` is rejected).
    ParseFrameCase,
    /// The getty gate ignores `-F`.
    GettyGateNoForce,
    /// The getty gate never refuses a holder.
    GettyGateIgnoreHolder,
    /// The getty gate loses the self-holder exemption.
    GettyGateNoSelf,
    /// The getty 7-data-bit floor is dropped.
    GettyBitsGuard,
    /// The getty default baud becomes 1200.
    GettyBaudDefault,
    /// A named `-s` slot is used even when no card is there.
    GettySlotPresent,
    /// The stty gate ignores `-F`.
    SttyGateNoForce,
    /// The stty gate never refuses a holder.
    SttyGateIgnoreHolder,
    /// The programmed control/command bytes are swapped.
    SttyWriteSwap,
    /// `stty` programs the line even without a baud/framing request.
    SttyConsoleAlways,
    /// The holder scan drops the pppnetd name.
    HolderDropPpp,
    /// The holder scan stops skipping its own pid.
    HolderSelf,
    /// The holder scan accepts UNUSED slots.
    HolderUnused,
}

impl GirMut {
    fn tag(self) -> &'static str {
        match self {
            GirMut::Clean => "clean",
            GirMut::IrqOnPolled => "irq-on-polled",
            GirMut::SttyKeepsIrd => "stty-keeps-ird",
            GirMut::SttyDefaultZero => "stty-default-zero",
            GirMut::ParseVerbRaw => "parse-verb-raw",
            GirMut::ParseSerialRaw => "parse-serial-raw",
            GirMut::ParseBaud110 => "parse-baud-110",
            GirMut::ParseFrameCase => "parse-frame-case",
            GirMut::GettyGateNoForce => "getty-gate-no-force",
            GirMut::GettyGateIgnoreHolder => "getty-gate-ignore-holder",
            GirMut::GettyGateNoSelf => "getty-gate-no-self",
            GirMut::GettyBitsGuard => "getty-bits-guard",
            GirMut::GettyBaudDefault => "getty-baud-default",
            GirMut::GettySlotPresent => "getty-slot-present",
            GirMut::SttyGateNoForce => "stty-gate-no-force",
            GirMut::SttyGateIgnoreHolder => "stty-gate-ignore-holder",
            GirMut::SttyWriteSwap => "stty-write-swap",
            GirMut::SttyConsoleAlways => "stty-console-always",
            GirMut::HolderDropPpp => "holder-drop-ppp",
            GirMut::HolderSelf => "holder-self",
            GirMut::HolderUnused => "holder-unused",
        }
    }
    fn index(self) -> usize {
        match self {
            GirMut::Clean => 0,
            GirMut::IrqOnPolled => 1,
            GirMut::SttyKeepsIrd => 2,
            GirMut::SttyDefaultZero => 3,
            GirMut::ParseVerbRaw => 4,
            GirMut::ParseSerialRaw => 5,
            GirMut::ParseBaud110 => 6,
            GirMut::ParseFrameCase => 7,
            GirMut::GettyGateNoForce => 8,
            GirMut::GettyGateIgnoreHolder => 9,
            GirMut::GettyGateNoSelf => 10,
            GirMut::GettyBitsGuard => 11,
            GirMut::GettyBaudDefault => 12,
            GirMut::GettySlotPresent => 13,
            GirMut::SttyGateNoForce => 14,
            GirMut::SttyGateIgnoreHolder => 15,
            GirMut::SttyWriteSwap => 16,
            GirMut::SttyConsoleAlways => 17,
            GirMut::HolderDropPpp => 18,
            GirMut::HolderSelf => 19,
            GirMut::HolderUnused => 20,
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

/// Extract `ssc_net_holder()` from the pinned `ssc_slot.h`, verbatim.
fn extract_holder(src: &str) -> Result<String, String> {
    let sig = "static int ssc_net_holder(void)";
    if src.matches(sig).count() != 1 {
        return Err("ssc_slot.h: ssc_net_holder() not unique".into());
    }
    let start = src.find(sig).unwrap();
    let brace = start + src[start..].find('{').ok_or("ssc_net_holder(): no body")?;
    let bytes = src.as_bytes();
    let mut depth = 0i32;
    let mut end = None;
    for (off, &b) in bytes[brace..].iter().enumerate() {
        match b {
            b'{' => depth += 1,
            b'}' => {
                depth -= 1;
                if depth == 0 {
                    end = Some(brace + off + 1);
                    break;
                }
            }
            _ => {}
        }
    }
    let end = end.ok_or("ssc_net_holder(): unbalanced braces")?;
    let text = src[start..end].to_string();
    for a in GIR_HOLDER_ANCHORS {
        let hits = text.matches(a).count();
        if hits != 1 {
            return Err(format!("ssc_net_holder() anchor {a:?}: {hits} hits"));
        }
    }
    Ok(text)
}

fn build_dir(mode: GirMut) -> PathBuf {
    crate::tmp::track_path(std::env::temp_dir().join(format!(
        "a2-ephyra-gir-{}-{}",
        std::process::id(),
        mode.tag()
    )))
}

fn check_sha(what: &str, text: &str, want: &str) -> Result<(), String> {
    let got = crate::sha256::sha256_hex(text.as_bytes());
    if got != want {
        return Err(format!(
            "{what} sha256 {got} does not match the A2-1263 pin {want}; \
             update the pin and the transcription together"
        ));
    }
    Ok(())
}

fn build_exe(mode: GirMut) -> Result<PathBuf, String> {
    let tree = gir_tree()?;
    let dir = build_dir(mode);
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let read = |rel: &str| -> Result<String, String> {
        let p = tree.join(rel);
        std::fs::read_to_string(&p).map_err(|e| format!("read {}: {e}", p.display()))
    };
    let getty = read("apps/maux/getty.c")?;
    let stty = read("apps/maux/stty.c")?;
    let slot = read("apps/maux/ssc_slot.h")?;
    let pgrep = read("apps/maux/pgrep_core.h")?;
    let mut ssc = read("apps/maux/ssc_core.h")?;
    let mut stty_core = read("apps/maux/stty_core.h")?;

    check_sha("ssc_core.h", &ssc, GIR_SSC_CORE_SHA256)?;
    check_sha("stty_core.h", &stty_core, GIR_STTY_CORE_SHA256)?;
    check_sha("ssc_slot.h", &slot, GIR_SSC_SLOT_SHA256)?;
    check_sha("getty.c", &getty, GIR_GETTY_C_SHA256)?;
    check_sha("stty.c", &stty, GIR_STTY_C_SHA256)?;
    check_sha("pgrep_core.h", &pgrep, GIR_PGREP_CORE_SHA256)?;

    // Every transcribed statement must be in the pinned source once and in
    // the harness once: a re-pin cannot silently leave a stale transcription.
    for a in GIR_GETTY_ANCHORS {
        if getty.matches(a).count() != 1 || GIR_HARNESS.matches(a).count() != 1 {
            return Err(format!(
                "getty.c anchor {a:?}: source {} hits, harness {} hits",
                getty.matches(a).count(),
                GIR_HARNESS.matches(a).count()
            ));
        }
    }
    for a in GIR_STTY_ANCHORS {
        if stty.matches(a).count() != 1 || GIR_HARNESS.matches(a).count() != 1 {
            return Err(format!(
                "stty.c anchor {a:?}: source {} hits, harness {} hits",
                stty.matches(a).count(),
                GIR_HARNESS.matches(a).count()
            ));
        }
    }
    let mut holder = extract_holder(&slot)?;
    let mut harness = GIR_HARNESS.to_string();

    match mode {
        GirMut::IrqOnPolled => {
            ssc = patch(
                &ssc,
                "#define SSC_CMD_IRQ_ON  0x09",
                "#define SSC_CMD_IRQ_ON  0x0B",
                "IrqOnPolled",
            )?;
        }
        GirMut::SttyKeepsIrd => {
            stty_core = patch(
                &stty_core,
                "(unsigned char)((command & 0x1F) & ~SSC_CMD_IRD)",
                "(unsigned char)(command & 0x1F) /* A2-1271 mutation */",
                "SttyKeepsIrd",
            )?;
        }
        GirMut::SttyDefaultZero => {
            stty_core = patch(
                &stty_core,
                ": SSC_CMD_IRQ_ON;",
                ": 0x00; /* A2-1271 mutation */",
                "SttyDefaultZero",
            )?;
        }
        GirMut::ParseVerbRaw => {
            stty_core = patch(
                &stty_core,
                "{ \"raw\",    0,         ST_ICANON },",
                "{ \"raw\",    ST_ICANON, 0 }, /* A2-1271 mutation */",
                "ParseVerbRaw",
            )?;
        }
        GirMut::ParseSerialRaw => {
            stty_core = patch(
                &stty_core,
                "r->clr = 0;",
                "/* A2-1271 mutation */",
                "ParseSerialRaw",
            )?;
        }
        GirMut::ParseBaud110 => {
            ssc = patch(&ssc, "v = 109;", "/* A2-1271 mutation */", "ParseBaud110")?;
        }
        GirMut::ParseFrameCase => {
            ssc = patch(
                &ssc,
                "p = s[1] | 0x20;",
                "p = s[1]; /* A2-1271 mutation */",
                "ParseFrameCase",
            )?;
        }
        GirMut::GettyGateNoForce => {
            harness = patch(
                &harness,
                "if (!force && holder && holder != (int)getpid()) {",
                "if (holder && holder != (int)getpid()) { (void)force; /* A2-1271 mutation */",
                "GettyGateNoForce",
            )?;
        }
        GirMut::GettyGateIgnoreHolder => {
            harness = patch(
                &harness,
                "if (!force && holder && holder != (int)getpid()) {",
                "if (!force && 0 && holder && holder != (int)getpid()) { /* A2-1271 mutation */",
                "GettyGateIgnoreHolder",
            )?;
        }
        GirMut::GettyGateNoSelf => {
            harness = patch(
                &harness,
                "if (!force && holder && holder != (int)getpid()) {",
                "if (!force && holder) { /* A2-1271 mutation */",
                "GettyGateNoSelf",
            )?;
        }
        GirMut::GettyBitsGuard => {
            harness = patch(
                &harness,
                "if (i < argc || line.bits < 7) {",
                "if (i < argc) { /* A2-1271 mutation */",
                "GettyBitsGuard",
            )?;
        }
        GirMut::GettyBaudDefault => {
            harness = patch(
                &harness,
                "code = ssc_baud_code(\"9600\");",
                "code = ssc_baud_code(\"1200\"); /* A2-1271 mutation */",
                "GettyBaudDefault",
            )?;
        }
        GirMut::GettySlotPresent => {
            harness = patch(
                &harness,
                "slot = slot ? (ssc_present(slot) ? slot : 0) : ssc_find();",
                "slot = slot ? slot : ssc_find(); /* A2-1271 mutation */",
                "GettySlotPresent",
            )?;
        }
        GirMut::SttyGateNoForce => {
            harness = patch(
                &harness,
                "if (!r.force && ssc_net_holder()) {",
                "if (ssc_net_holder()) { /* A2-1271 mutation */",
                "SttyGateNoForce",
            )?;
        }
        GirMut::SttyGateIgnoreHolder => {
            harness = patch(
                &harness,
                "if (!r.force && ssc_net_holder()) {",
                "if (0 && ssc_net_holder()) { /* A2-1271 mutation */",
                "SttyGateIgnoreHolder",
            )?;
        }
        GirMut::SttyWriteSwap => {
            harness = patch(
                &harness,
                "ssc_write(slot, nt, nc);",
                "ssc_write(slot, nc, nt); /* A2-1271 mutation */",
                "SttyWriteSwap",
            )?;
        }
        GirMut::SttyConsoleAlways => {
            harness = patch(
                &harness,
                "line_change = r.have_code || r.have_frame;",
                "line_change = 1; /* A2-1271 mutation */",
                "SttyConsoleAlways",
            )?;
        }
        GirMut::HolderDropPpp => {
            holder = patch(
                &holder,
                " || !strcmp(name, \"pppnetd\")",
                " /* A2-1271 mutation */",
                "HolderDropPpp",
            )?;
        }
        GirMut::HolderSelf => {
            holder = patch(
                &holder,
                "if ((int)st.pid == me)\n            continue;",
                "if ((int)st.pid == me) {\n            /* A2-1271 mutation: the self pid is not skipped */\n        }",
                "HolderSelf",
            )?;
        }
        GirMut::HolderUnused => {
            holder = patch(
                &holder,
                "st.state == MAUX_PCB_UNUSED",
                "0 /* A2-1271 mutation */",
                "HolderUnused",
            )?;
        }
        GirMut::Clean => {}
    }
    if !ssc.contains("SSC_CMD_IRQ_ON") || !harness.contains("ssc_net_holder") {
        return Err("mutated source lost a contract marker".into());
    }
    for (name, text) in [
        ("ssc_core.h", &ssc),
        ("stty_core.h", &stty_core),
        ("pgrep_core.h", &pgrep),
        ("ssc_holder.extract.h", &holder),
        ("harness.c", &harness),
    ] {
        std::fs::write(dir.join(name), text).map_err(|e| e.to_string())?;
    }
    std::fs::write(dir.join("kstat.h"), GIR_KSTAT_SHIM).map_err(|e| e.to_string())?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("gir");
    let st = Command::new(&gcc)
        .args(["-std=c99", "-Wall", "-Wextra", "-Werror", "-O2", "-I"])
        .arg(&dir)
        .arg(format!("-DGIR_BUILD_TAG=\"{}\"", mode.tag()))
        .arg(dir.join("harness.c"))
        .arg("-o")
        .arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!(
            "gcc getty_ssc_irq ({}) failed: {}",
            mode.tag(),
            String::from_utf8_lossy(&st.stderr)
        ));
    }
    Ok(exe)
}

fn exe(mode: GirMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; 21] = [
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
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
    ];
    S[mode.index()]
        .get_or_init(|| build_exe(mode))
        .as_ref()
        .map_err(|e| e.clone())
}

fn render_script(case: &GirCase) -> String {
    let mut s = String::new();
    for i in &case.inputs {
        match i.kind {
            0 => s.push_str(&format!("S {}\n", i.a)),
            1 => s.push_str(&format!("G {} {} {} 0\n", i.a & 0x1F, i.a >> 5, i.c)),
            2 => s.push_str(&format!(
                "T {} {} {} {} {}\n",
                i.a & 0x1F,
                i.a >> 5,
                i.b,
                i.c,
                i.d
            )),
            _ => s.push_str(&format!("H {} {} {} {}\n", i.a, i.b, i.c, i.d)),
        }
    }
    s
}

fn run_script(exe: &Path, mode: GirMut, script: &str) -> Result<Vec<u8>, String> {
    let mut child = Command::new(exe)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| format!("spawn getty_ssc_irq harness: {e}"))?;
    child
        .stdin
        .as_mut()
        .ok_or("no stdin")?
        .write_all(script.as_bytes())
        .map_err(|e| format!("write getty_ssc_irq harness: {e}"))?;
    let out = child
        .wait_with_output()
        .map_err(|e| format!("wait getty_ssc_irq harness: {e}"))?;
    if !out.status.success() {
        return Err(format!(
            "getty_ssc_irq harness exit {:?}: {}",
            out.status.code(),
            String::from_utf8_lossy(&out.stderr)
        ));
    }
    let first = out.stdout.split(|&b| b == b'\n').next().unwrap_or(b"");
    let expect = format!("Z {}", mode.tag());
    if first != expect.as_bytes() {
        return Err(format!(
            "stale harness build: got {:?}, expected {expect}",
            String::from_utf8_lossy(first)
        ));
    }
    Ok(out.stdout)
}

/// One executed case: the observed (or reference) outputs.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case", tag = "kind")]
pub enum GirRec {
    Parse {
        serial: u8,
        force: u8,
        slot: u8,
        set: u8,
        clr: u8,
        have_code: u8,
        code: u8,
        have_frame: u8,
        bits: u8,
        parity: u8,
        stop: u8,
        err: String,
    },
    Getty {
        rc: u8,
        slot: u8,
        decision: u8,
        prog: u8,
        wctl: u8,
        wcmd: u8,
    },
    Stty {
        rc: u8,
        slot: u8,
        decision: u8,
        prog: u8,
        wctl: u8,
        wcmd: u8,
        report: u8,
    },
    Holder {
        names: Vec<String>,
        cmds: Vec<String>,
        pid: u32,
    },
}

/// The parsed harness output: the `$09` constant and the pool dumps too.
#[derive(Clone, Debug, Default)]
pub struct GirOutput {
    pub k: u8,
    pub recs: Vec<GirRec>,
    pub cmd_dump: Vec<String>,
    pub stty_dump: Vec<Vec<String>>,
    pub getty_dump: Vec<Vec<String>>,
}

fn num<T: std::str::FromStr>(s: &str) -> Result<T, String> {
    s.parse::<T>().map_err(|_| format!("bad number {s:?}"))
}

fn parse_output(text: &str) -> Result<GirOutput, String> {
    let mut out = GirOutput {
        stty_dump: vec![Vec::new(); GIR_PARSE_POOL],
        getty_dump: vec![Vec::new(); GIR_GETTY_POOL],
        ..Default::default()
    };
    let mut names: Vec<String> = Vec::new();
    let mut cmds: Vec<String> = Vec::new();
    let mut saw_k = false;
    for line in text.lines() {
        if line.is_empty() || line.starts_with("Z ") || line.starts_with("X ") {
            continue;
        } else if let Some(rest) = line.strip_prefix("K ") {
            out.k = num(rest)?;
            saw_k = true;
        } else if let Some(rest) = line.strip_prefix("D ") {
            let (_, cmd) = rest.split_once(' ').ok_or("D: missing command")?;
            out.cmd_dump.push(cmd.to_string());
        } else if let Some(rest) = line.strip_prefix("A S ") {
            let (shape, rest) = rest.split_once(' ').ok_or("A S: shape")?;
            let (argc, toks) = rest.split_once(' ').ok_or("A S: argc")?;
            let shape: usize = num(shape)?;
            let argc: usize = num(argc)?;
            let tokens: Vec<String> = toks.split(' ').map(str::to_string).collect();
            if shape >= GIR_PARSE_POOL || tokens.len() != argc {
                return Err(format!("A S dump malformed: {line}"));
            }
            out.stty_dump[shape] = tokens;
        } else if let Some(rest) = line.strip_prefix("A G ") {
            let (shape, rest) = rest.split_once(' ').ok_or("A G: shape")?;
            let (argc, toks) = rest.split_once(' ').ok_or("A G: argc")?;
            let shape: usize = num(shape)?;
            let argc: usize = num(argc)?;
            let tokens: Vec<String> = toks.split(' ').map(str::to_string).collect();
            if shape >= GIR_GETTY_POOL || tokens.len() != argc {
                return Err(format!("A G dump malformed: {line}"));
            }
            out.getty_dump[shape] = tokens;
        } else if let Some(rest) = line.strip_prefix("P ") {
            let parts: Vec<&str> = rest.splitn(12, ' ').collect();
            if parts.len() != 12 {
                return Err(format!("P record malformed: {line}"));
            }
            out.recs.push(GirRec::Parse {
                serial: num(parts[0])?,
                force: num(parts[1])?,
                slot: num(parts[2])?,
                set: num(parts[3])?,
                clr: num(parts[4])?,
                have_code: num(parts[5])?,
                code: num(parts[6])?,
                have_frame: num(parts[7])?,
                bits: num(parts[8])?,
                parity: num(parts[9])?,
                stop: num(parts[10])?,
                err: if parts[11] == "-" {
                    String::new()
                } else {
                    parts[11].to_string()
                },
            });
        } else if let Some(rest) = line.strip_prefix("Y ") {
            let p: Vec<&str> = rest.split(' ').collect();
            if p.len() != 6 {
                return Err(format!("Y record malformed: {line}"));
            }
            out.recs.push(GirRec::Getty {
                rc: num(p[0])?,
                slot: num(p[1])?,
                decision: num(p[2])?,
                prog: num(p[3])?,
                wctl: num(p[4])?,
                wcmd: num(p[5])?,
            });
        } else if let Some(rest) = line.strip_prefix("U ") {
            let p: Vec<&str> = rest.split(' ').collect();
            if p.len() != 7 {
                return Err(format!("U record malformed: {line}"));
            }
            out.recs.push(GirRec::Stty {
                rc: num(p[0])?,
                slot: num(p[1])?,
                decision: num(p[2])?,
                prog: num(p[3])?,
                wctl: num(p[4])?,
                wcmd: num(p[5])?,
                report: num(p[6])?,
            });
        } else if let Some(rest) = line.strip_prefix("n ") {
            let (_, name) = rest.split_once(' ').unwrap_or((rest, ""));
            names.push(name.to_string());
        } else if let Some(rest) = line.strip_prefix("c ") {
            let (_, cmd) = rest.split_once(' ').unwrap_or((rest, ""));
            cmds.push(cmd.to_string());
        } else if let Some(rest) = line.strip_prefix("H ") {
            out.recs.push(GirRec::Holder {
                names: std::mem::take(&mut names),
                cmds: std::mem::take(&mut cmds),
                pid: num(rest)?,
            });
        } else if let Some(rest) = line.strip_prefix("E ") {
            return Err(format!("harness error: {rest}"));
        } else {
            return Err(format!("unrecognized harness line: {line}"));
        }
    }
    if !saw_k {
        return Err("harness output has no K record".into());
    }
    Ok(out)
}

// ---- the independent reference model ----

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize)]
pub struct RefLine {
    pub baud: u32,
    pub bits: u8,
    pub parity: u8,
    pub stop: u8,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize)]
pub struct RefFrame {
    pub bits: u8,
    pub parity: u8,
    pub stop: u8,
}

#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize)]
pub struct RefSttyReq {
    pub serial: u8,
    pub force: u8,
    pub slot: u8,
    pub set: u8,
    pub clr: u8,
    pub have_code: u8,
    pub code: u8,
    pub have_frame: u8,
    pub frame: RefFrame,
}

/// The A2-876 baud table (index 0 is the external-clock code).
pub const REF_BAUDS: [u32; 16] = [
    115200, 50, 75, 109, 134, 150, 300, 600, 1200, 1800, 2400, 3600, 4800, 7200, 9600, 19200,
];

pub fn ref_baud_code(s: &str) -> Option<u8> {
    let b = s.as_bytes();
    if b.is_empty() {
        return None;
    }
    let mut v: u32 = 0;
    for &c in b {
        if !c.is_ascii_digit() || v > 100000 {
            return None;
        }
        v = v * 10 + (c - b'0') as u32;
    }
    if v == 110 {
        v = 109;
    }
    if v == 135 {
        v = 134;
    }
    REF_BAUDS.iter().position(|&x| x == v).map(|i| i as u8)
}

pub fn ref_framing(s: &str, frame: &mut RefFrame) -> bool {
    let b = s.as_bytes();
    if b.len() != 3 || !(b'5'..=b'8').contains(&b[0]) {
        return false;
    }
    let p = b[1].to_ascii_lowercase();
    if !b"noems".contains(&p) || (b[2] != b'1' && b[2] != b'2') {
        return false;
    }
    frame.bits = b[0] - b'0';
    frame.parity = p;
    frame.stop = b[2] - b'0';
    true
}

pub fn ref_control(l: &RefLine, code: u8) -> u8 {
    let mut c = 0x10u8 | (code & 0x0F);
    c |= (8 - l.bits) << 5;
    if l.stop == 2 {
        c |= 0x80;
    }
    c
}

pub fn ref_command(l: &RefLine, low: u8) -> u8 {
    let mode = match l.parity {
        b'o' => 0x20,
        b'e' => 0x60,
        b'm' => 0xA0,
        b's' => 0xE0,
        _ => 0x00,
    };
    mode | (low & 0x1F)
}

pub fn ref_decode(command: u8, control: u8) -> RefLine {
    let bits = 8 - ((control >> 5) & 3);
    let stop = if control & 0x80 != 0 { 2 } else { 1 };
    let parity = if command & 0x20 == 0 {
        b'n'
    } else {
        b"oems"[(command >> 6) as usize]
    };
    RefLine { baud: 0, bits, parity, stop }
}

/// `stty_registers()` from `stty_core.h`, independently re-implemented.
/// Returns `(new_control, new_command)`.
pub fn ref_stty_registers(req: &RefSttyReq, command: u8, control: u8) -> (u8, u8) {
    let mut l = ref_decode(command, control);
    let mut code = if control & 0x10 != 0 {
        control & 0x0F
    } else {
        14
    };
    if req.have_code == 1 {
        code = req.code;
    }
    if req.have_frame == 1 {
        l.bits = req.frame.bits;
        l.parity = req.frame.parity;
        l.stop = req.frame.stop;
    }
    let low = if command & 0x01 != 0 {
        (command & 0x1F) & !GIR_IRD
    } else {
        GIR_IRQ_ON
    };
    (ref_control(&l, code), ref_command(&l, low))
}

fn st_same(a: &str, b: &str) -> bool {
    let (ab, bb) = (a.as_bytes(), b.as_bytes());
    if ab.len() != bb.len() {
        return false;
    }
    for i in 0..ab.len() {
        let mut c = ab[i];
        if c.is_ascii_uppercase() {
            c = c.to_ascii_lowercase();
        }
        if c != bb[i] {
            return false;
        }
    }
    true
}

fn st_digits(s: &str) -> bool {
    !s.is_empty() && s.bytes().all(|c| c.is_ascii_digit())
}

const STTY_VERBS: [(&str, u8, u8); 8] = [
    ("raw", 0, 1),
    ("-raw", 1, 0),
    ("cooked", 1, 0),
    ("echo", 2, 0),
    ("-echo", 0, 2),
    ("opost", 4, 0),
    ("-opost", 0, 4),
    ("sane", 7, 0),
];

/// `stty_parse()` from `stty_core.h`, independently re-implemented. The
/// request state on error is the partially filled one, as in C.
pub fn ref_stty_parse(args: &[&str]) -> (RefSttyReq, Option<String>) {
    let mut r = RefSttyReq::default();
    let mut i = 1usize;
    while i < args.len() {
        let a = args[i];
        if a == "-f" {
            i += 1;
            if i >= args.len() || !st_same(args[i], "/dev/ttya0") {
                return (r, Some("-f takes /dev/ttya0".into()));
            }
            r.serial = 1;
            i += 1;
            continue;
        }
        if a == "-F" {
            r.force = 1;
            i += 1;
            continue;
        }
        if a == "-s" {
            i += 1;
            let ok = i < args.len()
                && args[i].as_bytes().len() == 1
                && (b'1'..=b'7').contains(&args[i].as_bytes()[0]);
            if !ok {
                return (r, Some("-s takes a slot, 1 to 7".into()));
            }
            r.slot = args[i].as_bytes()[0] - b'0';
            i += 1;
            continue;
        }
        if let Some((set, clr)) = STTY_VERBS.iter().find(|(w, _, _)| st_same(a, w)).map(|(_, s, c)| (*s, *c)) {
            r.set = (r.set & !clr) | set;
            r.clr = (r.clr & !set) | clr;
            i += 1;
            continue;
        }
        if st_digits(a) {
            match ref_baud_code(a) {
                Some(code) => {
                    r.have_code = 1;
                    r.code = code;
                }
                None => return (r, Some("unsupported baud rate".into())),
            }
            i += 1;
            continue;
        }
        let mut frame = RefFrame::default();
        if ref_framing(a, &mut frame) {
            r.have_frame = 1;
            r.frame = frame;
            i += 1;
            continue;
        }
        return (r, Some("unknown argument".into()));
    }
    if r.serial == 1 {
        if r.set != 0 || (r.clr & !1) != 0 {
            return (r, Some("/dev/ttya0 is always raw: no console modes".into()));
        }
        r.clr = 0;
    }
    (r, None)
}

fn present(mask: u8, slot: u8) -> bool {
    slot >= 1 && slot <= 7 && slot != 3 && (mask >> slot) & 1 != 0
}

fn find(mask: u8) -> u8 {
    for s in [2u8, 1, 4, 5, 6, 7] {
        if present(mask, s) {
            return s;
        }
    }
    0
}

fn holder_pid(spec: u8) -> u32 {
    match spec {
        1 => 101,
        2 => GIR_SELF_PID,
        _ => 0,
    }
}

pub fn ref_parse_rec(shape: u8) -> GirRec {
    let args = stty_pool()[shape as usize];
    let (r, bad) = ref_stty_parse(args);
    GirRec::Parse {
        serial: r.serial,
        force: r.force,
        slot: r.slot,
        set: r.set,
        clr: r.clr,
        have_code: r.have_code,
        code: r.code,
        have_frame: r.have_frame,
        bits: r.frame.bits,
        parity: r.frame.parity,
        stop: r.frame.stop,
        err: bad.unwrap_or_default(),
    }
}

pub fn ref_getty_rec(shape: u8, holder: u8, presence: u8) -> GirRec {
    let args = getty_pool()[shape as usize];
    let usage = || GirRec::Getty {
        rc: 2,
        slot: 0,
        decision: 3,
        prog: 0,
        wctl: 0,
        wcmd: 0,
    };
    let mut line = RefLine { baud: 9600, bits: 8, parity: b'n', stop: 1 };
    let mut i = 1usize;
    let mut force = false;
    let mut slot: u8 = 0;
    while i < args.len() && args[i].starts_with('-') && args[i].len() > 1 {
        match args[i] {
            "-1" | "-l" | "-h" => {}
            "-F" => force = true,
            "-s" => {
                let ok = i + 1 < args.len()
                    && args[i + 1].as_bytes().len() == 1
                    && (b'1'..=b'7').contains(&args[i + 1].as_bytes()[0]);
                if !ok {
                    return usage();
                }
                i += 1;
                slot = args[i].as_bytes()[0] - b'0';
            }
            _ => return usage(),
        }
        i += 1;
    }
    let mut code = ref_baud_code("9600").unwrap();
    if i < args.len() {
        match ref_baud_code(args[i]) {
            Some(c) => {
                code = c;
                i += 1;
            }
            None => return usage(),
        }
    }
    if i < args.len() {
        let mut f = RefFrame::default();
        if !ref_framing(args[i], &mut f) {
            return usage();
        }
        line.bits = f.bits;
        line.parity = f.parity;
        line.stop = f.stop;
        i += 1;
    }
    if i < args.len() || line.bits < 7 {
        return usage();
    }
    let slot = if slot != 0 {
        if present(presence, slot) {
            slot
        } else {
            0
        }
    } else {
        find(presence)
    };
    if slot == 0 {
        return GirRec::Getty { rc: 1, slot: 0, decision: 1, prog: 0, wctl: 0, wcmd: 0 };
    }
    let hp = holder_pid(holder);
    if !force && hp != 0 && hp != GIR_SELF_PID {
        return GirRec::Getty { rc: 1, slot: 0, decision: 2, prog: 0, wctl: 0, wcmd: 0 };
    }
    GirRec::Getty {
        rc: 0,
        slot,
        decision: 4,
        prog: 1,
        wctl: ref_control(&line, code),
        wcmd: ref_command(&line, GIR_IRQ_ON),
    }
}

pub fn ref_stty_rec(shape: u8, holder: u8, cmd: u8, ctl: u8, presence: u8) -> GirRec {
    let args = stty_pool()[shape as usize];
    let (req, bad) = ref_stty_parse(args);
    if bad.is_some() {
        return GirRec::Stty { rc: 2, slot: 0, decision: 3, prog: 0, wctl: 0, wcmd: 0, report: 0 };
    }
    let line_change = req.have_code == 1 || req.have_frame == 1;
    let slot = if req.slot != 0 {
        if present(presence, req.slot) {
            req.slot
        } else {
            0
        }
    } else {
        find(presence)
    };
    if line_change {
        if slot == 0 {
            return GirRec::Stty { rc: 1, slot: 0, decision: 1, prog: 0, wctl: 0, wcmd: 0, report: 0 };
        }
        if req.force == 0 && holder_pid(holder) != 0 {
            return GirRec::Stty { rc: 1, slot: 0, decision: 2, prog: 0, wctl: 0, wcmd: 0, report: 0 };
        }
        let (nt, nc) = ref_stty_registers(&req, cmd, ctl);
        return GirRec::Stty { rc: 0, slot, decision: 4, prog: 1, wctl: nt, wcmd: nc, report: 0 };
    }
    let report = if args.len() == 1 || (req.serial == 1 && req.set == 0 && req.clr == 0) {
        1
    } else {
        0
    };
    GirRec::Stty { rc: 0, slot, decision: 0, prog: 0, wctl: 0, wcmd: 0, report }
}

pub fn ref_holder_rec(rows: &[u8; 4]) -> GirRec {
    let mut kinds = [0u8; 5];
    let mut cmds: Vec<String> = Vec::new();
    for (i, &row) in rows.iter().enumerate() {
        kinds[i] = row >> 6;
        let idx = (row & 0x3F) as usize;
        if idx >= GIR_CMD_POOL {
            cmds.push(String::new());
        } else {
            cmds.push(cmd_pool()[idx].to_string());
        }
    }
    kinds[4] = 2;
    cmds.push("/bin/netd".to_string());
    let names: Vec<String> = cmds
        .iter()
        .map(|c| crate::getty_service_irq::pg_name_ref(c))
        .collect();
    let mut pid = 0u32;
    for i in 0..5 {
        let kind = kinds[i];
        if kind == 0 || kind == 1 {
            continue;
        }
        let p = 100 + i as u32;
        if p == GIR_SELF_PID {
            continue;
        }
        if kind == 3 {
            continue;
        }
        if names[i] == "netd" || names[i] == "pppnetd" {
            pid = p;
            break;
        }
    }
    GirRec::Holder { names, cmds, pid }
}

pub fn ref_replay(case: &GirCase) -> Vec<GirRec> {
    case.inputs
        .iter()
        .map(|i| match i.kind {
            0 => ref_parse_rec(i.a),
            1 => ref_getty_rec(i.a & 0x1F, i.a >> 5, i.c),
            2 => ref_stty_rec(i.a & 0x1F, i.a >> 5, i.b, i.c, i.d),
            _ => ref_holder_rec(&[i.a, i.b, i.c, i.d]),
        })
        .collect()
}

#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct GirChecks {
    pub parse: bool,
    pub getty: bool,
    pub stty: bool,
    pub holder: bool,
    pub irq: bool,
    pub pin: bool,
    pub replay: bool,
}

#[derive(Clone, Debug, Serialize)]
pub struct GirRun {
    pub checks: GirChecks,
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub inputs: usize,
    pub records: usize,
    #[serde(skip)]
    pub dut: Vec<GirRec>,
    #[serde(skip)]
    pub refs: Vec<GirRec>,
}

fn compute_checks(dut: &[GirRec], refs: &[GirRec], replay: bool, k: u8) -> GirChecks {
    let mut c = GirChecks { replay, pin: pins_ok(), ..Default::default() };
    c.irq = k == GIR_IRQ_ON
        && dut.iter().all(|r| match r {
            GirRec::Getty { prog: 1, wcmd, .. } | GirRec::Stty { prog: 1, wcmd, .. } => {
                wcmd & GIR_IRD == 0
            }
            _ => true,
        });
    if dut.len() != refs.len() {
        return c;
    }
    c.parse = true;
    c.getty = true;
    c.stty = true;
    c.holder = true;
    for (d, r) in dut.iter().zip(refs.iter()) {
        match (d, r) {
            (GirRec::Parse { .. }, GirRec::Parse { .. }) => {
                if d != r {
                    c.parse = false;
                }
            }
            (GirRec::Getty { .. }, GirRec::Getty { .. }) => {
                if d != r {
                    c.getty = false;
                }
            }
            (GirRec::Stty { .. }, GirRec::Stty { .. }) => {
                if d != r {
                    c.stty = false;
                }
            }
            (GirRec::Holder { .. }, GirRec::Holder { .. }) => {
                if d != r {
                    c.holder = false;
                }
            }
            _ => {
                c.parse = false;
                c.getty = false;
                c.stty = false;
                c.holder = false;
            }
        }
    }
    c
}

/// Differential run: the pinned A2-1252 code against the reference model.
pub fn run_gir(case: &GirCase, mode: GirMut) -> Result<GirRun, String> {
    if !case.in_support() {
        return Err("getty_ssc_irq case out of support".into());
    }
    let exe = exe(mode)?;
    let script = render_script(case);
    let out1 = run_script(exe, mode, &script)?;
    let out2 = run_script(exe, mode, &script)?;
    let replay = out1 == out2;
    let text = String::from_utf8_lossy(&out1);
    let out = parse_output(&text)?;
    let refs = ref_replay(case);
    let checks = compute_checks(&out.recs, &refs, replay, out.k);
    let order: [(&str, bool); 7] = [
        ("irq", checks.irq),
        ("parse", checks.parse),
        ("getty", checks.getty),
        ("stty", checks.stty),
        ("holder", checks.holder),
        ("pin", checks.pin),
        ("replay", checks.replay),
    ];
    let sig = order
        .iter()
        .find(|(_, ok)| !*ok)
        .map(|(n, _)| format!("gir:{n}"));
    Ok(GirRun {
        checks,
        passed: sig.is_none(),
        failure_signature: sig,
        inputs: case.inputs.len(),
        records: out.recs.len(),
        dut: out.recs,
        refs,
    })
}

/// The header dumps (pools, `$09`) of one clean run, for the pool parity test.
pub fn gir_header() -> Result<GirOutput, String> {
    let exe = exe(GirMut::Clean)?;
    let out = run_script(exe, GirMut::Clean, "S 0\n")?;
    let text = String::from_utf8_lossy(&out);
    parse_output(&text)
}

/// A field-by-field mismatch report (test failures and evidence).
pub fn diff_report(case: &GirCase) -> Result<String, String> {
    let run = run_gir(case, GirMut::Clean)?;
    let mut rep = String::new();
    if run.dut.len() != run.refs.len() {
        rep.push_str(&format!("records: {} vs {}\n", run.dut.len(), run.refs.len()));
    }
    for (i, (d, r)) in run.dut.iter().zip(run.refs.iter()).enumerate() {
        if d != r {
            rep.push_str(&format!("rec[{i}]: C {d:?}\n         ref {r:?}\n"));
        }
        if rep.len() > 8000 {
            rep.push_str("... (truncated)\n");
            break;
        }
    }
    if rep.is_empty() {
        rep.push_str("no differences\n");
    }
    Ok(rep)
}

/// `find_failure` adapter: `mutate = true` selects the primary mutation
/// (the polled `$0B` constant).
pub fn run_gir_clean(case: &GirCase, mutate: bool) -> Result<GirRun, String> {
    run_gir(case, if mutate { GirMut::IrqOnPolled } else { GirMut::Clean })
}

/// The maximum inputs the case model allows (kept here for the runner).
pub const GIR_CAP: usize = GIR_MAX_INPUTS;

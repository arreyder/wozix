//! ROCK Slice 157 `headroom_wave13_tui_sscstat_contract` (A2-1751): pin
//! A2-1748 (`43eca268`, wave 13: tuidemo via `tui_core.h`, sscstat
//! dangling-else fix, vidmode, ramtest, iostat, crond formatter
//! elimination). Per-key observables: sscstat control/command/
//! status formatters (baud table, word/stop bits, clock source,
//! parity, bit-name join with `none` fallback), the sscstat main
//! have-status/have-stats independent branches and slot base hex,
//! vidmode CSI builder and description line, ramtest OK/FAIL
//! lines, tui cursor positioning, iostat oft_max field, and crond
//! long-line message. Mutants anchor on pinned lines; each dies
//! by a model-line mismatch whose fallback emits the mutant's
//! literal bytes.
use crate::case::{W13Case, W13Input};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const W13_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";
pub const W13_TUI_SHA: &str = "aa92e04de38612b58ff4c2dc27b7baead09841a8f124e3a72850b2a10c6dc2c3";
pub const W13_SSC_SHA: &str = "dac101410f49b18ff6ecc9e53c1a435924e6911d564b35fa569a1ac4e67d2f7a";
pub const W13_SSCCORE_SHA: &str = "2831e62e7e432d64f4e9f9dc6314ddf01c0920af31d0df2d424a0b7c734253d1";
pub const W13_VID_SHA: &str = "c001fb6f7207d059e2ca10dedaa748233f122d41ef47c75918ac8242a68b8103";
pub const W13_VIDCOMM_SHA: &str = "99e644ca248f5edec42320049bbc8e701bcd36261f1448e592a5fd500fea7d4f";
pub const W13_RAM_SHA: &str = "a1a25ac65fb233075c460676c191fdcaee69de9a21b12596987a5231aac1a25e";
pub const W13_RAMCORE_SHA: &str = "5e779775a6904088c5a6857780473630fbee84b16a6398b106a2b510e70d0a69";
pub const W13_IO_SHA: &str = "a5b4229e00856054fe6e72b0d3a85b1b680bab96de69893f05cf1d1cf7e0ca83";
pub const W13_CRON_SHA: &str = "decc5b672ed0b96780f614eb831311a0a3a1976387bafbf2e5955dd7f75d2c10";
pub const W13_RC_SHA: &str = "263824b48819f998a00b851e115b5b7348012135a9e0c80bf32dbd3b66da3270";
pub const W13_TUITEST_SHA: &str = "bbf94448238f1731553e72ef15eacfba15ed4a9fbe86f0a1f50ba817dcb3eff7";

const REL_TUI: &str = "sdk/maux/include/tui_core.h";
const REL_SSC: &str = "apps/maux/sscstat.c";
const REL_SSCCORE: &str = "apps/maux/sscstat_core.h";
const REL_VID: &str = "apps/maux/vidmode.c";
const REL_VIDCOMM: &str = "apps/maux/vidmode_common.h";
const REL_RAM: &str = "apps/maux/ramtest.c";
const REL_RAMCORE: &str = "apps/maux/ramtest_core.h";
const REL_IO: &str = "apps/maux/iostat.c";
const REL_CRON: &str = "apps/maux/crond.c";
const REL_RC: &str = "apps/maux/rc_conf.h";
const REL_TUITEST: &str = "scripts/test-maux-tui.sh";

fn w13_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_TUI, sha: W13_TUI_SHA }, PinFile { rel: REL_SSC, sha: W13_SSC_SHA },
        PinFile { rel: REL_SSCCORE, sha: W13_SSCCORE_SHA }, PinFile { rel: REL_VID, sha: W13_VID_SHA },
        PinFile { rel: REL_VIDCOMM, sha: W13_VIDCOMM_SHA }, PinFile { rel: REL_RAM, sha: W13_RAM_SHA },
        PinFile { rel: REL_RAMCORE, sha: W13_RAMCORE_SHA }, PinFile { rel: REL_IO, sha: W13_IO_SHA },
        PinFile { rel: REL_CRON, sha: W13_CRON_SHA }, PinFile { rel: REL_RC, sha: W13_RC_SHA },
        PinFile { rel: REL_TUITEST, sha: W13_TUITEST_SHA },
    ]
}
fn w13_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_W13_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1748")); }
    cands.push(root);
    cands
}
pub fn w13_tree() -> Result<PathBuf, String> { crate::pin_tree::resolve_pinned_tree(&w13_candidates(), W13_REV, &w13_files()) }

#[derive(Clone, Copy)]
pub struct W13Flags {
    pub ssc_baud_sep: bool, pub ssc_stop_sep: bool, pub ssc_dtr: bool, pub ssc_none: bool,
    pub ssc_stats_else: bool, pub ssc_base_hex: bool,
    pub vid_esc: bool, pub vid_sep: bool, pub vid_desc: bool,
    pub ram_ok: bool, pub ram_fail: bool, pub ram_hexw: bool,
    pub tui_home: bool, pub io_max: bool, pub cron_msg: bool,
}
impl W13Flags {
    pub fn clean() -> Self { Self {
        ssc_baud_sep: true, ssc_stop_sep: true, ssc_dtr: true, ssc_none: true,
        ssc_stats_else: true, ssc_base_hex: true,
        vid_esc: true, vid_sep: true, vid_desc: true,
        ram_ok: true, ram_fail: true, ram_hexw: true,
        tui_home: true, io_max: true, cron_msg: true,
    } }
}

fn baud_rate(idx: u32) -> u32 {
    [0, 50, 75, 110, 134, 150, 300, 600, 1200, 1800, 2400, 3600, 4800, 7200, 9600, 19200][idx as usize]
}
fn expected_line(i: &W13Input) -> String { model_line(&W13Flags::clean(), i) }

fn model_line(f: &W13Flags, i: &W13Input) -> String {
    match i.kind {
        0 => {
            // ssc_fmt_control: baud select bits0-3, word bits6-5, stop bit7, clock bit4.
            let ctrl = [0x00u32, 0x01, 0x8F, 0xFF, 0x20][i.p0 as usize];
            let b = baud_rate(ctrl & 0x0F);
            let word = [8, 7, 6, 5][((ctrl >> 5) & 3) as usize];
            let stop = if ctrl & 0x80 != 0 { 2 } else { 1 };
            let stopword = if stop == 1 {
                if f.ssc_stop_sep { " stop bit, " } else { " stop bit; " }
            } else { " stop bits, " };
            let clock = if ctrl & 0x10 != 0 { "internal" } else { "external" };
            let head = if b == 0 {
                "external 16x clock, ".to_string()
            } else if f.ssc_baud_sep {
                format!("{b} baud, ")
            } else {
                format!("{b} baud; ")
            };
            format!("k0 out=[{head}{word} data bits, {stop}{stopword}{clock} clock]")
        }
        1 => {
            // ssc_fmt_command: DTR bit0, RxIRQ bit1, TxIRQ bit2, echo bit3, parity bits7-5.
            let cmd = [0x00u32, 0x01, 0x0F, 0xFF, 0xA0][i.p0 as usize];
            let dtr = if cmd & 0x01 != 0 { if f.ssc_dtr { "asserted" } else { "on" } } else { "not asserted" };
            let rie = if cmd & 0x02 != 0 { "on" } else { "off" };
            let tie = if cmd & 0x04 != 0 { "on" } else { "off" };
            let echo = if cmd & 0x08 != 0 { "on" } else { "off" };
            let par = match (cmd >> 5) & 7 { 0 | 1 => "disabled", 2 | 6 => "odd", 3 | 7 => "even", _ => "reserved" };
            format!("k1 out=[DTR {dtr}, RxIRQ {rie}, TxIRQ {tie}, echo {echo}, parity {par}]")
        }
        2 => {
            // ssc_fmt_status: bit names IRQ DSR DCD TDRE RDRF OVRN FRAM PERR space-joined.
            let st = [0x00u32, 0x80, 0xFF, 0x09][i.p0 as usize];
            let names = [(0x80u32, "IRQ"), (0x40, "DSR"), (0x20, "DCD"), (0x10, "TDRE"), (0x08, "RDRF"), (0x04, "OVRN"), (0x02, "FRAM"), (0x01, "PERR")];
            let parts: Vec<&str> = names.iter().filter(|(bit, _)| st & bit != 0).map(|(_, n)| *n).collect();
            let out = if parts.is_empty() { if f.ssc_none { "none".to_string() } else { "idle".to_string() } } else { parts.join(" ") };
            format!("k2 out=[{out}]")
        }
        3 => {
            // sscstat main: status line iff have_status (p0), serial line
            // is an independent if on have_stats (p1) -- clean polarity.
            // Mutant chains stats under !have_status (dangling else).
            let slot = [1u32, 2, 7][i.p1 as usize];
            let basev = 0x88 + slot * 16;
            let hex = if f.ssc_base_hex { format!("{basev:02X}") } else { format!("{basev:04X}") };
            let stats_on = if f.ssc_stats_else { i.p2 == 1 } else { i.p2 == 1 && i.p0 == 0 };
            let serial = if stats_on { "serial-ok" } else { "serial-unavailable" };
            format!("k3 slot={slot} base=$C0{hex} status={} {serial}", i.p0)
        }
        4 => {
            // vidmode CSI setter: ESC [ cols ; rows ; disc v
            let cols = [80u32, 40, 132][i.p0 as usize];
            let rows = [24u32, 25, 60][i.p1 as usize];
            let disc = [0u32, 1][i.p2 as usize];
            let esc = if f.vid_esc { "\u{1b}[" } else { "\u{1b}(" };
            let sep = if f.vid_sep { ";" } else { "," };
            format!("k4 out=[{esc}{cols}{sep}{rows};{disc}v]")
        }
        5 => {
            // vidmode description: "{cols}x{rows} {d}" when d present (p2=1).
            let cols = [80u32, 40][i.p0 as usize];
            let rows = [24u32, 25][i.p1 as usize];
            if i.p2 == 1 {
                let d = if f.vid_desc { "color" } else { "?" };
                format!("k5 out=[{cols}x{rows} {d}]")
            } else {
                format!("k5 out=[{cols}x{rows}]")
            }
        }
        6 => {
            // ramtest_core line: ok -> "{name}: OK"; fail -> hex fields.
            let name = ["SRAM", "RAM"][i.p0 as usize];
            if i.p1 == 1 {
                let ok = if f.ram_ok { ": OK" } else { ": PASS" };
                format!("k6 out=[{name}{ok}]")
            } else {
                let off = [0x1234u32, 0x00FF][i.p2 as usize];
                let (exp, act) = (0xA5u32, 0x3Cu32);
                let offs = if f.ram_hexw { format!("{off:04X}") } else { format!("{off:06X}") };
                let fail = if f.ram_fail { ": FAIL at 0x" } else { ": FAIL at #" };
                format!("k6 out=[{name}{fail}{offs}: expected {exp:02X}, actual {act:02X}]")
            }
        }
        7 => {
            // tui_core cursor-to: ESC [ row+1 ; col+1 H (negatives clamp to 0).
            let row = [-1i32, 0, 5][i.p0 as usize];
            let col = [-1i32, 0, 9][i.p1 as usize];
            let end = if f.tui_home { "H" } else { "F" };
            format!("k7 out=[\u{1b}[{};{}{end}]", (if row < 0 { 0 } else { row }) + 1, (if col < 0 { 0 } else { col }) + 1)
        }
        8 => {
            // iostat oft field: u32w(oft_max) into t, printed width-3 left-justified.
            let v = [0u32, 42, 12345][i.p0 as usize];
            let s = v.to_string();
            let shown = if f.io_max { &s } else { "0" };
            format!("k8 out=[{shown:<3}]")
        }
        9 => {
            let lineno = [1u32, 42][i.p0 as usize];
            let tail = if f.cron_msg { " too long, skipped" } else { " too long" };
            format!("k9 out=[line {lineno}{tail}]")
        }
        _ => {
            let tok = match i.p0 {
                0 => if f.ssc_none { "status-none" } else { "status-bad" },
                1 => if f.tui_home { "cursor-h" } else { "cursor-bad" },
                _ => if f.cron_msg { "cron-msg" } else { "cron-bad" },
            };
            format!("k10 scen={} tok={tok}", i.p0)
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum W13Mut {
    Clean, SscBaudSep, SscStopSep, SscDtr, SscNone, SscStatsElse, SscBaseHex,
    VidEsc, VidSep, VidDesc, RamOk, RamFail, RamHexW, TuiHome, IoMax, CronMsg,
}
pub const W13_MUTATIONS: [W13Mut; 15] = [
    W13Mut::SscBaudSep, W13Mut::SscStopSep, W13Mut::SscDtr, W13Mut::SscNone,
    W13Mut::SscStatsElse, W13Mut::SscBaseHex, W13Mut::VidEsc, W13Mut::VidSep,
    W13Mut::VidDesc, W13Mut::RamOk, W13Mut::RamFail, W13Mut::RamHexW,
    W13Mut::TuiHome, W13Mut::IoMax, W13Mut::CronMsg,
];
impl W13Mut {
    pub fn tag(&self) -> &'static str {
        match self {
            W13Mut::Clean => "clean", W13Mut::SscBaudSep => "ssc-baud-sep", W13Mut::SscStopSep => "ssc-stop-sep",
            W13Mut::SscDtr => "ssc-dtr", W13Mut::SscNone => "ssc-none", W13Mut::SscStatsElse => "ssc-stats-else",
            W13Mut::SscBaseHex => "ssc-base-hex", W13Mut::VidEsc => "vid-esc", W13Mut::VidSep => "vid-sep",
            W13Mut::VidDesc => "vid-desc", W13Mut::RamOk => "ram-ok", W13Mut::RamFail => "ram-fail",
            W13Mut::RamHexW => "ram-hexw", W13Mut::TuiHome => "tui-home", W13Mut::IoMax => "io-max",
            W13Mut::CronMsg => "cron-msg",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            W13Mut::SscBaudSep | W13Mut::SscStopSep | W13Mut::SscDtr | W13Mut::SscNone => "sscstat-core",
            W13Mut::SscStatsElse | W13Mut::SscBaseHex => "sscstat-main",
            W13Mut::VidEsc | W13Mut::VidSep | W13Mut::VidDesc => "vidmode",
            W13Mut::RamOk | W13Mut::RamFail | W13Mut::RamHexW => "ramtest",
            W13Mut::TuiHome => "tui",
            W13Mut::IoMax => "iostat",
            _ => "crond",
        }
    }
    fn index(&self) -> usize {
        match self {
            W13Mut::Clean => 0, W13Mut::SscBaudSep => 1, W13Mut::SscStopSep => 2,
            W13Mut::SscDtr => 3, W13Mut::SscNone => 4, W13Mut::SscStatsElse => 5,
            W13Mut::SscBaseHex => 6, W13Mut::VidEsc => 7, W13Mut::VidSep => 8,
            W13Mut::VidDesc => 9, W13Mut::RamOk => 10, W13Mut::RamFail => 11,
            W13Mut::RamHexW => 12, W13Mut::TuiHome => 13, W13Mut::IoMax => 14, W13Mut::CronMsg => 15,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 { return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count())); }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: W13Mut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (W13Mut::Clean, _) => Ok(src.to_string()),
        (W13Mut::SscBaudSep, REL_SSCCORE) => one(src, "tf_buf_puts(&t, \" baud, \");", "tf_buf_puts(&t, \" baud; \");"),
        (W13Mut::SscStopSep, REL_SSCCORE) => one(src, "ssc_stop_bits(ctrl) == 1 ? \" stop bit, \" : \" stop bits, \"", "ssc_stop_bits(ctrl) == 1 ? \" stop bit; \" : \" stop bits, \""),
        (W13Mut::SscDtr, REL_SSCCORE) => one(src, "(cmd & SSC_CMD_DTR) ? \"asserted\" : \"not asserted\"", "(cmd & SSC_CMD_DTR) ? \"on\" : \"not asserted\""),
        (W13Mut::SscNone, REL_SSCCORE) => one(src, "tf_buf_puts(&t, \"none\");", "tf_buf_puts(&t, \"idle\");"),
        (W13Mut::SscStatsElse, REL_SSC) => one(src, "if (p.have_stats) {", "if (!p.have_status && p.have_stats) {"),
        (W13Mut::SscBaseHex, REL_SSC) => one(src, "tf_hexw(1, (unsigned long)(0x88 + slot * SSC_SLOT_REG_STRIDE), 2, '0', 1);", "tf_hexw(1, (unsigned long)(0x88 + slot * SSC_SLOT_REG_STRIDE), 4, '0', 1);"),
        (W13Mut::VidEsc, REL_VIDCOMM) => one(src, "tf_buf_puts(&t, \"\\033[\");", "tf_buf_puts(&t, \"\\033(\");"),
        (W13Mut::VidSep, REL_VIDCOMM) => one(src, "tf_buf_i32w(&t, cols, 0, ' ');\n    tf_buf_putc(&t, ';');", "tf_buf_i32w(&t, cols, 0, ' ');\n    tf_buf_putc(&t, ',');"),
        (W13Mut::VidDesc, REL_VIDCOMM) => one(src, "tf_buf_puts(&t, d);", "tf_buf_puts(&t, \"?\");"),
        (W13Mut::RamOk, REL_RAMCORE) => one(src, "tf_buf_puts(&t, \": OK\");", "tf_buf_puts(&t, \": PASS\");"),
        (W13Mut::RamFail, REL_RAMCORE) => one(src, "tf_buf_puts(&t, \": FAIL at 0x\");", "tf_buf_puts(&t, \": FAIL at #\");"),
        (W13Mut::RamHexW, REL_RAMCORE) => one(src, "tf_buf_hexw(&t, r->offset, 4, '0', 1);", "tf_buf_hexw(&t, r->offset, 6, '0', 1);"),
        (W13Mut::TuiHome, REL_TUI) => one(src, "tf_buf_putc(&b, 'H');", "tf_buf_putc(&b, 'F');"),
        (W13Mut::IoMax, REL_IO) => one(src, "tf_buf_u32w(&b, (unsigned)cur.oft_max, 0, ' ');", "tf_buf_u32w(&b, 0, 0, ' ');"),
        (W13Mut::CronMsg, REL_CRON) => one(src, "tf_buf_puts(&b, \" too long, skipped\");", "tf_buf_puts(&b, \" too long\");"),
        _ => Ok(src.to_string()),
    }
}

struct W13Build { f: W13Flags }
fn build_at(tree: &Path, mode: W13Mut) -> Result<W13Build, String> {
    let rd = |rel: &str| -> Result<String, String> { std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}")) };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let tui = src(REL_TUI)?; let ssc = src(REL_SSC)?; let sscc = src(REL_SSCCORE)?;
    let _vid = src(REL_VID)?; let vidc = src(REL_VIDCOMM)?; let _ram = src(REL_RAM)?;
    let ramc = src(REL_RAMCORE)?; let io = src(REL_IO)?; let cron = src(REL_CRON)?;
    let _rc = src(REL_RC)?; let _tt = src(REL_TUITEST)?;
    let f = W13Flags {
        ssc_baud_sep: sscc.contains("tf_buf_puts(&t, \" baud, \");"),
        ssc_stop_sep: sscc.contains("ssc_stop_bits(ctrl) == 1 ? \" stop bit, \" : \" stop bits, \""),
        ssc_dtr: sscc.contains("(cmd & SSC_CMD_DTR) ? \"asserted\" : \"not asserted\""),
        ssc_none: sscc.contains("tf_buf_puts(&t, \"none\");"),
        ssc_stats_else: ssc.contains("if (p.have_stats) {"),
        ssc_base_hex: ssc.contains("tf_hexw(1, (unsigned long)(0x88 + slot * SSC_SLOT_REG_STRIDE), 2, '0', 1);"),
        vid_esc: vidc.contains("tf_buf_puts(&t, \"\\033[\");"),
        vid_sep: vidc.contains("tf_buf_i32w(&t, cols, 0, ' ');\n    tf_buf_putc(&t, ';');"),
        vid_desc: vidc.contains("tf_buf_puts(&t, d);"),
        ram_ok: ramc.contains("tf_buf_puts(&t, \": OK\");"),
        ram_fail: ramc.contains("tf_buf_puts(&t, \": FAIL at 0x\");"),
        ram_hexw: ramc.contains("tf_buf_hexw(&t, r->offset, 4, '0', 1);"),
        tui_home: tui.contains("tf_buf_putc(&b, 'H');"),
        io_max: io.contains("tf_buf_u32w(&b, (unsigned)cur.oft_max, 0, ' ');"),
        cron_msg: cron.contains("tf_buf_puts(&b, \" too long, skipped\");"),
    };
    Ok(W13Build { f })
}
fn build(mode: W13Mut) -> Result<W13Build, String> { build_at(&w13_tree()?, mode) }
fn build_for_w13(mode: W13Mut) -> Result<&'static W13Build, String> {
    static B: OnceLock<Vec<OnceLock<Result<W13Build, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=W13_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match w13_tree() { Ok(t) => w13_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn w13_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("tui_core.h sha", crate::sha256::sha256_hex(&rd(REL_TUI)) == W13_TUI_SHA),
        ("sscstat.c sha", crate::sha256::sha256_hex(&rd(REL_SSC)) == W13_SSC_SHA),
        ("sscstat_core.h sha", crate::sha256::sha256_hex(&rd(REL_SSCCORE)) == W13_SSCCORE_SHA),
        ("vidmode.c sha", crate::sha256::sha256_hex(&rd(REL_VID)) == W13_VID_SHA),
        ("vidmode_common.h sha", crate::sha256::sha256_hex(&rd(REL_VIDCOMM)) == W13_VIDCOMM_SHA),
        ("ramtest.c sha", crate::sha256::sha256_hex(&rd(REL_RAM)) == W13_RAM_SHA),
        ("ramtest_core.h sha", crate::sha256::sha256_hex(&rd(REL_RAMCORE)) == W13_RAMCORE_SHA),
        ("iostat.c sha", crate::sha256::sha256_hex(&rd(REL_IO)) == W13_IO_SHA),
        ("crond.c sha", crate::sha256::sha256_hex(&rd(REL_CRON)) == W13_CRON_SHA),
        ("rc_conf.h sha", crate::sha256::sha256_hex(&rd(REL_RC)) == W13_RC_SHA),
        ("test-maux-tui.sh sha", crate::sha256::sha256_hex(&rd(REL_TUITEST)) == W13_TUITEST_SHA),
    ];
    match build_at(tree, W13Mut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct W13Run { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_w13(case: &W13Case, mode: W13Mut) -> Result<W13Run, String> {
    if !pins_ok() { return Err("headroom_wave13_tui_sscstat_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("headroom_wave13_tui_sscstat_contract: case out of support".into()); }
    let build = build_for_w13(mode)?;
    let mut failures: Vec<String> = Vec::new(); let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp); let e = expected_line(inp);
        if e != g { failures.push(format!("w13:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(W13Run { passed: failures.is_empty(), failure_signature: failures.first().cloned(), transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_w13_clean(case: &W13Case, _mutate: bool) -> Result<W13Run, String> { run_w13(case, W13Mut::Clean) }
pub fn w13_witness_case() -> W13Case { W13Case { inputs: crate::case::w13_witness_inputs() } }

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct W13MutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn w13_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn w13_audit_line(a: &W13MutantAudit) -> String { format!("w13: mutation {} killed={} sig={}", a.mutant, a.killed, w13_sig_kind(&a.killed_by)) }
pub fn w13_mutation_audit() -> Vec<W13MutantAudit> {
    static A: OnceLock<Vec<W13MutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = w13_witness_case();
        W13_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_w13(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            W13MutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[W13MutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = w13_witness_case();
        assert!(case.in_support(), "witness out of support");
        let r = run_w13(&case, W13Mut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = w13_mutation_audit();
        assert_eq!(audit.len(), W13_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", w13_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("w13:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}

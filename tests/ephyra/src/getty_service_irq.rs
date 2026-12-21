//! ROCK Slice 34 `getty_service_irq` (A2-1261): the A2-1247/A2-1252 P6.17
//! contracts, differential against an independent Rust reference model and
//! the read-only `a2-1247` tree.
//!
//! Three contracts, one harness:
//!
//! * **getty boot gate**: `rc_getty_should_boot()` -- `ENABLE_GETTY` is
//!   tri-state (`AUTO` default / `YES` / `NO`), `AUTO` needs
//!   `RC_GETTY_MIN_BANKS` probed banks and an SSC and refuses while netd is
//!   resolved on (a level-3 preset counts), `YES` drops only the bank
//!   condition, and `cmd_boot` starts getty from the machine gate, not from
//!   the runlevel (getty's preset is on at every level);
//! * **`ssc_net_holder()`** (`ssc_slot.h`): ownership of the line is a live
//!   `netd`/`pppnetd` process found by a pgrep-style `SYS_PSTAT` scan whose
//!   name matching is the real `pgrep_core.h` `pg_name()` (the RX-IRQ bit is
//!   not an owner: the kernel ttyS0 driver sets it on a free line);
//! * **`SSC_CMD_IRQ_ON` ($09)**: getty and stty program the 6551 in the
//!   kernel's interrupt mode and never take the line polled, so kernel RX
//!   keeps working underneath; `stty_registers()` always ends with the RX
//!   IRQ bit on, and a never-programmed card gets exactly $09.
//!
//! The harness host-compiles the pinned **guest branch** of the
//! `apps/maux/service.c` (real `rc_conf.h`, and the real `pgrep_core.h`,
//! `ssc_core.h`, `stty_core.h`), shimming only `<maux.h>`, `<kstat.h>` and
//! `<ssc_slot.h>` (whose `ssc_write()` is 6502 inline asm); the
//! `ssc_net_holder()` loop is transcribed in `holder_model.h` over the real
//! `pg_name()`, and the real `ssc_slot.h` drive is pinned by source.
//!
//! Checks: `argv` (the per-service argv table, getty's `-s 2` + `GETTY_ARGS`
//! split), `getty` (the gate plus the exact boot spawn sequence), `holder`
//! (the extracted names and the holder pid), `irq` (the $09 constant, the
//! getty programming bytes and the full `stty_registers` arithmetic), `pin`
//! (the four source pins) and `replay` (two byte-identical runs).

use crate::case::{GiaCase, GIA_MAX_INPUTS};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::OnceLock;

/// The A2-1247/A2-1252 pinned constants.
pub const GIA_MIN_BANKS: u32 = 8;
pub const GIA_IRQ_ON: u8 = 0x09;
pub const GIA_IRD: u8 = 0x02; // receive interrupt DISABLED
pub const GIA_DTR: u8 = 0x01;
pub const GIA_BRG: u8 = 0x10;
pub const GIA_HTTPD_PORT: u32 = 80;
pub const GIA_GOPHERD_PORT: u32 = 70;
pub const GIA_TIMESYNC_DEFAULT: &str = "127.0.0.1:37";
/// The process row base pid the harness's shim reports (100 + row).
pub const GIA_ROW_PID: u32 = 100;

const SERVICE_NAMES: [&str; 9] = [
    "vidmode", "dmesg", "timesync", "inetd", "crond", "netd", "getty", "httpd", "gopherd",
];

/// The read-only A2-1247 revision markers: a stale tree must never pass.
const GIA_MARKERS: [(&str, &str); 4] = [
    ("apps/maux/rc_conf.h", "rc_getty_should_boot"),
    ("apps/maux/service.c", "getty_ssc2_present"),
    ("apps/maux/ssc_core.h", "SSC_CMD_IRQ_ON"),
    ("apps/maux/ssc_slot.h", "ssc_net_holder"),
];

/// Resolve the read-only A2-1247 tree (`$A2_GIA_TREE`, the sibling
/// `a2-1247` worktree, then this repo once merged).
const GIA_RC_CONF_SHA: &str = "6b659688bb407b428abf9c1ddbdb4ce867dca6f1b97fa06dd909ce8906815e10";
const GIA_SERVICE_SHA: &str = "6a020be25d0ca146929786263171c263c04c5ca26f477f9a0670a1cc829d56fc";
const GIA_SSC_CORE_SHA: &str = "76c5325dee864d89f3df070734fc3ce67263d833b96b31a6413558fc96635e48";
const GIA_SSC_SLOT_SHA: &str = "12752873717e31fc2a6a9cd9bcb9ae77621450204a6d1b756e6d55651dc7bc39";
const GIA_GETTY_SHA: &str = "e38f4cb75a13d01f0191210b187431c22274cc3aabc525a4229b7e41eb5d5aa1";
const GIA_STTY_CORE_SHA: &str = "ecbfd4592aad679d2b329b4b84dbfb7e3a9daa1714120d39ed8f993ba665c997";
const GIA_PGREP_CORE_SHA: &str = "11616fa82e78638f618d5a0296523fbe8bd84eb65d5471d47cb374f6940ca38f";
pub fn gia_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_per_file(Some("A2_GIA_TREE"), &["a2-1247"], &[crate::pin_tree::PinFile { rel: "apps/maux/rc_conf.h", sha: GIA_RC_CONF_SHA }, crate::pin_tree::PinFile { rel: "apps/maux/service.c", sha: GIA_SERVICE_SHA }, crate::pin_tree::PinFile { rel: "apps/maux/ssc_core.h", sha: GIA_SSC_CORE_SHA }, crate::pin_tree::PinFile { rel: "apps/maux/ssc_slot.h", sha: GIA_SSC_SLOT_SHA }, crate::pin_tree::PinFile { rel: "apps/maux/getty.c", sha: GIA_GETTY_SHA }, crate::pin_tree::PinFile { rel: "apps/maux/stty_core.h", sha: GIA_STTY_CORE_SHA }, crate::pin_tree::PinFile { rel: "apps/maux/pgrep_core.h", sha: GIA_PGREP_CORE_SHA }])
}

fn gia_markers_ok(p: &Path) -> bool {
    GIA_MARKERS.iter().all(|(f, needle)| {
        std::fs::read_to_string(p.join(f))
            .map(|t| t.contains(needle))
            .unwrap_or(false)
    })
}

/// The four source pins: the guard, the getty programming site and the
/// A2-1252 removal of the polled constant must still be in the tree.
pub fn gia_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let read = |rel: &str| std::fs::read_to_string(tree.join(rel)).unwrap_or_default();
    let rc = read("apps/maux/rc_conf.h");
    let svc = read("apps/maux/service.c");
    let slot = read("apps/maux/ssc_slot.h");
    let ssc = read("apps/maux/ssc_core.h");
    let getty = read("apps/maux/getty.c");
    let stty = read("apps/maux/stty_core.h");
    vec![
        (
            "boot",
            rc.contains("#define RC_GETTY_MIN_BANKS 8")
                && rc.contains("rc_getty_should_boot")
                && svc.contains("rc_getty_should_boot(c, getty_banks(), getty_ssc2_present())"),
        ),
        (
            "holder",
            slot.contains("ssc_net_holder")
                && slot.contains("pg_name(cmd, name, sizeof name)")
                && slot.contains("strcmp(name, \"netd\")")
                && slot.contains("strcmp(name, \"pppnetd\")")
                && slot.contains("st.state == MAUX_PCB_UNUSED")
                && slot.contains("(int)st.pid == me"),
        ),
        (
            "irq",
            ssc.contains("#define SSC_CMD_IRQ_ON  0x09")
                && !ssc.contains("SSC_CMD_POLLED")
                && getty.contains("ssc_command(&line, SSC_CMD_IRQ_ON)")
                && getty.contains("ssc_net_holder()")
                && stty.contains("& ~SSC_CMD_IRD")
                && stty.contains("SSC_CMD_IRQ_ON"),
        ),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| {
        gia_tree()
            .map(|t| gia_pins(&t).iter().all(|(_, ok)| *ok))
            .unwrap_or(false)
    })
}

/// `/etc/rc.conf` pool: the tri-state, the args and the netd/runlevel
/// interactions.
pub fn conf_pool() -> &'static [&'static str] {
    &[
        "",
        "DEFAULT_RUNLEVEL=3\n",
        "DEFAULT_RUNLEVEL=1\n",
        "ENABLE_GETTY=AUTO\n",
        "ENABLE_GETTY=YES\n",
        "ENABLE_GETTY=NO\n",
        "ENABLE_GETTY=NO\nGETTY_ARGS=2400 8n2\n",
        "ENABLE_GETTY=YES\nGETTY_ARGS=1200 7o2\n",
        "ENABLE_GETTY=AUTO\nGETTY_ARGS=\n",
        "ENABLE_GETTY=YES\nGETTY_ARGS=300 7e1\nENABLE_NETD=YES\n",
        "ENABLE_GETTY=AUTO\nENABLE_NETD=NO\nDEFAULT_RUNLEVEL=3\n",
        "ENABLE_GETTY=auto\nGETTY_ARGS=9600 8n1\n",
    ]
}

/// `/boot/cmdline` pool: runlevel overrides (the netd spawn level is the
/// boot level; the getty gate reads the *resolved default* level).
pub fn cmdline_pool() -> &'static [&'static str] {
    &[
        "",
        "runlevel=1",
        "runlevel=3",
        "single",
        "noinetd",
        "runlevel=3 single",
        "runlevel=9",
        "keep",
    ]
}

/// The process-command pool, shared with the harness's `cmd_pool` (the
/// harness prints every command, so a drift fails the `holder` check).
pub fn cmd_pool() -> &'static [&'static str] {
    &[
        "/bin/netd -t",
        "/bin/pppnetd",
        "/bin/networkd",
        "netd",
        "/bin/netd\t-t",
        "/bin/dir/netd",
        "/bin/pppnetd x",
        "/bin/netd2",
        "",
        "/bin/ne",
        "/usr/bin/netd",
        "/bin/pppd",
        "/bin/pppnetd/extra",
        "  /bin/netd",
        "/bin/netd ",
        "/bin/NETD",
    ]
}

const GIA_HARNESS: &str = include_str!("getty_service_irq/harness.c");
const GIA_MAUX_SHIM: &str = include_str!("getty_service_irq/maux_shim.h");
const GIA_KSTAT_SHIM: &str = include_str!("getty_service_irq/kstat_shim.h");
const GIA_SSC_SLOT_SHIM: &str = include_str!("getty_service_irq/ssc_slot_shim.h");
const GIA_HOLDER_MODEL: &str = include_str!("getty_service_irq/holder_model.h");

/// One mutation of the device under test.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum GiaMut {
    Clean,
    /// `RC_GETTY_MIN_BANKS` 8 -> 7.
    GettyMinBanks,
    /// The netd-resolved suppression term dropped.
    GettyIgnoreNetd,
    /// `AUTO` drops the bank condition (always starts).
    GettyAutoNoBanks,
    /// The SSC-presence term dropped.
    GettyNoSsc,
    /// `cmd_boot` gates getty by runlevel instead of the machine.
    GettyRunlevel,
    /// `GETTY_ARGS` passed as one argv word.
    GettyArgsLump,
    /// The real `pg_name()` keeps scanning past a tab.
    PgTabStop,
    /// The real `pg_name()` stops at the first slash.
    PgFirstSlash,
    /// The holder scan drops the pppnetd name.
    HolderDropPpp,
    /// The holder scan accepts UNUSED slots.
    HolderUnused,
    /// The holder scan matches names as substrings.
    HolderSubstring,
    /// `SSC_CMD_IRQ_ON` becomes the old polled $0B.
    IrqOnPolled,
    /// `stty_registers` keeps the incoming RX-IRQ bit.
    SttyKeepsIrd,
    /// The never-programmed default becomes 0 instead of $09.
    SttyDefaultZero,
}

impl GiaMut {
    fn tag(self) -> &'static str {
        match self {
            GiaMut::Clean => "clean",
            GiaMut::GettyMinBanks => "getty-min-banks",
            GiaMut::GettyIgnoreNetd => "getty-ignore-netd",
            GiaMut::GettyAutoNoBanks => "getty-auto-no-banks",
            GiaMut::GettyNoSsc => "getty-no-ssc",
            GiaMut::GettyRunlevel => "getty-runlevel",
            GiaMut::GettyArgsLump => "getty-args-lump",
            GiaMut::PgTabStop => "pg-tab-stop",
            GiaMut::PgFirstSlash => "pg-first-slash",
            GiaMut::HolderDropPpp => "holder-drop-ppp",
            GiaMut::HolderUnused => "holder-unused",
            GiaMut::HolderSubstring => "holder-substring",
            GiaMut::IrqOnPolled => "irq-on-polled",
            GiaMut::SttyKeepsIrd => "stty-keeps-ird",
            GiaMut::SttyDefaultZero => "stty-default-zero",
        }
    }
    fn index(self) -> usize {
        match self {
            GiaMut::Clean => 0,
            GiaMut::GettyMinBanks => 1,
            GiaMut::GettyIgnoreNetd => 2,
            GiaMut::GettyAutoNoBanks => 3,
            GiaMut::GettyNoSsc => 4,
            GiaMut::GettyRunlevel => 5,
            GiaMut::GettyArgsLump => 6,
            GiaMut::PgTabStop => 7,
            GiaMut::PgFirstSlash => 8,
            GiaMut::HolderDropPpp => 9,
            GiaMut::HolderUnused => 10,
            GiaMut::HolderSubstring => 11,
            GiaMut::IrqOnPolled => 12,
            GiaMut::SttyKeepsIrd => 13,
            GiaMut::SttyDefaultZero => 14,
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

fn build_dir(mode: GiaMut) -> PathBuf {
    crate::tmp::track_path(std::env::temp_dir().join(format!(
        "a2-ephyra-gia-{}-{}",
        std::process::id(),
        mode.tag()
    )))
}

fn build_exe(mode: GiaMut) -> Result<PathBuf, String> {
    let tree = gia_tree()?;
    let dir = build_dir(mode);
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let read = |rel: &str| -> Result<String, String> {
        let p = tree.join(rel);
        std::fs::read_to_string(&p).map_err(|e| format!("read {}: {e}", p.display()))
    };
    let mut rc_conf = read("apps/maux/rc_conf.h")?;
    let mut service = read("apps/maux/service.c")?;
    let mut pgrep = read("apps/maux/pgrep_core.h")?;
    let mut ssc = read("apps/maux/ssc_core.h")?;
    let mut stty = read("apps/maux/stty_core.h")?;
    let mut holder = GIA_HOLDER_MODEL.to_string();
    match mode {
        GiaMut::GettyMinBanks => {
            rc_conf = patch(&rc_conf, "#define RC_GETTY_MIN_BANKS 8", "#define RC_GETTY_MIN_BANKS 7", "GettyMinBanks")?;
        }
        GiaMut::GettyIgnoreNetd => {
            rc_conf = patch(
                &rc_conf,
                "if (!c->enable_getty || !ssc_present || c->enable_netd)",
                "if (!c->enable_getty || !ssc_present) /* A2-1261 mutation */",
                "GettyIgnoreNetd",
            )?;
        }
        GiaMut::GettyAutoNoBanks => {
            rc_conf = patch(
                &rc_conf,
                "return banks >= RC_GETTY_MIN_BANKS;",
                "{ (void)banks; return 1; } /* A2-1261 mutation */",
                "GettyAutoNoBanks",
            )?;
        }
        GiaMut::GettyNoSsc => {
            rc_conf = patch(
                &rc_conf,
                "|| !ssc_present ||",
                "|| (ssc_present ? 0 : 0) || /* A2-1261 mutation */",
                "GettyNoSsc",
            )?;
        }
        GiaMut::GettyRunlevel => {
            service = patch(
                &service,
                "rc_getty_should_boot(c, getty_banks(), getty_ssc2_present())",
                "(getty_banks() >= 0 && getty_ssc2_present() >= 0 && svc_enabled(s, c, level)) /* A2-1261 mutation */",
                "GettyRunlevel",
            )?;
        }
        GiaMut::GettyArgsLump => {
            service = patch(
                &service,
                "for (tok = strtok(args, \" \\t\"); tok && ac < maxa - 1;\n             tok = strtok(NULL, \" \\t\"))\n            av[ac++] = tok;",
                "tok = strtok(args, \" \\t\");\n        if (tok)\n            av[ac++] = args; /* A2-1261 mutation */",
                "GettyArgsLump",
            )?;
        }
        GiaMut::PgTabStop => {
            pgrep = patch(
                &pgrep,
                "while (cmd[i] && cmd[i] != ' ' && cmd[i] != '\\t')",
                "while (cmd[i] && cmd[i] != ' ') /* A2-1261 mutation */",
                "PgTabStop",
            )?;
        }
        GiaMut::PgFirstSlash => {
            pgrep = patch(
                &pgrep,
                "if (cmd[i] == '/')\n            start = i + 1;",
                "if (cmd[i] == '/') {\n            start = i + 1;\n            break;\n        } /* A2-1261 mutation */",
                "PgFirstSlash",
            )?;
        }
        GiaMut::HolderDropPpp => {
            holder = patch(
                &holder,
                " || !strcmp(name, \"pppnetd\")",
                " /* A2-1261 mutation */",
                "HolderDropPpp",
            )?;
        }
        GiaMut::HolderUnused => {
            holder = patch(
                &holder,
                "st.state == MAUX_PCB_UNUSED",
                "0 /* A2-1261 mutation */",
                "HolderUnused",
            )?;
        }
        GiaMut::HolderSubstring => {
            holder = patch(
                &holder,
                "!strcmp(name, \"netd\")",
                "strstr(name, \"netd\") != 0 /* A2-1261 mutation */",
                "HolderSubstring",
            )?;
        }
        GiaMut::IrqOnPolled => {
            ssc = patch(&ssc, "#define SSC_CMD_IRQ_ON  0x09", "#define SSC_CMD_IRQ_ON  0x0B", "IrqOnPolled")?;
        }
        GiaMut::SttyKeepsIrd => {
            stty = patch(
                &stty,
                "(unsigned char)((command & 0x1F) & ~SSC_CMD_IRD)",
                "(unsigned char)(command & 0x1F) /* A2-1261 mutation */",
                "SttyKeepsIrd",
            )?;
        }
        GiaMut::SttyDefaultZero => {
            stty = patch(
                &stty,
                ": SSC_CMD_IRQ_ON;",
                ": 0x00; /* A2-1261 mutation */",
                "SttyDefaultZero",
            )?;
        }
        _ => {}
    }
    if !rc_conf.contains("rc_getty_should_boot") || !ssc.contains("SSC_CMD_IRQ_ON") {
        return Err("mutated source lost a contract marker".into());
    }
    for (name, text) in [
        ("rc_conf.h", &rc_conf),
        ("service.c", &service),
        ("pgrep_core.h", &pgrep),
        ("ssc_core.h", &ssc),
        ("stty_core.h", &stty),
        ("holder_model.h", &holder),
    ] {
        std::fs::write(dir.join(name), text).map_err(|e| e.to_string())?;
    }
    std::fs::write(dir.join("maux.h"), GIA_MAUX_SHIM).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("kstat.h"), GIA_KSTAT_SHIM).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("ssc_slot.h"), GIA_SSC_SLOT_SHIM).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("harness.c"), GIA_HARNESS).map_err(|e| e.to_string())?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("gia");
    let st = Command::new(&gcc)
        .args(["-std=c99", "-Wall", "-Wextra", "-Werror", "-O2", "-I"])
        .arg(&dir)
        .arg(format!("-DSIA_BUILD_TAG=\"{}\"", mode.tag()))
        .arg(dir.join("harness.c"))
        .arg("-o")
        .arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!(
            "gcc getty_service_irq ({}) failed: {}",
            mode.tag(),
            String::from_utf8_lossy(&st.stderr)
        ));
    }
    Ok(exe)
}

fn exe(mode: GiaMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; 15] = [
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
    S[mode.index()].get_or_init(|| build_exe(mode)).as_ref().map_err(|e| e.clone())
}

fn hex_field(b: &[u8]) -> String {
    if b.is_empty() {
        "00".to_string()
    } else {
        b.iter().map(|x| format!("{x:02x}")).collect()
    }
}

fn render_script(case: &GiaCase) -> String {
    let conf = conf_pool();
    let cmd = cmdline_pool();
    let mut s = String::new();
    for i in &case.inputs {
        match i.kind {
            0 => s.push_str(&format!(
                "B {} {} {} {}\n",
                i.b,
                i.c & 1,
                hex_field(conf[i.a as usize].as_bytes()),
                hex_field(cmd[i.d as usize].as_bytes())
            )),
            1 => s.push_str(&format!("H {} {} {} {}\n", i.a, i.b, i.c, i.d)),
            _ => s.push_str(&format!("I {} {} {} {}\n", i.a, i.b, i.c, i.d)),
        }
    }
    s
}

fn run_script(exe: &Path, mode: GiaMut, script: &str) -> Result<Vec<u8>, String> {
    use std::io::Write as _;
    let mut child = Command::new(exe)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| format!("spawn getty_service_irq harness: {e}"))?;
    child
        .stdin
        .as_mut()
        .ok_or("no stdin")?
        .write_all(script.as_bytes())
        .map_err(|e| format!("write getty_service_irq harness: {e}"))?;
    let out = child
        .wait_with_output()
        .map_err(|e| format!("wait getty_service_irq harness: {e}"))?;
    if !out.status.success() {
        return Err(format!(
            "getty_service_irq harness exit {:?}: {}",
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
pub struct GiaRec {
    pub kind: u8,
    pub parse_rc: i32,
    pub level: u8,
    pub should_boot: u8,
    /// `B`/`S`: the boot spawn sequence (argv per spawn).
    pub boot: Vec<Vec<String>>,
    /// `A`: the argv table for every service.
    pub argv: Vec<(String, Vec<String>)>,
    /// `c`/`n`: the row commands and the real `pg_name()` results.
    pub cmds: Vec<String>,
    pub names: Vec<String>,
    /// `H`: the holder pid, 0 when none.
    pub holder: u32,
    /// `K`/`I`/`T`: the IRQ constants and bytes.
    pub k: u8,
    pub i_cmd: u8,
    pub i_ctl: u8,
    pub t_cmd: u8,
    pub t_ctl: u8,
}

impl Default for GiaRec {
    fn default() -> Self {
        GiaRec {
            kind: 0,
            parse_rc: 0,
            level: 0,
            should_boot: 0,
            boot: Vec::new(),
            argv: Vec::new(),
            cmds: Vec::new(),
            names: Vec::new(),
            holder: 0,
            k: 0,
            i_cmd: 0,
            i_ctl: 0,
            t_cmd: 0,
            t_ctl: 0,
        }
    }
}

pub fn parse_output(text: &str) -> Result<Vec<GiaRec>, String> {
    let mut out: Vec<GiaRec> = Vec::new();
    for line in text.lines() {
        if line.starts_with("Z ") || line.is_empty() {
            continue;
        }
        let tag = line.split(' ').next().unwrap_or("");
        match tag {
            "X" => {
                let f: Vec<&str> = line.split_whitespace().collect();
                if f.len() != 2 {
                    return Err(format!("bad harness header {line:?}"));
                }
                out.push(GiaRec {
                    kind: f[1].parse().map_err(|_| format!("bad kind {line:?}"))?,
                    ..Default::default()
                });
            }
            "R" | "L" | "P" | "B" | "S" | "A" | "c" | "n" | "H" | "K" | "I" | "T" => {
                let cur = out.last_mut().ok_or_else(|| format!("{tag} before X"))?;
                match tag {
                    "R" => cur.parse_rc = line[2..].trim().parse().map_err(|_| format!("bad R {line:?}"))?,
                    "L" => cur.level = line[2..].trim().parse().map_err(|_| format!("bad L {line:?}"))?,
                    "P" => cur.should_boot = line[2..].trim().parse().map_err(|_| format!("bad P {line:?}"))?,
                    "B" => {}
                    "S" => cur.boot.push(line[2..].split(' ').map(|s| s.to_string()).collect()),
                    "A" => {
                        let mut it = line.splitn(3, ' ');
                        it.next();
                        let name = it.next().ok_or_else(|| format!("bad A {line:?}"))?;
                        let rest = it.next().ok_or_else(|| format!("bad A {line:?}"))?;
                        let mut nums = rest.split(' ');
                        let nargs: usize = nums
                            .next()
                            .ok_or_else(|| format!("bad A {line:?}"))?
                            .parse()
                            .map_err(|_| format!("bad A nargs {line:?}"))?;
                        let args: Vec<String> = nums.map(|s| s.to_string()).collect();
                        if args.len() != nargs {
                            return Err(format!("A arg count {line:?}"));
                        }
                        cur.argv.push((name.to_string(), args));
                    }
                    "c" | "n" => {
                        let mut it = line.splitn(3, ' ');
                        it.next();
                        let _row = it.next().ok_or_else(|| format!("bad {tag} {line:?}"))?;
                        let val = it.next().unwrap_or("");
                        if tag == "c" {
                            cur.cmds.push(val.to_string());
                        } else {
                            cur.names.push(val.to_string());
                        }
                    }
                    "H" => cur.holder = line[2..].trim().parse().map_err(|_| format!("bad H {line:?}"))?,
                    "K" => cur.k = line[2..].trim().parse().map_err(|_| format!("bad K {line:?}"))?,
                    "I" => {
                        let f: Vec<&str> = line.split_whitespace().collect();
                        if f.len() != 3 {
                            return Err(format!("bad I {line:?}"));
                        }
                        cur.i_cmd = f[1].parse().map_err(|_| format!("bad I {line:?}"))?;
                        cur.i_ctl = f[2].parse().map_err(|_| format!("bad I {line:?}"))?;
                    }
                    _ => {
                        let f: Vec<&str> = line.split_whitespace().collect();
                        if f.len() != 3 {
                            return Err(format!("bad T {line:?}"));
                        }
                        cur.t_cmd = f[1].parse().map_err(|_| format!("bad T {line:?}"))?;
                        cur.t_ctl = f[2].parse().map_err(|_| format!("bad T {line:?}"))?;
                    }
                }
            }
            "E" => return Err(format!("harness error {line:?}")),
            _ => {}
        }
    }
    Ok(out)
}

// ---- the reference specification ----

fn ref_bool(v: &str) -> i32 {
    match v.to_ascii_lowercase().as_str() {
        "yes" | "1" | "true" | "on" => 1,
        "no" | "0" | "false" | "off" => 0,
        _ => -1,
    }
}

struct RefConf {
    default_runlevel: u8,
    exp_getty: i32,
    getty_auto: bool,
    getty_args: String,
    timesync_host: String,
    exp_netd: i32,
    enable_netd: bool,
}

impl RefConf {
    fn enable_getty(&self) -> bool {
        if self.exp_getty >= 0 {
            self.exp_getty == 1
        } else {
            true // the getty preset is on at every runlevel
        }
    }
}

fn trim_bytes(b: &[u8]) -> &[u8] {
    let mut s = b;
    while let Some((&c, rest)) = s.split_first() {
        if c == b' ' || c == b'\t' {
            s = rest;
        } else {
            break;
        }
    }
    while let Some((&c, rest)) = s.split_last() {
        if c == b' ' || c == b'\t' || c == b'\r' || c == b'\n' {
            s = rest;
        } else {
            break;
        }
    }
    s
}

/// rc_conf_parse + rc_conf_resolve for the fields the boot decision reads.
fn ref_conf(text: &[u8]) -> RefConf {
    let mut c = RefConf {
        default_runlevel: 2,
        exp_getty: -1,
        getty_auto: true,
        getty_args: "9600 8n1".to_string(),
        timesync_host: String::new(),
        exp_netd: -1,
        enable_netd: false,
    };
    for raw in text.split(|&b| b == b'\n') {
        let mut line = raw.to_vec();
        if let Some(h) = line.iter().position(|&b| b == b'#') {
            line.truncate(h);
        }
        let line = trim_bytes(&line).to_vec();
        if line.is_empty() {
            continue;
        }
        let eq = match line.iter().position(|&b| b == b'=') {
            Some(i) => i,
            None => continue,
        };
        let key = String::from_utf8_lossy(trim_bytes(&line[..eq])).to_ascii_lowercase();
        let mut val = trim_bytes(&line[eq + 1..]).to_vec();
        if val.len() >= 2
            && ((val[0] == b'"' && val[val.len() - 1] == b'"')
                || (val[0] == b'\'' && val[val.len() - 1] == b'\''))
        {
            val = val[1..val.len() - 1].to_vec();
        }
        let val = String::from_utf8_lossy(&val).to_string();
        match key.as_str() {
            "default_runlevel" | "runlevel" => {
                c.default_runlevel = val.as_bytes().first().copied().unwrap_or(b'2') - b'0';
            }
            "enable_getty" => {
                if val.eq_ignore_ascii_case("auto") {
                    c.exp_getty = -1;
                    c.getty_auto = true;
                } else {
                    let b = ref_bool(&val);
                    c.exp_getty = b;
                    c.getty_auto = false;
                }
            }
            "getty_args" => c.getty_args = val.clone(),
            "timesync_host" => c.timesync_host = val.clone(),
            "enable_netd" => c.exp_netd = ref_bool(&val),
            _ => {}
        }
    }
    c.enable_netd = if c.exp_netd >= 0 {
        c.exp_netd == 1
    } else {
        c.default_runlevel >= 3
    };
    c
}

/// rc_parse_boot_runlevel over the pool's cmdline texts.
fn ref_level(c: &RefConf, cmdline: &[u8]) -> u8 {
    let text = String::from_utf8_lossy(cmdline);
    let mut level = c.default_runlevel;
    let mut found = false;
    for w in text.split(|ch: char| ch <= ' ') {
        if w.is_empty() {
            continue;
        }
        if w == "single" {
            level = 1;
            found = true;
        } else if let Some(v) = w.strip_prefix("runlevel=") {
            if v.len() != 1 || !matches!(v, "1" | "2" | "3") {
                return c.default_runlevel;
            }
            level = v.as_bytes()[0] - b'0';
            found = true;
        }
    }
    if found {
        level
    } else {
        c.default_runlevel
    }
}

fn ref_should_boot(c: &RefConf, banks: u8, ssc: bool) -> bool {
    if !c.enable_getty() || !ssc || c.enable_netd {
        return false;
    }
    if c.getty_auto {
        (banks as u32) >= GIA_MIN_BANKS
    } else {
        true
    }
}

/// rc_enabled_at's preset (only dmesg and the network daemons matter here;
/// vidmode is handled by its VIDMODE value and getty by the machine gate).
fn ref_enabled(level: u8, name: &str) -> bool {
    match name {
        "dmesg" => level >= 2,
        _ => level >= 3,
    }
}

fn ref_argv(name: &str, c: &RefConf) -> Vec<String> {
    let path = format!("/bin/{name}");
    match name {
        "vidmode" => vec![path, "vidmode".into(), "80".into()],
        "timesync" => vec![path, "timesync".into(), GIA_TIMESYNC_DEFAULT.into()],
        "httpd" => vec![path, "-p".into(), GIA_HTTPD_PORT.to_string()],
        "gopherd" => vec![path, "-p".into(), GIA_GOPHERD_PORT.to_string()],
        "getty" => {
            let mut av = vec![path, "-s".into(), "2".into()];
            for tok in c.getty_args.split(|ch: char| ch == ' ' || ch == '\t') {
                if !tok.is_empty() {
                    av.push(tok.to_string());
                }
            }
            av
        }
        "netd" => vec![path, "-t".into()],
        _ => vec![path, name.into()],
    }
}

fn ref_boot(c: &RefConf, level: u8, banks: u8, ssc: bool) -> Vec<Vec<String>> {
    let mut out: Vec<Vec<String>> = Vec::new();
    for name in SERVICE_NAMES {
        let start = if name == "getty" {
            ref_should_boot(c, banks, ssc)
        } else if name == "vidmode" {
            true // VIDMODE defaults to "80": always started
        } else if name == "netd" && c.exp_netd >= 0 {
            c.exp_netd == 1 // explicit ENABLE_NETD wins over the preset
        } else {
            ref_enabled(level, name)
        };
        if !start {
            continue;
        }
        if name == "timesync" && c.timesync_host.is_empty() {
            continue; // no TIMESYNC_HOST: skipped, not spawned
        }
        out.push(ref_argv(name, c));
    }
    out
}

/// The `pgrep_core.h` `pg_name()` port (first token, after its last '/').
pub fn pg_name_ref(cmd: &str) -> String {
    let b = cmd.as_bytes();
    let mut i = 0usize;
    while i < b.len() && b[i] != b' ' && b[i] != b'\t' {
        i += 1;
    }
    let end = i;
    let mut start = 0usize;
    for k in 0..end {
        if b[k] == b'/' {
            start = k + 1;
        }
    }
    let mut out = String::new();
    let mut k = 0usize;
    while k < 15 && start + k < end {
        out.push(b[start + k] as char);
        k += 1;
    }
    out
}

/// ssc_net_holder() over four packed rows (`kind << 6 | cmd_index`).
pub fn ref_holder(rows: &[u8; 4]) -> (Vec<String>, Vec<String>, u32) {
    let cmds: Vec<String> = rows
        .iter()
        .map(|r| {
            let idx = (r & 0x3F) as usize;
            if idx < 16 {
                cmd_pool()[idx].to_string()
            } else {
                String::new()
            }
        })
        .collect();
    let names: Vec<String> = cmds.iter().map(|c| pg_name_ref(c)).collect();
    let mut holder = 0u32;
    for i in 0..4usize {
        let kind = (rows[i] >> 6) & 3;
        if kind == 0 || kind == 1 || kind == 3 {
            continue; // absent, UNUSED, or the command read fails
        }
        if names[i] == "netd" || names[i] == "pppnetd" {
            holder = GIA_ROW_PID + i as u32;
            break;
        }
    }
    (cmds, names, holder)
}

#[derive(Clone, Copy)]
struct RefLine {
    bits: u8,
    parity: char,
    stop: u8,
}

fn ssc_mode(parity: char) -> u8 {
    match parity {
        'o' => 0x20,
        'e' => 0x60,
        'm' => 0xA0,
        's' => 0xE0,
        _ => 0x00,
    }
}

fn ssc_command(l: &RefLine, low: u8) -> u8 {
    ssc_mode(l.parity) | (low & 0x1F)
}

fn ssc_control(l: &RefLine, code: u8) -> u8 {
    let mut c = GIA_BRG | (code & 0x0F);
    c |= (8u8.wrapping_sub(l.bits)) << 5;
    if l.stop == 2 {
        c |= 0x80;
    }
    c
}

fn ssc_decode(command: u8, control: u8) -> RefLine {
    RefLine {
        bits: 8 - ((control >> 5) & 3),
        stop: if control & 0x80 != 0 { 2 } else { 1 },
        parity: if command & 0x20 == 0 {
            'n'
        } else {
            *b"oems".get((command >> 6) as usize).unwrap_or(&b'n') as char
        },
    }
}

/// The getty programming bytes, the stty arithmetic and the constant.
pub fn ref_irq(a: u8, b: u8, c: u8, d: u8) -> (u8, u8, u8, u8, u8) {
    const PARITIES: [char; 5] = ['n', 'o', 'e', 'm', 's'];
    let gl = RefLine {
        bits: 5 + (c & 3),
        parity: PARITIES[((c >> 2) as usize) % 5],
        stop: if c & 0x20 != 0 { 2 } else { 1 },
    };
    let i_cmd = ssc_command(&gl, GIA_IRQ_ON);
    let i_ctl = ssc_control(&gl, 14); // 9600
    let mut l = ssc_decode(a, b);
    let mut code = if b & GIA_BRG != 0 { b & 0x0F } else { 14 };
    if (c >> 6) & 1 != 0 {
        code = d & 0x0F;
    }
    if (c >> 7) & 1 != 0 {
        l.bits = 5 + ((d >> 4) & 3);
        l.parity = if (d >> 6) & 1 != 0 { 'o' } else { 'n' };
        l.stop = if d & 0x80 != 0 { 2 } else { 1 };
    }
    let low = if a & GIA_DTR != 0 {
        (a & 0x1F) & !GIA_IRD
    } else {
        GIA_IRQ_ON
    };
    (GIA_IRQ_ON, i_cmd, i_ctl, ssc_command(&l, low), ssc_control(&l, code))
}

/// The pinned contracts, transcribed for every generated input.
pub fn ref_replay(case: &GiaCase) -> Vec<GiaRec> {
    let conf = conf_pool();
    let cmd = cmdline_pool();
    case.inputs
        .iter()
        .map(|i| {
            let mut r = GiaRec {
                kind: i.kind,
                ..Default::default()
            };
            match i.kind {
                0 => {
                    let c = ref_conf(conf[i.a as usize].as_bytes());
                    let level = ref_level(&c, cmd[i.d as usize].as_bytes());
                    let ssc = i.c & 1 != 0;
                    r.parse_rc = 0;
                    r.level = level;
                    r.should_boot = ref_should_boot(&c, i.b, ssc) as u8;
                    r.boot = ref_boot(&c, level, i.b, ssc);
                    r.argv = SERVICE_NAMES
                        .iter()
                        .map(|n| ((*n).to_string(), ref_argv(n, &c)))
                        .collect();
                }
                1 => {
                    let rows = [i.a, i.b, i.c, i.d];
                    let (cmds, names, holder) = ref_holder(&rows);
                    r.cmds = cmds;
                    r.names = names;
                    r.holder = holder;
                }
                _ => {
                    let (k, i_cmd, i_ctl, t_cmd, t_ctl) = ref_irq(i.a, i.b, i.c, i.d);
                    r.k = k;
                    r.i_cmd = i_cmd;
                    r.i_ctl = i_ctl;
                    r.t_cmd = t_cmd;
                    r.t_ctl = t_ctl;
                }
            }
            r
        })
        .collect()
}

#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct GiaChecks {
    pub argv: bool,
    pub getty: bool,
    pub holder: bool,
    pub irq: bool,
    pub pin: bool,
    pub replay: bool,
}

#[derive(Clone, Debug, Serialize)]
pub struct GiaRun {
    pub checks: GiaChecks,
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub inputs: usize,
    pub records: usize,
    #[serde(skip)]
    pub dut: Vec<GiaRec>,
    #[serde(skip)]
    pub refs: Vec<GiaRec>,
}

fn compute_checks(dut: &[GiaRec], refs: &[GiaRec], replay: bool) -> GiaChecks {
    let mut c = GiaChecks {
        replay,
        pin: pins_ok(),
        ..Default::default()
    };
    if dut.len() != refs.len() {
        return c;
    }
    c.argv = true;
    c.getty = true;
    c.holder = true;
    c.irq = true;
    for (d, r) in dut.iter().zip(refs.iter()) {
        if d.kind != r.kind {
            c.argv = false;
            c.getty = false;
            c.holder = false;
            c.irq = false;
            continue;
        }
        match d.kind {
            0 => {
                if d.argv != r.argv {
                    c.argv = false;
                }
                if d.parse_rc != r.parse_rc
                    || d.level != r.level
                    || d.should_boot != r.should_boot
                    || d.boot != r.boot
                {
                    c.getty = false;
                }
            }
            1 => {
                if d.cmds != r.cmds || d.names != r.names || d.holder != r.holder {
                    c.holder = false;
                }
            }
            _ => {
                if d.k != r.k || d.i_cmd != r.i_cmd || d.i_ctl != r.i_ctl
                    || d.t_cmd != r.t_cmd || d.t_ctl != r.t_ctl
                {
                    c.irq = false;
                }
            }
        }
    }
    c
}

/// Differential run: the pinned A2-1247/A2-1252 code against the reference.
pub fn run_gia(case: &GiaCase, mode: GiaMut) -> Result<GiaRun, String> {
    if !case.in_support() {
        return Err("getty_service_irq case out of support".into());
    }
    let exe = exe(mode)?;
    let script = render_script(case);
    let out1 = run_script(exe, mode, &script)?;
    let out2 = run_script(exe, mode, &script)?;
    let replay = out1 == out2;
    let text = String::from_utf8_lossy(&out1);
    let dut = parse_output(&text)?;
    if dut.iter().any(|d| d.kind == 0 && d.parse_rc != 0) {
        return Err("getty_service_irq case has an invalid rc.conf (out of support)".into());
    }
    let refs = ref_replay(case);
    let checks = compute_checks(&dut, &refs, replay);
    let order: [(&str, bool); 6] = [
        ("argv", checks.argv),
        ("getty", checks.getty),
        ("holder", checks.holder),
        ("irq", checks.irq),
        ("pin", checks.pin),
        ("replay", checks.replay),
    ];
    let sig = order.iter().find(|(_, ok)| !*ok).map(|(n, _)| format!("gia:{n}"));
    Ok(GiaRun {
        checks,
        passed: sig.is_none(),
        failure_signature: sig,
        inputs: case.inputs.len(),
        records: dut.len(),
        dut,
        refs,
    })
}

/// A field-by-field mismatch report (test failures and evidence).
pub fn diff_report(case: &GiaCase) -> Result<String, String> {
    let run = run_gia(case, GiaMut::Clean)?;
    let mut rep = String::new();
    if run.dut.len() != run.refs.len() {
        rep.push_str(&format!("records: {} vs {}\n", run.dut.len(), run.refs.len()));
    }
    for (i, (d, r)) in run.dut.iter().zip(run.refs.iter()).enumerate() {
        match d.kind {
            0 => {
                if d.argv != r.argv {
                    rep.push_str(&format!("rec[{i}] argv: C {:?} ref {:?}\n", d.argv, r.argv));
                }
                if d.parse_rc != r.parse_rc
                    || d.level != r.level
                    || d.should_boot != r.should_boot
                    || d.boot != r.boot
                {
                    rep.push_str(&format!(
                        "rec[{i}] getty: C rc={} level={} p={} boot={:?} ref rc={} level={} p={} boot={:?}\n",
                        d.parse_rc, d.level, d.should_boot, d.boot,
                        r.parse_rc, r.level, r.should_boot, r.boot
                    ));
                }
            }
            1 => {
                if d.cmds != r.cmds || d.names != r.names || d.holder != r.holder {
                    rep.push_str(&format!(
                        "rec[{i}] holder: C cmds={:?} names={:?} H={} ref cmds={:?} names={:?} H={}\n",
                        d.cmds, d.names, d.holder, r.cmds, r.names, r.holder
                    ));
                }
            }
            _ => {
                if d.k != r.k || d.i_cmd != r.i_cmd || d.i_ctl != r.i_ctl
                    || d.t_cmd != r.t_cmd || d.t_ctl != r.t_ctl
                {
                    rep.push_str(&format!(
                        "rec[{i}] irq: C K={} I=({},{}) T=({},{}) ref K={} I=({},{}) T=({},{})\n",
                        d.k, d.i_cmd, d.i_ctl, d.t_cmd, d.t_ctl,
                        r.k, r.i_cmd, r.i_ctl, r.t_cmd, r.t_ctl
                    ));
                }
            }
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
/// (the getty bank floor lowered to 7).
pub fn run_gia_clean(case: &GiaCase, mutate: bool) -> Result<GiaRun, String> {
    run_gia(case, if mutate { GiaMut::GettyMinBanks } else { GiaMut::Clean })
}

/// The maximum inputs the case model allows (kept here for the runner).
pub const GIA_CAP: usize = GIA_MAX_INPUTS;

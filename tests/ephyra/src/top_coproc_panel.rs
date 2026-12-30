//! ROCK Slice 87 `top_coproc_panel` (A2-1475): pin the shipped
//! A2-1469 (`b898d6da`) `top -c` coprocessor/expansion panel.
//!
//! Two drivers run the pinned code on the host, and every observable
//! is compared with an independent Rust model:
//!
//!   format/parse driver: the pinned `top_core.h` formatters and
//!   STATUS parser (host-compiled with the pinned `hwcap.c` slot
//!   decode) -- the HW caps row (SYS_KSTAT op-3 bitmask names,
//!   unknown-bits `+XX`, `none`), the Slots row (published classes,
//!   `c%02x` fallback, `(none published)`), the Mem/Timer/Net rows
//!   (NULL-map fallbacks, clamps, link states), the CoGS row (absent/
//!   busy/timeout/card-error/unavailable/OK states) and its detail
//!   row (temperature incl. negative, 5 V rail, uptime), and the
//!   9/11/17-byte STATUS parse shapes (short replies rejected);
//!   fixture driver: the real pinned `top.c` linked with
//!   `top_host_stub.c` runs `top -c -n 1` for the present/absent/
//!   busy/timeout/noop3 scenarios, batch `top -n 1` (no panel) and
//!   the usage exit -- the `-c` flag, the absent-card fallback
//!   (the op-3 map proves no CoGS, so the bus is never touched) and
//!   the LC-overlay `hw_cogs_row` dispatch are exercised end to end.
//!   The interactive `x` toggle line is text-pinned in `top.c` and
//!   anchor-checked on every build copy.
//!
//! Nine targeted mutations must all be killed.

use serde::{Deserialize, Serialize};
use std::io::Write;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::OnceLock;

pub const TPC_TOP_SHA: &str =
    "4a5631be21b29443968208caa0ad0d99bf015d1111e7f5461baf1a2ef419bfe8";
pub const TPC_CORE_SHA: &str =
    "9f932a7cb3281bce47f69bc659daa74b46ad8cdc73b27f58e08944b90a23bd13";
pub const TPC_STUB_SHA: &str =
    "1057743ce02129134f070f1bb9081364bc8ab75a20062b20aca2f6f0a404c52c";
pub const TPC_HOSTTEST_SHA: &str =
    "178ef0d3e0bc94f4e0e08f119eeeb7a6346d1f8a7d9b0269f3d344cf71ae2805";
pub const TPC_TUI_SHA: &str =
    "529bb75255aec1305d670538e8985aef47de62a4e2771316ec16507e11218c60";
pub const TPC_ORACLE_SHA: &str =
    "6b5b8d67a669e964c8275b6165dc6fbaf761681d8088b632e2f36264aaa4e280";
pub const TPC_KSTAT_SHA: &str =
    "6c433c8b5b02d99498d8f8007c495d3ebb633870c0093e69598e0a58224749e4";
pub const TPC_COGS_SHA: &str =
    "18816f8bb0f2054be67ad83618db46734aef033d8311ea323dd313027147bbec";
pub const TPC_PORT_SHA: &str =
    "0fc9a3c795fabe38782631997a2dcc5a9f6d6e64ce7f72d9e4ab6898d55c4758";
pub const TPC_MAUX_SHA: &str =
    "f60a54a30c3833c931920be98e1e58bd5c63661fd26cce35c83826b61f2d978f";
pub const TPC_HWCAP_SHA: &str =
    "879e47c0f69aae231670e3b99ab4cfd0aacbb5a627f0dd6b1228eb425fd7bc59";
pub const TPC_ASYNC_SHA: &str =
    "b96d57c7587e076f2491d7781d4a5edc9e5609abb1458c40314c014ac5a9f606";
pub const TPC_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";

const REL_TOP: &str = "apps/maux/top.c";
const REL_CORE: &str = "apps/maux/top_core.h";
const REL_STUB: &str = "apps/maux/top_host_stub.c";
const REL_HOSTTEST: &str = "apps/maux/top_core_host_test.c";
const REL_TUI: &str = "apps/maux/tui_diff.h";
const REL_ORACLE: &str = "scripts/test-top-coproc.py";
const REL_KSTAT: &str = "sdk/maux/include/kstat.h";
const REL_COGS: &str = "sdk/maux/include/cogs.h";
const REL_PORT: &str = "sdk/maux/include/cogs_port.h";
const REL_MAUX: &str = "sdk/maux/include/maux.h";
const REL_HWCAP: &str = "sdk/maux/common/hwcap.c";
const REL_ASYNC: &str = "sdk/maux/common/cogs_async.c";

fn tpc_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_TOP, sha: TPC_TOP_SHA },
        PinFile { rel: REL_CORE, sha: TPC_CORE_SHA },
        PinFile { rel: REL_STUB, sha: TPC_STUB_SHA },
        PinFile { rel: REL_HOSTTEST, sha: TPC_HOSTTEST_SHA },
        PinFile { rel: REL_TUI, sha: TPC_TUI_SHA },
        PinFile { rel: REL_ORACLE, sha: TPC_ORACLE_SHA },
        PinFile { rel: REL_KSTAT, sha: TPC_KSTAT_SHA },
        PinFile { rel: REL_COGS, sha: TPC_COGS_SHA },
        PinFile { rel: REL_PORT, sha: TPC_PORT_SHA },
        PinFile { rel: REL_MAUX, sha: TPC_MAUX_SHA },
        PinFile { rel: REL_HWCAP, sha: TPC_HWCAP_SHA },
        PinFile { rel: REL_ASYNC, sha: TPC_ASYNC_SHA },
    ]
}

/// Resolve the pinned A2-1469 tree via `pin_tree` (env, sibling
/// `a2-1469`, root, then git objects).
pub fn tpc_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&tpc_candidates(), TPC_REV, &tpc_files())
}

fn tpc_candidates() -> Vec<PathBuf> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_TOP_COPROC_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1469"));
    }
    cands.push(root);
    cands
}

pub fn tpc_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let (top, core, stub, tui, kstat, hwcap) = (
        txt(REL_TOP), txt(REL_CORE), txt(REL_STUB), txt(REL_TUI),
        txt(REL_KSTAT), txt(REL_HWCAP),
    );
    vec![
        ("top.c sha", crate::sha256::sha256_hex(&rd(REL_TOP)) == TPC_TOP_SHA),
        ("top_core.h sha", crate::sha256::sha256_hex(&rd(REL_CORE)) == TPC_CORE_SHA),
        ("top_host_stub.c sha", crate::sha256::sha256_hex(&rd(REL_STUB)) == TPC_STUB_SHA),
        ("top_core_host_test.c sha", crate::sha256::sha256_hex(&rd(REL_HOSTTEST)) == TPC_HOSTTEST_SHA),
        ("tui_diff.h sha", crate::sha256::sha256_hex(&rd(REL_TUI)) == TPC_TUI_SHA),
        ("test-top-coproc.py sha", crate::sha256::sha256_hex(&rd(REL_ORACLE)) == TPC_ORACLE_SHA),
        ("kstat.h sha", crate::sha256::sha256_hex(&rd(REL_KSTAT)) == TPC_KSTAT_SHA),
        ("cogs.h sha", crate::sha256::sha256_hex(&rd(REL_COGS)) == TPC_COGS_SHA),
        ("cogs_port.h sha", crate::sha256::sha256_hex(&rd(REL_PORT)) == TPC_PORT_SHA),
        ("maux.h sha", crate::sha256::sha256_hex(&rd(REL_MAUX)) == TPC_MAUX_SHA),
        ("hwcap.c sha", crate::sha256::sha256_hex(&rd(REL_HWCAP)) == TPC_HWCAP_SHA),
        ("cogs_async.c sha", crate::sha256::sha256_hex(&rd(REL_ASYNC)) == TPC_ASYNC_SHA),
        ("panel rows 7", top.contains("#define TOP_HW_PANEL_ROWS 7")),
        ("-c flag", top.contains("case 'c': show_hw = 1; break;")),
        ("x toggle", top.contains("k == 'x' || k == 'X'")),
        ("x toggle body", top.contains("show_hw = !show_hw;")),
        ("lc overlay", top.contains("section(\".lc.text\"")),
        ("cogs row in lc", top.contains("static int hw_cogs_row(")),
        ("absent dispatch", top.contains("if (have_hw && !maux_hw_has(hw, MAUX_CAP_COGS)) {")),
        ("usage documents -c", top.contains("usage: top [-b] [-c]")),
        ("maxcols 80", tui.contains("#define TUI_DIFF_MAXCOLS 80")),
        ("caps cogs bit", kstat.contains("#define MAUX_CAP_COGS     0x08")),
        ("slot name cogs", hwcap.contains("return \"cogs\";")),
        ("absent line", core.contains("\"CoGS : absent (no A2CoGS card)\"")),
        ("parse min len", core.contains("if (!p || !st || len < 9)")),
        ("timeout 300ms", core.contains("#define TOP_COGS_TIMEOUT_MS  300u")),
        ("stub scenario", stub.contains("TOP_HOST_SCENARIO")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match tpc_tree() {
        Ok(t) => tpc_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

// ---- mutations -----------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum TpcMut {
    Clean,
    TpcMinusCDropped,
    TpcXToggleDropped,
    TpcCapsLabelShifted,
    TpcAbsentLineBroken,
    TpcCatBoundShrunk,
    TpcSlotLabelWrong,
    TpcLcDispatchInverted,
    TpcParseShortAccepted,
    TpcTempSignDropped,
}

pub const TPC_MUTATIONS: [TpcMut; 9] = [
    TpcMut::TpcMinusCDropped,
    TpcMut::TpcXToggleDropped,
    TpcMut::TpcCapsLabelShifted,
    TpcMut::TpcAbsentLineBroken,
    TpcMut::TpcCatBoundShrunk,
    TpcMut::TpcSlotLabelWrong,
    TpcMut::TpcLcDispatchInverted,
    TpcMut::TpcParseShortAccepted,
    TpcMut::TpcTempSignDropped,
];

impl TpcMut {
    fn tag(self) -> &'static str {
        match self {
            TpcMut::Clean => "clean",
            TpcMut::TpcMinusCDropped => "TpcMinusCDropped",
            TpcMut::TpcXToggleDropped => "TpcXToggleDropped",
            TpcMut::TpcCapsLabelShifted => "TpcCapsLabelShifted",
            TpcMut::TpcAbsentLineBroken => "TpcAbsentLineBroken",
            TpcMut::TpcCatBoundShrunk => "TpcCatBoundShrunk",
            TpcMut::TpcSlotLabelWrong => "TpcSlotLabelWrong",
            TpcMut::TpcLcDispatchInverted => "TpcLcDispatchInverted",
            TpcMut::TpcParseShortAccepted => "TpcParseShortAccepted",
            TpcMut::TpcTempSignDropped => "TpcTempSignDropped",
        }
    }
    fn index(self) -> usize {
        if self == TpcMut::Clean {
            return 0;
        }
        TPC_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("patch anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}

fn patched_top(src: &str, mode: TpcMut) -> Result<String, String> {
    match mode {
        TpcMut::TpcMinusCDropped => one(src,
            "case 'c': show_hw = 1; break;",
            "case 'c': break;"),
        TpcMut::TpcXToggleDropped => one(src,
            "show_hw = !show_hw;",
            "show_hw = show_hw;"),
        TpcMut::TpcLcDispatchInverted => one(src,
            "if (have_hw && !maux_hw_has(hw, MAUX_CAP_COGS)) {",
            "if (have_hw && maux_hw_has(hw, MAUX_CAP_COGS)) {"),
        _ => Ok(src.to_string()),
    }
}

fn patched_core(src: &str, mode: TpcMut) -> Result<String, String> {
    match mode {
        TpcMut::TpcCapsLabelShifted => one(src,
            "{ MAUX_CAP_RAMWORKS, \"ramworks\" },",
            "{ MAUX_CAP_COGS, \"ramworks\" },"),
        TpcMut::TpcAbsentLineBroken => one(src,
            "\"CoGS : absent (no A2CoGS card)\"",
            "\"CoGS : absent\""),
        TpcMut::TpcCatBoundShrunk => one(src,
            "while (n + 1 < cap && *s)",
            "while (n + 1 < cap - 16 && *s)"),
        TpcMut::TpcParseShortAccepted => one(src,
            "if (!p || !st || len < 9)",
            "if (!p || !st || len < 5)"),
        TpcMut::TpcTempSignDropped => one(src,
            "\" temp %s%d.%dC\", t10 < 0 ? \"-\" : \"\",",
            "\" temp %s%d.%dC\", \"\","),
        _ => Ok(src.to_string()),
    }
}

fn patched_hwcap(src: &str, mode: TpcMut) -> Result<String, String> {
    match mode {
        TpcMut::TpcSlotLabelWrong => one(src,
            "return \"cogs\";",
            "return \"cogz\";"),
        _ => Ok(src.to_string()),
    }
}

// ---- drivers -------------------------------------------------------------

const TPC_C_DRIVER: &str = r##"#include <stdio.h>
#include <string.h>
#include "top_core.h"
static void hexrow(const char *kind, const char *buf) {
    const unsigned char *p = (const unsigned char *)buf;
    printf("%s", kind);
    while (*p) printf("%02x", *p++);
    printf("\n");
}
static void set_slots(struct maux_kstat_hw *hw, unsigned lo, unsigned hi) {
    unsigned all[8];
    int i;
    all[0] = lo & 15; all[1] = (lo >> 4) & 15;
    all[2] = (lo >> 8) & 15; all[3] = (lo >> 12) & 15;
    all[4] = hi & 15; all[5] = (hi >> 4) & 15;
    all[6] = (hi >> 8) & 15; all[7] = (hi >> 12) & 15;
    for (i = 0; i < 8; i++) hw->slots[i] = (unsigned char)all[i];
}
int main(void) {
    char line[512];
    char buf[81];
    while (fgets(line, sizeof line, stdin)) {
        unsigned kind, p0, p1, p2, p3, p4, p5, p6, p7;
        if (sscanf(line, "%u %u %u %u %u %u %u %u %u",
                   &kind, &p0, &p1, &p2, &p3, &p4, &p5, &p6, &p7) != 9)
            continue;
        memset(buf, 0, sizeof buf);
        if (kind == 0) {
            if (p0 == 0) {
                struct maux_kstat_hw hw;
                memset(&hw, 0, sizeof hw);
                hw.ver = (unsigned char)p3; hw.caps = (unsigned char)p2;
                hw.drivers = (unsigned char)p4;
                top_fmt_hw(buf, sizeof buf, p1 ? (const struct maux_kstat_hw *)0 : &hw);
            } else if (p0 == 1) {
                struct maux_kstat_hw hw;
                memset(&hw, 0, sizeof hw);
                set_slots(&hw, p2, p3);
                top_fmt_slots(buf, sizeof buf, p1 ? (const struct maux_kstat_hw *)0 : &hw);
            } else if (p0 == 2) {
                struct maux_kstat_sys sys;
                memset(&sys, 0, sizeof sys);
                sys.banks_total = (unsigned char)p2;
                sys.banks_free = (unsigned char)p3;
                sys.banks_lazy = (unsigned char)p4;
                sys.pool_total = (unsigned char)p5;
                sys.pool_free = (unsigned char)p6;
                top_fmt_mem(buf, sizeof buf, p1 ? (const struct maux_kstat_sys *)0 : &sys);
            } else {
                top_fmt_timer(buf, sizeof buf, p1);
            }
            hexrow("0", buf);
        } else if (kind == 1) {
            struct maux_kstat_hw hw;
            memset(&hw, 0, sizeof hw);
            hw.caps = (unsigned char)p1;
            set_slots(&hw, p2, p3);
            top_fmt_net(buf, sizeof buf, p0 ? (const struct maux_kstat_hw *)0 : &hw,
                        (int)p4, p5, p6, p7 & 0xFF, (p7 >> 8) & 0xFF);
            hexrow("1", buf);
        } else if (kind == 2) {
            struct top_cogs_status st;
            memset(&st, 0, sizeof st);
            st.link = (unsigned char)p1;
            st.ip[0] = (unsigned char)p2; st.ip[1] = (unsigned char)p3;
            st.ip[2] = (unsigned char)p4; st.ip[3] = (unsigned char)p5;
            st.rssi = (int)(signed char)(p6 & 0xFF);
            st.heap_kb = p7 & 0xFFFF;
            st.sockets = (p7 >> 16) & 0xFF;
            st.card_err = 13;
            top_fmt_cogs(buf, sizeof buf, (int)p0, &st);
            hexrow("2", buf);
        } else if (kind == 3) {
            struct top_cogs_status st;
            unsigned n;
            memset(&st, 0, sizeof st);
            st.have_temp = (p0 & 1) != 0;
            st.have_supply = (p0 & 2) != 0;
            st.have_uptime = (p0 & 4) != 0;
            st.temp_dc = (int)(short)(p1 & 0xFFFF);
            st.supply_mv = p2;
            st.uptime_s = p3;
            n = top_fmt_cogs_detail(buf, sizeof buf, &st);
            printf("3 %u ", n);
            if (n) {
                const unsigned char *q = (const unsigned char *)buf;
                while (*q) printf("%02x", *q++);
            }
            printf("\n");
        } else if (kind == 4) {
            unsigned char payload[32];
            struct top_cogs_status st;
            unsigned i;
            int rc;
            for (i = 0; i < sizeof payload; i++)
                payload[i] = (unsigned char)((p1 + 29 * i) & 0xFF);
            memset(&st, 0, sizeof st);
            rc = top_cogs_parse(payload, p0, &st);
            printf("4 %d %u %u %u %u %u %d %u %u %d %d %d %u %d %llu\n",
                   rc, st.link, st.ip[0], st.ip[1], st.ip[2], st.ip[3],
                   st.rssi, st.heap_kb, st.sockets, st.have_temp, st.temp_dc,
                   st.have_supply, st.supply_mv, st.have_uptime,
                   (unsigned long long)st.uptime_s);
        }
        fflush(stdout);
    }
    return 0;
}
"##;

struct TpcBuild {
    apps: PathBuf,
    sdk: PathBuf,
    c_bin: PathBuf,
    fixture: PathBuf,
    top_src: PathBuf,
}

fn write_into(dir: &Path, name: &str, src: &str) -> Result<PathBuf, String> {
    let p = dir.join(name);
    std::fs::write(&p, src).map_err(|e| format!("write {}: {e}", p.display()))?;
    Ok(p)
}

fn gcc(args: &[std::ffi::OsString], what: &str) -> Result<(), String> {
    let cc = std::env::var("CC").unwrap_or_else(|_| "gcc".to_string());
    let out = Command::new(&cc)
        .args(args)
        .env("CCACHE_DISABLE", "1")
        .output()
        .map_err(|e| format!("spawn {cc}: {e}"))?;
    if !out.status.success() {
        return Err(format!("{what}: {}", String::from_utf8_lossy(&out.stderr)));
    }
    Ok(())
}

fn build_check(mode: TpcMut) -> Result<TpcBuild, String> {
    let tree = tpc_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel))
        .map_err(|e| format!("read {rel}: {e}"));
    let top = patched_top(&rd(REL_TOP)?, mode)?;
    let core = patched_core(&rd(REL_CORE)?, mode)?;
    let hwcap = patched_hwcap(&rd(REL_HWCAP)?, mode)?;
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!(
        "a2-ephyra-tpc-build-{}-{}",
        std::process::id(),
        mode.tag()
    )));
    let apps = dir.join("apps");
    let sdk = dir.join("sdk");
    let common = dir.join("common");
    for d in [&apps, &sdk, &common] {
        std::fs::create_dir_all(d).map_err(|e| format!("mkdir {}: {e}", d.display()))?;
    }
    let top_src = write_into(&apps, "top.c", &top)?;
    write_into(&apps, "top_core.h", &core)?;
    write_into(&apps, "top_host_stub.c", &rd(REL_STUB)?)?;
    write_into(&apps, "tui_diff.h", &rd(REL_TUI)?)?;
    let driver_src = write_into(&apps, "driver.c", TPC_C_DRIVER)?;
    write_into(&sdk, "kstat.h", &rd(REL_KSTAT)?)?;
    write_into(&sdk, "cogs.h", &rd(REL_COGS)?)?;
    write_into(&sdk, "cogs_port.h", &rd(REL_PORT)?)?;
    write_into(&sdk, "maux.h", &rd(REL_MAUX)?)?;
    let hwcap_src = write_into(&common, "hwcap.c", &hwcap)?;
    let async_src = write_into(&common, "cogs_async.c", &rd(REL_ASYNC)?)?;
    let stub_src = apps.join("top_host_stub.c");
    let os = |p: &Path| p.as_os_str().to_os_string();
    let c_bin = dir.join("driver");
    gcc(&[
        std::ffi::OsString::from("-std=c99"),
        std::ffi::OsString::from("-O1"),
        std::ffi::OsString::from("-I"), os(&apps),
        std::ffi::OsString::from("-idirafter"), os(&sdk),
        os(&driver_src), os(&hwcap_src),
        std::ffi::OsString::from("-o"), os(&c_bin),
    ], "cc driver")?;
    let fixture = dir.join("top_fixture");
    gcc(&[
        std::ffi::OsString::from("-std=c99"),
        std::ffi::OsString::from("-O2"),
        std::ffi::OsString::from("-Wno-unused-function"),
        std::ffi::OsString::from("-Wno-format-truncation"),
        std::ffi::OsString::from("-D_POSIX_C_SOURCE=200809L"),
        std::ffi::OsString::from("-I"), os(&apps),
        std::ffi::OsString::from("-idirafter"), os(&sdk),
        os(&top_src), os(&stub_src), os(&async_src), os(&hwcap_src),
        std::ffi::OsString::from("-o"), os(&fixture),
    ], "cc fixture")?;
    Ok(TpcBuild { apps, sdk, c_bin, fixture, top_src })
}

fn build_dir(mode: TpcMut) -> Result<&'static TpcBuild, String> {
    static S: [OnceLock<Result<TpcBuild, String>>; 10] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(),
    ];
    S[mode.index()].get_or_init(|| build_check(mode)).as_ref().map_err(|e| e.clone())
}

// ---- the Rust model ------------------------------------------------------

fn trunc80(s: String) -> String {
    s.chars().take(80).collect()
}

fn hex(s: &str) -> String {
    s.bytes().map(|b| format!("{b:02x}")).collect()
}

fn slots_of(lo: u32, hi: u32) -> [u32; 8] {
    [
        lo & 15, (lo >> 4) & 15, (lo >> 8) & 15, (lo >> 12) & 15,
        hi & 15, (hi >> 4) & 15, (hi >> 8) & 15, (hi >> 12) & 15,
    ]
}

fn slot_name(cls: u32) -> &'static str {
    match cls {
        1 => "cogs",
        2 => "w5100",
        3 => "nsc",
        _ => "-",
    }
}

fn tpc_model_row0(inp: &crate::case::TpcInput) -> String {
    match inp.p0 {
        0 => {
            if inp.p1 == 1 {
                return trunc80("HW   : SYS_KSTAT op 3 unavailable (no hw map)".into());
            }
            let caps = inp.p2 & 0xFF;
            let known: [(u32, &str); 6] = [
                (0x01, "serial"), (0x02, "mb"), (0x04, "ramworks"),
                (0x08, "cogs"), (0x10, "w5100"), (0x20, "nsc"),
            ];
            let mut parts: Vec<&str> = Vec::new();
            for (bit, name) in known {
                if caps & bit != 0 {
                    parts.push(name);
                }
            }
            let mut s = parts.join(",");
            if caps & !0x3F != 0 {
                if !s.is_empty() {
                    s.push(',');
                }
                s.push_str(&format!("+{:02x}", caps & !0x3F));
            }
            if s.is_empty() {
                s = "none".into();
            }
            trunc80(format!("HW   : v{} caps {} | drivers {}", inp.p3 & 0xFF, s, inp.p4 & 0xFF))
        }
        1 => {
            if inp.p1 == 1 {
                return trunc80("Slots: (none published)".into());
            }
            let mut s = "Slots:".to_string();
            let mut any = false;
            for (i, cls) in slots_of(inp.p2, inp.p3).iter().enumerate() {
                if *cls == 0 {
                    continue;
                }
                let name = slot_name(*cls);
                if name == "-" {
                    s.push_str(&format!(" {i}:c{cls:02x}"));
                } else {
                    s.push_str(&format!(" {i}:{name}"));
                }
                any = true;
            }
            if !any {
                s.push_str(" (none published)");
            }
            trunc80(s)
        }
        2 => {
            if inp.p1 == 1 {
                return trunc80("Mem  : SYS_KSTAT op 0 unavailable".into());
            }
            let (bt, bf, bl, pt, pf) = (
                inp.p2 & 0xFF, inp.p3 & 0xFF, inp.p4 & 0xFF, inp.p5 & 0xFF, inp.p6 & 0xFF,
            );
            let tot = if bt > pt { bt - pt } else { 0 };
            let used = if tot > bf + bl { tot - bf - bl } else { 0 };
            trunc80(format!(
                "Mem  : RamWorks {bt} banks | proc {used}/{tot} ({bf} free, {bl} cache) | pool {pf}/{pt} free"
            ))
        }
        _ => {
            let name = match inp.p1 {
                1 => "mouse VIA",
                2 => "MB VIA (Mockingboard)",
                3 => "coop",
                _ => "unprobed",
            };
            trunc80(format!("Timer: {name} (60 Hz)"))
        }
    }
}

fn tpc_model_net(inp: &crate::case::TpcInput) -> String {
    let null = inp.p0 == 1;
    let caps = if null { 0 } else { inp.p1 & 0xFF };
    let has_ssc = !null && caps & 0x01 != 0;
    let has_w5 = !null && caps & 0x10 != 0;
    let mut s = format!(
        "Net  : ssc {} | w5100 {}",
        if has_ssc { "yes" } else { "no" },
        if has_w5 { "yes" } else { "no" }
    );
    if has_w5 {
        let slot = slots_of(inp.p2, inp.p3).iter().position(|c| *c == 2);
        if let Some(i) = slot {
            if i > 0 {
                s.push_str(&format!(" @{i}"));
            }
        }
    }
    match inp.p4 {
        0 => s.push_str(&format!(
            " | link irqs {} rx {} B ovr {} drop {}",
            inp.p5, inp.p6, inp.p7 & 0xFF, (inp.p7 >> 8) & 0xFF
        )),
        1 => s.push_str(" | link inactive"),
        _ => s.push_str(" | link unavailable"),
    }
    trunc80(s)
}

fn tpc_model_cogs(inp: &crate::case::TpcInput) -> String {
    let s = match inp.p0 {
        0 => "CoGS : absent (no A2CoGS card)".to_string(),
        1 => "CoGS : busy (FIFO leased by another process)".to_string(),
        2 => "CoGS : unavailable (no STATUS reply in 300 ms)".to_string(),
        3 => "CoGS : card refused STATUS (error 13)".to_string(),
        4 => "CoGS : unavailable (transport error)".to_string(),
        5 => {
            let link = match inp.p1 {
                0 => "down",
                1 => "joining",
                2 => "up",
                _ => "?",
            };
            let rssi = inp.p6 as u8 as i8 as i32;
            format!(
                "CoGS : link {link} ip {}.{}.{}.{} rssi {rssi} dBm heap {}K sock {}",
                inp.p2, inp.p3, inp.p4, inp.p5,
                inp.p7 & 0xFFFF, (inp.p7 >> 16) & 0xFF
            )
        }
        _ => "CoGS : unavailable".to_string(),
    };
    trunc80(s)
}

fn tpc_model_detail(inp: &crate::case::TpcInput) -> String {
    if inp.p0 == 0 {
        return String::new();
    }
    let mut s = "CoGS :".to_string();
    if inp.p0 & 1 != 0 {
        let t = inp.p1 as u16 as i16 as i32;
        let a = t.abs();
        s.push_str(&format!(" temp {}{}.{}C", if t < 0 { "-" } else { "" }, a / 10, a % 10));
    }
    if inp.p0 & 2 != 0 {
        s.push_str(&format!(" 5V {}mV", inp.p2));
    }
    if inp.p0 & 4 != 0 {
        s.push_str(&format!(" up {}s", inp.p3));
    }
    trunc80(s)
}

fn tpc_model_parse(inp: &crate::case::TpcInput) -> String {
    let len = inp.p0 as usize;
    let byte = |i: usize| -> u32 { (inp.p1 + 29 * i as u32) & 0xFF };
    if len < 9 {
        return "-1 0 0 0 0 0 0 0 0 0 0 0 0 0 0".into();
    }
    let rssi = byte(5) as u8 as i8 as i32;
    let heap = byte(6) | byte(7) << 8;
    let (ht, temp) = if len >= 11 {
        (1, (byte(9) | byte(10) << 8) as u16 as i16 as i32)
    } else {
        (0, 0)
    };
    let (hs, supply, hu, uptime) = if len >= 17 {
        (1, byte(11) | byte(12) << 8, 1, (byte(13) | byte(14) << 8) | (byte(15) | byte(16) << 8) << 16)
    } else {
        (0, 0, 0, 0)
    };
    format!(
        "0 {} {} {} {} {} {rssi} {heap} {} {ht} {temp} {hs} {supply} {hu} {uptime}",
        byte(0), byte(1), byte(2), byte(3), byte(4), byte(8)
    )
}

/// (rc, must_contain, must_not_contain) over fixture stdout (usage on stderr).
fn tpc_fixture_expect(scenario: u32, args: u32) -> (i32, Vec<&'static str>, Vec<&'static str>) {
    if args == 1 {
        return (
            0,
            vec!["PID PPID ST BNK"],
            vec!["HW   :", "Slots:", "CoGS :", "Timer:", "Net  :"],
        );
    }
    if args == 2 {
        return (1, vec![], vec![]);
    }
    match scenario {
        0 => (
            0,
            vec![
                "HW   : v1 caps serial,mb,ramworks,cogs,w5100,nsc | drivers 3",
                "Slots: 4:cogs 5:w5100 7:nsc",
                "Mem  : RamWorks 48 banks | proc 28/40 (10 free, 2 cache) | pool 5/8 free",
                "Timer: MB VIA (Mockingboard) (60 Hz)",
                "Net  : ssc yes | w5100 yes @5 | link inactive",
                "CoGS : link up ip 10.42.0.23 rssi -52 dBm heap 212K sock 1",
                "CoGS : temp 41.2C 5V 5012mV up 123s",
            ],
            vec!["absent"],
        ),
        1 => (
            0,
            vec![
                "CoGS : absent (no A2CoGS card)",
                "HW   : v1 caps serial,mb,ramworks | drivers 0",
                "Net  : ssc yes | w5100 no | link inactive",
            ],
            vec!["CoGS : temp", "link up"],
        ),
        2 => (0, vec!["CoGS : busy (FIFO leased by another process)"], vec![]),
        3 => (0, vec!["CoGS : unavailable (no STATUS reply in 300 ms)"], vec![]),
        _ => (
            0,
            vec![
                "HW   : SYS_KSTAT op 3 unavailable (no hw map)",
                "Slots: (none published)",
                "CoGS : absent (no A2CoGS card)",
            ],
            vec!["CoGS : temp"],
        ),
    }
}

// ---- the run -------------------------------------------------------------

fn fmt_inp(inp: &crate::case::TpcInput) -> String {
    format!("{} {} {} {} {} {} {} {} {}", inp.kind, inp.p0, inp.p1, inp.p2, inp.p3, inp.p4, inp.p5, inp.p6, inp.p7)
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct TpcRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

pub fn run_tpc(case: &crate::case::TpcCase, mode: TpcMut) -> Result<TpcRun, String> {
    if !pins_ok() {
        return Err("top_coproc_panel: source pins do not hold".into());
    }
    run_case(case, mode)
}

pub fn run_tpc_clean(case: &crate::case::TpcCase, _mutate: bool) -> Result<TpcRun, String> {
    run_case(case, TpcMut::Clean)
}

fn run_driver(bin: &Path, lines: &[String]) -> Result<Vec<String>, String> {
    let mut child = Command::new(bin)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| format!("spawn {}: {e}", bin.display()))?;
    {
        let stdin = child.stdin.as_mut().ok_or("driver stdin")?;
        for l in lines {
            writeln!(stdin, "{l}").map_err(|e| format!("write driver stdin: {e}"))?;
        }
    }
    let out = child.wait_with_output().map_err(|e| format!("driver wait: {e}"))?;
    if !out.status.success() {
        return Err(format!(
            "driver {} exit {:?}: {}",
            bin.display(),
            out.status.code(),
            String::from_utf8_lossy(&out.stderr)
        ));
    }
    Ok(String::from_utf8_lossy(&out.stdout).lines().map(|s| s.to_string()).collect())
}

const TPC_SCENARIOS: [&str; 5] = ["present", "absent", "busy", "timeout", "noop3"];

fn run_case(case: &crate::case::TpcCase, mode: TpcMut) -> Result<TpcRun, String> {
    if !case.in_support() {
        return Err("top_coproc_panel: case out of support".into());
    }
    let build = build_dir(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let mut transcript = String::new();
    // The interactive x-toggle anchor is checked on the build copy: the
    // batch fixture cannot drive the tty key loop, so a dropped toggle
    // is killed here at the source the guest links.
    let top_src = std::fs::read_to_string(&build.top_src).unwrap_or_default();
    if !top_src.contains("show_hw = !show_hw;") {
        failures.push("tpc:xtoggle:anchor_missing".into());
        transcript.push_str("xtoggle anchor FAIL\n");
    } else {
        transcript.push_str("xtoggle anchor ok\n");
    }
    let c_inputs: Vec<&crate::case::TpcInput> =
        case.inputs.iter().filter(|i| i.kind != 5).collect();
    let c_lines: Vec<String> = c_inputs.iter().map(|i| fmt_inp(i)).collect();
    let c_out = if c_lines.is_empty() {
        Vec::new()
    } else {
        
        run_driver(&build.c_bin, &c_lines)?
    };
    if c_out.len() != c_lines.len() {
        return Err(format!(
            "top_coproc_panel: driver returned {} lines for {} inputs",
            c_out.len(),
            c_lines.len()
        ));
    }
    let mut ci = 0usize;
    for inp in &case.inputs {
        if inp.kind == 5 {
            let args: Vec<&str> = match inp.p1 {
                0 => vec!["-c", "-n", "1"],
                1 => vec!["-n", "1"],
                _ => vec!["-Z"],
            };
            let out = Command::new(&build.fixture)
                .args(&args)
                .env("TOP_HOST_SCENARIO", TPC_SCENARIOS[inp.p0 as usize])
                .stdin(Stdio::null())
                .output()
                .map_err(|e| format!("spawn fixture: {e}"))?;
            let rc = out.status.code().unwrap_or(-1);
            let stdout_s = String::from_utf8_lossy(&out.stdout).into_owned();
            let stderr_s = String::from_utf8_lossy(&out.stderr).into_owned();
            let (erc, want, unwanted) = tpc_fixture_expect(inp.p0, inp.p1);
            let mut ok = rc == erc;
            for w in &want {
                if !stdout_s.contains(w) {
                    ok = false;
                }
            }
            for u in &unwanted {
                if stdout_s.contains(u) {
                    ok = false;
                }
            }
            if inp.p1 == 2 && !(stderr_s.contains("usage") && stderr_s.contains("-c")) {
                ok = false;
            }
            if stdout_s.lines().any(|l| l.chars().count() > 80) {
                ok = false;
            }
            transcript.push_str(&format!(
                "fixture scen={} args={} rc={} exp_rc={} stdout_sha={} {}\n",
                inp.p0, inp.p1, rc, erc,
                crate::sha256::sha256_hex(stdout_s.as_bytes()),
                if ok { "ok" } else { "FAIL" }
            ));
            if !ok {
                failures.push(format!(
                    "tpc:fixture:scen={}:args={}:rc={}:want={:?}",
                    inp.p0, inp.p1, rc, want
                ));
            }
            continue;
        }
        let line = &c_out[ci];
        ci += 1;
        let (exp, ok) = match inp.kind {
            0 => {
                let e = hex(&tpc_model_row0(inp));
                (e.clone(), *line == format!("0{e}"))
            }
            1 => {
                let e = hex(&tpc_model_net(inp));
                (e.clone(), *line == format!("1{e}"))
            }
            2 => {
                let e = hex(&tpc_model_cogs(inp));
                (e.clone(), *line == format!("2{e}"))
            }
            3 => {
                let s = tpc_model_detail(inp);
                let e = format!("3 {} {}", s.len(), hex(&s));
                (e.clone(), line.trim_end() == e.trim_end())
            }
            _ => {
                let e = format!("4 {}", tpc_model_parse(inp));
                (e.clone(), line == &e)
            }
        };
        transcript.push_str(&format!(
            "kind{} p0={} p1={} p2={} p3={} exp={} got={} {}\n",
            inp.kind, inp.p0, inp.p1, inp.p2, inp.p3, exp, line,
            if ok { "ok" } else { "FAIL" }
        ));
        if !ok {
            failures.push(format!(
                "tpc:kind{}:p0={}:p1={}:p2={}:p3={}:exp={}:got={}",
                inp.kind, inp.p0, inp.p1, inp.p2, inp.p3, exp, line
            ));
        }
    }
    Ok(TpcRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}

/// One tripwire per mutation family in `TPC_MUTATIONS`.
pub fn tpc_witness_case() -> crate::case::TpcCase {
    crate::case::TpcCase { inputs: crate::case::tpc_witness_inputs() }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = tpc_witness_case();
        assert!(case.in_support());
        let r = run_tpc(&case, TpcMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = tpc_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in TPC_MUTATIONS {
            let r = run_tpc(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            sigs.insert(r.failure_signature.expect("signature"));
        }
        assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
    }
}

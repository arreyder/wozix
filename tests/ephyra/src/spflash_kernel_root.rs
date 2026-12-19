//! ROCK-71 `spflash_kernel_root` (A2-1359): pin the A2-1355
//! (`af649e16`, `P1-SPFLASH-KERNEL-ROOT-UNIT`) kernel SmartPort
//! mounted-root `(slot, unit)` contract HOST-side:
//!   1. the Bank-59 statfs stamp in
//!      `os/maux/vfs/b59-patches/0017-A2-1355-statfs-root-slot-unit.patch`
//!      (`sfs.reserved = 0x50530000 | unit<<8 | slot`, LE bytes
//!      `[slot, unit, 'S', 'P']`, only when slot 1..7 and unit 1..8),
//!      extracted verbatim from the pinned patch;
//!   2. `spflash_kernel_root_decode()` in `apps/maux/spflash_core.h`
//!      (host-compiled unchanged via the pinned header, and its
//!      verbatim body is the mutation surface);
//!   3. the rule-0 precedence branch in `apps/maux/spflash.c`
//!      `resolve_root()`: a valid kernel stamp wins immediately
//!      (`via = SP_ROOT_KERNEL`); an absent/invalid stamp falls
//!      through fail-closed to the A2-1337 legacy chain.
//! The real-silicon catch pinned here: booted on slot 5 unit 4,
//! SYS_DEVLIST lists only `s5d1`/`s5d2` and two A/B units may hold
//! byte-identical cloned images, so only the kernel stamp names
//! the root unambiguously (`root unit 4 (slot 5)`, rc 0).
//! Pinned trees are read-only (`$A2_SKR_TREE`, sibling `a2-1355`
//! default); mutations patch only temp copies. 0 prod guest bytes.

use crate::case::SkrCase;
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::OnceLock;

/// `apps/maux/spflash_core.h` at a2-1355 `af649e16`.
const SKR_H_SHA: &str = "499d8f1237ce1d702ff12e9cc5fc2ccd16c7ed02e8ee740a4289349d9e15580e";
/// `apps/maux/spflash.c` at a2-1355 `af649e16`.
const SKR_C_SHA: &str = "866b846976b03f45de7f97b50081bdd353a3024cc1f796810b131935b3bd0237";
/// `apps/maux/spflash_host_test.c` at a2-1355 `af649e16`.
const SKR_HT_SHA: &str = "82ce2379c66af94737ce6920922f63d19bf92108af762244e3face7875564568";
/// `os/maux/vfs/b59-patches/0017-A2-1355-statfs-root-slot-unit.patch` at a2-1355.
const SKR_PATCH_SHA: &str = "5dcb31d19900bf05e78bbfae1614258978693429cfa29ee72a2aca8a7e04c8e6";
/// `sdk/maux/include/maux.h` at a2-1355 `af649e16`.
const SKR_MAUX_H_SHA: &str = "5cf4e7a1b6958137db117a02d4ff61a589a77274043beeb6d3b8da8ae762fc7f";

const REL_H: &str = "apps/maux/spflash_core.h";
const REL_C: &str = "apps/maux/spflash.c";
const REL_HT: &str = "apps/maux/spflash_host_test.c";
const REL_PATCH: &str = "os/maux/vfs/b59-patches/0017-A2-1355-statfs-root-slot-unit.patch";
const REL_MAUX_H: &str = "sdk/maux/include/maux.h";

/// Resolve the pinned read-only a2-1355 tree (`$A2_SKR_TREE`,
/// sibling `a2-1355`, then the worktree root) by the patch pin.
pub fn skr_tree() -> Result<PathBuf, String> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_SKR_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1355"));
    }
    cands.push(root);
    let mut tried = Vec::new();
    for p in cands {
        if crate::sha256::sha256_hex(&std::fs::read(p.join(REL_PATCH)).unwrap_or_default()) == SKR_PATCH_SHA {
            return Ok(p);
        }
        tried.push(p.display().to_string());
    }
    Err(format!("no pinned A2-1355 spflash-kernel-root tree ({}); set A2_SKR_TREE", tried.join(", ")))
}

/// Fail-closed source pins against the pinned a2-1355 bytes.
pub fn skr_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let (hb, cb, htb, pb, mb) = (rd(REL_H), rd(REL_C), rd(REL_HT), rd(REL_PATCH), rd(REL_MAUX_H));
    let h = String::from_utf8_lossy(&hb).into_owned();
    let c = String::from_utf8_lossy(&cb).into_owned();
    let ht = String::from_utf8_lossy(&htb).into_owned();
    let p = String::from_utf8_lossy(&pb).into_owned();
    let m = String::from_utf8_lossy(&mb).into_owned();
    vec![
        ("hdr_sha", crate::sha256::sha256_hex(&hb) == SKR_H_SHA),
        ("c_sha", crate::sha256::sha256_hex(&cb) == SKR_C_SHA),
        ("hosttest_sha", crate::sha256::sha256_hex(&htb) == SKR_HT_SHA),
        ("patch_sha", crate::sha256::sha256_hex(&pb) == SKR_PATCH_SHA),
        ("maux_h_sha", crate::sha256::sha256_hex(&mb) == SKR_MAUX_H_SHA),
        ("decode_fn", h.contains("static inline int spflash_kernel_root_decode(unsigned long reserved,")),
        ("decode_magic", h.contains("b2 != 'S' || b3 != 'P'")),
        ("decode_ranges", h.contains("b0 < 1 || b0 > 7 || b1 < 1 || b1 > 8")),
        ("via_kernel4", h.contains("#define SP_ROOT_KERNEL 4")),
        ("branch_decode", c.contains("if (spflash_kernel_root_decode(vf.reserved, &kslot, &kunit)) {")),
        ("branch_via", c.contains("r.via = SP_ROOT_KERNEL;")),
        ("branch_return", c.contains("r.unit = (int)kunit;")),
        ("patch_stamp", p.contains("sfs.reserved = 0x50530000u | ((uint32_t)sp_vfs_unit << 8) | (uint32_t)sp_slot;")),
        ("patch_range", p.contains("if (sp_slot >= 1u && sp_slot <= 7u && sp_vfs_unit >= 1u && sp_vfs_unit <= 8u)")),
        ("patch_extern", p.contains("extern uint8_t sp_slot;") && p.contains("extern uint8_t sp_vfs_unit;")),
        ("patch_hosttest", p.contains("reserved == 0x50530405u")),
        ("hosttest_s5u4", ht.contains("kernel stamp decodes slot 5 unit 4")),
        ("hosttest_cloned", ht.contains("cloned A/B units stay ambiguous without the stamp")),
        ("hosttest_guard", ht.contains("stamped root unit 4 write refused")),
        ("maux_h_doc", m.contains("LE bytes [root_slot 1..7, root_unit 1..8, 'S', 'P']")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| skr_tree().map(|t| skr_pins(&t).iter().all(|(_, ok)| *ok)).unwrap_or(false))
}

/// Brace-balanced extraction starting at `needle` (which must open
/// the construct with `{` on its line).
fn extract_braced(src: &str, needle: &str, what: &str) -> Result<String, String> {
    let hits = src.matches(needle).count();
    if hits != 1 {
        return Err(format!("{what} not unique ({hits} hits)"));
    }
    let start = src.find(needle).ok_or("missing")?;
    let mut depth = 0i32;
    for (i, b) in src.as_bytes()[start..].iter().enumerate() {
        match *b {
            b'{' => depth += 1,
            b'}' => {
                depth -= 1;
                if depth == 0 {
                    return Ok(src[start..start + i + 1].to_string());
                }
            }
            _ => {}
        }
    }
    Err(format!("unbalanced {what}"))
}

/// The two added patch lines (range `if` + stamp assignment) from
/// 0017, diff `+` stripped, verbatim.
fn extract_stamp(patch: &str) -> Result<String, String> {
    let lines: Vec<&str> = patch
        .lines()
        .filter_map(|l| l.strip_prefix('+'))
        .collect();
    let at = lines
        .iter()
        .position(|l| l.contains("sfs.reserved = 0x50530000u"))
        .ok_or("stamp assignment missing in 0017")?;
    if at == 0 || !lines[at - 1].contains("if (sp_slot >= 1u") {
        return Err("stamp range-if missing above assignment in 0017".to_string());
    }
    Ok(format!("{}\n{}", lines[at - 1], lines[at]))
}

/// One mutation of the pinned sources (temp copies only).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum SkrMut {
    Clean,
    MagicS,
    MagicP,
    SlotHigh,
    SlotLow,
    UnitHigh,
    UnitLow,
    SwapOut,
    FailOpen,
    StampMagic,
    StampUnitShift,
    StampSlotRange,
    StampUnitRange,
    KernelVia,
    PrecedenceDrop,
}

pub const SKR_MUTATIONS: [SkrMut; 14] = [
    SkrMut::MagicS,
    SkrMut::MagicP,
    SkrMut::SlotHigh,
    SkrMut::SlotLow,
    SkrMut::UnitHigh,
    SkrMut::UnitLow,
    SkrMut::SwapOut,
    SkrMut::FailOpen,
    SkrMut::StampMagic,
    SkrMut::StampUnitShift,
    SkrMut::StampSlotRange,
    SkrMut::StampUnitRange,
    SkrMut::KernelVia,
    SkrMut::PrecedenceDrop,
];

impl SkrMut {
    fn tag(self) -> &'static str {
        match self {
            SkrMut::Clean => "clean",
            SkrMut::MagicS => "magic-s",
            SkrMut::MagicP => "magic-p",
            SkrMut::SlotHigh => "slot-high",
            SkrMut::SlotLow => "slot-low",
            SkrMut::UnitHigh => "unit-high",
            SkrMut::UnitLow => "unit-low",
            SkrMut::SwapOut => "swap-out",
            SkrMut::FailOpen => "fail-open",
            SkrMut::StampMagic => "stamp-magic",
            SkrMut::StampUnitShift => "stamp-unit-shift",
            SkrMut::StampSlotRange => "stamp-slot-range",
            SkrMut::StampUnitRange => "stamp-unit-range",
            SkrMut::KernelVia => "kernel-via",
            SkrMut::PrecedenceDrop => "precedence-drop",
        }
    }
    fn index(self) -> usize {
        match self {
            SkrMut::Clean => 0,
            SkrMut::MagicS => 1,
            SkrMut::MagicP => 2,
            SkrMut::SlotHigh => 3,
            SkrMut::SlotLow => 4,
            SkrMut::UnitHigh => 5,
            SkrMut::UnitLow => 6,
            SkrMut::SwapOut => 7,
            SkrMut::FailOpen => 8,
            SkrMut::StampMagic => 9,
            SkrMut::StampUnitShift => 10,
            SkrMut::StampSlotRange => 11,
            SkrMut::StampUnitRange => 12,
            SkrMut::KernelVia => 13,
            SkrMut::PrecedenceDrop => 14,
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

const DRIVER_C: &str = r##"
/* a2-ephyra spflash_kernel_root driver (A2-1359): host-compiles the pinned
 * a2-1355 spflash_core.h, the stamp lines extracted verbatim from 0017,
 * and the rule-0 precedence branch extracted verbatim from spflash.c.
 * Ops (one output line each):
 *   D <reserved>            -> R <ret> <slot> <unit>   (outs preset 77/88)
 *   N <reserved>            -> R <ret>                  (NULL out-params)
 *   S <slot> <unit> <preset>-> R <reserved_after>
 *   T <slot> <unit>         -> R <slot> <unit>          (stamp, then decode)
 *   P <reserved> <leg_unit> <leg_slot> <leg_via> -> R <unit> <slot> <via>
 *   G <target> <root>       -> R <verdict>
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "spflash_core.h"

static uint32_t skr_stamp(uint32_t preset, uint8_t slot_in, uint8_t unit_in)
{
    struct { uint32_t reserved; } sfs;
    uint8_t sp_slot = slot_in;
    uint8_t sp_vfs_unit = unit_in;
    sfs.reserved = preset;
    /* ---- verbatim from 0017-A2-1355 ---- */
__SKR_STAMP__
    /* ---- end verbatim ---- */
    return sfs.reserved;
}

static struct spflash_root skr_precedence(unsigned long res, int leg_unit,
                                          unsigned leg_slot, unsigned leg_via)
{
    struct { unsigned long reserved; } vf;
    struct spflash_root r;
    unsigned kslot = 0, kunit = 0;
    vf.reserved = res;
    r.slot = leg_slot;
    r.unit = leg_unit;
    r.via = (int)leg_via;
    /* ---- verbatim from spflash.c resolve_root() at a2-1355 ---- */
__SKR_BRANCH__
    /* ---- end verbatim ---- */
    return r;
}

int main(void)
{
    static char line[4096];
    while (fgets(line, sizeof line, stdin)) {
        char op[4] = {0};
        if (sscanf(line, "%3s", op) != 1)
            continue;
        if (!strcmp(op, "D")) {
            unsigned long res = 0;
            unsigned slot = 77, unit = 88;
            int r;
            sscanf(line, "%*s %lu", &res);
            r = spflash_kernel_root_decode(res, &slot, &unit);
            printf("R %d %u %u\n", r, slot, unit);
        } else if (!strcmp(op, "N")) {
            unsigned long res = 0;
            int r;
            sscanf(line, "%*s %lu", &res);
            r = spflash_kernel_root_decode(res, NULL, NULL);
            printf("R %d\n", r);
        } else if (!strcmp(op, "S")) {
            unsigned slot = 0, unit = 0;
            uint32_t preset = 0;
            sscanf(line, "%*s %u %u %u", &slot, &unit, &preset);
            printf("R %u\n", skr_stamp(preset, (uint8_t)slot, (uint8_t)unit));
        } else if (!strcmp(op, "T")) {
            unsigned slot = 0, unit = 0, ds = 77, du = 88;
            uint32_t word;
            int r;
            sscanf(line, "%*s %u %u", &slot, &unit);
            word = skr_stamp(0u, (uint8_t)slot, (uint8_t)unit);
            r = spflash_kernel_root_decode((unsigned long)word, &ds, &du);
            printf("R %d %u %u\n", r, ds, du);
        } else if (!strcmp(op, "P")) {
            unsigned long res = 0;
            int leg_unit = 0;
            unsigned leg_slot = 0, leg_via = 0;
            struct spflash_root r;
            sscanf(line, "%*s %lu %d %u %u", &res, &leg_unit, &leg_slot, &leg_via);
            r = skr_precedence(res, leg_unit, leg_slot, leg_via);
            printf("R %d %u %d\n", r.unit, r.slot, r.via);
        } else if (!strcmp(op, "G")) {
            int t = 0, root = 0;
            sscanf(line, "%*s %d %d", &t, &root);
            printf("R %d\n", spflash_guard_write(t, root));
        }
        fflush(stdout);
    }
    return 0;
}
"##;

fn build_exe(mode: SkrMut) -> Result<PathBuf, String> {
    let tree = skr_tree()?;
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!(
        "a2-ephyra-skr-build-{}-{}",
        std::process::id(),
        mode.tag()
    )));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let hpath = tree.join(REL_H);
    let mut h = std::fs::read_to_string(&hpath).map_err(|e| format!("read {}: {e}", hpath.display()))?;
    let csrc = std::fs::read_to_string(tree.join(REL_C)).map_err(|e| e.to_string())?;
    let psrc = std::fs::read_to_string(tree.join(REL_PATCH)).map_err(|e| e.to_string())?;
    let mut stamp = extract_stamp(&psrc)?;
    let mut branch = extract_braced(
        &csrc,
        "if (spflash_kernel_root_decode(vf.reserved, &kslot, &kunit)) {",
        "kernel branch",
    )?;
    match mode {
        SkrMut::Clean => {}
        SkrMut::MagicS => h = patch(&h, "b2 != 'S'", "b2 != 'T' /* A2-1359 mutation */", "MagicS")?,
        SkrMut::MagicP => h = patch(&h, "b3 != 'P'", "b3 != 'Q' /* A2-1359 mutation */", "MagicP")?,
        SkrMut::SlotHigh => h = patch(&h, "b0 > 7", "b0 > 8 /* A2-1359 mutation */", "SlotHigh")?,
        SkrMut::SlotLow => h = patch(&h, "b0 < 1", "b0 == 99 /* A2-1359 mutation */", "SlotLow")?,
        SkrMut::UnitHigh => h = patch(&h, "b1 > 8", "b1 > 9 /* A2-1359 mutation */", "UnitHigh")?,
        SkrMut::UnitLow => h = patch(&h, "b1 < 1", "b1 == 99 /* A2-1359 mutation */", "UnitLow")?,
        SkrMut::SwapOut => {
            h = patch(&h, "*slot = b0;", "*slot = b1; /* A2-1359 mutation */", "SwapOutSlot")?;
            h = patch(&h, "*unit = b1;", "*unit = b0; /* A2-1359 mutation */", "SwapOutUnit")?;
        }
        SkrMut::FailOpen => h = patch(&h, "b1 > 8)\n        return 0;", "b1 > 8)\n        return 1; /* A2-1359 mutation */", "FailOpen")?,
        SkrMut::StampMagic => stamp = patch(&stamp, "0x50530000u", "0x50540000u /* A2-1359 mutation */", "StampMagic")?,
        SkrMut::StampUnitShift => stamp = patch(&stamp, "(uint32_t)sp_vfs_unit << 8", "(uint32_t)sp_vfs_unit << 16 /* A2-1359 mutation */", "StampUnitShift")?,
        SkrMut::StampSlotRange => stamp = patch(&stamp, "sp_slot <= 7u", "sp_slot <= 8u /* A2-1359 mutation */", "StampSlotRange")?,
        SkrMut::StampUnitRange => stamp = patch(&stamp, "sp_vfs_unit <= 8u", "sp_vfs_unit <= 9u /* A2-1359 mutation */", "StampUnitRange")?,
        SkrMut::KernelVia => branch = patch(&branch, "r.via = SP_ROOT_KERNEL;", "r.via = SP_ROOT_SINGLE; /* A2-1359 mutation */", "KernelVia")?,
        SkrMut::PrecedenceDrop => branch = patch(
            &branch,
            "if (spflash_kernel_root_decode(vf.reserved, &kslot, &kunit)) {",
            "if (0 && spflash_kernel_root_decode(vf.reserved, &kslot, &kunit)) { /* A2-1359 mutation */",
            "PrecedenceDrop",
        )?,
    }
    std::fs::write(dir.join("spflash_core.h"), &h).map_err(|e| e.to_string())?;
    let driver = DRIVER_C.replace("__SKR_STAMP__", &stamp).replace("__SKR_BRANCH__", &branch);
    std::fs::write(dir.join("driver.c"), driver).map_err(|e| e.to_string())?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("skr_driver");
    let st_out = Command::new(&gcc)
        .args(["-std=c99", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", "-Wno-unused-function", "-no-pie"])
        .arg("-I")
        .arg(&dir)
        .arg(dir.join("driver.c"))
        .arg("-o")
        .arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st_out.status.success() {
        return Err(format!(
            "gcc spflash_kernel_root ({}) failed: {}",
            mode.tag(),
            String::from_utf8_lossy(&st_out.stderr)
        ));
    }
    Ok(exe)
}

fn exe(mode: SkrMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; 15] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
    ];
    S[mode.index()].get_or_init(|| build_exe(mode)).as_ref().map_err(|e| e.clone())
}

// ---- tables + independent Rust reference models (A2-1355 spec) ----

fn word(slot: u32, unit: u32, b2: u32, b3: u32) -> u32 {
    (b3 << 24) | (b2 << 16) | (unit << 8) | slot
}

/// Reserved-word table: valid pairs (incl. multi-unit 5/4, 7/8),
/// asymmetric swap bait, zero/corrupt/out-of-range/magic variants.
pub fn skr_reserved(idx: u8) -> u32 {
    let (s, p): (u32, u32) = (b'S' as u32, b'P' as u32);
    match idx % 24 {
        0 => word(5, 4, s, p),
        1 => word(1, 1, s, p),
        2 => word(7, 8, s, p),
        3 => word(3, 2, s, p),
        4 => 0,
        5 => word(0, 4, s, p),
        6 => word(8, 4, s, p),
        7 => word(5, 0, s, p),
        8 => word(5, 9, s, p),
        9 => word(5, 4, s ^ 0x03, p), // 'P' in the S slot
        10 => word(5, 4, s, p ^ 0x03), // 'S' in the P slot
        11 => word(4, 5, s, p),
        12 => 0xFFFF_FFFF,
        13 => word(255, 4, s, p),
        14 => word(5, 255, s, p),
        15 => word(5, 4, b's' as u32, b'p' as u32),
        16 => word(2, 8, s, p),
        17 => word(6, 1, s, p),
        18 => word(0, 0, s, p),
        19 => word(4, 4, s, p),
        20 => word(5, 4, p, s), // reversed magic
        21 => word(5, 4, 0, p),
        22 => word(1, 8, s, p),
        _ => word(7, 1, s, p),
    }
}

pub const SKR_STAMP_SLOTS: [u8; 5] = [0, 1, 5, 7, 8];
pub const SKR_STAMP_UNITS: [u8; 5] = [0, 1, 4, 8, 9];
pub const SKR_STAMP_PRESET: u32 = 0xA5A5_A5A5;

/// (ret, slot, unit); on failure the caller's sentinels (77/88) stand.
pub fn decode_model(reserved: u32) -> (u32, u32, u32) {
    let b0 = reserved & 0xFF;
    let b1 = (reserved >> 8) & 0xFF;
    let b2 = (reserved >> 16) & 0xFF;
    let b3 = (reserved >> 24) & 0xFF;
    if b2 != b'S' as u32 || b3 != b'P' as u32 || !(1..=7).contains(&b0) || !(1..=8).contains(&b1) {
        return (0, 77, 88);
    }
    (1, b0, b1)
}

/// Kernel stamp encode: valid (slot 1..7, unit 1..8) writes the
/// word; anything else leaves the preset word untouched.
pub fn stamp_model(slot: u8, unit: u8, preset: u32) -> u32 {
    if (1..=7).contains(&slot) && (1..=8).contains(&unit) {
        0x5053_0000 | ((unit as u32) << 8) | slot as u32
    } else {
        preset
    }
}

/// (reserved, legacy_unit, legacy_slot, legacy_via) per scenario idx.
pub fn skr_precedence(idx: u8) -> (u32, i32, u32, u32) {
    let (s, p): (u32, u32) = (b'S' as u32, b'P' as u32);
    match idx % 8 {
        0 => (word(5, 4, s, p), -1, 5, 0), // cloned A/B, stamp-only root
        1 => (word(5, 4, s, p), 1, 5, 2),  // stamp beats legacy SINGLE
        2 => (0, -1, 5, 0),                // old kernel: fail closed
        3 => (word(5, 4, 0, p), 2, 5, 3),  // corrupt stamp: legacy GEOM kept
        4 => (word(7, 8, s, p), -1, 7, 0), // unit 8 never in DEVLIST
        5 => (word(0, 4, s, p), -1, 5, 0), // slot 0: fail closed
        6 => (word(5, 9, s, p), 1, 5, 2),  // unit 9: legacy SINGLE kept
        _ => (word(1, 1, s, p), -1, 1, 0),
    }
}

/// Rule-0 model: valid stamp wins via SP_ROOT_KERNEL (4); else legacy.
pub fn precedence_model(reserved: u32, leg_unit: i32, leg_slot: u32, leg_via: u32) -> (i32, u32, u32) {
    let (ret, slot, unit) = decode_model(reserved);
    if ret == 1 {
        (unit as i32, slot, 4)
    } else {
        (leg_unit, leg_slot, leg_via)
    }
}

/// 0 ok, 1 range, 2 root, 3 root-unknown (mirrors spflash_guard_write).
pub fn guard_model(target: i32, root: i32) -> u32 {
    if !(1..=8).contains(&target) {
        1
    } else if !(1..=8).contains(&root) {
        3
    } else if target == root {
        2
    } else {
        0
    }
}

fn fnv(bytes: &[u8]) -> u32 {
    let mut h: u32 = 0x811c9dc5;
    for &b in bytes {
        h ^= b as u32;
        h = h.wrapping_mul(0x01000193);
    }
    h
}

fn signature_for(kind: u8) -> &'static str {
    match kind {
        0 => "skr:decode",
        1 => "skr:stamp",
        2 => "skr:precedence",
        3 => "skr:guard",
        4 => "skr:roundtrip",
        _ => "skr:decode-null",
    }
}

/// Coverage/class labels for the campaign aggregator.
pub fn skr_classes(case: &SkrCase) -> Vec<&'static str> {
    let mut v: Vec<&'static str> = Vec::new();
    for inp in &case.inputs {
        v.push(match inp.kind {
            0 => "decode",
            1 => "stamp",
            2 => "precedence",
            3 => "guard",
            4 => "roundtrip",
            _ => "decode_null",
        });
        match inp.kind {
            0 | 5 => {
                let (ret, ..) = decode_model(skr_reserved(inp.a));
                v.push(if ret == 1 { "decode_valid" } else { "decode_reject" });
                if inp.a == 0 { v.push("slot5_unit4"); }
            }
            1 | 4 => {
                let valid = (1..=7).contains(&SKR_STAMP_SLOTS[inp.a as usize])
                    && (1..=8).contains(&SKR_STAMP_UNITS[inp.b as usize]);
                v.push(if valid { "stamp_valid" } else { "stamp_reject" });
            }
            2 => {
                let (res, lu, _ls, _lv) = skr_precedence(inp.a);
                let (unit, ..) = precedence_model(res, lu, 0, 0);
                v.push(if unit < 0 { "precedence_fail_closed" } else { "precedence_kernel" });
            }
            _ => {}
        }
    }
    v.sort_unstable();
    v.dedup();
    v
}

/// Public run result for the campaign harness.
#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct SkrRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn run_case(case: &SkrCase, mode: SkrMut) -> Result<SkrRun, String> {
    if !pins_ok() {
        return Ok(SkrRun { passed: false, failure_signature: Some("skr:pin".into()), transcript_sha: String::new() });
    }
    let exe_path = exe(mode)?;
    let mut input = String::new();
    let mut expected_out: Vec<String> = Vec::new();
    let mut groups: Vec<u8> = Vec::new();
    for inp in &case.inputs {
        groups.push(inp.kind);
        match inp.kind {
            0 => {
                let res = skr_reserved(inp.a);
                let (ret, slot, unit) = decode_model(res);
                input.push_str(&format!("D {res}\n"));
                expected_out.push(format!("R {ret} {slot} {unit}"));
            }
            1 => {
                let slot = SKR_STAMP_SLOTS[inp.a as usize];
                let unit = SKR_STAMP_UNITS[inp.b as usize];
                let after = stamp_model(slot, unit, SKR_STAMP_PRESET);
                input.push_str(&format!("S {slot} {unit} {SKR_STAMP_PRESET}\n"));
                expected_out.push(format!("R {after}"));
            }
            2 => {
                let (res, leg_unit, leg_slot, leg_via) = skr_precedence(inp.a);
                let (unit, slot, via) = precedence_model(res, leg_unit, leg_slot, leg_via);
                input.push_str(&format!("P {res} {leg_unit} {leg_slot} {leg_via}\n"));
                expected_out.push(format!("R {unit} {slot} {via}"));
            }
            3 => {
                let target = inp.a as i32;
                let root = inp.b as i32 - 1;
                input.push_str(&format!("G {target} {root}\n"));
                expected_out.push(format!("R {}", guard_model(target, root)));
            }
            4 => {
                let slot = SKR_STAMP_SLOTS[inp.a as usize];
                let unit = SKR_STAMP_UNITS[inp.b as usize];
                let w = stamp_model(slot, unit, 0);
                let (ret, ds, du) = decode_model(w);
                input.push_str(&format!("T {slot} {unit}\n"));
                expected_out.push(format!("R {ret} {ds} {du}"));
            }
            _ => {
                let res = skr_reserved(inp.a);
                let (ret, ..) = decode_model(res);
                input.push_str(&format!("N {res}\n"));
                expected_out.push(format!("R {ret}"));
            }
        }
    }
    static CTR: AtomicU64 = AtomicU64::new(0);
    let sp = std::process::id() as u64 * 1_000_000 + CTR.fetch_add(1, Ordering::Relaxed);
    let in_path = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-skr-{sp}.in")));
    std::fs::write(&in_path, &input).map_err(|e| e.to_string())?;
    let fin = std::fs::File::open(&in_path).map_err(|e| e.to_string())?;
    let out = Command::new(exe_path)
        .stdin(Stdio::from(fin))
        .output()
        .map_err(|e| format!("spawn driver: {e}"))?;
    let _ = std::fs::remove_file(&in_path);
    if !out.status.success() {
        return Ok(SkrRun { passed: false, failure_signature: Some("skr:driver_crash".into()), transcript_sha: String::new() });
    }
    let stdout = String::from_utf8_lossy(&out.stdout);
    let actual: Vec<&str> = stdout.lines().collect();
    let mut failure: Option<String> = None;
    for i in 0..expected_out.len().max(actual.len()) {
        let e = expected_out.get(i).map(|s| s.as_str()).unwrap_or("");
        let a = actual.get(i).copied().unwrap_or("");
        if e != a {
            if std::env::var_os("A2_SKR_DEBUG").is_some() {
                eprintln!("SKR MISMATCH line {i}: expected {e:?} actual {a:?}");
            }
            let g = groups.get(i).copied().unwrap_or(0);
            failure = Some(signature_for(g).to_string());
            break;
        }
    }
    let sha = format!("{:x}", fnv(stdout.as_bytes()));
    Ok(SkrRun { passed: failure.is_none(), failure_signature: failure, transcript_sha: sha })
}

pub fn run_skr(case: &SkrCase, mode: SkrMut) -> Result<SkrRun, String> {
    run_case(case, mode)
}

pub fn run_skr_clean(case: &SkrCase, _mutate: bool) -> Result<SkrRun, String> {
    run_case(case, SkrMut::Clean)
}

pub fn skr_witness_case() -> SkrCase {
    SkrCase { inputs: crate::case::skr_witness_inputs_pub() }
}

pub const SKR_MAX: usize = crate::case::SKR_MAX_INPUTS;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = skr_witness_case();
        assert!(case.in_support());
        let r = run_skr(&case, SkrMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn all_mutations_kill_on_witness() {
        let case = skr_witness_case();
        for m in SKR_MUTATIONS {
            let r = run_skr(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
        }
    }
}

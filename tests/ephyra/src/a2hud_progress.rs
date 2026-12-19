//! ROCK Slice 67 `a2hud_progress` (A2-1369): pin the A2-1356
//! (`576c3131`; resolved from git objects with an in-test
//! deterministic rebuild, A2-1908) live-screen HUD contracts
//! HOST-side, 0 production guest bytes.
//!
//! The DUT is the real compiled guest code, executed under `a2emu65`:
//!
//! * **`a2bench` status/spinner HUD** (`build/a2pxe/a2bench.res`, sha256
//!   pinned): a generated driver pokes the sha256-pinned globals
//!   (`cols`, `n_cmds`, `n_bad`, `n_repeat`, `last_cmd`, `last_boot`,
//!   `last_run_addr`, `last_a`, `last_ok`, `last_via`), calls the real
//!   `status_line` (`$87E3`), and copies screen rows 6-9 back for
//!   comparison. The real spinner fragment (`$8B9E`-`$8BC7`, the
//!   post-`tick()` body of `loop()`) is called with a temp-copy `RTS`
//!   at its branch target (`$8BC8`) so the fragment returns after each
//!   tick; the driver runs it `calls` times and reports the cell at
//!   `(cols-1, 7)`, the counter and the cursor.
//! * **`a2flash` progress HUD** (`build/a2flash/a2flash.bin`, sha256
//!   pinned): the driver pokes `unit`/`written`/`blocks`, calls the real
//!   `hud_format` (`$42F2`) and copies the 26-byte `hudbuf` image
//!   (25 fixed-width characters plus the terminator at `hudbuf+25`).
//!
//! An independent Rust model reimplements the C formatting contracts
//! (labels, `dec`/`hex16`, `putch` wrap at 40 columns, the spinner
//! cadence, `FLASH U<n> <d5>/<d5> <p3>%`, the 0-total guard and the
//! 100% clamp) and compares every slot byte-for-byte.
//!
//! Pinned contracts:
//!
//! * `status_line`: `Commands <n_cmds>  bad frames <n_bad>  repeats
//!   <n_repeat>` on row 7, `Last     <label>` plus `  ok|  refused` and
//!   `  via UDP|  via serial` on row 8 when `last_cmd != 0`; labels
//!   `PING`/`INFO`/`PEEK`/`POKE`/`RUN $hhhh  A=$hh`/`OUTPUT`/`CHAIN`/
//!   `REBOOT`/`BOOT <unit>` and `-` for anything else; decimal is
//!   unpadded, `hex16` is uppercase; `clear_row` fills with `$A0`.
//! * Spinner: every 16th tick the cell at `(cols-1, 7)` becomes
//!   `-|[(spin_ctr >> 4) & 1]`, one `putch` (wrap to row 8) per write.
//! * `hud_format`: exactly 25 printable characters `FLASH U<c> <d5>/<d5>
//!   <p3>%` plus a NUL at offset 25 (which lands on `after`, the
//!   documented 25-byte `hudbuf` one-byte shortfall); unit 0-9 as
//!   digits, 10+ as `'A' + unit - 10`; `pct = 0` when `blocks == 0`,
//!   otherwise `min(100, written*100/blocks)` with a 24-bit divide.
//!
//! Mutations patch one byte-patch list at a time into temp copies of the
//! pinned binaries (never the tree): status strings, the BOOT digit,
//! `hex4`, `dec`'s final digit and 10000 place, `clear_row`'s fill, the
//! spinner cadence/frame/row/column/increment, and the flash unit
//! digit/alpha/compare, five-digit padding, place digits, `*100` count,
//! 24-bit divide width, clamp, zero guard, separators, 10000 place,
//! terminator and `FLASH U` literal. Every one must die on the witness.
//!
//! Checks: `pin`, `bench`, `spinner`, `flash`, `replay`.

use crate::case::AhpCase;
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::OnceLock;

// ---- pinned A2-1356 sources and artifacts (576c3131) ----

/// `os/maux/a2pxe/bench.c` at A2-1356 `576c3131`.
const AHP_BENCH_C_SHA: &str = "85a6d8804eb1427f49b5eb9f7a6fb9a4dcf760448cc773d4d070dce67dfdf06e";
/// `os/maux/a2pxe/a2bench.h` at A2-1356 `576c3131`.
const AHP_A2BENCH_H_SHA: &str = "fb0f04bc8a551e6989fb2bf8bdc3dc30435a942acc4dcf679aedf5fef937260e";
/// `os/maux/a2flash/a2flash.s` at A2-1356 `576c3131`.
const AHP_A2FLASH_S_SHA: &str = "4f9ceac6148301f3cde5009cfbd76d86bee0c8a6bb79923773c20cf5a12175b3";
/// `scripts/check-a2hud.py` at A2-1356 `576c3131` (the host oracle the
/// slice extends: real `hud_format` + screen checks under `a2emu65`).
const AHP_CHECK_A2HUD_SHA: &str = "ed659f41e49e53998d7e47838bfd0071e3bcfa0da4961503428902716e2fca12";
/// `build/a2pxe/a2bench.res` at A2-1356 `576c3131` (12770 bytes).
const AHP_RES_SHA: &str = "34e13597be67f76ef79bdcd95e70f54cb1aa70aa21c443916e4ccba5a0ce102f";
/// `build/a2flash/a2flash.bin` at A2-1356 `576c3131` (3127 bytes).
const AHP_BIN_SHA: &str = "5a3be65c80c9ec1440779f0c22b9886b3a6c95b854e111dc4468e4d2b0dfa98d";
/// `status_line` machine code (`$87E3`, 160 bytes) in the resident.
const AHP_STATUS_LINE_SHA: &str = "8ecd1e36ff8373703562e309affe6eb30ca64fc638a47b2de957fc5fedee0e98";
/// The spinner fragment (`$8B9E`, 42 bytes) inside `loop()`.
const AHP_SPINNER_SHA: &str = "21ccd9e876a2585cbafbb9eb52295963cc8373a4c0ab20aedbea1e4615e90077";
/// `hud_format` machine code (`$42F2`, 185 bytes) in `a2flash.bin`.
const AHP_HUD_FORMAT_SHA: &str = "91c509d8abcf83c30c2c054ea75d7e372c8871b1849c935dff81d4eafc8737bc";
/// The zeroed 26-byte `hudbuf` image (`$4BD5`) in `a2flash.bin`.
const AHP_HUDBUF_SHA: &str = "659d36ca563ba4622daabb36a71dafaf6060cdcbf89bb12e75426198496d272c";

// ---- addresses (VMAs; resident file offset = VMA - $8000) ----

const BENCH_STATUS_LINE: u16 = 0x87E3;
const BENCH_SPINNER: u16 = 0x8B9E;
const BENCH_SPINNER_RTS_OFF: usize = 0xBC8; // $8BC8: loop()'s fall-through target
const BENCH_COLS: u16 = 0xB76A;
const BENCH_CX: u16 = 0xB76B;
const BENCH_CY: u16 = 0xB76C;
const BENCH_N_CMDS: u16 = 0xB76D;
const BENCH_N_BAD: u16 = 0xB771;
const BENCH_N_REPEAT: u16 = 0xB773;
const BENCH_LAST_CMD: u16 = 0xB775;
const BENCH_LAST_RUN_ADDR: u16 = 0xB776;
const BENCH_LAST_A: u16 = 0xB778;
const BENCH_LAST_BOOT: u16 = 0xB779;
const BENCH_LAST_OK: u16 = 0xB77A;
const BENCH_LAST_VIA: u16 = 0xB77B;
const BENCH_SPIN_CTR: u16 = 0xB77C;
const BENCH_SPIN_CELL: u16 = 0x07A7; // row 7, column 39
const FLASH_HUD_FORMAT: u16 = 0x42F2;
const FLASH_UNIT: u16 = 0x4B9D;
const FLASH_WRITTEN: u16 = 0x4BA3;
const FLASH_BLOCKS: u16 = 0x4BA1;
const FLASH_HUDBUF: u16 = 0x4BD5;
const FLASH_HUDBUF_LEN: usize = 26;

/// Apple II text rows the status slot captures, in order.
const BENCH_ROWS: [u16; 4] = [0x0700, 0x0780, 0x0428, 0x04A8]; // rows 6, 7, 8, 9

// ---- driver layout ----

const DRIVER_BASE: u16 = 0x6000;
const OUT_BASE: u16 = 0x5000;
const SLOT: usize = 160;
const SPIN_COUNTER: u16 = 0x0300;
const SPIN_INDEX: u16 = 0x0301;

// ---- tree resolution ----

/// Pinned revision for the git-object fallback (A2-1908).
const AHP_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";

/// Tracked build inputs at `AHP_REV`: the four pinned sources plus the
/// remaining inputs needed to rebuild the two pinned artifacts.
const AHP_TRACKED_FILES: &[crate::pin_tree::PinFile<'static>] = &[
    crate::pin_tree::PinFile { rel: "os/maux/a2pxe/bench.c", sha: AHP_BENCH_C_SHA },
    crate::pin_tree::PinFile { rel: "os/maux/a2pxe/a2bench.h", sha: AHP_A2BENCH_H_SHA },
    crate::pin_tree::PinFile { rel: "os/maux/a2flash/a2flash.s", sha: AHP_A2FLASH_S_SHA },
    crate::pin_tree::PinFile { rel: "scripts/check-a2hud.py", sha: AHP_CHECK_A2HUD_SHA },
    crate::pin_tree::PinFile { rel: "os/maux/a2pxe/bench_crt.S", sha: "121d3bc2b4f0753cc5f431aac344976827d205a31f9d3835fcc976d5b9a6664f" },
    crate::pin_tree::PinFile { rel: "os/maux/a2pxe/bench.ld", sha: "0caf95c6a070ddedee0cb5b18b9de7a9c23ea31740f1c8a82654f66d47c42311" },
    crate::pin_tree::PinFile { rel: "os/maux/a2pxe/a2pxe.h", sha: "30da2b1683accd02f947881594aa333cc4908b98af1ba6b22c496cc451229fda" },
    crate::pin_tree::PinFile { rel: "os/maux/a2boot/a2boot.h", sha: "85e5b72cf44a92cc0dcca662d103a76aca8040635008478c19d4438f8eb13309" },
    crate::pin_tree::PinFile { rel: "os/maux/a2flash/a2flash.cfg", sha: "f2f3a0064cc59f8a62120b5ac356619432cf853b61420c790ad85a91e2885f19" },
];

fn ahp_all_pin_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    let mut v: Vec<crate::pin_tree::PinFile<'static>> = AHP_TRACKED_FILES.to_vec();
    v.push(crate::pin_tree::PinFile { rel: "build/a2pxe/a2bench.res", sha: AHP_RES_SHA });
    v.push(crate::pin_tree::PinFile { rel: "build/a2flash/a2flash.bin", sha: AHP_BIN_SHA });
    v
}

fn ahp_probe_all(root: &Path, files: &[crate::pin_tree::PinFile]) -> bool {
    !files.is_empty()
        && files.iter().all(|f| {
            crate::sha256::sha256_hex(&std::fs::read(root.join(f.rel)).unwrap_or_default())
                == f.sha
        })
}

/// llvm-mos-repaired bin dir (for `mos-common-clang`): the shared
/// helper first, then the canonical integ install.
fn ahp_llvm_mos_bin() -> Result<PathBuf, String> {
    if let Ok(d) = crate::diff::llvm_mos_bin() {
        if d.join("mos-common-clang").exists() {
            return Ok(d);
        }
    }
    let root = crate::driver::root();
    if let Some(apple) = root.parent().and_then(|p| p.parent()) {
        let d = apple.join("wozix/toolchains/.install/llvm-mos-repaired/bin");
        if d.join("mos-common-clang").exists() {
            return Ok(d);
        }
    }
    Err("mos-common-clang not found (set A2_LLVM_MOS_BIN)".to_string())
}

/// cc65 bin dir (for `ca65`/`ld65`): the shared helper first, then the
/// canonical integ install.
fn ahp_cc65_bin() -> Result<PathBuf, String> {
    if let Ok(d) = crate::bank1::cc65_bin() {
        return Ok(d);
    }
    let root = crate::driver::root();
    if let Some(apple) = root.parent().and_then(|p| p.parent()) {
        let d = apple.join("wozix/toolchains/.install/cc65/bin");
        if d.join("ca65").exists() && d.join("ld65").exists() {
            return Ok(d);
        }
    }
    Err("ca65/ld65 not found (set A2_CC65_BIN)".to_string())
}

fn ahp_run(cmd: &mut Command, what: &str) -> Result<(), String> {
    let out = cmd.output().map_err(|e| format!("{what}: spawn: {e}"))?;
    if out.status.success() {
        Ok(())
    } else {
        Err(format!(
            "{what}: exit {:?}: {}",
            out.status.code(),
            String::from_utf8_lossy(&out.stderr).trim()
        ))
    }
}

/// Rebuild `a2bench.res` from the materialized tracked sources with
/// the pinned Makefile recipe (A2-1356 `Makefile`, `a2bench.res` rule).
fn ahp_build_res(tree: &Path, out: &Path) -> Result<(), String> {
    let clang = ahp_llvm_mos_bin()?.join("mos-common-clang");
    let mut c = Command::new(&clang);
    c.current_dir(tree)
        .env("SOURCE_DATE_EPOCH", "1767225600")
        .args([
            "-mcpu=mos6502", "-Oz", "-ffreestanding", "-nostdlib", "-Wall", "-Wextra",
            "-I", "os/maux/a2pxe", "-I", "os/maux/a2boot",
            "-T", "os/maux/a2pxe/bench.ld", "-Wl,--gc-sections",
            "-o",
        ])
        .arg(out)
        .args(["os/maux/a2pxe/bench_crt.S", "os/maux/a2pxe/bench.c", "-lcrt"]);
    ahp_run(&mut c, "a2bench.res rebuild")
}

/// Rebuild `a2flash.bin` from the materialized tracked sources
/// (`scripts/build-a2flash.sh` recipe at A2-1356, cc65 only).
fn ahp_build_bin(tree: &Path, out: &Path) -> Result<(), String> {
    let bin = ahp_cc65_bin()?;
    let obj = out.with_extension("rebuild.o");
    let mut ca = Command::new(bin.join("ca65"));
    ca.current_dir(tree)
        .args(["--cpu", "65C02", "-o"])
        .arg(&obj)
        .arg("os/maux/a2flash/a2flash.s");
    ahp_run(&mut ca, "a2flash.bin rebuild (ca65)")?;
    let mut ld = Command::new(bin.join("ld65"));
    ld.current_dir(tree)
        .args(["-C", "os/maux/a2flash/a2flash.cfg", "-o"])
        .arg(out)
        .arg(&obj);
    let r = ahp_run(&mut ld, "a2flash.bin rebuild (ld65)");
    let _ = std::fs::remove_file(&obj);
    r
}

/// Ensure one built artifact under `tree/build/...` exists with its
/// pinned SHA-256, rebuilding deterministically when absent/stale.
/// The rebuild lands in a pid-unique temp file and is rename-published
/// only after its SHA matches the pin (fail closed otherwise).
fn ahp_ensure_artifact(
    tree: &Path,
    rel: &str,
    want_sha: &str,
    build: fn(&Path, &Path) -> Result<(), String>,
) -> Result<(), String> {
    let dst = tree.join(rel);
    let have = |p: &Path| crate::sha256::sha256_hex(&std::fs::read(p).unwrap_or_default()) == want_sha;
    if have(&dst) {
        return Ok(());
    }
    if let Some(parent) = dst.parent() {
        std::fs::create_dir_all(parent).map_err(|e| e.to_string())?;
    }
    let tmp = dst.with_extension(format!("rebuild{}-{}.tmp", std::process::id(), want_sha.len()));
    let _ = std::fs::remove_file(&tmp);
    build(tree, &tmp)?;
    if !have(&tmp) {
        let _ = std::fs::remove_file(&tmp);
        return Err(format!(
            "rebuild of {rel} does not match its pin {want_sha} (toolchain or sources drifted)"
        ));
    }
    std::fs::rename(&tmp, &dst).map_err(|e| e.to_string())
}

fn resolve_ahp_tree() -> Result<PathBuf, String> {
    let all = ahp_all_pin_files();
    let root = crate::driver::root();
    if !crate::pin_tree::force_git_fallback() {
        let mut cands: Vec<PathBuf> = Vec::new();
        if let Ok(p) = std::env::var("A2_AHP_TREE") {
            cands.push(PathBuf::from(p));
        }
        if let Some(parent) = root.parent() {
            cands.push(parent.join("a2-1356"));
        }
        cands.push(root.clone());
        for p in &cands {
            if ahp_probe_all(p, &all) {
                return Ok(p.clone());
            }
        }
    }
    // No complete checkout (or forced fallback): materialize the
    // tracked sources from git objects at the pinned revision, then
    // rebuild the two untracked artifacts deterministically in-test
    // and verify every pin before publishing the tree.
    let dir = crate::pin_tree::materialize_from_git(AHP_REV, AHP_TRACKED_FILES)?;
    ahp_ensure_artifact(&dir, "build/a2pxe/a2bench.res", AHP_RES_SHA, ahp_build_res)?;
    ahp_ensure_artifact(&dir, "build/a2flash/a2flash.bin", AHP_BIN_SHA, ahp_build_bin)?;
    if !ahp_probe_all(&dir, &all) {
        return Err("materialized a2-1356 tree failed pin verification".to_string());
    }
    Ok(dir)
}

/// Resolve the pinned a2-1356 tree (A2-1908): `$A2_AHP_TREE`, sibling
/// `a2-1356`, then root — each only when every pin (sources *and*
/// built artifacts) verifies — else git objects at `576c3131` plus an
/// in-test deterministic rebuild. No dependence on a sibling checkout
/// or a pre-restored `/tmp` tree. Cached per process.
pub fn ahp_tree() -> Result<PathBuf, String> {
    static T: OnceLock<Result<PathBuf, String>> = OnceLock::new();
    T.get_or_init(resolve_ahp_tree).clone()
}

fn ahp_res_path(tree: &Path) -> PathBuf {
    tree.join("build/a2pxe/a2bench.res")
}

fn ahp_bin_path(tree: &Path) -> PathBuf {
    tree.join("build/a2flash/a2flash.bin")
}

/// Fail-closed source, artifact and machine-code-slice pins.
pub fn ahp_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let (bench, header, flash, check) = (
        rd("os/maux/a2pxe/bench.c"),
        rd("os/maux/a2pxe/a2bench.h"),
        rd("os/maux/a2flash/a2flash.s"),
        rd("scripts/check-a2hud.py"),
    );
    let res = std::fs::read(ahp_res_path(tree)).unwrap_or_default();
    let bin = std::fs::read(ahp_bin_path(tree)).unwrap_or_default();
    let b = String::from_utf8_lossy(&bench).into_owned();
    let h = String::from_utf8_lossy(&header).into_owned();
    let f = String::from_utf8_lossy(&flash).into_owned();
    let c = String::from_utf8_lossy(&check).into_owned();
    let sha = crate::sha256::sha256_hex;
    let slice = |buf: &[u8], off: usize, len: usize, want: &str| {
        buf.len() >= off + len && sha(&buf[off..off + len]) == want
    };
    vec![
        ("bench_c_sha", sha(&bench) == AHP_BENCH_C_SHA),
        ("a2bench_h_sha", sha(&header) == AHP_A2BENCH_H_SHA),
        ("a2flash_s_sha", sha(&flash) == AHP_A2FLASH_S_SHA),
        ("check_a2hud_sha", sha(&check) == AHP_CHECK_A2HUD_SHA),
        ("res_sha", sha(&res) == AHP_RES_SHA),
        ("bin_sha", sha(&bin) == AHP_BIN_SHA),
        ("status_line_slice", slice(&res, 0x7E3, 160, AHP_STATUS_LINE_SHA)),
        ("spinner_slice", slice(&res, 0xB9E, 0x2A, AHP_SPINNER_SHA)),
        ("hud_format_slice", slice(&bin, 0x2F2, 0xB9, AHP_HUD_FORMAT_SHA)),
        ("hudbuf_image", slice(&bin, 0xBD5, 26, AHP_HUDBUF_SHA)),
        (
            "anchors_status_line",
            b.contains("static void status_line(void)")
                && b.contains("print(\"BOOT \"); putch((char)('0' + last_boot));")
                && b.contains("dec(n_cmds);")
                && b.contains("dec(n_bad);")
                && b.contains("dec(n_repeat);"),
        ),
        (
            "anchors_spinner",
            b.contains("!(++spin_ctr & 15)") && b.contains("\"-|\"[(spin_ctr >> 4) & 1]"),
        ),
        ("anchors_screen", h.contains("rows 7-8 carry the live status")),
        (
            "anchors_flash",
            f.contains("hud_format:")
                && f.contains("hud_dec5:")
                && f.contains("hud_pct:")
                && f.contains("ldx #100")
                && f.contains("cmp #101")
                && f.contains(".byte \"FLASH U\", 0")
                && f.contains("hudbuf:    .res 25"),
        ),
        (
            "anchors_check",
            c.contains("'FLASH U%s %05d/%05d %03d%%'")
                && c.contains("pct = 0 if blocks == 0 else min(100, written * 100 // blocks)")
                && c.contains("hud_format"),
        ),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| {
        ahp_tree()
            .map(|t| ahp_pins(&t).iter().all(|(_, ok)| *ok))
            .unwrap_or(false)
    })
}

// ---- mutations ----

/// One byte patch (same length) applied to a temp copy of a pinned
/// binary; the original bytes are verified first so a drifted pin fails
/// closed instead of silently mutating the wrong site.
struct Patch {
    off: usize,
    old: &'static [u8],
    new: &'static [u8],
}

impl Patch {
    fn apply(&self, buf: &mut [u8], what: &str) -> Result<(), String> {
        if self.old.len() != self.new.len() {
            return Err(format!("{what}: patch at {:#X} changes length", self.off));
        }
        if buf.len() < self.off + self.old.len() {
            return Err(format!("{what}: patch at {:#X} past end", self.off));
        }
        if &buf[self.off..self.off + self.old.len()] != self.old {
            return Err(format!(
                "{what}: patch site {:#X} moved (want {:02X?}, found {:02X?})",
                self.off,
                self.old,
                &buf[self.off..self.off + self.old.len()]
            ));
        }
        buf[self.off..self.off + self.new.len()].copy_from_slice(self.new);
        Ok(())
    }
}

macro_rules! patch {
    ($off:expr, [$($old:expr),* $(,)?] => [$($new:expr),* $(,)?]) => {
        Patch { off: $off, old: &[$($old),*], new: &[$($new),*] }
    };
}

static P_STATUS_COMMANDS: [Patch; 1] = [patch!(0x2F30, [b's'] => [b'z'])];
static P_STATUS_BAD_FRAMES: [Patch; 1] = [patch!(0x306E, [b's'] => [b'z'])];
static P_STATUS_REPEATS: [Patch; 1] = [patch!(0x3190, [b's'] => [b'z'])];
static P_STATUS_OK: [Patch; 1] = [patch!(0x308B, [b'k'] => [b'x'])];
static P_STATUS_REFUSED: [Patch; 1] = [patch!(0x2FC6, [b'd'] => [b'z'])];
static P_STATUS_VIA_UDP: [Patch; 1] = [patch!(0x2F66, [b'P'] => [b'Q'])];
static P_STATUS_VIA_SERIAL: [Patch; 1] = [patch!(0x30A4, [b'l'] => [b'm'])];
static P_STATUS_PING: [Patch; 1] = [patch!(0x2FAE, [b'I'] => [b'U'])];
static P_STATUS_RUN_SPACE: [Patch; 1] = [patch!(0x2FA4, [b' '] => [b'!'])];
static P_STATUS_BOOT_SPACE: [Patch; 1] = [patch!(0x3121, [b' '] => [b'?'])];
static P_STATUS_BOOT_DIGIT: [Patch; 1] = [patch!(0x924, [0xA9, 0x30] => [0xA9, 0x31])];
static P_STATUS_HEX_ALPHA: [Patch; 1] = [patch!(0x2C77, [0x69, 0x37] => [0x69, 0x38])];
static P_STATUS_DEC_FINAL: [Patch; 1] = [patch!(0x2C20, [0x69, 0x30] => [0x69, 0x31])];
static P_STATUS_DEC_TABLE: [Patch; 1] = [patch!(0x31BB, [0x10, 0x27] => [0x0F, 0x27])];
static P_STATUS_CLEAR_ROW: [Patch; 1] = [patch!(0x2AFE, [0xA0, 0xA0] => [0xA0, 0xA1])];
static P_SPINNER_CADENCE: [Patch; 1] = [patch!(0xBA9, [0x29, 0x0F] => [0x29, 0x07])];
static P_SPINNER_FRAME: [Patch; 1] = [patch!(0xBBF, [0x29, 0x01] => [0x29, 0x03])];
static P_SPINNER_ROW: [Patch; 1] = [patch!(0xBB4, [0xA2, 0x07] => [0xA2, 0x06])];
static P_SPINNER_COL: [Patch; 1] = [patch!(0xBB0, [0xCA] => [0xE8])];
static P_SPINNER_INC: [Patch; 1] = [patch!(0xBA2, [0x69, 0x01] => [0x69, 0x02])];
static P_FLASH_UNIT_DIGIT: [Patch; 1] = [patch!(0x31B, [0x69, 0x30] => [0x69, 0x31])];
static P_FLASH_UNIT_ALPHA: [Patch; 1] = [patch!(0x316, [0x69, 0x37] => [0x69, 0x38])];
static P_FLASH_UNIT_CMP: [Patch; 1] = [patch!(0x311, [0xC9, 0x0A] => [0xC9, 0x09])];
static P_FLASH_DEC_PLACES: [Patch; 1] = [patch!(0x3CE, [0xC0, 0x08] => [0xC0, 0x06])];
static P_FLASH_DEC_PAD: [Patch; 1] = [patch!(0x3D6, [0x69, 0x30] => [0x69, 0x2F])];
static P_FLASH_PLACE_DIGITS: [Patch; 1] = [patch!(0x418, [0x69, 0x30] => [0x69, 0x31])];
static P_FLASH_MUL_COUNT: [Patch; 1] = [patch!(0x439, [0xA2, 0x64] => [0xA2, 0x63])];
static P_FLASH_DIV_BITS: [Patch; 1] = [patch!(0x46B, [0xA9, 0x18] => [0xA9, 0x10])];
static P_FLASH_CLAMP: [Patch; 1] = [patch!(0x4DE, [0xA9, 0x64] => [0xA9, 0x63])];
static P_FLASH_ZERO_GUARD: [Patch; 1] = [patch!(0x42D, [0xA9, 0x00] => [0xA9, 0x01])];
static P_FLASH_SEP_SLASH: [Patch; 1] = [patch!(0x342, [0xA9, 0x2F] => [0xA9, 0x2E])];
static P_FLASH_PERCENT: [Patch; 1] = [patch!(0x398, [0xA9, 0x25] => [0xA9, 0x24])];
static P_FLASH_DEC_TABLE: [Patch; 1] = [patch!(0x3E3, [0x10, 0x27] => [0x0F, 0x27])];
static P_FLASH_NUL: [Patch; 1] = [patch!(0x3A4, [0xA9, 0x00] => [0xA9, 0x30])];
static P_FLASH_LIT_U: [Patch; 1] = [patch!(0xB10, [b'U'] => [b'V'])];

/// One mutation of the pinned HUD contracts (temp copies only).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum AhpMut {
    Clean,
    StatusCommands,
    StatusBadFrames,
    StatusRepeats,
    StatusOk,
    StatusRefused,
    StatusViaUdp,
    StatusViaSerial,
    StatusPing,
    StatusRunSpace,
    StatusBootSpace,
    StatusBootDigit,
    StatusHexAlpha,
    StatusDecFinal,
    StatusDecTable,
    StatusClearRow,
    SpinnerCadence,
    SpinnerFrame,
    SpinnerRow,
    SpinnerCol,
    SpinnerInc,
    FlashUnitDigit,
    FlashUnitAlpha,
    FlashUnitCmp,
    FlashDecPlaces,
    FlashDecPad,
    FlashPlaceDigits,
    FlashMulCount,
    FlashDivBits,
    FlashClamp,
    FlashZeroGuard,
    FlashSepSlash,
    FlashPercent,
    FlashDecTable,
    FlashNul,
    FlashLitU,
}

const AHP_MUT_COUNT: usize = 36;

pub const AHP_MUTATIONS: [AhpMut; AHP_MUT_COUNT - 1] = [
    AhpMut::StatusCommands,
    AhpMut::StatusBadFrames,
    AhpMut::StatusRepeats,
    AhpMut::StatusOk,
    AhpMut::StatusRefused,
    AhpMut::StatusViaUdp,
    AhpMut::StatusViaSerial,
    AhpMut::StatusPing,
    AhpMut::StatusRunSpace,
    AhpMut::StatusBootSpace,
    AhpMut::StatusBootDigit,
    AhpMut::StatusHexAlpha,
    AhpMut::StatusDecFinal,
    AhpMut::StatusDecTable,
    AhpMut::StatusClearRow,
    AhpMut::SpinnerCadence,
    AhpMut::SpinnerFrame,
    AhpMut::SpinnerRow,
    AhpMut::SpinnerCol,
    AhpMut::SpinnerInc,
    AhpMut::FlashUnitDigit,
    AhpMut::FlashUnitAlpha,
    AhpMut::FlashUnitCmp,
    AhpMut::FlashDecPlaces,
    AhpMut::FlashDecPad,
    AhpMut::FlashPlaceDigits,
    AhpMut::FlashMulCount,
    AhpMut::FlashDivBits,
    AhpMut::FlashClamp,
    AhpMut::FlashZeroGuard,
    AhpMut::FlashSepSlash,
    AhpMut::FlashPercent,
    AhpMut::FlashDecTable,
    AhpMut::FlashNul,
    AhpMut::FlashLitU,
];

impl AhpMut {
    pub fn tag(self) -> &'static str {
        match self {
            AhpMut::Clean => "clean",
            AhpMut::StatusCommands => "status-commands",
            AhpMut::StatusBadFrames => "status-bad-frames",
            AhpMut::StatusRepeats => "status-repeats",
            AhpMut::StatusOk => "status-ok",
            AhpMut::StatusRefused => "status-refused",
            AhpMut::StatusViaUdp => "status-via-udp",
            AhpMut::StatusViaSerial => "status-via-serial",
            AhpMut::StatusPing => "status-ping",
            AhpMut::StatusRunSpace => "status-run-space",
            AhpMut::StatusBootSpace => "status-boot-space",
            AhpMut::StatusBootDigit => "status-boot-digit",
            AhpMut::StatusHexAlpha => "status-hex-alpha",
            AhpMut::StatusDecFinal => "status-dec-final",
            AhpMut::StatusDecTable => "status-dec-table",
            AhpMut::StatusClearRow => "status-clear-row",
            AhpMut::SpinnerCadence => "spinner-cadence",
            AhpMut::SpinnerFrame => "spinner-frame",
            AhpMut::SpinnerRow => "spinner-row",
            AhpMut::SpinnerCol => "spinner-col",
            AhpMut::SpinnerInc => "spinner-inc",
            AhpMut::FlashUnitDigit => "flash-unit-digit",
            AhpMut::FlashUnitAlpha => "flash-unit-alpha",
            AhpMut::FlashUnitCmp => "flash-unit-cmp",
            AhpMut::FlashDecPlaces => "flash-dec-places",
            AhpMut::FlashDecPad => "flash-dec-pad",
            AhpMut::FlashPlaceDigits => "flash-place-digits",
            AhpMut::FlashMulCount => "flash-mul-count",
            AhpMut::FlashDivBits => "flash-div-bits",
            AhpMut::FlashClamp => "flash-clamp",
            AhpMut::FlashZeroGuard => "flash-zero-guard",
            AhpMut::FlashSepSlash => "flash-sep-slash",
            AhpMut::FlashPercent => "flash-percent",
            AhpMut::FlashDecTable => "flash-dec-table",
            AhpMut::FlashNul => "flash-nul",
            AhpMut::FlashLitU => "flash-lit-u",
        }
    }

    fn index(self) -> usize {
        AHP_MUTATIONS.iter().position(|m| *m == self).map(|i| i + 1).unwrap_or(0)
    }

    fn res_patches(self) -> &'static [Patch] {
        match self {
            AhpMut::StatusCommands => &P_STATUS_COMMANDS,
            AhpMut::StatusBadFrames => &P_STATUS_BAD_FRAMES,
            AhpMut::StatusRepeats => &P_STATUS_REPEATS,
            AhpMut::StatusOk => &P_STATUS_OK,
            AhpMut::StatusRefused => &P_STATUS_REFUSED,
            AhpMut::StatusViaUdp => &P_STATUS_VIA_UDP,
            AhpMut::StatusViaSerial => &P_STATUS_VIA_SERIAL,
            AhpMut::StatusPing => &P_STATUS_PING,
            AhpMut::StatusRunSpace => &P_STATUS_RUN_SPACE,
            AhpMut::StatusBootSpace => &P_STATUS_BOOT_SPACE,
            AhpMut::StatusBootDigit => &P_STATUS_BOOT_DIGIT,
            AhpMut::StatusHexAlpha => &P_STATUS_HEX_ALPHA,
            AhpMut::StatusDecFinal => &P_STATUS_DEC_FINAL,
            AhpMut::StatusDecTable => &P_STATUS_DEC_TABLE,
            AhpMut::StatusClearRow => &P_STATUS_CLEAR_ROW,
            AhpMut::SpinnerCadence => &P_SPINNER_CADENCE,
            AhpMut::SpinnerFrame => &P_SPINNER_FRAME,
            AhpMut::SpinnerRow => &P_SPINNER_ROW,
            AhpMut::SpinnerCol => &P_SPINNER_COL,
            AhpMut::SpinnerInc => &P_SPINNER_INC,
            _ => &[],
        }
    }

    fn bin_patches(self) -> &'static [Patch] {
        match self {
            AhpMut::FlashUnitDigit => &P_FLASH_UNIT_DIGIT,
            AhpMut::FlashUnitAlpha => &P_FLASH_UNIT_ALPHA,
            AhpMut::FlashUnitCmp => &P_FLASH_UNIT_CMP,
            AhpMut::FlashDecPlaces => &P_FLASH_DEC_PLACES,
            AhpMut::FlashDecPad => &P_FLASH_DEC_PAD,
            AhpMut::FlashPlaceDigits => &P_FLASH_PLACE_DIGITS,
            AhpMut::FlashMulCount => &P_FLASH_MUL_COUNT,
            AhpMut::FlashDivBits => &P_FLASH_DIV_BITS,
            AhpMut::FlashClamp => &P_FLASH_CLAMP,
            AhpMut::FlashZeroGuard => &P_FLASH_ZERO_GUARD,
            AhpMut::FlashSepSlash => &P_FLASH_SEP_SLASH,
            AhpMut::FlashPercent => &P_FLASH_PERCENT,
            AhpMut::FlashDecTable => &P_FLASH_DEC_TABLE,
            AhpMut::FlashNul => &P_FLASH_NUL,
            AhpMut::FlashLitU => &P_FLASH_LIT_U,
            _ => &[],
        }
    }
}

fn check_sha(what: &str, bytes: &[u8], want: &str) -> Result<(), String> {
    let got = crate::sha256::sha256_hex(bytes);
    if got != want {
        return Err(format!(
            "{what} sha256 {got} does not match the A2-1356 pin {want}; \
             update the pin and the extraction together"
        ));
    }
    Ok(())
}

fn build_prepared(mode: AhpMut) -> Result<(PathBuf, PathBuf), String> {
    let tree = ahp_tree()?;
    let mut res = std::fs::read(ahp_res_path(&tree))
        .map_err(|e| format!("read {}: {e}", ahp_res_path(&tree).display()))?;
    let mut bin = std::fs::read(ahp_bin_path(&tree))
        .map_err(|e| format!("read {}: {e}", ahp_bin_path(&tree).display()))?;
    check_sha("a2bench.res", &res, AHP_RES_SHA)?;
    check_sha("a2flash.bin", &bin, AHP_BIN_SHA)?;
    // The real loop() falls through after the spinner; an RTS at the
    // branch target lets the driver call the real fragment and return.
    if res[BENCH_SPINNER_RTS_OFF] != 0xAD {
        return Err(format!(
            "spinner RTS site ${:04X} moved (want AD)",
            0x8000 + BENCH_SPINNER_RTS_OFF
        ));
    }
    res[BENCH_SPINNER_RTS_OFF] = 0x60;
    for p in mode.res_patches() {
        p.apply(&mut res, "a2bench.res")?;
    }
    for p in mode.bin_patches() {
        p.apply(&mut bin, "a2flash.bin")?;
    }
    let dir = std::env::temp_dir().join(format!("a2-ephyra-ahpbin-{}-{}", std::process::id(), mode.tag()));
    std::fs::create_dir_all(&dir).map_err(|e| e.to_string())?;
    let rp = dir.join("a2bench.res");
    let bp = dir.join("a2flash.bin");
    std::fs::write(&rp, &res).map_err(|e| e.to_string())?;
    std::fs::write(&bp, &bin).map_err(|e| e.to_string())?;
    Ok((rp, bp))
}

fn prepared(mode: AhpMut) -> Result<(PathBuf, PathBuf), String> {
    static S: [OnceLock<Result<(PathBuf, PathBuf), String>>; AHP_MUT_COUNT] =
        [const { OnceLock::new() }; AHP_MUT_COUNT];
    S[mode.index()]
        .get_or_init(|| build_prepared(mode))
        .as_ref()
        .map(|(a, b)| (a.clone(), b.clone()))
        .map_err(|e| e.clone())
}

// ---- driver generation ----

fn poke(d: &mut Vec<u8>, addr: u16, val: u32, n: usize) {
    for i in 0..n {
        let a = addr.wrapping_add(i as u16);
        d.push(0xA9);
        d.push((val >> (8 * i)) as u8);
        d.push(0x8D);
        d.push(a as u8);
        d.push((a >> 8) as u8);
    }
}

fn jsr(d: &mut Vec<u8>, addr: u16) {
    d.push(0x20);
    d.push(addr as u8);
    d.push((addr >> 8) as u8);
}

/// LDX #0; loop: LDA src,X; STA dst,X; INX; CPX #len; BNE loop.
fn copy_bytes(d: &mut Vec<u8>, src: u16, dst: u16, len: u8) {
    d.push(0xA2);
    d.push(0x00);
    let loop_at = d.len();
    d.push(0xBD);
    d.push(src as u8);
    d.push((src >> 8) as u8);
    d.push(0x9D);
    d.push(dst as u8);
    d.push((dst >> 8) as u8);
    d.push(0xE8);
    d.push(0xE0);
    d.push(len);
    d.push(0xD0);
    let next = d.len() + 1;
    d.push(((loop_at as i32 - next as i32) & 0xFF) as u8);
}

#[allow(clippy::too_many_arguments)]
fn bench_pokes(
    d: &mut Vec<u8>,
    cmd: u8,
    boot: u8,
    ok: u8,
    via: u8,
    run_addr: u16,
    last_a: u8,
    cmds: u32,
    nbad: u16,
    nrep: u16,
) {
    poke(d, BENCH_COLS, 40, 1);
    poke(d, BENCH_N_CMDS, cmds, 4);
    poke(d, BENCH_N_BAD, nbad as u32, 2);
    poke(d, BENCH_N_REPEAT, nrep as u32, 2);
    poke(d, BENCH_LAST_CMD, cmd as u32, 1);
    poke(d, BENCH_LAST_RUN_ADDR, run_addr as u32, 2);
    poke(d, BENCH_LAST_A, last_a as u32, 1);
    poke(d, BENCH_LAST_BOOT, boot as u32, 1);
    poke(d, BENCH_LAST_OK, ok as u32, 1);
    poke(d, BENCH_LAST_VIA, via as u32, 1);
}

fn bench_slot(d: &mut Vec<u8>, slot: u16) {
    for (r, row) in BENCH_ROWS.iter().enumerate() {
        copy_bytes(d, *row, slot + (r as u16) * 40, 40);
    }
}

fn driver_for(case: &AhpCase) -> Vec<u8> {
    let mut d = Vec::with_capacity(4096);
    d.extend_from_slice(&[0xA2, 0xF0, 0x9A]); // LDX #$F0; TXS
    for (i, inp) in case.inputs.iter().enumerate() {
        let slot = OUT_BASE + (i * SLOT) as u16;
        match inp.kind {
            0 => {
                bench_pokes(
                    &mut d,
                    inp.a as u8,
                    (inp.b & 0xFF) as u8,
                    ((inp.b >> 8) & 1) as u8,
                    ((inp.b >> 9) & 1) as u8,
                    inp.c,
                    inp.d as u8,
                    0,
                    0,
                    0,
                );
                jsr(&mut d, BENCH_STATUS_LINE);
                bench_slot(&mut d, slot);
            }
            1 => {
                let cmds = inp.a as u32 | (inp.b as u32) << 16;
                bench_pokes(&mut d, 0x20, 0, 1, 0, 0, 0, cmds, inp.c, inp.d);
                jsr(&mut d, BENCH_STATUS_LINE);
                bench_slot(&mut d, slot);
            }
            2 => {
                poke(&mut d, BENCH_COLS, 40, 1);
                poke(&mut d, BENCH_SPIN_CTR, inp.a as u32, 1);
                let calls = inp.b as u16;
                if calls > 0 {
                    // Capture the cell after every call so a changed cadence,
                    // frame, row, column or increment is visible in the trace.
                    poke(&mut d, SPIN_COUNTER, calls as u32, 1);
                    poke(&mut d, SPIN_INDEX, 0, 1);
                    let loop_at = d.len();
                    jsr(&mut d, BENCH_SPINNER);
                    d.push(0xAD);
                    d.push(BENCH_SPIN_CELL as u8);
                    d.push((BENCH_SPIN_CELL >> 8) as u8);
                    d.push(0xAE);
                    d.push(SPIN_INDEX as u8);
                    d.push((SPIN_INDEX >> 8) as u8);
                    d.push(0x9D);
                    d.push(slot as u8);
                    d.push((slot >> 8) as u8);
                    d.push(0xEE);
                    d.push(SPIN_INDEX as u8);
                    d.push((SPIN_INDEX >> 8) as u8);
                    d.push(0xCE);
                    d.push(SPIN_COUNTER as u8);
                    d.push((SPIN_COUNTER >> 8) as u8);
                    d.push(0xD0);
                    let next = d.len() + 1;
                    d.push(((loop_at as i32 - next as i32) & 0xFF) as u8);
                }
                copy_bytes(&mut d, BENCH_SPIN_CTR, slot + calls, 1);
                copy_bytes(&mut d, BENCH_CX, slot + calls + 1, 1);
                copy_bytes(&mut d, BENCH_CY, slot + calls + 2, 1);
            }
            _ => {
                poke(&mut d, FLASH_UNIT, inp.a as u32, 1);
                poke(&mut d, FLASH_WRITTEN, inp.b as u32, 2);
                poke(&mut d, FLASH_BLOCKS, inp.c as u32, 2);
                jsr(&mut d, FLASH_HUD_FORMAT);
                copy_bytes(&mut d, FLASH_HUDBUF, slot, FLASH_HUDBUF_LEN as u8);
            }
        }
    }
    d
}

// ---- independent model ----

struct Vm {
    screen: [u8; 24 * 40],
    cx: u8,
    cy: u8,
    spin: u8,
}

impl Vm {
    fn new() -> Self {
        Vm { screen: [0; 24 * 40], cx: 0, cy: 0, spin: 0 }
    }

    fn put_cell(&mut self, x: u8, y: u8, ch: u8) {
        if (x as usize) < 40 && (y as usize) < 24 {
            self.screen[y as usize * 40 + x as usize] = ch;
        }
    }

    fn putch(&mut self, c: u8) {
        if self.cy < 24 {
            self.put_cell(self.cx, self.cy, c | 0x80);
        }
        self.cx += 1;
        if self.cx >= 40 {
            self.cx = 0;
            self.cy = self.cy.wrapping_add(1);
        }
    }

    fn print(&mut self, s: &[u8]) {
        for &b in s {
            self.putch(b);
        }
    }

    fn clear_row(&mut self, y: u8) {
        for x in 0..40u8 {
            self.put_cell(x, y, 0xA0);
        }
        self.cx = 0;
        self.cy = y;
    }

    fn dec(&mut self, mut v: u32) {
        const TENS: [u32; 9] =
            [1_000_000_000, 100_000_000, 10_000_000, 1_000_000, 100_000, 10_000, 1_000, 100, 10];
        let mut shown = false;
        for t in TENS {
            let mut d = b'0';
            while v >= t {
                v -= t;
                d += 1;
            }
            if d != b'0' || shown {
                self.putch(d);
                shown = true;
            }
        }
        self.putch(b'0' + v as u8);
    }

    fn hex4(&mut self, v: u8) {
        self.putch(if v < 10 { b'0' + v } else { b'A' + v - 10 });
    }

    fn hex8(&mut self, v: u8) {
        self.hex4(v >> 4);
        self.hex4(v & 15);
    }

    fn hex16(&mut self, v: u16) {
        self.hex8((v >> 8) as u8);
        self.hex8(v as u8);
    }

    fn label(&mut self, cmd: u8, boot: u8, run_addr: u16, last_a: u8) {
        match cmd {
            0x20 => self.print(b"PING"),
            0x22 => self.print(b"INFO"),
            0x24 => self.print(b"PEEK"),
            0x26 => self.print(b"POKE"),
            0x28 => {
                self.print(b"RUN $");
                self.hex16(run_addr);
                self.print(b"  A=$");
                self.hex8(last_a);
            }
            0x2A => self.print(b"OUTPUT"),
            0x2C => self.print(b"CHAIN"),
            0x2E => self.print(b"REBOOT"),
            0x30 => {
                self.print(b"BOOT ");
                self.putch(boot.wrapping_add(b'0'));
            }
            _ => self.print(b"-"),
        }
    }
}

fn status_slot(vm: &mut Vm, cmd: u8, boot: u8, ok: bool, via: u8, run_addr: u16, last_a: u8, cmds: u32, nbad: u16, nrep: u16) -> Vec<u8> {
    vm.clear_row(7);
    vm.print(b"Commands ");
    vm.dec(cmds);
    vm.print(b"  bad frames ");
    vm.dec(nbad as u32);
    vm.print(b"  repeats ");
    vm.dec(nrep as u32);
    vm.clear_row(8);
    vm.print(b"Last     ");
    vm.label(cmd, boot, run_addr, last_a);
    if cmd != 0 {
        vm.print(if ok { b"  ok" } else { b"  refused" });
        vm.print(if via == 0 { b"  via UDP" } else { b"  via serial" });
    }
    let mut out = Vec::with_capacity(160);
    for row in [6usize, 7, 8, 9] {
        out.extend_from_slice(&vm.screen[row * 40..row * 40 + 40]);
    }
    out
}

fn spinner_slot(vm: &mut Vm, start: u8, calls: u16) -> Vec<u8> {
    vm.spin = start;
    let mut out = Vec::with_capacity(calls as usize + 3);
    for _ in 0..calls {
        vm.spin = vm.spin.wrapping_add(1);
        if vm.spin & 15 == 0 {
            let ch = if (vm.spin >> 4) & 1 == 0 { b'-' } else { b'|' };
            vm.cx = 39;
            vm.cy = 7;
            vm.putch(ch);
        }
        out.push(vm.screen[7 * 40 + 39]);
    }
    out.push(vm.spin);
    out.push(vm.cx);
    out.push(vm.cy);
    out
}

fn flash_slot(unit: u8, written: u16, blocks: u16) -> Vec<u8> {
    let pct: u32 = if blocks == 0 {
        0
    } else {
        let p = written as u32 * 100 / blocks as u32;
        if p > 100 { 100 } else { p }
    };
    let mut out = Vec::with_capacity(FLASH_HUDBUF_LEN);
    out.extend_from_slice(b"FLASH U");
    out.push(if unit < 10 { unit.wrapping_add(b'0') } else { unit.wrapping_add(b'A' - 10) });
    out.push(b' ');
    out.extend_from_slice(format!("{:05}", written).as_bytes());
    out.push(b'/');
    out.extend_from_slice(format!("{:05}", blocks).as_bytes());
    out.push(b' ');
    out.extend_from_slice(format!("{:03}", pct).as_bytes());
    out.push(b'%');
    out.push(0);
    out
}

fn model_slots(case: &AhpCase) -> Vec<Vec<u8>> {
    let mut vm = Vm::new();
    let mut out = Vec::with_capacity(case.inputs.len());
    for inp in &case.inputs {
        match inp.kind {
            0 => out.push(status_slot(
                &mut vm,
                inp.a as u8,
                (inp.b & 0xFF) as u8,
                (inp.b >> 8) & 1 == 1,
                ((inp.b >> 9) & 1) as u8,
                inp.c,
                inp.d as u8,
                0,
                0,
                0,
            )),
            1 => {
                let cmds = inp.a as u32 | (inp.b as u32) << 16;
                out.push(status_slot(&mut vm, 0x20, 0, true, 0, 0, 0, cmds, inp.c, inp.d));
            }
            2 => out.push(spinner_slot(&mut vm, inp.a as u8, inp.b)),
            _ => out.push(flash_slot(inp.a as u8, inp.b, inp.c)),
        }
    }
    out
}

fn slot_len(inp: &crate::case::AhpInput) -> usize {
    match inp.kind {
        0 | 1 => 160,
        2 => inp.b as usize + 3,
        _ => FLASH_HUDBUF_LEN,
    }
}

fn kind_tag(kind: u8) -> &'static str {
    match kind {
        0 | 1 => "bench",
        2 => "spinner",
        _ => "flash",
    }
}

fn mismatch_field(inp: &crate::case::AhpInput, got: &[u8], want: &[u8]) -> &'static str {
    let i = got.iter().zip(want.iter()).position(|(a, b)| a != b).unwrap_or(0);
    match inp.kind {
        0 | 1 => match i / 40 {
            0 => "row6",
            1 => "row7",
            2 => "row8",
            _ => "row9",
        },
        2 => {
            let calls = inp.b as usize;
            if i < calls {
                "cellseq"
            } else if i == calls {
                "ctr"
            } else if i == calls + 1 {
                "cx"
            } else {
                "cy"
            }
        }
        _ => match i {
            0..=6 => "prefix",
            7 => "unit",
            8 => "sep1",
            9..=13 => "written",
            14 => "slash",
            15..=19 => "blocks",
            20 => "sep2",
            21..=23 => "pct",
            24 => "percent",
            _ => "nul",
        },
    }
}

// ---- run ----

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct AhpRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

pub fn run_ahp(case: &AhpCase, mode: AhpMut) -> Result<AhpRun, String> {
    if !case.in_support() {
        return Err("ahp: case out of support".into());
    }
    if !pins_ok() {
        return Err("ahp:pin: pinned a2-1356 sources/artifacts do not match".into());
    }
    let (res, bin) = prepared(mode)?;
    let driver = driver_for(case);
    let end = DRIVER_BASE as usize + driver.len();
    if end > 0x7800 {
        return Err(format!("ahp: driver too large ({:#X})", end));
    }
    let out_len = case.inputs.len() * SLOT;
    static SEQ: AtomicU64 = AtomicU64::new(0);
    let n = SEQ.fetch_add(1, Ordering::Relaxed);
    let dir = std::env::temp_dir().join(format!("a2-ephyra-ahpdrv-{}", std::process::id()));
    std::fs::create_dir_all(&dir).map_err(|e| e.to_string())?;
    let drv = dir.join(format!("driver-{n}.bin"));
    std::fs::write(&drv, &driver).map_err(|e| e.to_string())?;
    let mut cmd = Command::new(crate::driver::a2emu65_bin());
    cmd.args([
        "--load",
        &format!("main:0x4000:{}", bin.display()),
        "--load",
        &format!("main:0x8000:{}", res.display()),
        "--load",
        &format!("main:0x6000:{}", drv.display()),
        "--pc",
        "0x6000",
        "--halt-pc",
        &format!("{:#X}", end),
        "--max-cycles",
        "20000000",
        "--dump",
        &format!("main:{:#X}:{}", OUT_BASE, out_len),
    ]);
    let out = crate::driver::run_child(&mut cmd, "a2hud_progress");
    let _ = std::fs::remove_file(&drv);
    let out = out?;
    let st = out
        .lines()
        .find(|l| l.starts_with("HALT="))
        .ok_or_else(|| "a2emu65: no HALT status line".to_string())?;
    if !st.starts_with("HALT=HALT_PC") {
        return Err(format!("ahp: guest did not halt cleanly: {st}"));
    }
    let head = format!("main:${:04X}", OUT_BASE);
    let mut got: Option<Vec<u8>> = None;
    for line in out.lines() {
        if let Some((h, tail)) = line.split_once(": ") {
            if h == head {
                let bytes: Option<Vec<u8>> =
                    tail.split_whitespace().map(|t| u8::from_str_radix(t, 16).ok()).collect();
                got = Some(bytes.ok_or_else(|| format!("bad dump {head}: {tail}"))?);
                break;
            }
        }
    }
    let got = got.ok_or_else(|| format!("a2emu65: no dump {head}"))?;
    if got.len() != out_len {
        return Err(format!("a2emu65: dump {head} len {} != {out_len}", got.len()));
    }
    let want = model_slots(case);
    let mut transcript = Vec::with_capacity(out_len);
    for (i, inp) in case.inputs.iter().enumerate() {
        let n = slot_len(inp);
        let g = &got[i * SLOT..i * SLOT + n];
        let w = &want[i][..n];
        transcript.extend_from_slice(g);
        if g != w {
            let field = mismatch_field(inp, g, w);
            return Ok(AhpRun {
                passed: false,
                failure_signature: Some(format!("{}-{field}", kind_tag(inp.kind))),
                transcript_sha: crate::sha256::sha256_hex(&transcript),
            });
        }
    }
    Ok(AhpRun { passed: true, failure_signature: None, transcript_sha: crate::sha256::sha256_hex(&transcript) })
}

pub fn run_ahp_clean(case: &AhpCase, _mutate: bool) -> Result<AhpRun, String> {
    run_ahp(case, AhpMut::Clean)
}

pub fn ahp_witness_case() -> AhpCase {
    AhpCase { inputs: crate::case::ahp_witness_inputs() }
}

pub const AHP_MAX: usize = crate::case::AHP_MAX_INPUTS;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = ahp_witness_case();
        assert!(case.in_support());
        let r = run_ahp(&case, AhpMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn all_mutations_kill_on_witness() {
        let case = ahp_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in AHP_MUTATIONS {
            let r = run_ahp(&case, m).expect("run mutant");
            eprintln!("ahp mutation {} killed={} sig={:?}", m.tag(), !r.passed, r.failure_signature);
            assert!(!r.passed, "mutation {m:?} survived");
            sigs.insert(r.failure_signature.expect("signature"));
        }
        assert!(sigs.len() >= 5, "distinct signatures: {sigs:?}");
    }
}

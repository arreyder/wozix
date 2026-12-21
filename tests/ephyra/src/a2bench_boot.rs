//! ROCK Slice 52 `a2bench_boot` (A2-1305): pin the A2-1301 @ 4b112232
//! `a2bench` remote-boot and serial-console contracts HOST-side.
//!
//! Four contracts, two harnesses:
//!
//! * **`BC_BOOT $30` validator & idempotent cache** (`bench.c`): unit 1-8
//!   only (`BE_RANGE`); missing SmartPort signature (`$C501 != $20` /
//!   `$C505 != $03`) fails closed (`BE_NOSMART`) and a card read error is
//!   `BE_SPFAIL`; the `BR_ACK` with the unit goes out before the
//!   post-action jump; a repeated `BC_BOOT` with the same seq/type/CRC is
//!   answered from the cache and never runs the SmartPort read twice.
//!   The request path is the extracted real `handle()` cache prefix, the
//!   extracted `case BC_BOOT:` body, the extracted `sp_boot_unit()` and
//!   `err()` over a modeled card; `ssc_init`, `con_cmd`, `con_byte`,
//!   `con_exec`, `con_status` and `has_a2` are extracted verbatim too.
//! * **`sp_call` & `$0801` boot-handoff** (`bench_crt.S`): the entry is
//!   the byte at `$C5FF` plus 3, the inline list is
//!   `{3, unit, $00, $08, 0, 0, 0}`, carry routes to `sp_err`, `$60-$9F`
//!   survives a trashing card, and a good block 0 is entered at `$0801`
//!   with `X = $2B = $43 = $50`. The real `sp_call` ($81EC, 81 B),
//!   `sp_boot_unit` ($A4E4, 38 B) and `go_boot` ($81D8, 20 B) machine
//!   code is extracted from the sha256-pinned `a2bench.res` and executed
//!   under `a2emu65` against a modeled SmartPort card at `$C500`.
//! * **Slot 2 SSC 6551 console**: command `$01` (DTR on, RTS low, RX/TX
//!   interrupts off, never `$0B`) and control `$1E` (9600 8N1), both from
//!   the extracted `ssc_init()`.
//! * **Burst classification**: a burst with `"A2"` or a leading `'A'` is
//!   the frame path (a lone trailing `'A'` defers for a possible frame
//!   start); anything else is fed to the console, where non-printable
//!   bytes drop the partial line so a binary frame cannot inject a
//!   command.
//!
//! Mutations patch the extracted fragment, the transcription or a temp
//! copy of `a2bench.res` (never a built artifact):
//! `UnitZero`, `UnitNine`, `NoSmartMap`, `CacheBypass`, `PostFirst`,
//! `Cmd0B`, `Ctl1D`, `InjectBinary`, `A2AsConsole`, `TrailingADefer`,
//! `SigFirst`, `SigSecond`, `SigSkip`, `ZpNoRestore`, `EntryDecoy`,
//! `HandoffX60`. Every one must die on the witness.
//!
//! Checks: `boot` (validator/cache/order), `console` (classification,
//! injection), `ssc` (`$01`/`$1E`), `guest` (real `sp_call`/handoff),
//! `pin` and `replay`.

use crate::case::{BbCase, BbInput, BB_MAX_INPUTS};
use crate::driver::{a2emu65_bin, run_child, TempCase};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::OnceLock;

/// `os/maux/a2pxe/a2bench.h` at A2-1301 `4b112232`.
pub const BB_A2BENCH_H_SHA256: &str =
    "8c25be7694d722e4ce15083ef3fffb41fe22da9bbace8679fcdd3eced8a148f0";
/// `os/maux/a2pxe/bench.c` at A2-1301 `4b112232`.
pub const BB_BENCH_C_SHA256: &str =
    "5abae397be65ffa6d69695a2932eb09937f80bf8973b7d926212163056374745";
/// `os/maux/a2pxe/bench_crt.S` at A2-1301 `4b112232`.
pub const BB_BENCH_CRT_S_SHA256: &str =
    "175e914025543ebe385716461ace6a514b6d719a069bed9d3ff152ed5444d358";
/// The linked resident `build/a2pxe/a2bench.res` (A2-1301 `4b112232`).
pub const BB_RES_SHA256: &str =
    "fce875158c4a58252697e34b84d99569168dfeee3780e81263981d97ca710108";
/// `sp_call` bytes (`$81EC`, 81 B) in the resident.
pub const BB_SP_CALL_SHA256: &str =
    "17bb97973cc63d268cf0490bc16f19675be9cf342248d6ee1a24dd27e9f8e0a3";
/// `sp_boot_unit` bytes (`$A4E4`, 38 B) in the resident.
pub const BB_SP_BOOT_UNIT_SHA256: &str =
    "f76d8810a6e101f1e9f343be0c90b9bc52cad883fe8ab4e80808b2c16f5a6f80";
/// `go_boot` bytes (`$81D8`, 20 B) in the resident.
pub const BB_GO_BOOT_SHA256: &str =
    "6e592e1f31246dececdac20792fbe80499f6b9e7a84d9d488d3589dc22a3119f";

const BB_RES_LEN: usize = 12688;
const BB_SP_CALL_OFF: usize = 0x1EC;
const BB_SP_CALL_LEN: usize = 0x51;
const BB_SP_BOOT_UNIT_OFF: usize = 0x24E4;
const BB_SP_BOOT_UNIT_LEN: usize = 0x26;
const BB_GO_BOOT_OFF: usize = 0x1D8;
const BB_GO_BOOT_LEN: usize = 0x14;

const BB_MARKERS: [(&str, &str); 3] = [
    ("os/maux/a2pxe/a2bench.h", "#define BC_BOOT         0x30"),
    ("os/maux/a2pxe/bench.c", "static u8 sp_boot_unit(u8 unit)"),
    ("os/maux/a2pxe/bench_crt.S", "; the SmartPort entry is the ProDOS entry + 3"),
];

/// Statements that must occur exactly once in the pinned source, and
/// exactly once in the generated harness (extraction or transcription).
const BB_ANCHORS: [(&str, &str); 24] = [
    ("os/maux/a2pxe/bench.c", "SSC_COMMAND = 0x01;"),
    ("os/maux/a2pxe/bench.c", "SSC_CONTROL = 0x1E;"),
    ("os/maux/a2pxe/bench.c", "if (len != 1 || b[0] < 1 || b[0] > 8) {"),
    ("os/maux/a2pxe/bench.c", "e == 0xFF ? BE_NOSMART : BE_SPFAIL"),
    (
        "os/maux/a2pxe/bench.c",
        "if (have_last[tr] && last_seq[tr] == seq && last_type[tr] == type && last_crc[tr] == crc) {",
    ),
    ("os/maux/a2pxe/bench.c", "if (sfill && (has_a2(sbuf, sfill) || sbuf[0] == 'A'))"),
    ("os/maux/a2pxe/bench.c", "send_answer(TR_SSC, 0, 0);"),
    ("os/maux/a2pxe/bench.c", "/* the unit's block 0 is at $0800: enter it */"),
    ("os/maux/a2pxe/bench.c", "return 1;                       /* help */"),
    ("os/maux/a2pxe/bench.c", "soutc(udp_up ? '1' : '0');"),
    ("os/maux/a2pxe/bench.c", "else if ((e = sp_boot_unit((u8)v)) != 0) {"),
    (
        "os/maux/a2pxe/bench.c",
        "if (c >= 0x20 && c < 0x7F) {        /* printable: part of the line */",
    ),
    ("os/maux/a2pxe/bench.c", "if (p[i - 1] == 'A' && p[i] == '2')"),
    ("os/maux/a2pxe/bench.c", "sp_list[4] = sp_list[5] = sp_list[6] = 0;   /* block 0 */"),
    ("os/maux/a2pxe/bench.c", "while (*text && n < 40)"),
    (
        "os/maux/a2pxe/bench_crt.S",
        "; a SmartPort: $Cn01=$20 (and $Cn05=$03: a2flash's check)",
    ),
    (
        "os/maux/a2pxe/bench_crt.S",
        "; the SmartPort entry is the ProDOS entry + 3",
    ),
    (
        "os/maux/a2pxe/bench_crt.S",
        "; $60-$9F: the C registers and its zero page",
    ),
    (
        "os/maux/a2pxe/bench_crt.S",
        "; into scratch[0..63] (C's, and free while we are here)",
    ),
    ("os/maux/a2pxe/bench_crt.S", "; slot 5 * 16"),
    ("os/maux/a2pxe/bench_crt.S", "jmp     $0801"),
    ("os/maux/a2pxe/bench_crt.S", "stx     $2B"),
    ("os/maux/a2pxe/bench_crt.S", "stx     $43"),
    ("os/maux/a2pxe/bench_crt.S", "sp_call:"),
];

/// Resolve the pinned tree (`$A2_BB_TREE`, sibling `a2-1301`, then root).
const BB_BENCH_LD_SHA256: &str = "0caf95c6a070ddedee0cb5b18b9de7a9c23ea31740f1c8a82654f66d47c42311";
const BB_A2PXE_H_SHA256: &str = "30da2b1683accd02f947881594aa333cc4908b98af1ba6b22c496cc451229fda";
const BB_A2BOOT_H_SHA256: &str = "85e5b72cf44a92cc0dcca662d103a76aca8040635008478c19d4438f8eb13309";
pub fn bb_tree() -> Result<PathBuf, String> {
    let files: &[crate::pin_tree::PinFile<'static>] = &[
        crate::pin_tree::PinFile { rel: "os/maux/a2pxe/a2bench.h", sha: BB_A2BENCH_H_SHA256 },
        crate::pin_tree::PinFile { rel: "os/maux/a2pxe/bench.c", sha: BB_BENCH_C_SHA256 },
        crate::pin_tree::PinFile { rel: "os/maux/a2pxe/bench_crt.S", sha: BB_BENCH_CRT_S_SHA256 },
        crate::pin_tree::PinFile { rel: "os/maux/a2pxe/bench.ld", sha: BB_BENCH_LD_SHA256 },
        crate::pin_tree::PinFile { rel: "os/maux/a2pxe/a2pxe.h", sha: BB_A2PXE_H_SHA256 },
        crate::pin_tree::PinFile { rel: "os/maux/a2boot/a2boot.h", sha: BB_A2BOOT_H_SHA256 },
    ];
    let tree = crate::pin_tree::resolve_per_file(Some("A2_BB_TREE"), &["a2-1301"], files)?;
    // The resident is an untracked build artifact: rebuild it
    // deterministically into git-materialized scratch trees (never
    // into a real checkout) and verify the BB_RES_SHA256 pin.
    if tree.starts_with(std::env::temp_dir()) {
        crate::pin_tree::ensure_built_artifact(
            &tree,
            "build/a2pxe/a2bench.res",
            BB_RES_SHA256,
            bb_build_res,
        )?;
    }
    Ok(tree)
}

fn bb_build_res(tree: &Path, out: &Path) -> Result<(), String> {
    let clang = crate::driver::llvm_mos_bin()?.join("mos-common-clang");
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
    let st = c.status().map_err(|e| format!("a2bench.res rebuild spawn: {e}"))?;
    if st.success() {
        Ok(())
    } else {
        Err(format!("a2bench.res rebuild failed: {st}"))
    }
}

/// The a2bench build directory (`$A2_BB_BUILD_DIR`, else the tree's
/// `build/a2pxe`), holding `a2bench.res`.
pub fn bb_build_dir(tree: &Path) -> Result<PathBuf, String> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(d) = std::env::var("A2_BB_BUILD_DIR") {
        cands.push(PathBuf::from(d));
    }
    cands.push(tree.join("build/a2pxe"));
    for d in &cands {
        if d.join("a2bench.res").is_file() {
            return Ok(d.clone());
        }
    }
    Err(format!(
        "no a2bench.res in ({})",
        cands.iter().map(|p| p.display().to_string()).collect::<Vec<_>>().join(", ")
    ))
}

/// Fail-closed source and artifact pins.
pub fn bb_pins(tree: &Path, build: &Path) -> Vec<(&'static str, bool)> {
    let read = |rel: &str| std::fs::read_to_string(tree.join(rel)).unwrap_or_default();
    let header = read("os/maux/a2pxe/a2bench.h");
    let bench = read("os/maux/a2pxe/bench.c");
    let crt = read("os/maux/a2pxe/bench_crt.S");
    let res = std::fs::read(build.join("a2bench.res")).unwrap_or_default();
    let mut anchors_ok = true;
    for (file, a) in BB_ANCHORS {
        let text = match file {
            "os/maux/a2pxe/bench.c" => &bench,
            _ => &crt,
        };
        if text.matches(a).count() != 1 {
            anchors_ok = false;
        }
    }
    let slice_sha = |off: usize, len: usize, want: &str| {
        res.len() >= off + len && crate::sha256::sha256_hex(&res[off..off + len]) == want
    };
    vec![
        ("markers", bb_tree().map(|t| t == tree).unwrap_or(false)),
        (
            "hashes",
            crate::sha256::sha256_hex(header.as_bytes()) == BB_A2BENCH_H_SHA256
                && crate::sha256::sha256_hex(bench.as_bytes()) == BB_BENCH_C_SHA256
                && crate::sha256::sha256_hex(crt.as_bytes()) == BB_BENCH_CRT_S_SHA256,
        ),
        ("anchors", anchors_ok),
        ("res_len", res.len() == BB_RES_LEN),
        ("res_sha", crate::sha256::sha256_hex(&res) == BB_RES_SHA256),
        (
            "sp_call",
            slice_sha(BB_SP_CALL_OFF, BB_SP_CALL_LEN, BB_SP_CALL_SHA256),
        ),
        (
            "sp_boot_unit",
            slice_sha(BB_SP_BOOT_UNIT_OFF, BB_SP_BOOT_UNIT_LEN, BB_SP_BOOT_UNIT_SHA256),
        ),
        (
            "go_boot",
            slice_sha(BB_GO_BOOT_OFF, BB_GO_BOOT_LEN, BB_GO_BOOT_SHA256),
        ),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| {
        bb_tree()
            .and_then(|t| bb_build_dir(&t).map(|b| (t, b)))
            .map(|(t, b)| bb_pins(&t, &b).iter().all(|(_, ok)| *ok))
            .unwrap_or(false)
    })
}

/// One mutation of the pinned contract (temp copy only).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum BbMut {
    Clean,
    /// `b[0] < 1` becomes `b[0] < 0`: unit 0 is accepted.
    UnitZero,
    /// `b[0] > 8` becomes `b[0] > 9`: unit 9 is accepted.
    UnitNine,
    /// Every `sp_err != 0` maps to `BE_SPFAIL`: a missing SmartPort is
    /// no longer named.
    NoSmartMap,
    /// The repeat cache check is dropped: a repeated request runs again.
    CacheBypass,
    /// The post-action runs before the answer goes out.
    PostFirst,
    /// `SSC_COMMAND = 0x01` becomes the receiver-irq-arming `$0B`.
    Cmd0B,
    /// `SSC_CONTROL = 0x1E` becomes `$1D`.
    Ctl1D,
    /// Non-printable console bytes stop dropping the partial line.
    InjectBinary,
    /// A burst carrying `"A2"` is fed to the console.
    A2AsConsole,
    /// A lone leading `'A'` is no longer deferred for a frame start.
    TrailingADefer,
    /// `cmp #$20` becomes `cmp #$21`: a SmartPort is refused.
    SigFirst,
    /// `cmp #$03` becomes `cmp #$04`: a SmartPort is refused.
    SigSecond,
    /// The `$C501` branch is removed: a bad first signature is accepted.
    SigSkip,
    /// The `$60-$9F` restore loop is removed.
    ZpNoRestore,
    /// `adc #3` becomes `adc #2`: the dispatcher enters one byte early.
    EntryDecoy,
    /// `ldx #$50` becomes `ldx #$60`: the boot-block X is wrong.
    HandoffX60,
}

pub const BB_MUTATIONS: [BbMut; 16] = [
    BbMut::UnitZero,
    BbMut::UnitNine,
    BbMut::NoSmartMap,
    BbMut::CacheBypass,
    BbMut::PostFirst,
    BbMut::Cmd0B,
    BbMut::Ctl1D,
    BbMut::InjectBinary,
    BbMut::A2AsConsole,
    BbMut::TrailingADefer,
    BbMut::SigFirst,
    BbMut::SigSecond,
    BbMut::SigSkip,
    BbMut::ZpNoRestore,
    BbMut::EntryDecoy,
    BbMut::HandoffX60,
];

impl BbMut {
    pub fn tag(self) -> &'static str {
        match self {
            BbMut::Clean => "clean",
            BbMut::UnitZero => "unit-zero",
            BbMut::UnitNine => "unit-nine",
            BbMut::NoSmartMap => "nosmart-map",
            BbMut::CacheBypass => "cache-bypass",
            BbMut::PostFirst => "post-first",
            BbMut::Cmd0B => "cmd-0b",
            BbMut::Ctl1D => "ctl-1d",
            BbMut::InjectBinary => "inject-binary",
            BbMut::A2AsConsole => "a2-as-console",
            BbMut::TrailingADefer => "trailing-a-defer",
            BbMut::SigFirst => "sig-first",
            BbMut::SigSecond => "sig-second",
            BbMut::SigSkip => "sig-skip",
            BbMut::ZpNoRestore => "zp-no-restore",
            BbMut::EntryDecoy => "entry-decoy",
            BbMut::HandoffX60 => "handoff-x60",
        }
    }
    fn index(self) -> usize {
        match self {
            BbMut::Clean => 0,
            BbMut::UnitZero => 1,
            BbMut::UnitNine => 2,
            BbMut::NoSmartMap => 3,
            BbMut::CacheBypass => 4,
            BbMut::PostFirst => 5,
            BbMut::Cmd0B => 6,
            BbMut::Ctl1D => 7,
            BbMut::InjectBinary => 8,
            BbMut::A2AsConsole => 9,
            BbMut::TrailingADefer => 10,
            BbMut::SigFirst => 11,
            BbMut::SigSecond => 12,
            BbMut::SigSkip => 13,
            BbMut::ZpNoRestore => 14,
            BbMut::EntryDecoy => 15,
            BbMut::HandoffX60 => 16,
        }
    }
    /// (resident offset, pinned bytes, replacement) for the guest harness.
    fn guest_patch(self) -> Option<(usize, [u8; 2], [u8; 2])> {
        match self {
            BbMut::SigFirst => Some((BB_SP_CALL_OFF + 22, [0x20, 0xD0], [0x21, 0xD0])),
            BbMut::SigSecond => Some((BB_SP_CALL_OFF + 28, [0xC9, 0x03], [0xC9, 0x04])),
            BbMut::SigSkip => Some((BB_SP_CALL_OFF + 23, [0xD0, 0x23], [0xEA, 0xEA])),
            BbMut::ZpNoRestore => Some((BB_SP_CALL_OFF + 70, [0x95, 0x60], [0xEA, 0xEA])),
            BbMut::EntryDecoy => Some((BB_SP_CALL_OFF + 36, [0x69, 0x03], [0x69, 0x02])),
            BbMut::HandoffX60 => Some((BB_GO_BOOT_OFF + 11, [0xA2, 0x50], [0xA2, 0x60])),
            _ => None,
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

fn check_sha(what: &str, bytes: &[u8], want: &str) -> Result<(), String> {
    let got = crate::sha256::sha256_hex(bytes);
    if got != want {
        return Err(format!(
            "{what} sha256 {got} does not match the A2-1301 pin {want}; \
             update the pin and the extraction together"
        ));
    }
    Ok(())
}

/// Extract one function verbatim (brace-matched) from the pinned source.
fn extract_func(src: &str, sig: &str, anchors: &[&str], what: &str) -> Result<String, String> {
    if src.matches(sig).count() != 1 {
        return Err(format!("{what}: {sig:?} not unique"));
    }
    let start = src.find(sig).unwrap();
    let brace = start + src[start..].find('{').ok_or(format!("{what}: no body"))?;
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
    let end = end.ok_or(format!("{what}: unbalanced braces"))?;
    let text = src[start..end].to_string();
    for a in anchors {
        let hits = text.matches(a).count();
        if hits != 1 {
            return Err(format!("{what} anchor {a:?}: {hits} hits"));
        }
    }
    Ok(text)
}

/// Extract the `case BC_BOOT:` body (label through its `break;`).
fn extract_boot_case(src: &str) -> Result<String, String> {
    let start = src
        .find("case BC_BOOT:                       /* A2-1301")
        .ok_or("bench.c: no BC_BOOT case")?;
    let nl = src[start..].find('\n').ok_or("bench.c: no BC_BOOT label end")?;
    let body_start = start + nl + 1;
    let default = src[body_start..]
        .find("    default:")
        .ok_or("bench.c: no default after BC_BOOT")?
        + body_start;
    let body = src[body_start..default].trim_end().to_string();
    for a in [
        "if (len != 1 || b[0] < 1 || b[0] > 8) {",
        "e = sp_boot_unit(b[0]);",
        "e == 0xFF ? BE_NOSMART : BE_SPFAIL",
        "post = 3;",
        "answer(tr, BR_ACK, seq, 1);",
    ] {
        if body.matches(a).count() != 1 {
            return Err(format!("bench.c BC_BOOT anchor {a:?}: {} hits", body.matches(a).count()));
        }
    }
    if !body.trim_end().ends_with("break;") {
        return Err("bench.c BC_BOOT body does not end in break;".into());
    }
    Ok(body)
}

/// Extract the `handle()` cache prefix (check through `last_ok = 1;`).
fn extract_cache(src: &str) -> Result<String, String> {
    let sig = "if (have_last[tr] && last_seq[tr] == seq && last_type[tr] == type && last_crc[tr] == crc) {";
    let start = src.find(sig).ok_or("bench.c: no cache check")?;
    let end_needle = "last_ok = 1;";
    let end = src[start..]
        .find(end_needle)
        .ok_or("bench.c: no cache tail")?
        + start
        + end_needle.len();
    Ok(src[start..end].to_string())
}

const BB_HARNESS: &str = include_str!("a2bench_boot/harness.c");

fn build_harness(mode: BbMut) -> Result<PathBuf, String> {
    let tree = bb_tree()?;
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!(
        "a2-ephyra-bb-{}-{}",
        std::process::id(),
        mode.tag()
    )));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let read = |rel: &str| -> Result<String, String> {
        let p = tree.join(rel);
        std::fs::read_to_string(&p).map_err(|e| format!("read {}: {e}", p.display()))
    };
    let header = read("os/maux/a2pxe/a2bench.h")?;
    let bench = read("os/maux/a2pxe/bench.c")?;
    let crt = read("os/maux/a2pxe/bench_crt.S")?;
    check_sha("a2bench.h", header.as_bytes(), BB_A2BENCH_H_SHA256)?;
    check_sha("bench.c", bench.as_bytes(), BB_BENCH_C_SHA256)?;
    check_sha("bench_crt.S", crt.as_bytes(), BB_BENCH_CRT_S_SHA256)?;

    let mut pinned = String::new();
    pinned.push_str(&extract_func(&bench, "static u8 lower(u8 c)", &[], "lower")?);
    pinned.push_str("\n\n");
    pinned.push_str(&extract_func(&bench, "static u8 has_a2(const u8 *p, u16 n)", &["if (p[i - 1] == 'A' && p[i] == '2')"], "has_a2")?);
    pinned.push_str("\n\n");
    pinned.push_str(&extract_func(
        &bench,
        "static u8 con_cmd(void)",
        &["return 1;                       /* help */"],
        "con_cmd",
    )?);
    pinned.push_str("\n\n");
    pinned.push_str(&extract_func(
        &bench,
        "static void con_status(void)",
        &["soutc(udp_up ? '1' : '0');"],
        "con_status",
    )?);
    pinned.push_str("\n\n");
    pinned.push_str(&extract_func(
        &bench,
        "static void con_byte(u8 c)",
        &["if (c >= 0x20 && c < 0x7F) {        /* printable: part of the line */"],
        "con_byte",
    )?);
    pinned.push_str("\n\n");
    pinned.push_str(&extract_func(
        &bench,
        "static void con_exec(void)",
        &["else if ((e = sp_boot_unit((u8)v)) != 0) {"],
        "con_exec",
    )?);
    pinned.push_str("\n\n");
    pinned.push_str(&extract_func(
        &bench,
        "static void ssc_init(void)",
        &["SSC_COMMAND = 0x01;"],
        "ssc_init",
    )?);
    pinned.push_str("\n\n");
    pinned.push_str(&extract_func(
        &bench,
        "static u8 sp_boot_unit(u8 unit)",
        &["sp_list[4] = sp_list[5] = sp_list[6] = 0;   /* block 0 */"],
        "sp_boot_unit",
    )?);
    pinned.push_str("\n\n");
    pinned.push_str(&extract_func(
        &bench,
        "static void err(u8 tr, u16 seq, u8 code, const char *text)",
        &["while (*text && n < 40)"],
        "err",
    )?);
    pinned.push('\n');

    let mut harness = BB_HARNESS.to_string();
    let cache = extract_cache(&bench)?;
    let boot_body = extract_boot_case(&bench)?;
    let cache_ph = "    {\n        /* pinned.inc: <cache> (bench.c handle() first four statements) */\n    }";
    if harness.matches(cache_ph).count() != 1 {
        return Err("harness cache placeholder not unique".into());
    }
    harness = harness.replace(cache_ph, &cache);
    let boot_ph = "        do {\n            /* pinned.inc: <boot_case> (bench.c case BC_BOOT) */\n        } while (0);";
    if harness.matches(boot_ph).count() != 1 {
        return Err("harness boot placeholder not unique".into());
    }
    harness = harness.replace(boot_ph, &format!("        do {{\n{boot_body}\n        }} while (0);"));

    // Anchor-check the pristine extraction/transcription, then mutate the
    // copy: a mutation may legitimately change an anchor's bytes later.
    let combined_clean = format!("{harness}\n{pinned}");
    for (file, a) in BB_ANCHORS {
        let src = match file {
            "os/maux/a2pxe/bench.c" => &bench,
            _ => &crt,
        };
        if src.matches(a).count() != 1 || combined_clean.matches(a).count() != 1 {
            return Err(format!(
                "anchor {a:?}: source {} hits, harness {} hits",
                src.matches(a).count(),
                combined_clean.matches(a).count()
            ));
        }
    }

    let mut harness_out = harness;
    let mut pinned_out = pinned;
    match mode {
        BbMut::Clean => {}
        BbMut::UnitZero => {
            harness_out = patch(&harness_out, "b[0] < 1 || b[0] > 8", "b[0] < 0 || b[0] > 8", "UnitZero")?;
        }
        BbMut::UnitNine => {
            harness_out = patch(&harness_out, "b[0] < 1 || b[0] > 8", "b[0] < 1 || b[0] > 9", "UnitNine")?;
        }
        BbMut::NoSmartMap => {
            harness_out = patch(
                &harness_out,
                "e == 0xFF ? BE_NOSMART : BE_SPFAIL",
                "e == 0xFF ? BE_SPFAIL : BE_SPFAIL",
                "NoSmartMap",
            )?;
        }
        BbMut::CacheBypass => {
            harness_out = patch(
                &harness_out,
                "if (have_last[tr] && last_seq[tr] == seq && last_type[tr] == type && last_crc[tr] == crc) {",
                "if (0) {",
                "CacheBypass",
            )?;
        }
        BbMut::PostFirst => {
            harness_out = patch(
                &harness_out,
                "    send_answer(TR_SSC, 0, 0);\n    do_post();",
                "    do_post();\n    send_answer(TR_SSC, 0, 0);",
                "PostFirst",
            )?;
        }
        BbMut::Cmd0B => {
            pinned_out = patch(&pinned_out, "SSC_COMMAND = 0x01;", "SSC_COMMAND = 0x0B;", "Cmd0B")?;
        }
        BbMut::Ctl1D => {
            pinned_out = patch(&pinned_out, "SSC_CONTROL = 0x1E;", "SSC_CONTROL = 0x1D;", "Ctl1D")?;
        }
        BbMut::InjectBinary => {
            pinned_out = patch(
                &pinned_out,
                "if (c >= 0x20 && c < 0x7F) {        /* printable: part of the line */",
                "if (c < 0x7F) {                   /* InjectBinary mutation */",
                "InjectBinary",
            )?;
        }
        BbMut::A2AsConsole => {
            harness_out = patch(
                &harness_out,
                "if (sfill && (has_a2(sbuf, sfill) || sbuf[0] == 'A')) {",
                "if (sfill && 0) {",
                "A2AsConsole",
            )?;
        }
        BbMut::TrailingADefer => {
            harness_out = patch(
                &harness_out,
                "if (sfill && (has_a2(sbuf, sfill) || sbuf[0] == 'A')) {",
                "if (sfill && (has_a2(sbuf, sfill))) {",
                "TrailingADefer",
            )?;
        }
        _ => {}
    }

    // The anchors were checked against harness+extraction; on disk the
    // harness keeps the extraction in `pinned.inc` (included above).
    std::fs::write(dir.join("harness.c"), &harness_out).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("pinned.inc"), &pinned_out).map_err(|e| e.to_string())?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("bb_driver");
    let st = Command::new(&gcc)
        .args([
            "-std=c99",
            "-O1",
            "-Wall",
            "-Wextra",
            "-Wno-unused-parameter",
            "-Wno-unused-function",
            "-Wno-unused-but-set-variable",
            "-no-pie",
        ])
        .arg("-I")
        .arg(&dir)
        .arg(dir.join("harness.c"))
        .arg("-o")
        .arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!(
            "gcc a2bench_boot ({}) failed: {}",
            mode.tag(),
            String::from_utf8_lossy(&st.stderr)
        ));
    }
    Ok(exe)
}

fn exe(mode: BbMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; 17] = [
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
    S[mode.index()].get_or_init(|| build_harness(mode)).as_ref().map_err(|e| e.clone())
}

// ---- console model (mirrors the extracted con_byte/con_cmd) ---------------

const CN_MAX: usize = 16;

#[derive(Default)]
struct ConModel {
    cline: Vec<u8>,
    cn: usize,
}

impl ConModel {
    fn lower(c: u8) -> u8 {
        if c.is_ascii_uppercase() {
            c + 32
        } else {
            c
        }
    }
    fn cmd(&self) -> u8 {
        let n = self.cn;
        if n == 0 {
            return 0;
        }
        let a = Self::lower(self.cline[0]);
        let z = Self::lower(self.cline[n - 1]);
        if a == b'h' && z == b'p' && n == 4 {
            1
        } else if a == b's' && z == b's' && n == 6 {
            2
        } else if a == b'i' && z == b'o' && n == 4 {
            2
        } else if a == b'r' && z == b't' && n == 6 {
            3
        } else if a == b'b' && (n == 4 || z.is_ascii_digit()) {
            4
        } else {
            0
        }
    }
    fn status_line(out: &mut Vec<u8>) {
        let s = b"st u0 s1 b5\r\n";
        out.extend_from_slice(s);
    }
    fn byte(&mut self, c: u8, out: &mut Vec<u8>, hand: &mut Option<String>, calls: &mut u32) {
        if c == b'\r' || c == b'\n' {
            if self.cn == 0 {
                return;
            }
            out.extend_from_slice(b"\r\n");
            match self.cmd() {
                1 => out.extend_from_slice(b"help status info boot N reboot\r\n"),
                2 => Self::status_line(out),
                3 => {
                    out.extend_from_slice(b"reboot\r\n");
                    *hand = Some("slot:5".into());
                }
                4 => {
                    let mut v: u16 = 0;
                    let mut ok = true;
                    for i in 4..self.cn {
                        let c = self.cline[i];
                        if c == b' ' {
                            continue;
                        }
                        if !c.is_ascii_digit() {
                            ok = false;
                            break;
                        }
                        v = v * 10 + (c - b'0') as u16;
                        if v > 300 {
                            ok = false;
                            break;
                        }
                    }
                    if !ok || v < 1 || v > 8 {
                        out.extend_from_slice(b"err: unit 1-8\r\n");
                    } else {
                        *calls += 1;
                        out.extend_from_slice(format!("boot {v}\r\n").as_bytes());
                        *hand = Some("boot:5".into());
                    }
                }
                _ => out.extend_from_slice(b"err: unknown (help)\r\n"),
            }
            self.cn = 0;
            return;
        }
        if (0x20..0x7F).contains(&c) {
            if self.cn < CN_MAX {
                if self.cn < self.cline.len() {
                    self.cline[self.cn] = c;
                } else {
                    self.cline.push(c);
                }
                self.cn += 1;
            }
            return;
        }
        self.cn = 0;
    }
}

// ---- host model ------------------------------------------------------------

const BURST_HEX: [&str; 15] = [
    "68656C700D",
    "7374617475730D",
    "696E666F0D",
    "626F6F7420320D",
    "626F6F7420390D",
    "7265626F6F740D",
    "6A756E6B0D",
    "4132",
    "41320068656C700D",
    "0068656C700D",
    "41",
    "32",
    "68656C700D",
    "0D",
    "626F6F742000320D",
];

const LINE_HEX: [&str; 9] = [
    "68656C70",
    "737461747573",
    "696E666F",
    "7265626F6F74",
    "626F6F74",
    "626F6F742032",
    "78797A",
    "424F4F542033",
    "626F6F742030",
];

fn host_input_lines(case: &BbCase) -> Vec<String> {
    let mut v = Vec::new();
    for i in &case.inputs {
        match i.kind {
            0 => v.push(format!("B {} {} {} {}", i.a, i.b, i.c, i.d)),
            1 => v.push(format!("C {} {}", BURST_HEX[i.a as usize], i.b)),
            2 => v.push(format!("Y {}", LINE_HEX[i.a as usize])),
            3 => v.push("S".into()),
            _ => {}
        }
    }
    v
}

fn hexs(bytes: &[u8]) -> String {
    if bytes.is_empty() {
        "-".to_string()
    } else {
        bytes.iter().map(|b| format!("{b:02X}")).collect()
    }
}

fn has_a2(b: &[u8]) -> bool {
    (1..b.len()).any(|i| b[i - 1] == b'A' && b[i] == b'2')
}

fn model_boot(input: &BbInput) -> String {
    let unit = input.a;
    let sig = input.b;
    let read = input.c;
    let repeat = input.d;
    let mut have_last = false;
    let mut last = (0u16, 0u8, 0u16);
    let mut reps = 0u32;
    let mut cmds = 0u32;
    let mut calls = 0u32;
    let mut errs = 0u32;
    let mut ack: Option<(u8, Vec<u8>)> = None;
    let mut post = 0u8;
    let mut hand: Option<String> = None;
    let mut event = 0i32;
    let mut ack_at = 0i32;
    let mut post_at = 0i32;
    let mut list = vec![0u8; 7];
    let mut sperr = 0u8;

    let seq: u16 = 0x0102;
    let ty: u8 = 0x30;
    let nreq = if repeat == 0 { 1 } else { 2 };
    for r in 0..nreq {
        let crc: u16 = if r == 1 && repeat == 2 { 0x00AC } else { 0x00AB };
        if have_last && last.0 == seq && last.1 == ty && last.2 == crc {
            reps += 1;
        } else {
            cmds += 1;
            if unit < 1 || unit > 8 {
                errs += 1;
                ack = Some((0x3F, err_body(3, "unit 1-8")));
            } else {
                list = vec![3, unit, 0x00, 0x08, 0, 0, 0];
                calls += 1;
                sperr = if sig != 0 {
                    0xFF
                } else if read == 1 {
                    0x90
                } else {
                    0x00
                };
                if sperr != 0 {
                    errs += 1;
                    let (code, text) = if sperr == 0xFF {
                        (6, "no SmartPort in slot 5")
                    } else {
                        (7, "read failed")
                    };
                    ack = Some((0x3F, err_body(code, text)));
                } else {
                    post = 3;
                    ack = Some((0x27, vec![unit]));
                    hand = Some("boot:5".into());
                }
            }
            have_last = true;
            last = (seq, ty, crc);
        }
        event += 1;
        ack_at = event;
        if post != 0 {
            event += 1;
            post_at = event;
        }
    }
    let order = if post != 0 {
        if ack_at < post_at { "1" } else { "0" }
    } else {
        "-1"
    };
    let ack_s = match &ack {
        Some((t, b)) => format!("{t:02X}:{}", hexs(b)),
        None => "-".to_string(),
    };
    format!(
        "R calls={calls} reps={reps} cmds={cmds} errs={errs} ack={ack_s} hand={} order={order} list={} sperr={sperr:02X}",
        hand.as_deref().unwrap_or("-"),
        hexs(&list)
    )
}

fn err_body(code: u8, text: &str) -> Vec<u8> {
    let mut v = vec![code];
    for b in text.bytes().take(39) {
        v.push(b);
    }
    v
}

fn model_host_lines(case: &BbCase) -> Vec<String> {
    let mut out = Vec::new();
    let mut con = ConModel::default();
    let mut sbuf: Vec<u8> = Vec::new();
    for i in &case.inputs {
        match i.kind {
            0 => {
                // reset_scenario(): a request resets the console line and sfill
                con = ConModel::default();
                sbuf.clear();
                out.push(model_boot(i));
            }
            1 => {
                let bytes = hex_decode(BURST_HEX[i.a as usize]);
                if i.b == 1 {
                    sbuf.clear();
                }
                sbuf.extend_from_slice(&bytes);
                let mut c_out: Vec<u8> = Vec::new();
                let mut hand: Option<String> = None;
                let is_console = !(sbuf.first() == Some(&b'A') || has_a2(&sbuf));
                if is_console {
                    for &b in &sbuf {
                        con.byte(b, &mut c_out, &mut hand, &mut 0);
                    }
                    sbuf.clear();
                }
                out.push(format!(
                    "R feed={} out={} hand={}",
                    if is_console { "c" } else { "f" },
                    hexs(&c_out),
                    hand.as_deref().unwrap_or("-")
                ));
            }
            2 => {
                let bytes = hex_decode(LINE_HEX[i.a as usize]);
                con.cn = bytes.len().min(CN_MAX);
                con.cline.resize(con.cn, 0);
                con.cline.copy_from_slice(&bytes[..con.cn]);
                out.push(format!("R cmd={}", con.cmd()));
            }
            3 => out.push("R regs cmd=01 ctl=1E st=00".into()),
            _ => {}
        }
    }
    out
}

fn hex_decode(s: &str) -> Vec<u8> {
    let mut v = Vec::new();
    let b = s.as_bytes();
    let mut i = 0;
    while i + 1 < b.len() {
        let hi = (b[i] as char).to_digit(16).unwrap_or(0) as u8;
        let lo = (b[i + 1] as char).to_digit(16).unwrap_or(0) as u8;
        v.push((hi << 4) | lo);
        i += 2;
    }
    v
}

// ---- guest harness ---------------------------------------------------------

fn guest_stub(unit: u8, seed: u8) -> Vec<u8> {
    let mut v: Vec<u8> = vec![0xA2, 0x00]; // ldx #0
    v.extend([0x8A, 0x18, 0x69, seed]); // txa; clc; adc #seed
    v.extend([0x95, 0x60, 0xE8, 0xE0, 0x40, 0xD0, 0xF5]); // sta $60,x; inx; cpx #$40; bne
    v.extend([0xA9, unit]); // lda #unit
    v.extend([0x20, 0xE4, 0xA4]); // jsr sp_boot_unit
    v.extend([0x8D, 0x05, 0x07]); // sta $0705
    v.extend([0xAD, 0x05, 0x07]); // lda sp_err
    v.extend([0xD0, 0x0B]); // bne halt
    v.extend([0xA9, 0x01, 0x8D, 0x06, 0x07]); // lda #1; sta $0706
    v.extend([0x20, 0xD8, 0x81]); // jsr go_boot
    v.extend([0x4C, 0x80, 0x03]); // jmp halt
    v.extend([0x4C, 0x80, 0x03]); // halt: jmp halt
    v
}

fn guest_card(sig: u8, read: u8) -> Vec<u8> {
    let mut card = vec![0u8; 0x300];
    match sig {
        0 => {
            card[0x01] = 0x20;
            card[0x05] = 0x03;
        }
        1 => {
            card[0x01] = 0x00;
            card[0x05] = 0x03;
        }
        2 => {
            card[0x01] = 0x20;
            card[0x05] = 0x00;
        }
        _ => {}
    }
    card[0x0C] = 0x60; // the wrong-entry decoy at $C50C
    card[0xFF] = 0x0A; // entry = $C500 + $0A + 3 = $C50D
    if read == 1 {
        // the read fails: still consume the inline call and return to ra+4
        let handler: &[u8] = &[
            0x68, 0x85, 0x20, // pla; sta $20
            0x68, 0x85, 0x21, // pla; sta $21
            0xA5, 0x21, 0x48, // lda $21; pha (return hi)
            0xA5, 0x20, 0x18, 0x69, 0x03, 0x48, // lda $20; clc; adc #3; pha (RTS +1)
            0xA2, 0x00, 0xA9, 0xAA, // ldx #0; lda #$AA
            0x95, 0x60, 0xE8, 0xE0, 0x40, 0xD0, 0xF9, // trash $60-$9F
            0xA9, 0x90, 0x38, 0x60, // lda #$90; sec; rts
        ];
        card[0x0D..0x0D + handler.len()].copy_from_slice(handler);
    } else {
        let handler: &[u8] = &[
            0x68, 0x85, 0x20, // pla; sta $20
            0x68, 0x85, 0x21, // pla; sta $21
            // JSR pushes A+2: the list pointer is at ra+2/ra+3
            0xA0, 0x02, // ldy #2
            0xB1, 0x20, // lda ($20),y: the list pointer lo
            0x85, 0x26, // sta $26
            0xC8, // iny
            0xB1, 0x20, // lda ($20),y: the list pointer hi
            0x85, 0x27, // sta $27
            0xA0, 0x00, // ldy #0
            0xB1, 0x26, 0x99, 0x30, 0x07, // lda ($26),y; sta $0730,y
            0xC8, 0xC0, 0x07, 0xD0, 0xF6, // iny; cpy #7; bne
            0xA9, 0x00, 0x85, 0x22, // lda #0; sta $22
            0xA9, 0xC6, 0x85, 0x23, // lda #$C6; sta $23
            0xA9, 0x00, 0x85, 0x24, // lda #0; sta $24
            0xA9, 0x08, 0x85, 0x25, // lda #8; sta $25
            0xA0, 0x00, // ldy #0
            0xB1, 0x22, 0x91, 0x24, 0xC8, 0xD0, 0xF9, // copy 256 bytes
            0xE6, 0x23, 0xE6, 0x25, // inc $23; inc $25
            0xA0, 0x00, // ldy #0
            0xB1, 0x22, 0x91, 0x24, 0xC8, 0xD0, 0xF9, // copy 256 bytes
            0xA2, 0x00, 0xA9, 0xAA, // ldx #0; lda #$AA
            0x95, 0x60, 0xE8, 0xE0, 0x40, 0xD0, 0xF9, // trash $60-$9F
            0xA5, 0x21, 0x48, // lda $21; pha
            0xA5, 0x20, 0x18, 0x69, 0x03, 0x48, // lda $20; clc; adc #3; pha (RTS +1)
            0xA9, 0x00, 0x18, 0x60, // lda #0; clc; rts
        ];
        card[0x0D..0x0D + handler.len()].copy_from_slice(handler);
    }
    let payload: &[u8] = &[
        0xEA, // $0800 pad
        0x8E, 0x11, 0x07, // stx $0711
        0xAD, 0x2B, 0x00, 0x8D, 0x12, 0x07, // lda $2B; sta $0712
        0xAD, 0x43, 0x00, 0x8D, 0x13, 0x07, // lda $43; sta $0713
        0xA9, 0xA5, 0x8D, 0x14, 0x07, // lda #$A5; sta $0714
        0x4C, 0x80, 0x03, // jmp halt
    ];
    card[0x100..0x100 + payload.len()].copy_from_slice(payload);
    card
}

fn res_copy(mode: BbMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; 17] = [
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
        .get_or_init(|| {
            let tree = bb_tree()?;
            let build = bb_build_dir(&tree)?;
            let mut res = std::fs::read(build.join("a2bench.res"))
                .map_err(|e| format!("read a2bench.res: {e}"))?;
            check_sha("a2bench.res", &res, BB_RES_SHA256)?;
            if let Some((off, expect, repl)) = mode.guest_patch() {
                if res.len() < off + 2 || res[off..off + 2] != expect {
                    return Err(format!(
                        "{} patch site ${:04X} moved (want {:02X}{:02X})",
                        mode.tag(),
                        0x8000 + off,
                        expect[0],
                        expect[1]
                    ));
                }
                res[off..off + 2].copy_from_slice(&repl);
            }
            let dir = crate::tmp::track_path(std::env::temp_dir().join(format!(
                "a2-ephyra-bbres-{}-{}",
                std::process::id(),
                mode.tag()
            )));
            std::fs::create_dir_all(&dir).map_err(|e| e.to_string())?;
            let p = dir.join("a2bench.res");
            std::fs::write(&p, &res).map_err(|e| e.to_string())?;
            Ok(p)
        })
        .as_ref()
        .map_err(|e| e.clone())
}

fn guest_run(input: &BbInput, mode: BbMut) -> Result<String, String> {
    let res = res_copy(mode)?;
    static SEQ: AtomicU64 = AtomicU64::new(0);
    let n = SEQ.fetch_add(1, Ordering::Relaxed);
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-bbr-{}-{n}", std::process::id())));
    std::fs::create_dir_all(&dir).map_err(|e| e.to_string())?;
    let stub = dir.join("stub.bin");
    let card = dir.join("card.bin");
    let rts = dir.join("rts.bin");
    std::fs::write(&stub, guest_stub(input.a, input.d)).map_err(|e| e.to_string())?;
    std::fs::write(&card, guest_card(input.b, input.c)).map_err(|e| e.to_string())?;
    std::fs::write(&rts, [0x60u8]).map_err(|e| e.to_string())?;
    let mut cmd = Command::new(a2emu65_bin());
    cmd.args([
        "--load",
        &format!("main:0x8000:{}", res.display()),
        "--load",
        &format!("main:0x0300:{}", stub.display()),
        "--load",
        &format!("main:0xC500:{}", card.display()),
        "--load",
        &format!("rom:0xFB2F:{}", rts.display()),
        "--load",
        &format!("rom:0xFC58:{}", rts.display()),
        "--pc",
        "0x0300",
        "--halt-pc",
        "0x0380",
        "--max-cycles",
        "400000",
        "--dump",
        "main:0x0060:64",
        "--dump",
        "main:0x0700:64",
        "--dump",
        "main:0x0800:24",
        "--dump",
        "main:0xB40F:9",
    ]);
    let out = run_child(&mut cmd, "a2bench_boot");
    let _ = std::fs::remove_dir_all(&dir);
    let out = out?;
    let st = out
        .lines()
        .find(|l| l.starts_with("HALT="))
        .ok_or_else(|| "a2emu65: no HALT status line".to_string())?;
    let f = |k: &str| -> Result<u32, String> {
        st.split_whitespace()
            .find_map(|t| t.strip_prefix(k))
            .and_then(|v| u32::from_str_radix(v.trim_start_matches('$'), 16).ok())
            .ok_or_else(|| format!("a2emu65 status field {k} missing: {st}"))
    };
    let pc = f("PC=")? as u16;
    let a = f("A=")? as u8;
    let x = f("X=")? as u8;
    let dump = |head: &str| -> Result<Vec<u8>, String> {
        for line in out.lines() {
            if let Some((h, tail)) = line.split_once(": ") {
                if h == head {
                    let bytes: Option<Vec<u8>> = tail
                        .split_whitespace()
                        .map(|t| u8::from_str_radix(t, 16).ok())
                        .collect();
                    return bytes.ok_or_else(|| format!("bad dump {head}: {tail}"));
                }
            }
        }
        Err(format!("a2emu65: no dump {head}"))
    };
    let zp = dump("main:$0060")?;
    let rec = dump("main:$0700")?;
    let blk = dump("main:$0800")?;
    let list = dump("main:$B40F")?;
    Ok(format!(
        "G pc={pc:04X} a={a:02X} x={x:02X} zp={} rec={} blk={} list={}",
        hexs(&zp),
        hexs(&rec),
        hexs(&blk),
        hexs(&list)
    ))
}

fn model_guest(input: &BbInput) -> String {
    let unit = input.a;
    let sig = input.b;
    let read = input.c;
    let seed = input.d;
    let sig_ok = sig == 0;
    let ok = sig_ok && read == 0;
    let sperr: u8 = if !sig_ok {
        0xFF
    } else if read == 1 {
        0x90
    } else {
        0x00
    };
    let (a, x) = if ok { (0xA5u8, 0x50u8) } else { (sperr, 0x40u8) };
    let zp: Vec<u8> = (0..64).map(|i| seed.wrapping_add(i as u8)).collect();
    let mut rec = vec![0u8; 64];
    rec[5] = sperr;
    rec[6] = if ok { 1 } else { 0 };
    if ok {
        rec[0x11] = 0x50;
        rec[0x12] = 0x50;
        rec[0x13] = 0x50;
        rec[0x14] = 0xA5;
    }
    if sig_ok && read == 0 {
        rec[0x30..0x37].copy_from_slice(&[3, unit, 0, 8, 0, 0, 0]);
    }
    let blk: Vec<u8> = if ok {
        vec![
            0xEA, 0x8E, 0x11, 0x07, 0xAD, 0x2B, 0x00, 0x8D, 0x12, 0x07, 0xAD, 0x43, 0x00, 0x8D, 0x13, 0x07,
            0xA9, 0xA5, 0x8D, 0x14, 0x07, 0x4C, 0x80, 0x03,
        ]
    } else {
        vec![0u8; 24]
    };
    let list = vec![1, sperr, 3, unit, 0, 8, 0, 0, 0];
    format!(
        "G pc=0380 a={a:02X} x={x:02X} zp={} rec={} blk={} list={}",
        hexs(&zp),
        hexs(&rec),
        hexs(&blk),
        hexs(&list)
    )
}

// ---- run --------------------------------------------------------------------

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct BbRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn fnv(bytes: &[u8]) -> u32 {
    let mut h: u32 = 0x811c9dc5;
    for &b in bytes {
        h ^= b as u32;
        h = h.wrapping_mul(0x01000193);
    }
    h
}

fn run_host_lines(case: &BbCase, mode: BbMut) -> Result<Vec<String>, String> {
    let e = exe(mode)?;
    let lines = host_input_lines(case);
    let tmp = TempCase::new("a2bb")?;
    let inp = tmp.write("in", lines.join("\n").as_bytes())?;
    let fin = std::fs::File::open(&inp).map_err(|e| e.to_string())?;
    let out = Command::new(e)
        .stdin(Stdio::from(fin))
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .output()
        .map_err(|e| format!("spawn bb_driver: {e}"))?;
    if !out.status.success() {
        return Err(format!(
            "bb_driver failed: {}",
            String::from_utf8_lossy(&out.stderr)
        ));
    }
    Ok(String::from_utf8_lossy(&out.stdout)
        .lines()
        .filter(|l| l.starts_with("R "))
        .map(|l| l.to_string())
        .collect())
}

pub fn run_bb(case: &BbCase, mode: BbMut) -> Result<BbRun, String> {
    if !pins_ok() {
        return Ok(BbRun {
            passed: false,
            failure_signature: Some("abb:pin".into()),
            transcript_sha: String::new(),
        });
    }
    let expected = model_host_lines(case);
    let actual = run_host_lines(case, mode)?;
    let mut failure: Option<&'static str> = None;
    let mut hi = 0usize;
    for i in &case.inputs {
        if i.kind <= 3 {
            let e = expected.get(hi).cloned().unwrap_or_default();
            let a = actual.get(hi).cloned().unwrap_or_default();
            if e != a {
                if std::env::var_os("A2_BB_DEBUG").is_some() {
                    eprintln!("BB HOST MISMATCH kind {}: expected {e:?} actual {a:?}", i.kind);
                }
                failure = Some(match i.kind {
                    0 => "abb:boot",
                    1 => "abb:console",
                    2 => "abb:line",
                    _ => "abb:ssc",
                });
                if failure.is_some() {
                    break;
                }
            }
            hi += 1;
        }
    }
    let mut transcript: Vec<String> = actual.clone();
    if failure.is_none() {
        for i in &case.inputs {
            if i.kind == 4 {
                let a = guest_run(i, mode)?;
                transcript.push(a.clone());
                let e = model_guest(i);
                if a != e {
                    if std::env::var_os("A2_BB_DEBUG").is_some() {
                        eprintln!("BB GUEST MISMATCH: expected {e:?} actual {a:?}");
                    }
                    failure = Some("abb:guest");
                    break;
                }
            }
        }
    }
    let sha = format!("{:x}", fnv(transcript.join("\n").as_bytes()));
    Ok(BbRun {
        passed: failure.is_none(),
        failure_signature: failure.map(|s| s.to_string()),
        transcript_sha: sha,
    })
}

pub fn run_bb_clean(case: &BbCase, _mutate: bool) -> Result<BbRun, String> {
    run_bb(case, BbMut::Clean)
}

pub fn bb_witness_case() -> BbCase {
    let raw: [(u8, u8, u8, u8, u8); 11] = [
        (4, 2, 0, 0, 0x11), // guest: the good boot (kills Sig*, Zp, Entry, Handoff)
        (4, 1, 1, 0, 0x22), // guest: bad first signature (kills SigSkip)
        (4, 3, 0, 1, 0x33), // guest: card read error
        (0, 0, 0, 0, 0),    // unit 0 refused
        (0, 9, 0, 0, 0),    // unit 9 refused
        (0, 3, 3, 0, 0),    // no SmartPort -> BE_NOSMART
        (0, 3, 0, 0, 1),    // repeat from cache
        (0, 5, 0, 0, 0),    // a good boot and its ACK order
        (3, 0, 0, 0, 0),    // ssc_init $01/$1E
        (1, 14, 1, 0, 0),   // boot\x002 injection tripwire
        (1, 8, 1, 0, 0),    // "A2"+NUL burst: frame path
    ];
    let mut inputs: Vec<BbInput> = raw
        .iter()
        .map(|&(kind, a, b, c, d)| BbInput { kind, a, b, c, d })
        .collect();
    inputs.push(BbInput { kind: 2, a: 7, b: 0, c: 0, d: 0 }); // a Y line...
    inputs.push(BbInput { kind: 0, a: 2, b: 0, c: 0, d: 0 }); // ...then a request resets it
    inputs.push(BbInput { kind: 1, a: 1, b: 1, c: 0, d: 0 }); // the reset line executes

    inputs.push(BbInput { kind: 1, a: 10, b: 1, c: 0, d: 0 }); // lone 'A'
    inputs.push(BbInput { kind: 1, a: 11, b: 0, c: 0, d: 0 }); // '2'
    inputs.push(BbInput { kind: 1, a: 13, b: 0, c: 0, d: 0 }); // CR
    BbCase { inputs }
}

pub const BB_MAX: usize = BB_MAX_INPUTS;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn pins_hold() {
        let tree = bb_tree().expect("pinned tree resolves");
        let build = bb_build_dir(&tree).expect("a2bench.res resolves");
        for (name, ok) in bb_pins(&tree, &build) {
            assert!(ok, "pin {name} failed on {}", tree.display());
        }
    }

    #[test]
    fn clean_witness_passes() {
        let case = bb_witness_case();
        assert!(case.in_support());
        let r = run_bb(&case, BbMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = bb_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in BB_MUTATIONS {
            let r = run_bb(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            let sig = r.failure_signature.expect("signature");
            sigs.insert(sig);
        }
        assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
    }
}

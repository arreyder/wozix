//! ROCK Slice 69 `lsslot_hw_ids` (A2-1375, ROCK-77): the A2-1373 `/bin/lsslot`
//! read-only hardware identification invariants, differential against an
//! independent Rust reference model and the read-only `a2-1373` tree.
//!
//! Three contracts, one harness:
//!
//! * **A2CoGS, read-only:** the presence test is `cogs.drv`'s -- ID `$A2` at
//!   `+5`, VERSION at `+6`, STATUS at `+1`, eight samples, a VERSION that
//!   stays put, and a VERSION/STATUS that are not the floating-bus values.
//!   The probe may read only those three offsets of `$C080 + slot*16`, each
//!   with an absolute single-cycle `lda`: DATA (`+0`) is a FIFO whose read
//!   pops a byte and CONTROL (`+4`) is never touched -- the ROCK slice reads
//!   the rule from the production source text, because the register reads
//!   are inline `lda`s that only the linked image can execute.
//! * **A2Pico2, read-only:** a SmartPort ROM page whose CRC-16/CCITT-FALSE
//!   is `$B67E` (the bench A2retroNET-Link card) or one carrying an
//!   `A2Pico`/`A2retro` ASCII tag is the card; the softSP page is not, and
//!   a near miss is not. Only the card's own `$Cn00-$CnFF` page is read.
//! * **RamWorks Aux RAM:** the summary is `SYS_KSTAT` `banks_total` times
//!   64 KiB, never a `$C073` probe: 0 banks is "unknown", 1 is the stock
//!   aux, 2..63 is expanded, 64 (and up) is `RamWorks-compatible`.
//!
//! The harness host-compiles the pinned `lsslot_core.h` **verbatim** -- the
//! four functions under test are pure -- and the Rust side drives the real
//! functions over deterministic sample arrays and 256-byte ROM pages. The
//! aux *line* and the CoGS probe's bus discipline are production text, so
//! those two checks parse the copied `lsslot.c` and fail on any edit of the
//! emit order, the literals, the register list or the gating rules.
//! Mutations patch only the copied production text, never the model.
//!
//! Checks: `cogs` (the eight-sample decision), `page` (CRC/tag/softSP),
//! `aux` (kib/kind), `probe` (the 21 absolute `lda` `+1/+5/+6` arms, no
//! DATA/CONTROL, no stores, the 8x3 sample loop and the call gates),
//! `format` (the aux line's exact emit sequence), `pin` (source markers and
//! the five sha256 pins) and `replay` (two byte-identical runs).

use crate::case::LhiCase;
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::OnceLock;

/// The pinned A2-1373 `apps/maux/lsslot_core.h` sha256 (`a2-1373` @ `f976c57b`).
pub const LHI_CORE_SHA256: &str =
    "b4e2f270984bfb8ae0d315b4450e15fe1d2f905b4199b5074893d06cb73014f3";
/// The pinned A2-1373 `apps/maux/lsslot.c` sha256.
pub const LHI_LSSLOT_SHA256: &str =
    "83ae15261c1e52422b85d57d936586760cf5f01d1610178d031bcc628ddd2768";
/// The pinned A2-1373 `apps/maux/lsslot_host_test.c` sha256.
pub const LHI_HOSTTEST_SHA256: &str =
    "8867dc848aaf8599aaffba99b8abe6dcac1f61bf04985daba9a3433657bba236";
/// The pinned A2-1373 `scripts/check-lsslot-cogs-io.py` sha256.
pub const LHI_AUDIT_COGS_SHA256: &str =
    "cbcb838aea097278a0e5b03ada7fa64412967fb8cf76187db1b3cf3e491dda38";
/// The pinned A2-1373 `scripts/check-lsslot-rom.py` sha256.
pub const LHI_AUDIT_ROM_SHA256: &str =
    "f4de6824c4f2da4176198f268aa7709dfc13388c7d449dc16aa6ab7367af8b6f";

/// The A2CoGS register offsets and ID value.
pub const LHI_COGS_ID: u8 = 0xA2;
pub const LHI_COGS_STA: u8 = 1;
pub const LHI_COGS_VER: u8 = 6;
pub const LHI_COGS_ID_OFF: u8 = 5;
/// The bench A2Pico2 page's CRC-16/CCITT-FALSE.
pub const LHI_A2PICO2_CRC: u16 = 0xB67E;
/// One RamWorks bank is 64 KiB.
pub const LHI_AUX_BANK_KIB: u32 = 64;

/// The 21 registers the CoGS probe may read, in `cogs_rd`'s arm order:
/// `$C080 + 16 * slot + {1, 5, 6}` for slots 1..7.
pub fn lhi_cogs_addrs() -> Vec<u16> {
    let mut v = Vec::new();
    for slot in 1u16..=7 {
        for reg in [LHI_COGS_STA, LHI_COGS_ID_OFF, LHI_COGS_VER] {
            v.push(0xC080 + 16 * slot + reg as u16);
        }
    }
    v
}

/// The DATA FIFO addresses (`$C080 + 16 * slot`, slot 1..7).
pub fn lhi_cogs_data_addrs() -> Vec<u16> {
    (1u16..=7).map(|s| 0xC080 + 16 * s).collect()
}

/// The read-only A2-1373 revision markers: a stale tree must never pass.
const LHI_MARKERS: [(&str, &str); 12] = [
    ("apps/maux/lsslot_core.h", "static inline int lss_cogs_ok"),
    ("apps/maux/lsslot_core.h", "#define LSS_COGS_ID       0xA2"),
    ("apps/maux/lsslot_core.h", "static int lss_cogs_samples"),
    ("apps/maux/lsslot_core.h", "#define LSS_A2PICO2_CRC 0xB67Eu"),
    ("apps/maux/lsslot_core.h", "static int lss_a2pico2"),
    ("apps/maux/lsslot_core.h", "static inline int lss_softsp"),
    ("apps/maux/lsslot_core.h", "#define LSS_AUX_BANK_KIB 64u"),
    ("apps/maux/lsslot.c", "COGS_SLOT(9) COGS_SLOT(A) COGS_SLOT(B) COGS_SLOT(C)"),
    ("apps/maux/lsslot.c", "ks.banks_total == 1 ? \" bank, \" : \" banks, \""),
    ("apps/maux/lsslot.c", "if (internal || (type == LSS_SMARTPORT && !softsp))"),
    ("apps/maux/lsslot.c", "if (type == LSS_SMARTPORT && !softsp && !cogs)"),
    ("apps/maux/lsslot.c", "(read-only)\\n"),
];

/// Resolve the read-only A2-1373 tree (`$A2_LHI_TREE`, the sibling
/// `a2-1373` worktree, then this repo once merged).
pub fn lhi_tree() -> Result<PathBuf, String> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_LHI_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1373"));
    }
    cands.push(root);
    let mut tried = Vec::new();
    for p in cands {
        if lhi_markers_ok(&p) {
            return Ok(p);
        }
        tried.push(p.display().to_string());
    }
    Err(format!(
        "no pinned A2-1373 revision tree ({}); set A2_LHI_TREE (lsslot_core.h sha256 {})",
        tried.join(", "),
        LHI_CORE_SHA256
    ))
}

fn sha_of(p: &Path) -> Option<String> {
    std::fs::read(p)
        .ok()
        .map(|b| crate::sha256::sha256_hex(&b))
}

fn lhi_markers_ok(p: &Path) -> bool {
    if !LHI_MARKERS.iter().all(|(f, needle)| {
        std::fs::read_to_string(p.join(f))
            .map(|t| t.contains(needle))
            .unwrap_or(false)
    }) {
        return false;
    }
    sha_of(&p.join("apps/maux/lsslot_core.h")).as_deref() == Some(LHI_CORE_SHA256)
        && sha_of(&p.join("apps/maux/lsslot.c")).as_deref() == Some(LHI_LSSLOT_SHA256)
}

/// The source pins: the probe/format/gating shape, the host-test witnesses,
/// the two audit scripts and the five sha256 pins.
pub fn lhi_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let read = |rel: &str| std::fs::read_to_string(tree.join(rel)).unwrap_or_default();
    let core = read("apps/maux/lsslot_core.h");
    let lss = read("apps/maux/lsslot.c");
    let ht = read("apps/maux/lsslot_host_test.c");
    let ac = read("scripts/check-lsslot-cogs-io.py");
    let ar = read("scripts/check-lsslot-rom.py");
    let core_sha = sha_of(&tree.join("apps/maux/lsslot_core.h")).as_deref() == Some(LHI_CORE_SHA256);
    let lss_sha = sha_of(&tree.join("apps/maux/lsslot.c")).as_deref() == Some(LHI_LSSLOT_SHA256);
    let ht_sha = sha_of(&tree.join("apps/maux/lsslot_host_test.c")).as_deref()
        == Some(LHI_HOSTTEST_SHA256);
    let ac_sha = sha_of(&tree.join("scripts/check-lsslot-cogs-io.py")).as_deref()
        == Some(LHI_AUDIT_COGS_SHA256);
    let ar_sha = sha_of(&tree.join("scripts/check-lsslot-rom.py")).as_deref()
        == Some(LHI_AUDIT_ROM_SHA256);
    vec![
        (
            "cogs-id",
            core.contains("#define LSS_COGS_ID       0xA2")
                && core.contains("#define LSS_COGS_OFF_ID   5")
                && core.contains("#define LSS_COGS_OFF_VER  6")
                && core.contains("#define LSS_COGS_OFF_STA  1"),
        ),
        (
            "cogs-rule",
            core.contains("id == LSS_COGS_ID && version != 0x00 && version != 0xFF &&")
                && core.contains("version != LSS_COGS_ID && status != 0xFF;"),
        ),
        (
            "cogs-samples",
            core.contains("if (n <= 0 || !id || !version || !status)")
                && core.contains("if (!lss_cogs_ok(id[i], version[i], status[i]) || version[i] != version[0])")
                && core.contains("__attribute__((noinline, used))"),
        ),
        (
            "a2pico2",
            core.contains("#define LSS_A2PICO2_CRC 0xB67Eu")
                && core.contains(
                    "static const char *const tags[] = { \"A2Pico\", \"A2retro\" };",
                )
                && core.contains("if (lss_crc16(page, 256) == LSS_A2PICO2_CRC)"),
        ),
        (
            "softsp",
            core.contains("static const char tag[] = \"SoftSP\";")
                && core.contains("k = (c == (unsigned char)tag[0]) ? 1 : 0;")
                && core.contains("for (i = 8; i < 256; i++)"),
        ),
        (
            "crc",
            core.contains("static inline unsigned lss_crc_update(unsigned crc, const volatile unsigned char *p, int n)")
                && core.contains("crc = ((crc << 8) ^ (x << 12) ^ (x << 5) ^ x) & 0xFFFFu;")
                && core.contains("return lss_crc_update(0xFFFFu, p, n);"),
        ),
        (
            "aux",
            core.contains("#define LSS_AUX_BANK_KIB 64u")
                && core.contains("return banks * LSS_AUX_BANK_KIB;")
                && core.contains("if (banks <= 1) return \"stock aux\";")
                && core.contains("if (banks >= 64) return \"RamWorks-compatible\";")
                && core.contains("return \"expanded aux\";"),
        ),
        (
            "probe-call",
            lss.contains("for (i = 0; i < 8; i++) {")
                && lss.contains("id[i] = cogs_rd(slot, LSS_COGS_OFF_ID);")
                && lss.contains("ver[i] = cogs_rd(slot, LSS_COGS_OFF_VER);")
                && lss.contains("sta[i] = cogs_rd(slot, LSS_COGS_OFF_STA);"),
        ),
        (
            "gates",
            lss.contains("if (internal || (type == LSS_SMARTPORT && !softsp))")
                && lss.contains("if (type == LSS_SMARTPORT && !softsp && !cogs)")
                && lss.contains("if (type == LSS_NONE && !cogs)"),
        ),
        (
            "no-c073",
            !strip_c_comments(&lss).to_uppercase().contains("C073")
                && !strip_c_comments(&core).to_uppercase().contains("C073"),
        ),
        (
            "audit-cogs",
            ac.contains("A read of DATA (+0) pops the card's FIFO")
                && ac.contains("want = sorted(0xC080 + 16 * s + r for s in range(1, 8) for r in (1, 5, 6))")
                && ac.contains("data = {0xC080 + 16 * s for s in range(1, 8)}")
                && ac.contains("assert not bad"),
        ),
        (
            "audit-rom",
            ar.contains("Run lsslot's linked reader and CRC on synthetic ROM in a2emu65")
                && ar.contains("crc = binascii.crc_hqx(rom, 0xFFFF)"),
        ),
        (
            "host-test",
            ht.contains("lss_cogs_samples(ok_id, ok_ver, ok_sta, 8)")
                && ht.contains("LSS_A2PICO2_CRC == 0xB67E")
                && ht.contains("strcmp(lss_aux_kind(64), \"RamWorks-compatible\") == 0")
                && ht.contains("check(!lss_cogs_samples(id, ver, sta, 0)"),
        ),
        ("sha-core", core_sha),
        ("sha-lsslot", lss_sha),
        ("sha-hosttest", ht_sha),
        ("sha-audit-cogs", ac_sha),
        ("sha-audit-rom", ar_sha),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| {
        lhi_tree()
            .map(|t| lhi_pins(&t).iter().all(|(_, ok)| *ok))
            .unwrap_or(false)
    })
}

const LHI_HARNESS: &str = include_str!("lsslot_hw_ids/harness.c");

/// One mutation of the device under test. The compiled variants patch the
/// copied `lsslot_core.h`; the text variants patch the copied `lsslot.c`.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum LhiMut {
    Clean,
    /// `lss_cogs_ok` no longer checks the ID: any bus is a card.
    CogsIgnoresId,
    /// STATUS `$FF` (nothing driving the bus) is accepted.
    CogsAcceptsFfStatus,
    /// VERSION `$00` (a floating/stuck-low read) is accepted.
    CogsAcceptsZeroVersion,
    /// VERSION `$A2` (the ID echoed on a stuck bus) is accepted.
    CogsAcceptsIdVersion,
    /// A VERSION that moves across the eight samples is accepted.
    CogsVersionMoves,
    /// Only the first sample is required to pass.
    CogsOneSampleOk,
    /// Zero samples (or NULL pointers) is a card.
    CogsEmptyOk,
    /// The A2Pico2 CRC constant is one off.
    A2picoWrongCrc,
    /// The tag match folds case (`a2pico` matches).
    A2picoTagCaseFold,
    /// A partial tag is accepted.
    A2picoTagPartial,
    /// CRC-16 initialised to zero instead of $FFFF.
    A2picoCrcInit,
    /// Only the CRC identifies the page; the ASCII tags are dropped.
    A2picoOnlyCrc,
    /// The SoftSP scan never restarts the overlap match.
    SoftspNoOverlapReset,
    /// A RamWorks bank is 32 KiB.
    AuxKib32,
    /// 64 banks is not yet RamWorks-compatible.
    AuxKindBoundary,
    /// Zero banks is "stock aux".
    AuxKindStock,
    /// The CoGS probe gains a DATA ($C0x0) read.
    ProbeDataRead,
    /// The CoGS probe gains a CONTROL ($C0x4) read.
    ProbeControlRead,
    /// The CoGS probe uses an indexed access (a page-cross could pop DATA).
    ProbeIndexed,
    /// The CoGS probe gains a store cycle (RMW on slot space).
    ProbeStore,
    /// The CoGS call gate drops the internal-80-column-ROM case.
    ProbeGateDropInternal,
    /// The A2Pico2 gate no longer excludes a slot the CoGS claimed.
    A2picoGateIgnoresCogs,
    /// The aux line says "banks" even for one bank.
    FmtPluralBroken,
    /// The aux line's unit is "Kib".
    FmtUnitBroken,
    /// The zero-bank line loses its explanation.
    FmtZeroUnknown,
    /// The aux line drops the KiB count.
    FmtDropsKib,
}

impl LhiMut {
    fn tag(self) -> &'static str {
        match self {
            LhiMut::Clean => "clean",
            LhiMut::CogsIgnoresId => "cogs-ignores-id",
            LhiMut::CogsAcceptsFfStatus => "cogs-accepts-ff-status",
            LhiMut::CogsAcceptsZeroVersion => "cogs-accepts-zero-version",
            LhiMut::CogsAcceptsIdVersion => "cogs-accepts-id-version",
            LhiMut::CogsVersionMoves => "cogs-version-moves",
            LhiMut::CogsOneSampleOk => "cogs-one-sample-ok",
            LhiMut::CogsEmptyOk => "cogs-empty-ok",
            LhiMut::A2picoWrongCrc => "a2pico-wrong-crc",
            LhiMut::A2picoTagCaseFold => "a2pico-tag-case-fold",
            LhiMut::A2picoTagPartial => "a2pico-tag-partial",
            LhiMut::A2picoCrcInit => "a2pico-crc-init",
            LhiMut::A2picoOnlyCrc => "a2pico-only-crc",
            LhiMut::SoftspNoOverlapReset => "softsp-no-overlap-reset",
            LhiMut::AuxKib32 => "aux-kib-32",
            LhiMut::AuxKindBoundary => "aux-kind-boundary",
            LhiMut::AuxKindStock => "aux-kind-stock",
            LhiMut::ProbeDataRead => "probe-data-read",
            LhiMut::ProbeControlRead => "probe-control-read",
            LhiMut::ProbeIndexed => "probe-indexed",
            LhiMut::ProbeStore => "probe-store",
            LhiMut::ProbeGateDropInternal => "probe-gate-drop-internal",
            LhiMut::A2picoGateIgnoresCogs => "a2pico-gate-ignores-cogs",
            LhiMut::FmtPluralBroken => "fmt-plural-broken",
            LhiMut::FmtUnitBroken => "fmt-unit-broken",
            LhiMut::FmtZeroUnknown => "fmt-zero-unknown",
            LhiMut::FmtDropsKib => "fmt-drops-kib",
        }
    }
    fn index(self) -> usize {
        LHI_MUTS.iter().position(|m| *m == self).unwrap_or(0)
    }
}

/// Every mutation, in harness-index order.
pub const LHI_MUTS: [LhiMut; 27] = [
    LhiMut::Clean,
    LhiMut::CogsIgnoresId,
    LhiMut::CogsAcceptsFfStatus,
    LhiMut::CogsAcceptsZeroVersion,
    LhiMut::CogsAcceptsIdVersion,
    LhiMut::CogsVersionMoves,
    LhiMut::CogsOneSampleOk,
    LhiMut::CogsEmptyOk,
    LhiMut::A2picoWrongCrc,
    LhiMut::A2picoTagCaseFold,
    LhiMut::A2picoTagPartial,
    LhiMut::A2picoCrcInit,
    LhiMut::A2picoOnlyCrc,
    LhiMut::SoftspNoOverlapReset,
    LhiMut::AuxKib32,
    LhiMut::AuxKindBoundary,
    LhiMut::AuxKindStock,
    LhiMut::ProbeDataRead,
    LhiMut::ProbeControlRead,
    LhiMut::ProbeIndexed,
    LhiMut::ProbeStore,
    LhiMut::ProbeGateDropInternal,
    LhiMut::A2picoGateIgnoresCogs,
    LhiMut::FmtPluralBroken,
    LhiMut::FmtUnitBroken,
    LhiMut::FmtZeroUnknown,
    LhiMut::FmtDropsKib,
];

fn patch(text: &str, needle: &str, repl: &str, what: &str) -> Result<String, String> {
    let hits = text.matches(needle).count();
    if hits != 1 {
        return Err(format!("{what} mutation site not unique ({hits} hits)"));
    }
    Ok(text.replace(needle, repl))
}

fn build_dir(mode: LhiMut) -> PathBuf {
    crate::tmp::track_path(std::env::temp_dir().join(format!(
        "a2-ephyra-lhi-{}-{}",
        std::process::id(),
        mode.tag()
    )))
}

/// The copied device-under-test sources after `mode` patched them.
fn dut_sources(tree: &Path, mode: LhiMut) -> Result<(String, String), String> {
    let mut core = std::fs::read_to_string(tree.join("apps/maux/lsslot_core.h"))
        .map_err(|e| format!("read lsslot_core.h: {e}"))?;
    let mut lss = std::fs::read_to_string(tree.join("apps/maux/lsslot.c"))
        .map_err(|e| format!("read lsslot.c: {e}"))?;
    match mode {
        LhiMut::CogsIgnoresId => {
            core = patch(
                &core,
                "    return id == LSS_COGS_ID && version != 0x00 && version != 0xFF &&\n           version != LSS_COGS_ID && status != 0xFF;",
                "    (void)id; /* A2-1375 mutation: the ID is ignored */\n    return version != 0x00 && version != 0xFF &&\n           version != LSS_COGS_ID && status != 0xFF;",
                "CogsIgnoresId",
            )?;
        }
        LhiMut::CogsAcceptsFfStatus => {
            core = patch(
                &core,
                "           version != LSS_COGS_ID && status != 0xFF;",
                "           version != LSS_COGS_ID; /* A2-1375 mutation: a floating STATUS is a card */\n    (void)status;",
                "CogsAcceptsFfStatus",
            )?;
        }
        LhiMut::CogsAcceptsZeroVersion => {
            core = patch(
                &core,
                "return id == LSS_COGS_ID && version != 0x00 && version != 0xFF &&",
                "return id == LSS_COGS_ID && version != 0xFF && /* A2-1375 mutation: VERSION $00 accepted */",
                "CogsAcceptsZeroVersion",
            )?;
        }
        LhiMut::CogsAcceptsIdVersion => {
            core = patch(
                &core,
                "version != LSS_COGS_ID && status != 0xFF;",
                "status != 0xFF; /* A2-1375 mutation: VERSION $A2 accepted */",
                "CogsAcceptsIdVersion",
            )?;
        }
        LhiMut::CogsVersionMoves => {
            core = patch(
                &core,
                "if (!lss_cogs_ok(id[i], version[i], status[i]) || version[i] != version[0])",
                "if (!lss_cogs_ok(id[i], version[i], status[i])) /* A2-1375 mutation: a moving VERSION is accepted */",
                "CogsVersionMoves",
            )?;
        }
        LhiMut::CogsOneSampleOk => {
            core = patch(
                &core,
                "for (i = 0; i < n; i++)\n        if (!lss_cogs_ok(id[i], version[i], status[i]) || version[i] != version[0])\n            return 0;\n    return 1;",
                "if (n > 0 && lss_cogs_ok(id[0], version[0], status[0])) return 1; /* A2-1375 mutation: one sample is enough */\n    for (i = 0; i < n; i++)\n        if (!lss_cogs_ok(id[i], version[i], status[i]) || version[i] != version[0])\n            return 0;\n    return 1;",
                "CogsOneSampleOk",
            )?;
        }
        LhiMut::CogsEmptyOk => {
            core = patch(
                &core,
                "if (n <= 0 || !id || !version || !status)\n        return 0;",
                "if (n <= 0 || !id || !version || !status)\n        return 1; /* A2-1375 mutation: no samples is a card */",
                "CogsEmptyOk",
            )?;
        }
        LhiMut::A2picoWrongCrc => {
            core = patch(
                &core,
                "#define LSS_A2PICO2_CRC 0xB67Eu",
                "#define LSS_A2PICO2_CRC 0xB67Fu /* A2-1375 mutation: the CRC is one off */",
                "A2picoWrongCrc",
            )?;
        }
        LhiMut::A2picoTagCaseFold => {
            core = patch(
                &core,
                "static const char *const tags[] = { \"A2Pico\", \"A2retro\" };",
                "static const char *const tags[] = { \"a2pico\", \"a2retro\" }; /* A2-1375 mutation: the tag folds case */",
                "A2picoTagCaseFold",
            )?;
        }
        LhiMut::A2picoTagPartial => {
            core = patch(
                &core,
                "            if (j == len)\n                return 1;",
                "            if (j + 1 >= len)\n                return 1; /* A2-1375 mutation: a partial tag matches */",
                "A2picoTagPartial",
            )?;
        }
        LhiMut::A2picoCrcInit => {
            core = patch(
                &core,
                "return lss_crc_update(0xFFFFu, p, n);",
                "return lss_crc_update(0x0000u, p, n); /* A2-1375 mutation: wrong CRC init */",
                "A2picoCrcInit",
            )?;
        }
        LhiMut::A2picoOnlyCrc => {
            core = patch(
                &core,
                "    for (k = 0; k < sizeof tags / sizeof tags[0]; k++) {",
                "    return 0; /* A2-1375 mutation: only the CRC identifies the page */\n    for (k = 0; k < sizeof tags / sizeof tags[0]; k++) {",
                "A2picoOnlyCrc",
            )?;
        }
        LhiMut::SoftspNoOverlapReset => {
            core = patch(
                &core,
                "            k = (c == (unsigned char)tag[0]) ? 1 : 0;",
                "            k = 0; /* A2-1375 mutation: no overlap restart */",
                "SoftspNoOverlapReset",
            )?;
        }
        LhiMut::AuxKib32 => {
            core = patch(
                &core,
                "#define LSS_AUX_BANK_KIB 64u",
                "#define LSS_AUX_BANK_KIB 32u /* A2-1375 mutation: a bank is 32 KiB */",
                "AuxKib32",
            )?;
        }
        LhiMut::AuxKindBoundary => {
            core = patch(
                &core,
                "if (banks >= 64) return \"RamWorks-compatible\";",
                "if (banks > 64) return \"RamWorks-compatible\"; /* A2-1375 mutation: 64 banks is not RamWorks */",
                "AuxKindBoundary",
            )?;
        }
        LhiMut::AuxKindStock => {
            core = patch(
                &core,
                "if (banks <= 1) return \"stock aux\";",
                "if (banks < 1) return \"stock aux\"; /* A2-1375 mutation: zero banks is stock */",
                "AuxKindStock",
            )?;
        }
        LhiMut::ProbeDataRead => {
            lss = patch(
                &lss,
                "    COGS_SLOT(9) COGS_SLOT(A) COGS_SLOT(B) COGS_SLOT(C)",
                "    COGS_SLOT(9) COGS_R(90) COGS_SLOT(A) COGS_SLOT(B) COGS_SLOT(C)",
                "ProbeDataRead",
            )?;
        }
        LhiMut::ProbeControlRead => {
            lss = patch(
                &lss,
                "    COGS_SLOT(9) COGS_SLOT(A) COGS_SLOT(B) COGS_SLOT(C)",
                "    COGS_SLOT(9) COGS_R(94) COGS_SLOT(A) COGS_SLOT(B) COGS_SLOT(C)",
                "ProbeControlRead",
            )?;
        }
        LhiMut::ProbeIndexed => {
            lss = patch(
                &lss,
                "lda $C0\" #h \"\\n\\tplp\"",
                "lda $C0\" #h \",x\\n\\tplp\"",
                "ProbeIndexed",
            )?;
        }
        LhiMut::ProbeStore => {
            lss = patch(
                &lss,
                "lda $C0\" #h \"\\n\\tplp\"",
                "lda $C0\" #h \"\\n\\tsta $C0\" #h \"\\n\\tplp\"",
                "ProbeStore",
            )?;
        }
        LhiMut::ProbeGateDropInternal => {
            lss = patch(
                &lss,
                "if (internal || (type == LSS_SMARTPORT && !softsp))",
                "if (type == LSS_SMARTPORT && !softsp) /* A2-1375 mutation: slot 3 is never probed */",
                "ProbeGateDropInternal",
            )?;
        }
        LhiMut::A2picoGateIgnoresCogs => {
            lss = patch(
                &lss,
                "if (type == LSS_SMARTPORT && !softsp && !cogs)",
                "if (type == LSS_SMARTPORT && !softsp) /* A2-1375 mutation: a CoGS slot is also an A2Pico2 */",
                "A2picoGateIgnoresCogs",
            )?;
        }
        LhiMut::FmtPluralBroken => {
            lss = patch(
                &lss,
                "ks.banks_total == 1 ? \" bank, \" : \" banks, \"",
                "\" banks, \" /* A2-1375 mutation: one bank is plural */",
                "FmtPluralBroken",
            )?;
        }
        LhiMut::FmtUnitBroken => {
            lss = patch(
                &lss,
                "tf_puts(1, \" KiB (\");",
                "tf_puts(1, \" Kib (\"); /* A2-1375 mutation: the unit is misnamed */",
                "FmtUnitBroken",
            )?;
        }
        LhiMut::FmtZeroUnknown => {
            lss = patch(
                &lss,
                "tf_puts(1, \"unknown (no aux banks reported)\\n\");",
                "tf_puts(1, \"unknown\\n\"); /* A2-1375 mutation: the zero-bank line loses its reason */",
                "FmtZeroUnknown",
            )?;
        }
        LhiMut::FmtDropsKib => {
            lss = patch(
                &lss,
                "                tf_u32(1, lss_aux_kib((unsigned)ks.banks_total));\n",
                "",
                "FmtDropsKib",
            )?;
        }
        LhiMut::Clean => {}
    }
    if !core.contains("static inline int lss_cogs_ok")
        || !core.contains("static int lss_a2pico2")
        || !lss.contains("static unsigned char cogs_rd")
    {
        return Err("mutated source lost a contract marker".into());
    }
    Ok((core, lss))
}

fn build_exe(mode: LhiMut) -> Result<PathBuf, String> {
    let tree = lhi_tree()?;
    let dir = build_dir(mode);
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let (core, lss) = dut_sources(&tree, mode)?;
    std::fs::write(dir.join("lsslot_core.h"), &core).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("lsslot.c"), &lss).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("harness.c"), LHI_HARNESS).map_err(|e| e.to_string())?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("lhi");
    let st = Command::new(&gcc)
        .args(["-std=c99", "-Wall", "-Wextra", "-Werror", "-O2", "-I"])
        .arg(&dir)
        .arg(format!("-DLHI_BUILD_TAG=\"{}\"", mode.tag()))
        .arg(dir.join("harness.c"))
        .arg("-o")
        .arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!(
            "gcc lsslot_hw_ids ({}) failed: {}",
            mode.tag(),
            String::from_utf8_lossy(&st.stderr)
        ));
    }
    Ok(exe)
}

fn exe(mode: LhiMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; 27] = [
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

fn render_script(case: &LhiCase) -> String {
    let mut s = String::new();
    for i in &case.inputs {
        match i.kind {
            0 => s.push_str(&format!("C {} {} {} {}\n", i.a, i.b, i.c, i.d)),
            1 => s.push_str(&format!("P {} {} {} {}\n", i.a, i.b, i.c, i.d)),
            _ => s.push_str(&format!("A {}\n", i.a)),
        }
    }
    s
}

fn run_script(exe: &Path, mode: LhiMut, script: &str) -> Result<Vec<u8>, String> {
    use std::io::Write as _;
    let mut child = Command::new(exe)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| format!("spawn lsslot_hw_ids harness: {e}"))?;
    child
        .stdin
        .as_mut()
        .ok_or("no stdin")?
        .write_all(script.as_bytes())
        .map_err(|e| format!("write lsslot_hw_ids harness: {e}"))?;
    let out = child
        .wait_with_output()
        .map_err(|e| format!("wait lsslot_hw_ids harness: {e}"))?;
    if !out.status.success() {
        return Err(format!(
            "lsslot_hw_ids harness exit {:?}: {}",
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
#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct LhiRec {
    pub kind: u8,
    /// `C`: `lss_cogs_samples` and the first sample's bytes.
    pub cogs_ok: u8,
    pub id0: u8,
    pub ver0: u8,
    pub sta0: u8,
    pub n: u8,
    /// `P`: the A2Pico2/softSP decisions and the page's CRC.
    pub a2pico2: u8,
    pub softsp: u8,
    pub crc: u16,
    pub page0: u8,
    pub page254: u8,
    pub page255: u8,
    /// `A`: the bank count's KiB and kind.
    pub kib: u32,
    pub kindcode: u8,
    pub kindname: String,
}

pub fn parse_output(text: &str) -> Result<Vec<LhiRec>, String> {
    let mut out: Vec<LhiRec> = Vec::new();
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
                out.push(LhiRec {
                    kind: f[1].parse().map_err(|_| format!("bad kind {line:?}"))?,
                    ..Default::default()
                });
            }
            "C" => {
                let cur = out.last_mut().ok_or_else(|| "C before X".to_string())?;
                let f: Vec<&str> = line.split_whitespace().collect();
                if f.len() != 6 {
                    return Err(format!("bad C {line:?}"));
                }
                let p = |i: usize| -> Result<u32, String> {
                    f[i].parse().map_err(|_| format!("bad C field {i} {line:?}"))
                };
                cur.cogs_ok = p(1)? as u8;
                cur.id0 = p(2)? as u8;
                cur.ver0 = p(3)? as u8;
                cur.sta0 = p(4)? as u8;
                cur.n = p(5)? as u8;
            }
            "P" => {
                let cur = out.last_mut().ok_or_else(|| "P before X".to_string())?;
                let f: Vec<&str> = line.split_whitespace().collect();
                if f.len() != 7 {
                    return Err(format!("bad P {line:?}"));
                }
                let p = |i: usize| -> Result<u32, String> {
                    f[i].parse().map_err(|_| format!("bad P field {i} {line:?}"))
                };
                cur.a2pico2 = p(1)? as u8;
                cur.softsp = p(2)? as u8;
                cur.crc = p(3)? as u16;
                cur.page0 = p(4)? as u8;
                cur.page254 = p(5)? as u8;
                cur.page255 = p(6)? as u8;
            }
            "A" => {
                let cur = out.last_mut().ok_or_else(|| "A before X".to_string())?;
                let f: Vec<&str> = line.splitn(4, ' ').collect();
                if f.len() != 4 {
                    return Err(format!("bad A {line:?}"));
                }
                cur.kib = f[1].parse().map_err(|_| format!("bad kib {line:?}"))?;
                cur.kindcode = f[2].parse().map_err(|_| format!("bad kind code {line:?}"))?;
                cur.kindname = f[3].trim().to_string();
            }
            "E" => return Err(format!("harness error {line:?}")),
            _ => {}
        }
    }
    Ok(out)
}

// ---- the independent reference specification ----

/// `lss_cogs_ok`: ID `$A2`, VERSION neither the floating-bus ends nor the
/// ID echo, STATUS not the floating bus.
pub fn ref_cogs_ok(id: u8, version: u8, status: u8) -> bool {
    id == LHI_COGS_ID && version != 0x00 && version != 0xFF && version != LHI_COGS_ID
        && status != 0xFF
}

/// `lss_cogs_samples` over the same sample construction the harness uses:
/// `n` samples of (ID $A2, VERSION, STATUS), every one passing, VERSION
/// steady; zero samples and NULL pointers are not a card.
pub fn ref_cogs_samples(n: u8, ver: u8, sta: u8, flags: u8) -> LhiRec {
    let mut id = [LHI_COGS_ID; 8];
    let mut vs = [ver; 8];
    let mut st = [sta; 8];
    let idx = if n > 0 { (n - 1) as usize } else { 0 };
    if flags & 1 != 0 {
        id[0] = 0x00;
    }
    if flags & 2 != 0 {
        vs[idx] = ver ^ 0x01;
    }
    if flags & 4 != 0 {
        st[0] = 0xFF;
    }
    if flags & 8 != 0 {
        id[(n / 2) as usize] = 0x5A;
    }
    if flags & 32 != 0 {
        id[idx] = 0x7E;
    }
    let ok = if flags & 16 != 0 || n == 0 {
        0
    } else {
        let mut good = true;
        for i in 0..n as usize {
            if !ref_cogs_ok(id[i], vs[i], st[i]) || vs[i] != vs[0] {
                good = false;
            }
        }
        u8::from(good)
    };
    LhiRec {
        kind: 0,
        cogs_ok: ok,
        id0: id[0],
        ver0: vs[0],
        sta0: st[0],
        n,
        ..Default::default()
    }
}

/// CRC-16/CCITT-FALSE, bitwise (poly $1021, init $FFFF, MSB first). The
/// byte-fold in `lss_crc_update` must agree with this everywhere.
pub fn ref_crc16(data: &[u8]) -> u16 {
    let mut crc: u16 = 0xFFFF;
    for &b in data {
        crc ^= (b as u16) << 8;
        for _ in 0..8 {
            crc = if crc & 0x8000 != 0 {
                (crc << 1) ^ 0x1021
            } else {
                crc << 1
            };
        }
    }
    crc
}

/// The harness's xorshift32 page seed (identical arithmetic).
pub fn ref_page(seed: u8, feat: u8, off: u8, delta: u8) -> [u8; 256] {
    let mut x: u32 = 0x9E37_79B9u32 ^ ((seed as u32).wrapping_mul(0x0100_0193));
    let mut p = [0u8; 256];
    for byte in p.iter_mut() {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        *byte = (x >> 24) as u8;
    }
    let put = |p: &mut [u8; 256], off: u8, s: &str| {
        let n = s.len();
        let at = if off as usize + n > 256 {
            256 - n
        } else {
            off as usize
        };
        p[at..at + n].copy_from_slice(s.as_bytes());
    };
    match feat & 15 {
        1 => put(&mut p, off, "A2Pico"),
        2 => put(&mut p, off, "A2retro"),
        3 => put(&mut p, off, "A2Pic"),
        4 => {
            ref_solve(&mut p);
        }
        5 => {
            p = [0u8; 256];
            p[0x0A] = 0x38;
            p[0x0B] = 0x60;
            p[0x0C] = 0xEA;
            p[0xF0..0xF8].copy_from_slice(b"6ASoftSP");
            p[0xFF] = 0x0A;
        }
        6 => put(&mut p, off, "a2pico"),
        7 => {
            put(&mut p, off, "A2Pico");
            p[off as usize] ^= delta;
        }
        8 => {
            ref_solve(&mut p);
            p[delta as usize] ^= 0x01;
        }
        9 => {
            p = [0u8; 256];
            put(&mut p, off, "SoftSSoftSP");
        }
        _ => {}
    }
    p
}

/// Solve the last two bytes for CRC `$B67E`, first (lo, hi) in that order.
fn ref_solve(p: &mut [u8; 256]) {
    for lo in 0..=255u8 {
        for hi in 0..=255u8 {
            p[254] = lo;
            p[255] = hi;
            if ref_crc16(p) == LHI_A2PICO2_CRC {
                return;
            }
        }
    }
}

/// `lss_a2pico2`: the CRC is `$B67E`, or the page carries an `A2Pico` or
/// `A2retro` tag at any offset (case-sensitive, whole tag inside the page).
pub fn ref_a2pico2(p: &[u8; 256]) -> bool {
    if ref_crc16(p) == LHI_A2PICO2_CRC {
        return true;
    }
    ["A2Pico", "A2retro"].iter().any(|tag| {
        let t = tag.as_bytes();
        (0..=256 - t.len()).any(|i| &p[i..i + t.len()] == t)
    })
}

/// `lss_softsp`: the "SoftSP" tail scan from offset 8, with the overlap
/// restart the header has (`k = (c == tag[0]) ? 1 : 0`).
pub fn ref_softsp(p: &[u8; 256]) -> bool {
    let tag = b"SoftSP";
    let mut k = 0usize;
    for i in 8..256 {
        let c = p[i];
        if c == tag[k] {
            k += 1;
            if k == tag.len() {
                return true;
            }
        } else {
            k = if c == tag[0] { 1 } else { 0 };
        }
    }
    false
}

/// `lss_aux_kib`.
pub fn ref_aux_kib(banks: u32) -> u32 {
    banks * LHI_AUX_BANK_KIB
}

/// `lss_aux_kind`.
pub fn ref_aux_kind(banks: u32) -> &'static str {
    if banks <= 1 {
        "stock aux"
    } else if banks >= 64 {
        "RamWorks-compatible"
    } else {
        "expanded aux"
    }
}

/// The aux line `lsslot.c`'s main() emits for `banks` (the format check
/// pins the emit order and literals; this is the independent formatter).
pub fn ref_aux_line(banks: u32) -> String {
    if banks == 0 {
        "aux ram  unknown (no aux banks reported)\n".to_string()
    } else {
        format!(
            "aux ram  {} KiB ({} {}, {})\n",
            ref_aux_kib(banks),
            banks,
            if banks == 1 { "bank" } else { "banks" },
            ref_aux_kind(banks)
        )
    }
}

pub fn ref_page_rec(a: u8, b: u8, c: u8, d: u8) -> LhiRec {
    let p = ref_page(a, b, c, d);
    LhiRec {
        kind: 1,
        a2pico2: u8::from(ref_a2pico2(&p)),
        softsp: u8::from(ref_softsp(&p)),
        crc: ref_crc16(&p),
        page0: p[0],
        page254: p[254],
        page255: p[255],
        ..Default::default()
    }
}

pub fn ref_aux_rec(a: u8) -> LhiRec {
    let banks = a as u32;
    LhiRec {
        kind: 2,
        kib: ref_aux_kib(banks),
        kindcode: match ref_aux_kind(banks) {
            "stock aux" => 0,
            "expanded aux" => 1,
            "RamWorks-compatible" => 2,
            _ => 3,
        },
        kindname: ref_aux_kind(banks).to_string(),
        ..Default::default()
    }
}

pub fn ref_replay(case: &LhiCase) -> Vec<LhiRec> {
    case.inputs
        .iter()
        .map(|i| match i.kind {
            0 => ref_cogs_samples(i.a, i.b, i.c, i.d),
            1 => ref_page_rec(i.a, i.b, i.c, i.d),
            _ => ref_aux_rec(i.a),
        })
        .collect()
}

// ---- the production-text contracts ----

/// Strip C comments: prose may name a softswitch a probe must never touch.
fn strip_c_comments(src: &str) -> String {
    let b = src.as_bytes();
    let mut out = String::with_capacity(src.len());
    let mut i = 0;
    while i < b.len() {
        if b[i] == b'/' && i + 1 < b.len() && b[i + 1] == b'*' {
            i += 2;
            while i + 1 < b.len() && !(b[i] == b'*' && b[i + 1] == b'/') {
                i += 1;
            }
            i += 2;
            out.push(' ');
        } else if b[i] == b'/' && i + 1 < b.len() && b[i + 1] == b'/' {
            while i < b.len() && b[i] != b'\n' {
                i += 1;
            }
        } else {
            out.push(b[i] as char);
            i += 1;
        }
    }
    out
}

/// The CoGS probe's register discipline, read from the production text:
/// exactly the 21 `$C080 + slot*16 + {1,5,6}` arms, each an absolute `lda`
/// through `php/ldp`, no DATA (`+0`), no CONTROL (`+4`), no store cycle, the
/// eight-sample 1/5/6 loop and the three call gates.
pub fn probe_ok(lss: &str, core: &str) -> bool {
    // The macro's instruction template: an absolute lda with a fixed address.
    let asm = "lda $C0\" #h \"";
    if !lss.contains(&format!("php\\n\\t{asm}\\n\\tplp")) || lss.contains("sta $C0") {
        return false;
    }
    let region = match (lss.find("static unsigned char cogs_rd"), lss.find("static int cogs_present")) {
        (Some(a), Some(b)) if a < b => &lss[a..b],
        _ => return false,
    };
    if region.contains(",x") || region.contains(",X") || region.contains("sta ") {
        return false;
    }
    // Expand the COGS_SLOT arms of the switch exactly as the preprocessor
    // would: slot nibble + 1/5/6.
    let mut addrs: Vec<u16> = Vec::new();
    let mut rest = region;
    while let Some(i) = rest.find("COGS_SLOT(") {
        let after = &rest[i + "COGS_SLOT(".len()..];
        let hex = match after.chars().next() {
            Some(c) if c.is_ascii_hexdigit() => c,
            _ => return false,
        };
        // `COGS_SLOT(9)` expands to `COGS_R(91)`: the digit is the $C0xx
        // page's high nibble (8 + slot), so `case 0x91` is $C091.
        let page = hex.to_digit(16).unwrap() as u16;
        if !(9..=15).contains(&page) {
            return false;
        }
        let slot = page - 8;
        for reg in [1u16, 5, 6] {
            addrs.push(0xC080 + 16 * slot + reg);
        }
        rest = &after[1..];
    }
    // An added single-register arm (COGS_R) is a discipline break unless it
    // is one of the three legal offsets of a legal slot; the expansion above
    // covers the COGS_SLOT form, so any COGS_R in this function is suspect.
    if region.contains("COGS_R(") {
        return false;
    }
    if addrs != lhi_cogs_addrs() {
        return false;
    }
    // The sample loop: eight iterations, ID then VERSION then STATUS.
    let present = match (lss.find("static int cogs_present"), lss.find("/* A2-894: the live")) {
        (Some(a), Some(b)) if a < b => &lss[a..b],
        _ => return false,
    };
    present.contains("for (i = 0; i < 8; i++) {")
        && present.contains("id[i] = cogs_rd(slot, LSS_COGS_OFF_ID);")
        && present.contains("ver[i] = cogs_rd(slot, LSS_COGS_OFF_VER);")
        && present.contains("sta[i] = cogs_rd(slot, LSS_COGS_OFF_STA);")
        && present.contains("lss_cogs_samples(id, ver, sta, 8)")
        && !present.contains("LSS_COGS_OFF_ID + 0")
        // DATA (+0) and CONTROL (+4) are not named anywhere near the probe.
        && !core.contains("0xC080 + slot * 16 + 0")
    // The three gates: a CoGS probe for slot 3 and a non-softSP SmartPort
    // slot; the A2Pico2 page only when the CoGS probe did not claim it; the
    // W5100 registers only for a slot with no known ROM and no CoGS.
        && lss.contains("if (internal || (type == LSS_SMARTPORT && !softsp))")
        && lss.contains("if (type == LSS_SMARTPORT && !softsp && !cogs)")
        && lss.contains("if (type == LSS_NONE && !cogs)")
        // No destructive $C073 RamWorks bank probe anywhere in the code
        // (the prose may name it as the thing NOT to do).
        && !strip_c_comments(lss).to_uppercase().contains("C073")
        && !strip_c_comments(core).to_uppercase().contains("C073")
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum FmtTok {
    Lit,
    NumKib,
    NumBanks,
    Plural,
    Kind,
    IfZero,
    Else,
}

/// The aux line's emit sequence, read from the production text. The
/// literals are returned separately so the check can compare them exactly.
fn aux_block(lss: &str) -> Option<String> {
    let start = lss.find("tf_puts(1, \"aux ram  \");")?;
    let tail = &lss[start..];
    let cut = tail
        .find("tf_puts(1, \"banks    unknown (SYS_KSTAT unavailable)")
        .or_else(|| tail.find("tf_puts(1, \"aux ram  unknown (SYS_KSTAT unavailable)"))?;
    Some(tail[..cut].to_string())
}

/// Extract the ordered emit tokens and literals from the aux block.
fn aux_tokens(lss: &str) -> Option<(Vec<FmtTok>, Vec<String>)> {
    let block = aux_block(lss)?;
    let mut toks: Vec<(usize, FmtTok, String)> = Vec::new();
    let mut push = |at: usize, t: FmtTok, lit: String| toks.push((at, t, lit));
    // Literal puts.
    let mut i = 0;
    while let Some(j) = block[i..].find("tf_puts(1, \"") {
        let at = i + j;
        let body = at + "tf_puts(1, \"".len();
        let mut k = body;
        let mut lit = String::new();
        let bytes = block.as_bytes();
        while k < bytes.len() && bytes[k] != b'"' {
            if bytes[k] == b'\\' && k + 1 < bytes.len() {
                lit.push(match bytes[k + 1] {
                    b'n' => '\n',
                    b't' => '\t',
                    other => other as char,
                });
                k += 2;
            } else {
                lit.push(bytes[k] as char);
                k += 1;
            }
        }
        push(at, FmtTok::Lit, lit);
        i = k + 1;
    }
    for (needle, t) in [
        ("tf_u32(1, lss_aux_kib((unsigned)ks.banks_total));", FmtTok::NumKib),
        ("tf_u32(1, (unsigned)ks.banks_total);", FmtTok::NumBanks),
        (
            "tf_puts(1, ks.banks_total == 1 ? \" bank, \" : \" banks, \");",
            FmtTok::Plural,
        ),
        (
            "tf_puts(1, lss_aux_kind((unsigned)ks.banks_total));",
            FmtTok::Kind,
        ),
        ("if (ks.banks_total == 0) {", FmtTok::IfZero),
        ("} else {", FmtTok::Else),
    ] {
        if let Some(at) = block.find(needle) {
            push(at, t, String::new());
        }
    }
    toks.sort_by_key(|(at, _, _)| *at);
    let mut kinds = Vec::new();
    let mut lits = Vec::new();
    for (_, t, lit) in toks {
        kinds.push(t);
        lits.push(lit);
    }
    Some((kinds, lits))
}

/// The aux line's source contract: exactly the documented emit sequence and
/// literals, zero banks explained, the plural rule and the kind name.
pub fn format_ok(lss: &str) -> bool {
    let (kinds, lits) = match aux_tokens(lss) {
        Some(v) => v,
        None => return false,
    };
    // Drop the structural `else` token: it is not an emit.
    let kinds: Vec<FmtTok> = kinds.into_iter().filter(|t| *t != FmtTok::Else).collect();
    let want = [
        FmtTok::Lit,
        FmtTok::IfZero,
        FmtTok::Lit,
        FmtTok::NumKib,
        FmtTok::Lit,
        FmtTok::NumBanks,
        FmtTok::Plural,
        FmtTok::Kind,
        FmtTok::Lit,
    ];
    if kinds != want {
        return false;
    }
    let lits: Vec<&String> = lits.iter().filter(|l| !l.is_empty()).collect();
    let want_lits = [
        "aux ram  ",
        "unknown (no aux banks reported)\n",
        " KiB (",
        ")\n",
    ];
    lits.len() == want_lits.len()
        && lits.iter().zip(want_lits.iter()).all(|(a, b)| a.as_str() == *b)
}

#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct LhiChecks {
    pub cogs: bool,
    pub page: bool,
    pub aux: bool,
    pub probe: bool,
    pub format: bool,
    pub pin: bool,
    pub replay: bool,
}

#[derive(Clone, Debug, Serialize)]
pub struct LhiRun {
    pub checks: LhiChecks,
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub inputs: usize,
    pub records: usize,
    #[serde(skip)]
    pub dut: Vec<LhiRec>,
    #[serde(skip)]
    pub refs: Vec<LhiRec>,
}

fn compute_checks(dut: &[LhiRec], refs: &[LhiRec], probe: bool, format: bool, replay: bool)
    -> LhiChecks
{
    let mut c = LhiChecks {
        probe,
        format,
        replay,
        pin: pins_ok(),
        ..Default::default()
    };
    if dut.len() != refs.len() || dut.is_empty() {
        return c;
    }
    c.cogs = true;
    c.page = true;
    c.aux = true;
    for (d, r) in dut.iter().zip(refs.iter()) {
        if d.kind != r.kind {
            c.cogs = false;
            c.page = false;
            c.aux = false;
            continue;
        }
        match d.kind {
            0 => {
                if d.cogs_ok != r.cogs_ok
                    || d.id0 != r.id0
                    || d.ver0 != r.ver0
                    || d.sta0 != r.sta0
                    || d.n != r.n
                {
                    c.cogs = false;
                }
            }
            1 => {
                if d.a2pico2 != r.a2pico2
                    || d.softsp != r.softsp
                    || d.crc != r.crc
                    || d.page0 != r.page0
                    || d.page254 != r.page254
                    || d.page255 != r.page255
                {
                    c.page = false;
                }
            }
            2 => {
                if d.kib != r.kib || d.kindcode != r.kindcode || d.kindname != r.kindname {
                    c.aux = false;
                }
            }
            _ => {}
        }
    }
    c
}

/// Differential run: the pinned A2-1373 code against the reference model.
pub fn run_lhi(case: &LhiCase, mode: LhiMut) -> Result<LhiRun, String> {
    if !case.in_support() {
        return Err("lsslot_hw_ids case out of support".into());
    }
    let exe = exe(mode)?;
    let dir = build_dir(mode);
    let lss = std::fs::read_to_string(dir.join("lsslot.c")).unwrap_or_default();
    let core = std::fs::read_to_string(dir.join("lsslot_core.h")).unwrap_or_default();
    let probe = probe_ok(&lss, &core);
    let format = format_ok(&lss);
    let script = render_script(case);
    let out1 = run_script(exe, mode, &script)?;
    let out2 = run_script(exe, mode, &script)?;
    let replay = out1 == out2;
    let text = String::from_utf8_lossy(&out1);
    let dut = parse_output(&text)?;
    let refs = ref_replay(case);
    let checks = compute_checks(&dut, &refs, probe, format, replay);
    let order: [(&str, bool); 7] = [
        ("cogs", checks.cogs),
        ("page", checks.page),
        ("aux", checks.aux),
        ("probe", checks.probe),
        ("format", checks.format),
        ("pin", checks.pin),
        ("replay", checks.replay),
    ];
    let sig = order
        .iter()
        .find(|(_, ok)| !*ok)
        .map(|(n, _)| format!("lhi:{n}"));
    Ok(LhiRun {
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
pub fn diff_report(case: &LhiCase) -> Result<String, String> {
    let run = run_lhi(case, LhiMut::Clean)?;
    let mut rep = String::new();
    if run.dut.len() != run.refs.len() {
        rep.push_str(&format!("records: {} vs {}\n", run.dut.len(), run.refs.len()));
    }
    if !run.checks.probe {
        rep.push_str("probe: the CoGS register discipline does not match the contract\n");
    }
    if !run.checks.format {
        rep.push_str("format: the aux line's emit sequence does not match the contract\n");
    }
    if !run.checks.pin {
        rep.push_str("pin: a source pin failed\n");
    }
    for (i, (d, r)) in run.dut.iter().zip(run.refs.iter()).enumerate() {
        if d.kind != r.kind {
            rep.push_str(&format!("rec[{i}] kind: {} vs {}\n", d.kind, r.kind));
            continue;
        }
        match d.kind {
            0 => {
                if d.cogs_ok != r.cogs_ok
                    || d.id0 != r.id0
                    || d.ver0 != r.ver0
                    || d.sta0 != r.sta0
                    || d.n != r.n
                {
                    rep.push_str(&format!(
                        "rec[{i}] cogs: C ok={} id={:#04x} ver={:#04x} sta={:#04x} n={} ref ok={} id={:#04x} ver={:#04x} sta={:#04x} n={}\n",
                        d.cogs_ok, d.id0, d.ver0, d.sta0, d.n,
                        r.cogs_ok, r.id0, r.ver0, r.sta0, r.n
                    ));
                }
            }
            1 => {
                if d.a2pico2 != r.a2pico2
                    || d.softsp != r.softsp
                    || d.crc != r.crc
                    || d.page254 != r.page254
                    || d.page255 != r.page255
                {
                    rep.push_str(&format!(
                        "rec[{i}] page: C pico={} soft={} crc={:#06x} {}:{} ref pico={} soft={} crc={:#06x} {}:{}\n",
                        d.a2pico2, d.softsp, d.crc, d.page254, d.page255,
                        r.a2pico2, r.softsp, r.crc, r.page254, r.page255
                    ));
                }
            }
            2 => {
                if d.kib != r.kib || d.kindcode != r.kindcode || d.kindname != r.kindname {
                    rep.push_str(&format!(
                        "rec[{i}] aux: C {} KiB {} (code {}) ref {} KiB {} (code {})\n",
                        d.kib, d.kindname, d.kindcode, r.kib, r.kindname, r.kindcode
                    ));
                }
            }
            _ => {}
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
/// (the CoGS ID check dropped, so any bus is a card).
pub fn run_lhi_clean(case: &LhiCase, mutate: bool) -> Result<LhiRun, String> {
    run_lhi(case, if mutate { LhiMut::CogsIgnoresId } else { LhiMut::Clean })
}

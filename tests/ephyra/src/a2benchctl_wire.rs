//! ROCK Slice 56 `a2benchctl_wire` (A2-1310): pin the A2-1295 @ c931e89
//! `tools/a2benchctl.py` host-controller and serial-boot wire contracts
//! HOST-side, with zero production guest bytes.
//!
//! The device under test is the real Python tool, loaded from a
//! sha256-checked copy: one mutation at a time is applied to the copy
//! (never to the tree), and the driver (`src/a2benchctl_wire/harness.py`)
//! runs it with a scripted fake link, emitting one canonical `R ...` line
//! per scenario op. The Rust model below reproduces every line; a
//! mismatch is a failed case, and each injected fault must die.
//!
//! Contracts pinned:
//!
//! * **Framing & CRC-16/XMODEM** (`crc16`/`build`/`parse`): `"A2"` magic,
//!   little-endian seq/length, the CRC over header+body, and the four
//!   fail-closed errors (`short`, `magic`, `length`, `crc`). The stream
//!   resync in `SerialLink._take` is pinned too: noise is dropped a byte
//!   at a time, a truncated candidate is kept for more bytes, an
//!   oversized length (> `BODY_MAX`) is dropped whole, and a corrupt
//!   candidate does not consume the bytes that follow it. The driver
//!   pins the attrs the tool programs into `tcsetattr` (the kernel pty
//!   normalizes `CS7` back to `CS8` on read-back).
//! * **`boot --unit`** (`Bench.boot_unit` + the CLI): strictly 1..8,
//!   `0`/`9..255`/negative/non-numeric rejected before any frame is sent,
//!   `BC_BOOT $30` carrying exactly the unit byte, the `BR_ACK $27` body
//!   checked against the unit, and `BR_ERROR` bodies classified through
//!   `ERRORS` (range/nosmart/spfail) plus the retry-until-answered
//!   discipline (6 attempts, stale seq skipped, damaged replies ignored).
//! * **`sscmode`** (`Bench.sscmode` + the CLI): `console` -> `$01`,
//!   `binary` -> `$00`, invalid modes refused before any frame, and the
//!   `BC_SSCMODE $32` ACK body checked against the mode.
//! * **Transport safety**: `SerialLink` opens 8N1 raw (`CS8|CREAD|CLOCAL`,
//!   no parity/stop/flow control, lflag/oflag 0, `IGNBRK|IGNPAR`) at
//!   9600/19200, rejects an unknown baud, and `text_of` strips the high
//!   bit and maps CR to LF so binary bytes cannot leak into console text.
//!
//! Mutations patch the pinned copy at the exact contract site:
//! `CrcInit`, `BuildMagic`, `BuildLen`, `ParseShort`, `ParseMagic`,
//! `ParseLength`, `ParseCrc`, `BootUnitZero`, `BootUnitNine`,
//! `BootUnitSkip`, `BootAckSkip`, `ErrMisclass`, `SeqIgnore`, `RetryDrop`,
//! `SscSwap`, `SscGuard`, `SscChoices`, `TakeTooBig`, `SerCflag7`,
//! `SerParity`, `SerStop2`, `SerLflag`, `TextHighBit`, `TextCr`. Every
//! one must die on the witness.
//!
//! Checks: `crc`, `build`, `parse`, `stream`, `boot`, `mode`, `serial`,
//! `text`, `pin` and `replay`.

use crate::case::{AbwCase, AbwInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::OnceLock;

/// `tools/a2benchctl.py` at A2-1295 `c931e89`.
pub const ABW_TOOL_SHA256: &str =
    "93f15081871c6ea7449fa26264839e95e079c8c6add166c7f4b951f7cd956ae7";
/// `scripts/test-a2benchctl.py` at A2-1295 `c931e89`.
pub const ABW_TEST_SHA256: &str =
    "a8a2cf3f2834072d60c7ed81a3d398ba1ed29147fcc2101d32cdf67854cb4662";

const ABW_SEQ0: u16 = 0x1234;
const ABW_LINK: &str = "UDP fake:1";
const ABW_RETRIES: usize = 5;
const ABW_HEADER: usize = 8;
const ABW_TRAILER: usize = 2;
const ABW_BODY_MAX: usize = 264;
const ABW_PTYPE: [u8; 5] = [0x20, 0x26, 0x30, 0x32, 0x3F];
const ABW_BAUDS: [u32; 3] = [9600, 19200, 12345];
const ABW_MODES: [&str; 5] = ["console", "binary", "text", "CONSOLE", ""];
const ABW_UNIT_TEXT: [&str; 6] = ["-1", "-255", "x", "1x", "", " 2"];

const ABW_MARKERS: [(&str, &str); 3] = [
    ("tools/a2benchctl.py", "BC_BOOT = 0x30"),
    ("tools/a2benchctl.py", "BC_SSCMODE = 0x32"),
    ("scripts/test-a2benchctl.py", "def test_boot_unit_and_sscmode(self):"),
];

/// Contract statements that must occur exactly once in the pinned source.
const ABW_ANCHORS: [(&str, &str); 25] = [
    ("tools/a2benchctl.py", "BC_BOOT = 0x30"),
    ("tools/a2benchctl.py", "BC_SSCMODE = 0x32"),
    ("tools/a2benchctl.py", "UNIT_MAX = 8"),
    ("tools/a2benchctl.py", "SSC_BINARY, SSC_CONSOLE = 0, 1"),
    ("tools/a2benchctl.py", "return binascii.crc_hqx(data, crc)"),
    (
        "tools/a2benchctl.py",
        "pkt = b'A2' + bytes([ptype, 0]) + struct.pack('<HH', seq & 0xFFFF, len(body)) + body",
    ),
    ("tools/a2benchctl.py", "if len(datagram) < HEADER + TRAILER:"),
    ("tools/a2benchctl.py", "if datagram[:2] != b'A2':"),
    ("tools/a2benchctl.py", "if HEADER + length + TRAILER != len(datagram):"),
    (
        "tools/a2benchctl.py",
        "if crc16(datagram[:HEADER + length]) != struct.unpack_from('<H', datagram, HEADER + length)[0]:",
    ),
    ("tools/a2benchctl.py", "if length <= BODY_MAX:"),
    ("tools/a2benchctl.py", "attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL"),
    ("tools/a2benchctl.py", "attrs[3] = 0"),
    ("tools/a2benchctl.py", "for attempt in range(1 + self.retries):"),
    ("tools/a2benchctl.py", "if rseq != self.seq:"),
    ("tools/a2benchctl.py", "if rtype == BR_ERROR:"),
    ("tools/a2benchctl.py", "if not 1 <= unit <= UNIT_MAX:"),
    ("tools/a2benchctl.py", "b = self.ask(BC_BOOT, bytes([unit]), want=BR_ACK)"),
    ("tools/a2benchctl.py", "if b != bytes([unit]):"),
    ("tools/a2benchctl.py", "if mode not in (SSC_BINARY, SSC_CONSOLE):"),
    ("tools/a2benchctl.py", "b = self.ask(BC_SSCMODE, bytes([mode]), want=BR_ACK)"),
    ("tools/a2benchctl.py", "mode = SSC_CONSOLE if a.mode == 'console' else SSC_BINARY"),
    ("tools/a2benchctl.py", "p.add_argument('mode', choices=('binary', 'console'))"),
    (
        "tools/a2benchctl.py",
        "return bytes((b & 0x7F) for b in data).replace(b'\\r', b'\\n').decode('ascii', 'replace')",
    ),
    ("scripts/test-a2benchctl.py", "rc, out, err = self.ctl('boot', '--unit', '3')"),
];

/// Resolve the pinned tree (`$A2_ABW_TREE`, sibling `a2-1295`, then root).
pub fn abw_tree() -> Result<PathBuf, String> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_ABW_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1295"));
    }
    cands.push(root);
    let mut tried = Vec::new();
    for p in cands {
        if ABW_MARKERS.iter().all(|(f, needle)| {
            std::fs::read_to_string(p.join(f))
                .map(|t| t.contains(needle))
                .unwrap_or(false)
        }) {
            return Ok(p);
        }
        tried.push(p.display().to_string());
    }
    Err(format!(
        "no A2-1295 revision tree ({}); set A2_ABW_TREE",
        tried.join(", ")
    ))
}

/// Fail-closed source pins: markers, both sha256s, and every anchor.
pub fn abw_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let read = |rel: &str| std::fs::read_to_string(tree.join(rel)).unwrap_or_default();
    let tool = read("tools/a2benchctl.py");
    let test = read("scripts/test-a2benchctl.py");
    let mut anchors_ok = true;
    for (file, a) in ABW_ANCHORS {
        let text = if file.starts_with("tools/") { &tool } else { &test };
        if text.matches(a).count() != 1 {
            anchors_ok = false;
        }
    }
    vec![
        ("markers", abw_tree().map(|t| t == tree).unwrap_or(false)),
        (
            "hashes",
            crate::sha256::sha256_hex(tool.as_bytes()) == ABW_TOOL_SHA256
                && crate::sha256::sha256_hex(test.as_bytes()) == ABW_TEST_SHA256,
        ),
        ("anchors", anchors_ok),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| {
        abw_tree()
            .map(|t| abw_pins(&t).iter().all(|(_, ok)| *ok))
            .unwrap_or(false)
    })
}

/// One mutation of the pinned contract (temp copy only).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum AbwMut {
    Clean,
    /// `crc16` default init `0xFFFF` becomes `0x0000`.
    CrcInit,
    /// The frame magic `b'A2'` becomes `b'A3'`.
    BuildMagic,
    /// The emitted body length becomes `len(body) + 1`.
    BuildLen,
    /// The `HEADER + TRAILER` short check is dropped.
    ParseShort,
    /// The `"A2"` magic check is dropped.
    ParseMagic,
    /// The length-field check is dropped.
    ParseLength,
    /// The CRC check is dropped.
    ParseCrc,
    /// `b[0] < 1` becomes `< 0`: unit 0 is accepted.
    BootUnitZero,
    /// `<= UNIT_MAX` becomes `<= UNIT_MAX + 1`: unit 9 is accepted.
    BootUnitNine,
    /// The whole 1..8 range check is dropped.
    BootUnitSkip,
    /// The ACK body check is dropped: any `BR_ACK` is accepted.
    BootAckSkip,
    /// `BR_ERROR` is no longer classified: an error reply becomes a lost answer.
    ErrMisclass,
    /// Stale-seq replies are no longer skipped.
    SeqIgnore,
    /// One attempt only: a lost answer is never retried.
    RetryDrop,
    /// The `console`/`binary` wire payloads are swapped.
    SscSwap,
    /// `Bench.sscmode` accepts any mode byte.
    SscGuard,
    /// The CLI choice list gains `text` (which maps to binary).
    SscChoices,
    /// `length <= BODY_MAX` becomes `<= BODY_MAX + 1`: an oversized frame is kept.
    TakeTooBig,
    /// `CS8` becomes `CS7`: 7 data bits on the wire.
    SerCflag7,
    /// `CS8` gains `PARENB`: the line programs parity.
    SerParity,
    /// `CS8` gains `CSTOPB`: two stop bits.
    SerStop2,
    /// `attrs[3] = 0` becomes `ECHO`: the line echoes.
    SerLflag,
    /// `(b & 0x7F)` becomes `b`: high bits leak into console text.
    TextHighBit,
    /// The CR -> LF mapping is dropped.
    TextCr,
}

pub const ABW_MUTATIONS: [AbwMut; 24] = [
    AbwMut::CrcInit,
    AbwMut::BuildMagic,
    AbwMut::BuildLen,
    AbwMut::ParseShort,
    AbwMut::ParseMagic,
    AbwMut::ParseLength,
    AbwMut::ParseCrc,
    AbwMut::BootUnitZero,
    AbwMut::BootUnitNine,
    AbwMut::BootUnitSkip,
    AbwMut::BootAckSkip,
    AbwMut::ErrMisclass,
    AbwMut::SeqIgnore,
    AbwMut::RetryDrop,
    AbwMut::SscSwap,
    AbwMut::SscGuard,
    AbwMut::SscChoices,
    AbwMut::TakeTooBig,
    AbwMut::SerCflag7,
    AbwMut::SerParity,
    AbwMut::SerStop2,
    AbwMut::SerLflag,
    AbwMut::TextHighBit,
    AbwMut::TextCr,
];

impl AbwMut {
    pub fn tag(self) -> &'static str {
        match self {
            AbwMut::Clean => "clean",
            AbwMut::CrcInit => "crc-init",
            AbwMut::BuildMagic => "build-magic",
            AbwMut::BuildLen => "build-len",
            AbwMut::ParseShort => "parse-short",
            AbwMut::ParseMagic => "parse-magic",
            AbwMut::ParseLength => "parse-length",
            AbwMut::ParseCrc => "parse-crc",
            AbwMut::BootUnitZero => "boot-unit-zero",
            AbwMut::BootUnitNine => "boot-unit-nine",
            AbwMut::BootUnitSkip => "boot-unit-skip",
            AbwMut::BootAckSkip => "boot-ack-skip",
            AbwMut::ErrMisclass => "err-misclass",
            AbwMut::SeqIgnore => "seq-ignore",
            AbwMut::RetryDrop => "retry-drop",
            AbwMut::SscSwap => "ssc-swap",
            AbwMut::SscGuard => "ssc-guard",
            AbwMut::SscChoices => "ssc-choices",
            AbwMut::TakeTooBig => "take-too-big",
            AbwMut::SerCflag7 => "ser-cflag7",
            AbwMut::SerParity => "ser-parity",
            AbwMut::SerStop2 => "ser-stop2",
            AbwMut::SerLflag => "ser-lflag",
            AbwMut::TextHighBit => "text-high-bit",
            AbwMut::TextCr => "text-cr",
        }
    }
    fn index(self) -> usize {
        match self {
            AbwMut::Clean => 0,
            AbwMut::CrcInit => 1,
            AbwMut::BuildMagic => 2,
            AbwMut::BuildLen => 3,
            AbwMut::ParseShort => 4,
            AbwMut::ParseMagic => 5,
            AbwMut::ParseLength => 6,
            AbwMut::ParseCrc => 7,
            AbwMut::BootUnitZero => 8,
            AbwMut::BootUnitNine => 9,
            AbwMut::BootUnitSkip => 10,
            AbwMut::BootAckSkip => 11,
            AbwMut::ErrMisclass => 12,
            AbwMut::SeqIgnore => 13,
            AbwMut::RetryDrop => 14,
            AbwMut::SscSwap => 15,
            AbwMut::SscGuard => 16,
            AbwMut::SscChoices => 17,
            AbwMut::TakeTooBig => 18,
            AbwMut::SerCflag7 => 19,
            AbwMut::SerParity => 20,
            AbwMut::SerStop2 => 21,
            AbwMut::SerLflag => 22,
            AbwMut::TextHighBit => 23,
            AbwMut::TextCr => 24,
        }
    }
    /// Apply this mutation to the pinned source text.
    fn apply(self, src: &str) -> Result<String, String> {
        let out = match self {
            AbwMut::Clean => src.to_string(),
            AbwMut::CrcInit => patch(src, "crc=0xFFFF", "crc=0x0000", "CrcInit")?,
            AbwMut::BuildMagic => patch(src, "pkt = b'A2' + bytes", "pkt = b'A3' + bytes", "BuildMagic")?,
            AbwMut::BuildLen => patch(
                src,
                "struct.pack('<HH', seq & 0xFFFF, len(body))",
                "struct.pack('<HH', seq & 0xFFFF, len(body) + 1)",
                "BuildLen",
            )?,
            AbwMut::ParseShort => patch(src, "if len(datagram) < HEADER + TRAILER:", "if False:", "ParseShort")?,
            AbwMut::ParseMagic => patch(src, "if datagram[:2] != b'A2':", "if False:", "ParseMagic")?,
            AbwMut::ParseLength => patch(
                src,
                "if HEADER + length + TRAILER != len(datagram):",
                "if False:",
                "ParseLength",
            )?,
            AbwMut::ParseCrc => patch(
                src,
                "if crc16(datagram[:HEADER + length]) != struct.unpack_from('<H', datagram, HEADER + length)[0]:",
                "if False:",
                "ParseCrc",
            )?,
            AbwMut::BootUnitZero => patch(
                src,
                "if not 1 <= unit <= UNIT_MAX:",
                "if not 0 <= unit <= UNIT_MAX:",
                "BootUnitZero",
            )?,
            AbwMut::BootUnitNine => patch(
                src,
                "if not 1 <= unit <= UNIT_MAX:",
                "if not 1 <= unit <= UNIT_MAX + 1:",
                "BootUnitNine",
            )?,
            AbwMut::BootUnitSkip => patch(src, "if not 1 <= unit <= UNIT_MAX:", "if False:", "BootUnitSkip")?,
            AbwMut::BootAckSkip => patch(src, "if b != bytes([unit]):", "if False:", "BootAckSkip")?,
            AbwMut::ErrMisclass => patch(src, "if rtype == BR_ERROR:", "if rtype == BR_ERROR + 1:", "ErrMisclass")?,
            AbwMut::SeqIgnore => patch(src, "if rseq != self.seq:", "if False:", "SeqIgnore")?,
            AbwMut::RetryDrop => patch(
                src,
                "for attempt in range(1 + self.retries):",
                "for attempt in range(1):",
                "RetryDrop",
            )?,
            AbwMut::SscSwap => patch(
                src,
                "mode = SSC_CONSOLE if a.mode == 'console' else SSC_BINARY",
                "mode = SSC_CONSOLE if a.mode == 'binary' else SSC_BINARY",
                "SscSwap",
            )?,
            AbwMut::SscGuard => patch(src, "if mode not in (SSC_BINARY, SSC_CONSOLE):", "if False:", "SscGuard")?,
            AbwMut::SscChoices => patch(
                src,
                "choices=('binary', 'console')",
                "choices=('binary', 'console', 'text')",
                "SscChoices",
            )?,
            AbwMut::TakeTooBig => patch(src, "if length <= BODY_MAX:", "if length <= BODY_MAX + 1:", "TakeTooBig")?,
            AbwMut::SerCflag7 => patch(src, "termios.CS8", "termios.CS7", "SerCflag7")?,
            AbwMut::SerParity => patch(
                src,
                "termios.CS8 | termios.CREAD | termios.CLOCAL",
                "termios.CS8 | termios.PARENB | termios.CREAD | termios.CLOCAL",
                "SerParity",
            )?,
            AbwMut::SerStop2 => patch(
                src,
                "termios.CS8 | termios.CREAD | termios.CLOCAL",
                "termios.CS8 | termios.CSTOPB | termios.CREAD | termios.CLOCAL",
                "SerStop2",
            )?,
            AbwMut::SerLflag => patch(src, "attrs[3] = 0", "attrs[3] = termios.ECHO", "SerLflag")?,
            AbwMut::TextHighBit => patch(src, "(b & 0x7F)", "b", "TextHighBit")?,
            AbwMut::TextCr => patch(src, ".replace(b'\\r', b'\\n')", "", "TextCr")?,
        };
        Ok(out)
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
            "{what} sha256 {got} does not match the A2-1295 pin {want}; \
             update the pin and the extraction together"
        ));
    }
    Ok(())
}

const ABW_HARNESS: &str = include_str!("a2benchctl_wire/harness.py");

/// The one driver script, written once per test process.
fn harness_path() -> Result<&'static PathBuf, String> {
    static P: OnceLock<Result<PathBuf, String>> = OnceLock::new();
    P.get_or_init(|| {
        let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-abw-{}", std::process::id())));
        std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
        let p = dir.join("harness.py");
        std::fs::write(&p, ABW_HARNESS).map_err(|e| format!("write {}: {e}", p.display()))?;
        Ok(p)
    })
    .as_ref()
    .map_err(|e| e.clone())
}

/// The pinned tool, one mutated temp copy per mode.
fn module_copy(mode: AbwMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; 25] = [const { OnceLock::new() }; 25];
    S[mode.index()]
        .get_or_init(|| {
            let tree = abw_tree()?;
            let path = tree.join("tools/a2benchctl.py");
            let src = std::fs::read_to_string(&path).map_err(|e| format!("read {}: {e}", path.display()))?;
            check_sha("tools/a2benchctl.py", src.as_bytes(), ABW_TOOL_SHA256)?;
            let patched = mode.apply(&src)?;
            let dir = crate::tmp::track_path(std::env::temp_dir().join(format!(
                "a2-ephyra-abw-mod-{}-{}",
                std::process::id(),
                mode.tag()
            )));
            std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
            let p = dir.join("a2benchctl.py");
            std::fs::write(&p, patched).map_err(|e| format!("write {}: {e}", p.display()))?;
            Ok(p)
        })
        .as_ref()
        .map_err(|e| e.clone())
}

// ---- model ------------------------------------------------------------------

fn fnv(bytes: &[u8]) -> u32 {
    let mut h: u32 = 0x811c9dc5;
    for &b in bytes {
        h ^= b as u32;
        h = h.wrapping_mul(0x01000193);
    }
    h
}

/// CRC-16/XMODEM (poly `$1021`, init `$FFFF`): `binascii.crc_hqx`.
fn abw_crc(data: &[u8]) -> u16 {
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

fn abw_build(ptype: u8, seq: u16, body: &[u8]) -> Vec<u8> {
    let mut pkt = vec![b'A', b'2', ptype, 0];
    pkt.extend_from_slice(&seq.to_le_bytes());
    pkt.extend_from_slice(&(body.len() as u16).to_le_bytes());
    pkt.extend_from_slice(body);
    let crc = abw_crc(&pkt);
    pkt.extend_from_slice(&crc.to_le_bytes());
    pkt
}

fn abw_hexd(bytes: &[u8]) -> String {
    if bytes.is_empty() {
        "-".to_string()
    } else {
        bytes.iter().map(|b| format!("{b:02X}")).collect()
    }
}

/// One token for the model comparison: alphanumerics plus `_.-`, `~XX`
/// otherwise (mirrors the driver's `enc`).
fn abw_enc(text: &str) -> String {
    let mut out = String::new();
    for ch in text.chars() {
        if ch.is_ascii_alphanumeric() || ch == '_' || ch == '.' || ch == '-' {
            out.push(ch);
        } else {
            out.push_str(&format!("~{:02X}", (ch as u32) & 0xFF));
        }
    }
    out
}

fn abw_data(n: usize, seed: u8) -> Vec<u8> {
    (0..n)
        .map(|i| seed.wrapping_add((i as u8).wrapping_mul(13)))
        .collect()
}

/// `parse` as a bool: a whole, magic- and CRC-checked frame.
fn abw_parse_ok(d: &[u8]) -> bool {
    if d.len() < ABW_HEADER + ABW_TRAILER {
        return false;
    }
    if &d[..2] != b"A2" {
        return false;
    }
    let length = u16::from_le_bytes([d[6], d[7]]) as usize;
    if ABW_HEADER + length + ABW_TRAILER != d.len() {
        return false;
    }
    let want = u16::from_le_bytes([d[ABW_HEADER + length], d[ABW_HEADER + length + 1]]);
    abw_crc(&d[..ABW_HEADER + length]) == want
}

fn model_parse(d: &[u8]) -> String {
    if d.len() < ABW_HEADER + ABW_TRAILER {
        return "R parse=err=short".into();
    }
    if &d[..2] != b"A2" {
        return "R parse=err=magic".into();
    }
    let ptype = d[2];
    let seq = u16::from_le_bytes([d[4], d[5]]);
    let length = u16::from_le_bytes([d[6], d[7]]) as usize;
    if ABW_HEADER + length + ABW_TRAILER != d.len() {
        return "R parse=err=length".into();
    }
    let want = u16::from_le_bytes([d[ABW_HEADER + length], d[ABW_HEADER + length + 1]]);
    if abw_crc(&d[..ABW_HEADER + length]) != want {
        return "R parse=err=crc".into();
    }
    format!(
        "R parse=ok type={ptype:02X} seq={seq:04X} body={}",
        abw_hexd(&d[ABW_HEADER..ABW_HEADER + length])
    )
}

fn parse_pool() -> Vec<Vec<u8>> {
    let good = abw_build(0x20, 0x1234, b"abc");
    let mut bad_len = good.clone();
    bad_len[6] = bad_len[6].wrapping_add(1);
    let mut bad_crc = good.clone();
    let last = bad_crc.len() - 1;
    bad_crc[last] ^= 0xFF;
    let mut bad_magic = good.clone();
    bad_magic[0] = b'B';
    let mut extra = good.clone();
    extra.push(b'X');
    vec![
        good,
        b"A2".to_vec(),
        bad_magic,
        bad_len,
        bad_crc,
        extra,
        Vec::new(),
        abw_build(0x30, 0x0102, &[5]),
        abw_build(0x32, 0x0A0B, &[1]),
    ]
}

fn stream_pool() -> Vec<Vec<Vec<u8>>> {
    let good = abw_build(0x20, 0x1234, b"abc");
    let boot = abw_build(0x30, 0x1235, &[3]);
    let mut corrupt = good.clone();
    let last = corrupt.len() - 1;
    corrupt[last] ^= 0xFF;
    let oversized = {
        let mut v = vec![b'A', b'2', 0x20, 0x00, 0x34, 0x12, 0x09, 0x01];
        v.extend_from_slice(&[0u8; 10]);
        v
    };
    let plan7 = {
        let mut v = vec![b'A', b'2', 0x20, 0x00, 0x34, 0x12, 0xF4, 0x01];
        v.extend_from_slice(&good);
        v
    };
    let noise = {
        let mut v = vec![0x99, 0x01];
        v.extend_from_slice(&good);
        v
    };
    let trailing_a = {
        let mut v = good.clone();
        v.push(b'A');
        v
    };
    let corrupt_then_boot = {
        let mut v = corrupt.clone();
        v.extend_from_slice(&boot);
        v
    };
    vec![
        vec![good.clone()],
        vec![noise],
        vec![good[..7].to_vec(), good[7..].to_vec()],
        vec![oversized],
        vec![corrupt_then_boot],
        vec![trailing_a],
        vec![vec![b'A']],
        vec![plan7],
        vec![good[..5].to_vec()],
    ]
}

fn find_a2(buf: &[u8], from: usize) -> Option<usize> {
    let end = buf.len().saturating_sub(1);
    (from.min(end)..end).find(|&i| buf[i] == b'A' && buf[i + 1] == b'2')
}

/// `SerialLink._take` over a plain buffer (no fd): a whole checked frame,
/// or `None` after dropping what no candidate can use.
fn model_take(buf: &mut Vec<u8>) -> Option<Vec<u8>> {
    let mut keep = if buf.last() == Some(&b'A') {
        buf.len().saturating_sub(1)
    } else {
        buf.len()
    };
    let mut at = find_a2(buf, 0);
    while let Some(a) = at {
        if buf.len() - a < ABW_HEADER {
            keep = keep.min(a);
            break;
        }
        let length = u16::from_le_bytes([buf[a + 6], buf[a + 7]]) as usize;
        let total = ABW_HEADER + length + ABW_TRAILER;
        if length <= ABW_BODY_MAX {
            if buf.len() - a < total {
                keep = keep.min(a);
            } else {
                let frame = buf[a..a + total].to_vec();
                if abw_parse_ok(&frame) {
                    buf.drain(..a + total);
                    return Some(frame);
                }
            }
        }
        at = find_a2(buf, a + 1);
    }
    buf.drain(..keep);
    None
}

fn model_stream(plan: usize) -> String {
    let chunks = stream_pool()[plan % 9].clone();
    let mut buf: Vec<u8> = Vec::new();
    let mut frames: Vec<Vec<u8>> = Vec::new();
    for chunk in chunks {
        buf.extend_from_slice(&chunk);
        while let Some(frame) = model_take(&mut buf) {
            frames.push(frame);
        }
    }
    let joined = frames
        .iter()
        .map(|f| abw_hexd(f))
        .collect::<Vec<_>>()
        .join(";");
    format!(
        "R stream frames={} left={}",
        if joined.is_empty() { "-".to_string() } else { joined },
        abw_hexd(&buf)
    )
}

fn py_bytes_repr(b: &[u8]) -> String {
    let mut s = String::from("b'");
    for &x in b {
        match x {
            b'\\' => s.push_str("\\\\"),
            b'\'' => s.push_str("\\'"),
            0x20..=0x7E => s.push(x as char),
            b'\t' => s.push_str("\\t"),
            b'\n' => s.push_str("\\n"),
            b'\r' => s.push_str("\\r"),
            _ => s.push_str(&format!("\\x{x:02x}")),
        }
    }
    s.push('\'');
    s
}

/// Python `int(text)` for the unit argument (ASCII: optional sign, digits).
fn int_arg(s: &str) -> Option<i64> {
    let t = s.trim_matches(|c: char| c.is_ascii_whitespace());
    if t.is_empty() {
        return None;
    }
    let bytes = t.as_bytes();
    let (neg, digits) = match bytes[0] {
        b'+' => (false, &bytes[1..]),
        b'-' => (true, &bytes[1..]),
        _ => (false, bytes),
    };
    if digits.is_empty() || !digits.iter().all(|b| b.is_ascii_digit()) {
        return None;
    }
    let mut v: i64 = 0;
    for &b in digits {
        v = v.saturating_mul(10).saturating_add((b - b'0') as i64);
    }
    Some(if neg { -v } else { v })
}

fn cli_line(tag: &str, rc: i32, sent: usize, frame: &[u8], kind: &str, text: &str) -> String {
    let frames = if sent == 0 || frame.is_empty() {
        "-".to_string()
    } else {
        std::iter::repeat_with(|| abw_hexd(frame))
            .take(sent)
            .collect::<Vec<_>>()
            .join(";")
    };
    format!(
        "R {tag} rc={rc} sent={sent} frames={frames} err={kind} text={}",
        abw_enc(text)
    )
}

enum BootArg<'a> {
    Number(u8),
    Text(&'a str),
}

fn model_boot(unit: BootArg<'_>, reply: u8, lost: u8) -> String {
    let unit = match unit {
        BootArg::Number(u) => Some(u as i64),
        BootArg::Text(t) => match int_arg(t) {
            Some(v) => Some(v),
            None => None,
        },
    };
    let Some(unit) = unit else {
        // argparse `type=int` refuses the value before anything is sent.
        return cli_line("boot", 2, 0, &[], "exit", "");
    };
    if !(1..=8).contains(&unit) {
        return cli_line("boot", 2, 0, &[], "usage", "--unit is 1-8");
    }
    let frame = abw_build(0x30, ABW_SEQ0.wrapping_add(1), &[unit as u8]);
    let mut sent = 0usize;
    for attempt in 0..=ABW_RETRIES {
        sent += 1;
        if (attempt as u8) < lost {
            continue;
        }
        match reply {
            0 | 7 | 9 => {}
            1 | 8 => return cli_line("boot", 0, sent, &frame, "ok", ""),
            2 => {
                let wrong = [unit as u8 + 1];
                let text = format!(
                    "BOOT: the answer is not the unit asked for ({})",
                    py_bytes_repr(&wrong)
                );
                return cli_line("boot", 1, sent, &frame, "error", &text);
            }
            3 => return cli_line("boot", 1, sent, &frame, "error", "range (3): unit 1-8"),
            4 => {
                return cli_line("boot", 1, sent, &frame, "error", "error (6): no SmartPort in slot 5")
            }
            5 => return cli_line("boot", 1, sent, &frame, "error", "error (7): read failed"),
            6 => return cli_line("boot", 1, sent, &frame, "error", "error (0):"),
            _ => {}
        }
    }
    cli_line(
        "boot",
        3,
        sent,
        &frame,
        "noanswer",
        &format!("no answer from {ABW_LINK} after {} tries", 1 + ABW_RETRIES),
    )
}

fn model_sscmode(idx: u8) -> String {
    let mode = ABW_MODES[(idx as usize) % ABW_MODES.len()];
    if mode != "binary" && mode != "console" {
        // argparse `choices` refuses the value before anything is sent.
        return cli_line("sscmode", 2, 0, &[], "exit", "");
    }
    let m: u8 = if mode == "console" { 1 } else { 0 };
    let frame = abw_build(0x32, ABW_SEQ0.wrapping_add(1), &[m]);
    cli_line("sscmode", 0, 1, &frame, "ok", "")
}

fn model_sscdirect(mode: u8) -> String {
    if mode > 1 {
        return format!(
            "R sscdirect err=usage sent=0 frames=- text={}",
            abw_enc("sscmode is binary or console")
        );
    }
    let frame = abw_build(0x32, ABW_SEQ0.wrapping_add(1), &[mode]);
    format!("R sscdirect ok sent=1 frames={}", abw_hexd(&frame))
}

fn model_serial(idx: u8) -> String {
    let baud = ABW_BAUDS[(idx as usize) % ABW_BAUDS.len()];
    if baud == 12345 {
        return "R serial err=baud sent=0".into();
    }
    format!("R serial cs8=1 par=0 stop=0 cread=1 clocal=1 raw=1 lflag=0 oflag=0 baud={baud}")
}

fn model_text(idx: u8) -> String {
    let pool: [&[u8]; 5] = [b"hello\r", b"\x80\xC1\xFF", b"a\r\nb", b"\r", b"A\x00B"];
    let data = pool[(idx as usize) % pool.len()];
    let masked: Vec<u8> = data.iter().map(|&b| b & 0x7F).collect();
    let out: Vec<u8> = masked
        .iter()
        .map(|&b| if b == b'\r' { b'\n' } else { b })
        .collect();
    format!("R text={}", abw_hexd(&out))
}

fn model_line(input: &AbwInput) -> String {
    match input.kind {
        0 => format!("R crc={:04X}", abw_crc(&abw_data(input.a as usize, input.b))),
        1 => {
            let ptype = ABW_PTYPE[(input.a as usize) % ABW_PTYPE.len()];
            let seq = ((input.b as u16) << 8) | input.c as u16;
            let body = abw_data(input.c as usize, input.d);
            format!("R build={}", abw_hexd(&abw_build(ptype, seq, &body)))
        }
        2 => model_parse(&parse_pool()[(input.a as usize) % 9]),
        3 => model_stream(input.a as usize),
        4 => model_boot(BootArg::Number(input.a), input.b, input.c),
        5 => model_sscmode(input.a),
        6 => model_sscdirect(input.a % 3),
        7 => model_serial(input.a),
        8 => model_text(input.a),
        _ => model_boot(BootArg::Text(ABW_UNIT_TEXT[(input.a as usize) % 6]), input.b, input.c),
    }
}

fn sig(kind: u8) -> &'static str {
    match kind {
        0 => "abw:crc",
        1 => "abw:build",
        2 => "abw:parse",
        3 => "abw:stream",
        4 | 9 => "abw:boot",
        5 | 6 => "abw:mode",
        7 => "abw:serial",
        _ => "abw:text",
    }
}

// ---- run --------------------------------------------------------------------

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct AbwRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn scenario_json(case: &AbwCase) -> String {
    let ops: Vec<serde_json::Value> = case
        .inputs
        .iter()
        .map(|i| match i.kind {
            0 => serde_json::json!({"op": "crc", "a": i.a, "b": i.b}),
            1 => serde_json::json!({"op": "build", "a": i.a, "b": i.b, "c": i.c, "d": i.d}),
            2 => serde_json::json!({"op": "parse", "a": i.a}),
            3 => serde_json::json!({"op": "stream", "a": i.a}),
            4 => serde_json::json!({"op": "boot", "a": i.a, "b": i.b, "c": i.c}),
            5 => serde_json::json!({"op": "sscmode", "a": i.a}),
            6 => serde_json::json!({"op": "sscdirect", "a": i.a}),
            7 => serde_json::json!({"op": "serial", "a": i.a}),
            8 => serde_json::json!({"op": "text", "a": i.a}),
            _ => serde_json::json!({"op": "boot_text", "a": i.a, "b": i.b, "c": i.c}),
        })
        .collect();
    serde_json::to_string(&serde_json::json!({"ops": ops})).expect("scenario serializes")
}

fn run_driver(case: &AbwCase, mode: AbwMut) -> Result<Vec<String>, String> {
    let harness = harness_path()?;
    let module = module_copy(mode)?;
    let scenario = scenario_json(case);
    let tmp = crate::driver::TempCase::new("a2abw")?;
    let inp = tmp.write("scenario.json", scenario.as_bytes())?;
    let fin = std::fs::File::open(&inp).map_err(|e| format!("open {}: {e}", inp.display()))?;
    let python = std::env::var("A2_PYTHON").unwrap_or_else(|_| "python3".to_string());
    let out = Command::new(&python)
        .arg(harness)
        .arg(module)
        .stdin(Stdio::from(fin))
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .output()
        .map_err(|e| format!("spawn {python}: {e}"))?;
    if !out.status.success() {
        return Err(format!(
            "abw driver failed ({}): {}",
            out.status,
            String::from_utf8_lossy(&out.stderr)
        ));
    }
    Ok(String::from_utf8_lossy(&out.stdout)
        .lines()
        .filter(|l| l.starts_with("R "))
        .map(|l| l.to_string())
        .collect())
}

pub fn run_abw(case: &AbwCase, mode: AbwMut) -> Result<AbwRun, String> {
    if !pins_ok() {
        return Ok(AbwRun {
            passed: false,
            failure_signature: Some("abw:pin".into()),
            transcript_sha: String::new(),
        });
    }
    let expected: Vec<String> = case.inputs.iter().map(model_line).collect();
    let actual = match run_driver(case, mode) {
        Ok(a) => a,
        Err(e) => {
            return Ok(AbwRun {
                passed: false,
                failure_signature: Some("abw:driver".into()),
                transcript_sha: format!("{:x}", fnv(e.as_bytes())),
            })
        }
    };
    let mut failure: Option<String> = None;
    for (i, inp) in case.inputs.iter().enumerate() {
        let e = expected.get(i).cloned().unwrap_or_default();
        let a = actual.get(i).cloned().unwrap_or_default();
        if e != a {
            if std::env::var_os("A2_ABW_DEBUG").is_some() {
                eprintln!("ABW MISMATCH kind {}: expected {e:?} actual {a:?}", inp.kind);
            }
            failure = Some(sig(inp.kind).to_string());
            break;
        }
    }
    let sha = format!("{:x}", fnv(actual.join("\n").as_bytes()));
    Ok(AbwRun {
        passed: failure.is_none(),
        failure_signature: failure,
        transcript_sha: sha,
    })
}

pub fn run_abw_clean(case: &AbwCase, mutate: bool) -> Result<AbwRun, String> {
    run_abw(case, if mutate { AbwMut::BootAckSkip } else { AbwMut::Clean })
}

pub fn abw_witness_case() -> AbwCase {
    AbwCase {
        inputs: crate::case::abw_witness_inputs(),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn pins_hold() {
        let tree = abw_tree().expect("pinned tree resolves");
        for (name, ok) in abw_pins(&tree) {
            assert!(ok, "pin {name} failed on {}", tree.display());
        }
    }

    #[test]
    fn crc_matches_crc_hqx_init_ffff() {
        // `binascii.crc_hqx(data, 0xFFFF)`: CRC-16/CCITT-FALSE, whose
        // canonical check value is 0x29B1 (0x31C3 is the init-0 XMODEM
        // variant; the tool pins the $FFFF init).
        assert_eq!(abw_crc(b"123456789"), 0x29B1);
        assert_eq!(abw_crc(b""), 0xFFFF);
    }

    #[test]
    fn clean_witness_passes() {
        let case = abw_witness_case();
        assert!(case.in_support());
        let r = run_abw(&case, AbwMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = abw_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in ABW_MUTATIONS {
            let r = run_abw(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            let sig = r.failure_signature.expect("signature");
            sigs.insert(sig);
        }
        assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
    }
}

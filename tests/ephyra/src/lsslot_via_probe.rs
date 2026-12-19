//! ROCK Slice 37 `lsslot_via_probe` (A2-1268): the A2-1250 lsslot 6522 VIA
//! safe-probing contract, differential against an independent Rust reference
//! model and the read-only `a2-1263` tree.
//!
//! Two contracts, one harness:
//!
//! * **`lss_via()`** (`lsslot_core.h`): the Mockingboard probe is the
//!   kernel's own `TIMER_PRB_MB` method -- T1L-L ($06) is a LATCH that
//!   echoes what is written, an empty slot cannot echo two distinct values
//!   in a row, and a 6522's IER ($0E) reads its enables with bit 7 set.
//!   The safety rule: the probe may read only $06 and $0E, may write only
//!   $06, and ends by writing the captured latch back. It must never READ
//!   T1C-L ($04) -- that read is `TIMER_ISR_MB`'s 60 Hz IRQ ack, so a probe
//!   doing it would steal a tick -- and never WRITE T1C-H ($05), which
//!   transfers the latches into the counter and restarts T1 in free-run
//!   mode (the kernel's scheduler owns it).
//! * **`lss_wants_via()`**: the probe runs only for a slot the ROM scan and
//!   the W5100 probe both called NONE, and never for slot 3 with the //e's
//!   internal 80-column ROM mapped (that page is the ROM, nothing to poke).
//!
//! The harness host-compiles the pinned `lsslot_core.h` **verbatim** (only
//! the `LSS_IO_RD`/`LSS_IO_WR` hooks are overridden, which is the header's
//! own supported seam) against four bus models -- a full 6522, an IER
//! without bit 7, a bus stuck at $A5, floating zeros -- and logs every
//! access, so the safety rule is read from the model, not asserted by the
//! probe's own return value. Mutations patch only the copied production
//! text, never the model.
//!
//! Checks: `access` (reads $06/$0E only, writes $06 only, no $04/$05
//! touch), `restore` ($06 is written back with the captured latch), `echo`
//! (the two-echo + IER-bit result, differential), `gate` (`lss_wants_via`'s
//! truth table), `pin` (the source markers and the header sha256) and
//! `replay` (two byte-identical runs).

use crate::case::LvpCase;
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::OnceLock;

/// The pinned A2-1250 `lsslot_core.h` sha256 (`a2-1263` @ `4773466`).
pub const LVP_CORE_SHA256: &str =
    "35e91c5e6454e0d84b0c78682252833b04d18ad646f454c95bb80656709cd502";

/// The VIA register offsets and echo constants under test.
pub const LVP_T1CL: u8 = 0x04;
pub const LVP_T1CH: u8 = 0x05;
pub const LVP_T1LL: u8 = 0x06;
pub const LVP_IER: u8 = 0x0E;
pub const LVP_ECHO1: u8 = 0xA5;
pub const LVP_ECHO2: u8 = 0x5A;

/// The read/write masks the contract allows (bits `1 << offset`).
pub const LVP_RD_ALLOWED: u32 = (1 << LVP_T1LL) | (1 << LVP_IER);
pub const LVP_WR_ALLOWED: u32 = 1 << LVP_T1LL;

/// The read-only A2-1250 revision markers: a stale tree must never pass.
const LVP_MARKERS: [(&str, &str); 5] = [
    ("apps/maux/lsslot_core.h", "static inline int lss_via"),
    ("apps/maux/lsslot_core.h", "LSS_VIA_T1LL"),
    ("apps/maux/lsslot_core.h", "static inline int lss_wants_via"),
    ("apps/maux/lsslot.c", "via = lss_via(p);"),
    ("apps/maux/lsslot.c", "if (lss_wants_via(type, w5100, internal))"),
];

/// Resolve the read-only A2-1250 tree (`$A2_LVP_TREE`, the sibling
/// `a2-1263` worktree, then this repo once merged).
pub fn lvp_tree() -> Result<PathBuf, String> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_LVP_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1263"));
    }
    cands.push(root);
    let mut tried = Vec::new();
    for p in cands {
        if lvp_markers_ok(&p) {
            return Ok(p);
        }
        tried.push(p.display().to_string());
    }
    Err(format!(
        "no pinned A2-1250 revision tree ({}); set A2_LVP_TREE (lsslot_core.h sha256 {})",
        tried.join(", "),
        LVP_CORE_SHA256
    ))
}

fn lvp_markers_ok(p: &Path) -> bool {
    if !LVP_MARKERS.iter().all(|(f, needle)| {
        std::fs::read_to_string(p.join(f))
            .map(|t| t.contains(needle))
            .unwrap_or(false)
    }) {
        return false;
    }
    match std::fs::read(p.join("apps/maux/lsslot_core.h")) {
        Ok(bytes) => crate::sha256::sha256_hex(&bytes) == LVP_CORE_SHA256,
        Err(_) => false,
    }
}

/// The source pins: the probe's echo/restore shape, the IER signature, the
/// gating rule, the call sites, and the header sha256.
pub fn lvp_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let read = |rel: &str| std::fs::read_to_string(tree.join(rel)).unwrap_or_default();
    let core = read("apps/maux/lsslot_core.h");
    let lss = read("apps/maux/lsslot.c");
    let sha = std::fs::read(tree.join("apps/maux/lsslot_core.h"))
        .map(|b| crate::sha256::sha256_hex(&b) == LVP_CORE_SHA256)
        .unwrap_or(false);
    vec![
        (
            "probe",
            core.contains("unsigned char latch = LSS_IO_RD(p, LSS_VIA_T1LL);")
                && core.contains("LSS_IO_WR(p, LSS_VIA_T1LL, LSS_VIA_ECHO1);")
                && core.contains("LSS_IO_WR(p, LSS_VIA_T1LL, LSS_VIA_ECHO2);")
                && core.contains("LSS_IO_WR(p, LSS_VIA_T1LL, latch);"),
        ),
        (
            "ier",
            core.contains("ok = (LSS_IO_RD(p, LSS_VIA_IER) & 0x80) != 0;")
                && core.contains("#define LSS_VIA_T1LL   0x06")
                && core.contains("#define LSS_VIA_IER    0x0E")
                && core.contains("#define LSS_VIA_ECHO1  0xA5")
                && core.contains("#define LSS_VIA_ECHO2  0x5A"),
        ),
        (
            "gate",
            core.contains("static inline int lss_wants_via(unsigned type, int w5100, int internal)")
                && core.contains("return type == LSS_NONE && !w5100 && !internal;"),
        ),
        (
            "call",
            lss.contains("if (lss_wants_via(type, w5100, internal))")
                && lss.contains("via = lss_via(p);"),
        ),
        ("sha", sha),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| {
        lvp_tree()
            .map(|t| lvp_pins(&t).iter().all(|(_, ok)| *ok))
            .unwrap_or(false)
    })
}

const LVP_HARNESS: &str = include_str!("lsslot_via_probe/harness.c");
const LVP_MODEL: &str = include_str!("lsslot_via_probe/via_model.h");

/// One mutation of the device under test.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum LvpMut {
    Clean,
    /// The latch capture reads T1C-L ($04): the kernel's IRQ ack is stolen.
    ViaReadsT1C,
    /// A T1C-H ($05) write is added: T1 would reload and restart.
    ViaWritesT1CH,
    /// The captured latch is never written back.
    ViaNoRestore,
    /// The restore writes the echo value, not the captured latch.
    ViaRestoresEcho1,
    /// The IER ($0E) signature is skipped.
    ViaSkipsIer,
    /// A single echo is accepted as a card.
    ViaOneEcho,
    /// The second echo constant becomes the first.
    ViaEcho2IsEcho1,
    /// `lss_wants_via` ignores the W5100 claim.
    GateIgnoresW5100,
    /// `lss_wants_via` ignores the internal 80-column ROM.
    GateIgnoresInternal,
    /// `lss_wants_via` probes every slot.
    GateAnySlot,
}

impl LvpMut {
    fn tag(self) -> &'static str {
        match self {
            LvpMut::Clean => "clean",
            LvpMut::ViaReadsT1C => "via-reads-t1c",
            LvpMut::ViaWritesT1CH => "via-writes-t1ch",
            LvpMut::ViaNoRestore => "via-no-restore",
            LvpMut::ViaRestoresEcho1 => "via-restores-echo1",
            LvpMut::ViaSkipsIer => "via-skips-ier",
            LvpMut::ViaOneEcho => "via-one-echo",
            LvpMut::ViaEcho2IsEcho1 => "via-echo2-is-echo1",
            LvpMut::GateIgnoresW5100 => "gate-ignores-w5100",
            LvpMut::GateIgnoresInternal => "gate-ignores-internal",
            LvpMut::GateAnySlot => "gate-any-slot",
        }
    }
    fn index(self) -> usize {
        match self {
            LvpMut::Clean => 0,
            LvpMut::ViaReadsT1C => 1,
            LvpMut::ViaWritesT1CH => 2,
            LvpMut::ViaNoRestore => 3,
            LvpMut::ViaRestoresEcho1 => 4,
            LvpMut::ViaSkipsIer => 5,
            LvpMut::ViaOneEcho => 6,
            LvpMut::ViaEcho2IsEcho1 => 7,
            LvpMut::GateIgnoresW5100 => 8,
            LvpMut::GateIgnoresInternal => 9,
            LvpMut::GateAnySlot => 10,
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

fn build_dir(mode: LvpMut) -> PathBuf {
    crate::tmp::track_path(std::env::temp_dir().join(format!(
        "a2-ephyra-lvp-{}-{}",
        std::process::id(),
        mode.tag()
    )))
}

fn build_exe(mode: LvpMut) -> Result<PathBuf, String> {
    let tree = lvp_tree()?;
    let dir = build_dir(mode);
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let p = tree.join("apps/maux/lsslot_core.h");
    let mut core = std::fs::read_to_string(&p).map_err(|e| format!("read {}: {e}", p.display()))?;
    match mode {
        LvpMut::ViaReadsT1C => {
            core = patch(
                &core,
                "unsigned char latch = LSS_IO_RD(p, LSS_VIA_T1LL);",
                "unsigned char latch = LSS_IO_RD(p, 0x04); /* A2-1268 mutation: a T1C-L read steals the kernel's IRQ ack */",
                "ViaReadsT1C",
            )?;
        }
        LvpMut::ViaWritesT1CH => {
            core = patch(
                &core,
                "LSS_IO_WR(p, LSS_VIA_T1LL, LSS_VIA_ECHO1);",
                "{ LSS_IO_WR(p, 0x05, 0x00); LSS_IO_WR(p, LSS_VIA_T1LL, LSS_VIA_ECHO1); } /* A2-1268 mutation: a T1C-H write restarts T1 */",
                "ViaWritesT1CH",
            )?;
        }
        LvpMut::ViaNoRestore => {
            core = patch(
                &core,
                "LSS_IO_WR(p, LSS_VIA_T1LL, latch);      /* put the latch back: T1 untouched */",
                "(void)latch; /* A2-1268 mutation: the captured latch is never written back */",
                "ViaNoRestore",
            )?;
        }
        LvpMut::ViaRestoresEcho1 => {
            core = patch(
                &core,
                "LSS_IO_WR(p, LSS_VIA_T1LL, latch);      /* put the latch back: T1 untouched */",
                "(void)latch; LSS_IO_WR(p, LSS_VIA_T1LL, LSS_VIA_ECHO1); /* A2-1268 mutation: restores the echo, not the latch */",
                "ViaRestoresEcho1",
            )?;
        }
        LvpMut::ViaSkipsIer => {
            core = patch(
                &core,
                "ok = (LSS_IO_RD(p, LSS_VIA_IER) & 0x80) != 0;",
                "ok = 1; /* A2-1268 mutation: the IER signature is never read */",
                "ViaSkipsIer",
            )?;
        }
        LvpMut::ViaOneEcho => {
            core = patch(
                &core,
                "if (LSS_IO_RD(p, LSS_VIA_T1LL) == LSS_VIA_ECHO2)\n            ok = (LSS_IO_RD(p, LSS_VIA_IER) & 0x80) != 0;",
                "ok = (LSS_IO_RD(p, LSS_VIA_IER) & 0x80) != 0; /* A2-1268 mutation: one echo is enough */",
                "ViaOneEcho",
            )?;
        }
        LvpMut::ViaEcho2IsEcho1 => {
            core = patch(
                &core,
                "#define LSS_VIA_ECHO2  0x5A",
                "#define LSS_VIA_ECHO2  0xA5 /* A2-1268 mutation: the second echo is the first */",
                "ViaEcho2IsEcho1",
            )?;
        }
        LvpMut::GateIgnoresW5100 => {
            core = patch(
                &core,
                "return type == LSS_NONE && !w5100 && !internal;",
                "(void)w5100; return type == LSS_NONE && !internal; /* A2-1268 mutation */",
                "GateIgnoresW5100",
            )?;
        }
        LvpMut::GateIgnoresInternal => {
            core = patch(
                &core,
                "return type == LSS_NONE && !w5100 && !internal;",
                "(void)internal; return type == LSS_NONE && !w5100; /* A2-1268 mutation */",
                "GateIgnoresInternal",
            )?;
        }
        LvpMut::GateAnySlot => {
            core = patch(
                &core,
                "return type == LSS_NONE && !w5100 && !internal;",
                "(void)type; (void)w5100; (void)internal; return 1; /* A2-1268 mutation */",
                "GateAnySlot",
            )?;
        }
        LvpMut::Clean => {}
    }
    if !core.contains("static inline int lss_via")
        || !core.contains("static inline int lss_wants_via")
    {
        return Err("mutated source lost a contract marker".into());
    }
    std::fs::write(dir.join("lsslot_core.h"), &core).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("via_model.h"), LVP_MODEL).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("harness.c"), LVP_HARNESS).map_err(|e| e.to_string())?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("lvp");
    let st = Command::new(&gcc)
        .args(["-std=c99", "-Wall", "-Wextra", "-Werror", "-O2", "-I"])
        .arg(&dir)
        .arg(format!("-DLVP_BUILD_TAG=\"{}\"", mode.tag()))
        .arg(dir.join("harness.c"))
        .arg("-o")
        .arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!(
            "gcc lsslot_via_probe ({}) failed: {}",
            mode.tag(),
            String::from_utf8_lossy(&st.stderr)
        ));
    }
    Ok(exe)
}

fn exe(mode: LvpMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; 11] = [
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

fn render_script(case: &LvpCase) -> String {
    let mut s = String::new();
    for i in &case.inputs {
        match i.kind {
            0 => s.push_str(&format!("V {} {} {} {}\n", i.a, i.b, i.c, i.d)),
            _ => s.push_str(&format!("G {} {} {} {}\n", i.a, i.b, i.c, i.d)),
        }
    }
    s
}

fn run_script(exe: &Path, mode: LvpMut, script: &str) -> Result<Vec<u8>, String> {
    use std::io::Write as _;
    let mut child = Command::new(exe)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| format!("spawn lsslot_via_probe harness: {e}"))?;
    child
        .stdin
        .as_mut()
        .ok_or("no stdin")?
        .write_all(script.as_bytes())
        .map_err(|e| format!("write lsslot_via_probe harness: {e}"))?;
    let out = child
        .wait_with_output()
        .map_err(|e| format!("wait lsslot_via_probe harness: {e}"))?;
    if !out.status.success() {
        return Err(format!(
            "lsslot_via_probe harness exit {:?}: {}",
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
pub struct LvpRec {
    pub kind: u8,
    pub ok: u8,
    pub rd_mask: u32,
    pub wr_mask: u32,
    pub first6: u8,
    pub last6: u8,
    pub nwr6: u32,
    pub t1r: u32,
    pub t1w: u32,
    pub t1ch: u32,
    pub nrd6: u32,
    pub nrd14: u32,
    /// `G`: the `lss_wants_via` result.
    pub wants: u8,
}

impl Default for LvpRec {
    fn default() -> Self {
        LvpRec {
            kind: 0,
            ok: 0,
            rd_mask: 0,
            wr_mask: 0,
            first6: 0,
            last6: 0,
            nwr6: 0,
            t1r: 0,
            t1w: 0,
            t1ch: 0,
            nrd6: 0,
            nrd14: 0,
            wants: 0,
        }
    }
}

pub fn parse_output(text: &str) -> Result<Vec<LvpRec>, String> {
    let mut out: Vec<LvpRec> = Vec::new();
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
                out.push(LvpRec {
                    kind: f[1].parse().map_err(|_| format!("bad kind {line:?}"))?,
                    ..Default::default()
                });
            }
            "V" => {
                let cur = out.last_mut().ok_or_else(|| format!("V before X"))?;
                let f: Vec<&str> = line.split_whitespace().collect();
                if f.len() != 12 {
                    return Err(format!("bad V {line:?}"));
                }
                let p = |i: usize| -> Result<u32, String> {
                    f[i].parse()
                        .map_err(|_| format!("bad V field {i} {line:?}"))
                };
                cur.ok = p(1)? as u8;
                cur.rd_mask = p(2)?;
                cur.wr_mask = p(3)?;
                cur.first6 = p(4)? as u8;
                cur.last6 = p(5)? as u8;
                cur.nwr6 = p(6)?;
                cur.t1r = p(7)?;
                cur.t1w = p(8)?;
                cur.t1ch = p(9)?;
                cur.nrd6 = p(10)?;
                cur.nrd14 = p(11)?;
            }
            "G" => {
                let cur = out.last_mut().ok_or_else(|| format!("G before X"))?;
                cur.wants = line[2..]
                    .trim()
                    .parse()
                    .map_err(|_| format!("bad G {line:?}"))?;
            }
            "E" => return Err(format!("harness error {line:?}")),
            _ => {}
        }
    }
    Ok(out)
}

// ---- the reference specification ----

struct RefBus {
    kind: u8,
    latch: u8,
    ier: u8,
    t1: u8,
    rd_mask: u32,
    wr_mask: u32,
    nrd6: u32,
    nrd14: u32,
    nwr6: u32,
    t1r: u32,
    t1w: u32,
    t1ch: u32,
    first6: u8,
    last6: u8,
}

impl RefBus {
    fn new(a: u8, b: u8, c: u8, d: u8) -> Self {
        let kind = a & 3;
        RefBus {
            kind,
            latch: if kind == 2 { 0xA5 } else { b },
            ier: c,
            t1: d,
            rd_mask: 0,
            wr_mask: 0,
            nrd6: 0,
            nrd14: 0,
            nwr6: 0,
            t1r: 0,
            t1w: 0,
            t1ch: 0,
            first6: 0,
            last6: 0,
        }
    }

    fn rd(&mut self, off: u8) -> u8 {
        let v = match self.kind {
            0 => match off {
                LVP_IER => self.ier | 0x80,
                LVP_T1CL => self.t1,
                _ => self.latch,
            },
            1 => match off {
                LVP_IER => self.ier & 0x7F,
                LVP_T1CL => self.t1,
                _ => self.latch,
            },
            2 => 0xA5,
            _ => 0x00,
        };
        if off == LVP_T1CL {
            self.t1 = self.t1.wrapping_sub(1);
        }
        self.rd_mask |= 1 << (off & 0x0F);
        match off {
            LVP_T1LL => {
                if self.nrd6 == 0 {
                    self.first6 = v;            // what the bus returned
                }
                self.nrd6 += 1;
            }
            LVP_IER => self.nrd14 += 1,
            LVP_T1CL => self.t1r += 1,
            _ => {}
        }
        v
    }

    fn wr(&mut self, off: u8, v: u8) {
        self.wr_mask |= 1 << (off & 0x0F);
        if off == LVP_T1LL {
            self.nwr6 += 1;
            self.last6 = v;
            if self.kind == 0 || self.kind == 1 {
                self.latch = v;
            }
            if self.kind == 2 {
                self.latch = 0xA5;
            }
        } else if off == LVP_T1CL {
            self.t1w += 1;
            self.t1 = v;
        } else if off == LVP_T1CH {
            self.t1ch += 1;
        }
    }
}

/// The documented probe sequence over the same bus model.
pub fn ref_via(a: u8, b: u8, c: u8, d: u8) -> LvpRec {
    let mut m = RefBus::new(a, b, c, d);
    let latch = m.rd(LVP_T1LL);
    let mut ok = 0u8;
    m.wr(LVP_T1LL, LVP_ECHO1);
    if m.rd(LVP_T1LL) == LVP_ECHO1 {
        m.wr(LVP_T1LL, LVP_ECHO2);
        if m.rd(LVP_T1LL) == LVP_ECHO2 {
            ok = (m.rd(LVP_IER) & 0x80 != 0) as u8;
        }
    }
    m.wr(LVP_T1LL, latch);
    LvpRec {
        kind: 0,
        ok,
        rd_mask: m.rd_mask,
        wr_mask: m.wr_mask,
        first6: m.first6,
        last6: m.last6,
        nwr6: m.nwr6,
        t1r: m.t1r,
        t1w: m.t1w,
        t1ch: m.t1ch,
        nrd6: m.nrd6,
        nrd14: m.nrd14,
        wants: 0,
    }
}

/// `lss_wants_via(type, w5100, internal)`.
pub fn ref_gate(a: u8, b: u8, c: u8, _d: u8) -> u8 {
    u8::from(a == 0 && b == 0 && c == 0)
}

pub fn ref_replay(case: &LvpCase) -> Vec<LvpRec> {
    case.inputs
        .iter()
        .map(|i| {
            if i.kind == 0 {
                ref_via(i.a, i.b, i.c, i.d)
            } else {
                LvpRec {
                    kind: 1,
                    wants: ref_gate(i.a, i.b, i.c, i.d),
                    ..Default::default()
                }
            }
        })
        .collect()
}

#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct LvpChecks {
    pub access: bool,
    pub restore: bool,
    pub echo: bool,
    pub gate: bool,
    pub pin: bool,
    pub replay: bool,
}

#[derive(Clone, Debug, Serialize)]
pub struct LvpRun {
    pub checks: LvpChecks,
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub inputs: usize,
    pub records: usize,
    #[serde(skip)]
    pub dut: Vec<LvpRec>,
    #[serde(skip)]
    pub refs: Vec<LvpRec>,
}

fn compute_checks(dut: &[LvpRec], refs: &[LvpRec], replay: bool) -> LvpChecks {
    let mut c = LvpChecks {
        replay,
        pin: pins_ok(),
        ..Default::default()
    };
    if dut.len() != refs.len() {
        return c;
    }
    c.access = true;
    c.restore = true;
    c.echo = true;
    c.gate = true;
    for (d, r) in dut.iter().zip(refs.iter()) {
        if d.kind != r.kind {
            c.access = false;
            c.restore = false;
            c.echo = false;
            c.gate = false;
            continue;
        }
        match d.kind {
            0 => {
                if d.rd_mask & !LVP_RD_ALLOWED != 0
                    || d.wr_mask & !LVP_WR_ALLOWED != 0
                    || d.t1r != 0
                    || d.t1w != 0
                    || d.t1ch != 0
                {
                    c.access = false;
                }
                if d.nwr6 < 1 || d.last6 != d.first6 {
                    c.restore = false;
                }
                if d.ok != r.ok || d.nrd6 != r.nrd6 || d.nrd14 != r.nrd14 {
                    c.echo = false;
                }
            }
            1 => {
                if d.wants != r.wants {
                    c.gate = false;
                }
            }
            _ => {}
        }
    }
    c
}

/// Differential run: the pinned A2-1250 code against the reference model.
pub fn run_lvp(case: &LvpCase, mode: LvpMut) -> Result<LvpRun, String> {
    if !case.in_support() {
        return Err("lsslot_via_probe case out of support".into());
    }
    let exe = exe(mode)?;
    let script = render_script(case);
    let out1 = run_script(exe, mode, &script)?;
    let out2 = run_script(exe, mode, &script)?;
    let replay = out1 == out2;
    let text = String::from_utf8_lossy(&out1);
    let dut = parse_output(&text)?;
    let refs = ref_replay(case);
    let checks = compute_checks(&dut, &refs, replay);
    let order: [(&str, bool); 6] = [
        ("access", checks.access),
        ("restore", checks.restore),
        ("echo", checks.echo),
        ("gate", checks.gate),
        ("pin", checks.pin),
        ("replay", checks.replay),
    ];
    let sig = order
        .iter()
        .find(|(_, ok)| !*ok)
        .map(|(n, _)| format!("lvp:{n}"));
    Ok(LvpRun {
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
pub fn diff_report(case: &LvpCase) -> Result<String, String> {
    let run = run_lvp(case, LvpMut::Clean)?;
    let mut rep = String::new();
    if run.dut.len() != run.refs.len() {
        rep.push_str(&format!("records: {} vs {}\n", run.dut.len(), run.refs.len()));
    }
    for (i, (d, r)) in run.dut.iter().zip(run.refs.iter()).enumerate() {
        if d.kind != r.kind {
            rep.push_str(&format!("rec[{i}] kind: {} vs {}\n", d.kind, r.kind));
            continue;
        }
        match d.kind {
            0 => {
                let allow_rd = d.rd_mask & !LVP_RD_ALLOWED;
                let allow_wr = d.wr_mask & !LVP_WR_ALLOWED;
                if allow_rd != 0 || allow_wr != 0 || d.t1r + d.t1w + d.t1ch != 0 {
                    rep.push_str(&format!(
                        "rec[{i}] access: rd={:#06x} wr={:#06x} t1r={} t1w={} t1ch={}\n",
                        d.rd_mask, d.wr_mask, d.t1r, d.t1w, d.t1ch
                    ));
                }
                if d.nwr6 < 1 || d.last6 != d.first6 {
                    rep.push_str(&format!(
                        "rec[{i}] restore: nwr6={} first6={:#04x} last6={:#04x}\n",
                        d.nwr6, d.first6, d.last6
                    ));
                }
                if d.ok != r.ok || d.nrd6 != r.nrd6 || d.nrd14 != r.nrd14 {
                    rep.push_str(&format!(
                        "rec[{i}] echo: C ok={} nrd6={} nrd14={} ref ok={} nrd6={} nrd14={}\n",
                        d.ok, d.nrd6, d.nrd14, r.ok, r.nrd6, r.nrd14
                    ));
                }
            }
            1 => {
                if d.wants != r.wants {
                    rep.push_str(&format!(
                        "rec[{i}] gate: C {} ref {}\n",
                        d.wants, r.wants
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
/// (the latch capture reads T1C-L, the kernel's IRQ ack).
pub fn run_lvp_clean(case: &LvpCase, mutate: bool) -> Result<LvpRun, String> {
    run_lvp(case, if mutate { LvpMut::ViaReadsT1C } else { LvpMut::Clean })
}

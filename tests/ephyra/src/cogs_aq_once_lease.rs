//! ROCK Slice 77 `cogs_aq_once_lease` (A2-1417): pin the A2-1413/A2-1415
//! `cogs_aq_*_once()` helpers (`sdk/maux/common/cogs_async.c` @ `ca1cd2c1`)
//! and the A2-1361 `cogs_time.h` clock conversion HOST-side by compiling
//! the real `cogs_async.c` + `cogs_time.h` from a temp copy against a
//! scripted fake FIFO and comparing every transcript line with an
//! independent Rust model:
//!   - single-owner FIFO lease invariants: `cogs_aq_open` acquires, and
//!     `hash_once`/`random_once`/`time_once` release on every path
//!     (happy reply, `$93` ERROR, short reply, deadline, build/submit
//!     failure, absent `ENODEV` / busy `EBUSY` with zero FIFO writes);
//!   - stray async events (`DATA $91`, foreign opcodes) are skipped
//!     without corrupting the reply or leaking the lease;
//!   - `RANDOM $31` chunking above 255 bytes and the short-reply refusal;
//!   - `cogs_time.h` differential over boundary timestamps (pre-1904,
//!     1904-epoch, 1970, Y2038, `COGS_UNIX_MAX`, `$FFFFFFFF`), the tz
//!     sign, short payloads, and `cogs_choose_time` precedence.
//!
//! Fifteen targeted mutations of temp copies of the pinned sources must
//! all be killed by the witness bundle. A2-1423 syncs the slice to the
//! A2-1422 fix (`fd0e9ab2`): a short `$B0` HASH reply is now terminal
//! (`cogs_aq_hash_once` breaks, closes and releases the lease), so the
//! short case is back in the generator and `HashShortReplyNoBreak`
//! reverts the fix -- killed through the bounded driver watchdog.

use crate::case::{CaCase, CA_MAX_INPUTS};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::OnceLock;

/// `sdk/maux/common/cogs_async.c` at the pinned A2-1415 tree.
pub const CA_ASYNC_SHA: &str =
    "5ad4b5af233965e08102d3e2fdaf145536a61d1f86a599c4ddd3a8ce30a61c15";
/// `sdk/maux/include/cogs.h` at the pinned A2-1415 tree.
pub const CA_COGS_H_SHA: &str =
    "52f3762b905df660bb64aff98e7309dbddcf384b3963563d5663769120d69240";
/// `apps/maux/cogs_time.h` at the pinned A2-1415 tree.
pub const CA_TIME_H_SHA: &str =
    "8851a9a56039fefe8543874cb2b4c96995bd2929a2be44f9ef28ca35e5313cd8";

const REL_ASYNC: &str = "sdk/maux/common/cogs_async.c";
const REL_COGS_H: &str = "sdk/maux/include/cogs.h";
const REL_TIME_H: &str = "apps/maux/cogs_time.h";

/// Resolve the pinned A2-1422 tree (`$A2_COGS_AQ_TREE`, sibling `a2-1422`,
/// then `a2-1415`/`a2-1413`, then root) by the `cogs_async.c` pin.
pub fn ca_tree() -> Result<PathBuf, String> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_COGS_AQ_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1422"));
        cands.push(parent.join("a2-1415"));
        cands.push(parent.join("a2-1413"));
    }
    cands.push(root);
    let mut tried = Vec::new();
    for p in cands {
        let bytes = std::fs::read(p.join(REL_ASYNC)).unwrap_or_default();
        if crate::sha256::sha256_hex(&bytes) == CA_ASYNC_SHA {
            return Ok(p);
        }
        tried.push(p.display().to_string());
    }
    Err(format!(
        "no pinned cogs_async tree ({}); set A2_COGS_AQ_TREE",
        tried.join(", ")
    ))
}

/// Fail-closed source pins against the pinned A2-1415 bytes.
pub fn ca_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let core = String::from_utf8_lossy(&rd(REL_ASYNC)).into_owned();
    let time = String::from_utf8_lossy(&rd(REL_TIME_H)).into_owned();
    vec![
        ("cogs_async.c", crate::sha256::sha256_hex(&rd(REL_ASYNC)) == CA_ASYNC_SHA),
        ("cogs.h", crate::sha256::sha256_hex(&rd(REL_COGS_H)) == CA_COGS_H_SHA),
        ("cogs_time.h", crate::sha256::sha256_hex(&rd(REL_TIME_H)) == CA_TIME_H_SHA),
        ("cogs_aq_time_once", core.contains("int cogs_aq_time_once(")),
        ("cogs_aq_random_once", core.contains("int cogs_aq_random_once(")),
        ("cogs_aq_hash_once", core.contains("int cogs_aq_hash_once(")),
        ("reply op|0x80", core.contains("unsigned char want = (unsigned char)(op | 0x80);")),
        ("short $B0 breaks", core.contains("a short $B0 reply is terminal")),
        ("RANDOM chunk cap", core.contains("len - done > COGS_RANDOM_MAX")),
        ("COGS_EPOCH_1904 2082844800", time.contains("#define COGS_EPOCH_1904       2082844800UL")),
        ("COGS_UNIX_MAX 4102444800", time.contains("#define COGS_UNIX_MAX         4102444800UL")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match ca_tree() {
        Ok(t) => ca_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

// ---- mutations -----------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum CaMut {
    Clean,
    TimeWantOp,
    TimeNoCloseOk,
    TimeNoCloseFail,
    TimeClamp,
    TimeOutLen,
    TimeCopyOff,
    TimeReturnOne,
    RandomShortOk,
    RandomChunkCap,
    RandomBuildOff,
    RandomDoneOne,
    HashShortReplyNoBreak,
    TimeEpoch,
    TimeTzSign,
    TimeShortLocal,
}

pub const CA_MUTATIONS: [CaMut; 15] = [
    CaMut::TimeWantOp,
    CaMut::TimeNoCloseOk,
    CaMut::TimeNoCloseFail,
    CaMut::TimeClamp,
    CaMut::TimeOutLen,
    CaMut::TimeCopyOff,
    CaMut::TimeReturnOne,
    CaMut::RandomShortOk,
    CaMut::RandomChunkCap,
    CaMut::RandomBuildOff,
    CaMut::RandomDoneOne,
    CaMut::HashShortReplyNoBreak,
    CaMut::TimeEpoch,
    CaMut::TimeTzSign,
    CaMut::TimeShortLocal,
];

impl CaMut {
    fn tag(self) -> &'static str {
        match self {
            CaMut::Clean => "clean",
            CaMut::TimeWantOp => "time_want_op",
            CaMut::TimeNoCloseOk => "time_no_close_ok",
            CaMut::TimeNoCloseFail => "time_no_close_fail",
            CaMut::TimeClamp => "time_clamp",
            CaMut::TimeOutLen => "time_out_len",
            CaMut::TimeCopyOff => "time_copy_off",
            CaMut::TimeReturnOne => "time_return_one",
            CaMut::RandomShortOk => "random_short_ok",
            CaMut::RandomChunkCap => "random_chunk_cap",
            CaMut::RandomBuildOff => "random_build_off",
            CaMut::RandomDoneOne => "random_done_one",
            CaMut::HashShortReplyNoBreak => "hash_short_no_break",
            CaMut::TimeEpoch => "time_epoch",
            CaMut::TimeTzSign => "time_tz_sign",
            CaMut::TimeShortLocal => "time_short_local",
        }
    }
    fn index(self) -> usize {
        if self == CaMut::Clean {
            return 0;
        }
        CA_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
    /// 0 = cogs_async.c, 2 = cogs_time.h.
    fn file(self) -> u8 {
        match self {
            CaMut::TimeEpoch | CaMut::TimeTzSign | CaMut::TimeShortLocal => 2,
            _ => 0,
        }
    }
}

fn patched(src: &str, mode: CaMut) -> Result<String, String> {
    let one = |old: &str, new: &str| -> Result<String, String> {
        if src.matches(old).count() != 1 {
            return Err(format!("patch anchor {:?} not unique ({})", old, src.matches(old).count()));
        }
        Ok(src.replacen(old, new, 1))
    };
    match mode {
        CaMut::Clean => Ok(src.to_string()),
        CaMut::TimeWantOp => one(
            "unsigned char want = (unsigned char)(op | 0x80);",
            "unsigned char want = (unsigned char)op;",
        ),
        CaMut::TimeNoCloseOk => one(
            "            memcpy(out, cogs_aq_payload(aq), n);\n            *out_len = n;\n            cogs_aq_close(aq);\n            return 0;",
            "            memcpy(out, cogs_aq_payload(aq), n);\n            *out_len = n;\n            return 0;",
        ),
        CaMut::TimeNoCloseFail => one(
            "fail:\n    cogs_aq_close(aq);\n    return -1;\n}\n\n#ifdef COGS_LC",
            "fail:\n    return -1;\n}\n\n#ifdef COGS_LC",
        ),
        CaMut::TimeClamp => one(
            "            unsigned n = ev.len < cap ? ev.len : cap;",
            "            unsigned n = ev.len;",
        ),
        CaMut::TimeOutLen => one(
            "            *out_len = n;",
            "            *out_len = ev.len;",
        ),
        CaMut::TimeCopyOff => one(
            "            memcpy(out, cogs_aq_payload(aq), n);",
            "            memcpy(out, cogs_aq_payload(aq) + 1, n);",
        ),
        CaMut::TimeReturnOne => one(
            "            memcpy(out, cogs_aq_payload(aq), n);\n            *out_len = n;\n            cogs_aq_close(aq);\n            return 0;",
            "            memcpy(out, cogs_aq_payload(aq), n);\n            *out_len = n;\n            cogs_aq_close(aq);\n            return 1;",
        ),
        CaMut::RandomShortOk => one(
            "                if (cogs_aq_random_parse(cogs_aq_payload(aq), ev.len,\n                                         out + done, want) != 0)\n                    goto fail;",
            "                if (cogs_aq_random_parse(cogs_aq_payload(aq), ev.len,\n                                         out + done, want) != 0)\n                    { }",
        ),
        CaMut::RandomChunkCap => one(
            "COGS_RANDOM_MAX ? COGS_RANDOM_MAX",
            "256u ? 256u",
        ),
        CaMut::RandomBuildOff => one(
            "cogs_aq_random_build(want, req, sizeof req)",
            "cogs_aq_random_build(want + 1, req, sizeof req)",
        ),
        CaMut::RandomDoneOne => one(
            "                done += want;\n                break;",
            "                done += 1;\n                break;",
        ),
        CaMut::HashShortReplyNoBreak => one(
            "            break;          /* a short $B0 reply is terminal: fall back */",
            "            /* a short $B0 reply is terminal: fall back */",
        ),
        CaMut::TimeEpoch => one(
            "#define COGS_EPOCH_1904       2082844800UL",
            "#define COGS_EPOCH_1904       2208988800UL",
        ),
        CaMut::TimeTzSign => one(
            "        u = base - (unsigned long)off;",
            "        u = base + (unsigned long)off;",
        ),
        CaMut::TimeShortLocal => one(
            "    if (n < 6u || p[0] == 0)",
            "    if (n < 5u || p[0] == 0)",
        ),
    }
}

fn build_exe(mode: CaMut) -> Result<PathBuf, String> {
    let tree = ca_tree()?;
    let dir = std::env::temp_dir().join(format!(
        "a2-ephyra-ca-build-{}-{}",
        std::process::id(),
        mode.tag()
    ));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let rd = |rel: &str| -> Result<String, String> {
        Ok(String::from_utf8_lossy(&std::fs::read(tree.join(rel)).map_err(|e| e.to_string())?).into_owned())
    };
    let mut files: Vec<(&str, String)> = vec![
        ("cogs_async.c", rd(REL_ASYNC)?),
        ("cogs.h", rd(REL_COGS_H)?),
        ("cogs_time.h", rd(REL_TIME_H)?),
    ];
    if mode != CaMut::Clean {
        let idx = mode.file() as usize;
        let src = files[idx].1.clone();
        files[idx].1 = patched(&src, mode)?;
    }
    for (name, content) in &files {
        std::fs::write(dir.join(name), content).map_err(|e| e.to_string())?;
    }
    std::fs::write(dir.join("driver.c"), DRIVER_C).map_err(|e| e.to_string())?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("ca_driver");
    let inc = format!("-I{}", dir.display());
    let st = Command::new(&gcc)
        .args(["-std=gnu99", "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-unused-function", "-no-pie"])
        .arg(&inc)
        .arg(dir.join("driver.c"))
        .arg(dir.join("cogs_async.c"))
        .arg("-o")
        .arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!(
            "gcc cogs_aq_once_lease ({}) failed: {}",
            mode.tag(),
            String::from_utf8_lossy(&st.stderr)
        ));
    }
    Ok(exe)
}

fn exe(mode: CaMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; 16] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
    ];
    S[mode.index()].get_or_init(|| build_exe(mode)).as_ref().map_err(|e| e.clone())
}

/// One tripwire per mutation family (the bundle must kill every mutant).
pub fn ca_witness_case() -> CaCase {
    CaCase { inputs: crate::case::ca_witness_inputs() }
}

pub const CA_MAX: usize = CA_MAX_INPUTS;

// ---- the Rust model ------------------------------------------------------

const EIO: i32 = 5;
const EBUSY: i32 = 16;
const ENODEV: i32 = 19;
const EBADF: i32 = 9;

#[derive(Clone, Debug, PartialEq, Eq)]
enum Ev {
    Reply(u8, usize),
    Stray,
}

struct Sim {
    lease: bool,
    lease_err: i32,
    acq: u32,
    rel: u32,
    sn: u32,
    recv: u32,
    clock: u64,
    q: Vec<Ev>,
    state: u8,
    deadline: u64,
    last_len: usize,
}

impl Sim {
    fn open(&mut self) -> Result<(), i32> {
        if self.lease_err != 0 {
            return Err(self.lease_err);
        }
        if self.lease {
            return Err(EBUSY);
        }
        self.lease = true;
        self.acq += 1;
        self.state = 1;
        Ok(())
    }
    fn submit(&mut self, timeout_ms: u64) {
        self.sn += 1;
        self.state = 2;
        self.deadline = if timeout_ms != 0 { self.clock + timeout_ms } else { 0 };
    }
    /// Poll once: `Some(kind)` or `None` (nothing yet, the caller idles).
    fn poll(&mut self) -> Option<u8> {
        if self.state == 2 && self.deadline != 0 && self.clock >= self.deadline {
            self.state = 4;
            return Some(0xFE);
        }
        if self.q.is_empty() {
            return None;
        }
        self.recv += 1;
        match self.q.remove(0) {
            Ev::Reply(op, len) => {
                self.last_len = len;
                if op == 0x93 {
                    self.state = 4;
                }
                Some(op)
            }
            Ev::Stray => Some(0x91),
        }
    }
    fn close(&mut self) {
        if self.state != 0 {
            if self.lease {
                self.lease = false;
                self.rel += 1;
            }
            self.state = 0;
            self.deadline = 0;
        }
    }
}

fn pat(i: usize) -> u8 {
    (i as u32 * 31 + 7) as u8
}

fn fnv32(bytes: &[u8]) -> u32 {
    let mut h: u32 = 0x811c9dc5;
    for &b in bytes {
        h ^= b as u32;
        h = h.wrapping_mul(0x01000193);
    }
    h
}

const CAPS: [usize; 6] = [0, 1, 2, 4, 6, 8];

fn request_op(kind: u32, a: u32) -> u8 {
    match kind {
        0 => match a {
            0 => 0x05,
            1 => 0x0F,
            _ => 0x06,
        },
        1 => 0x31,
        _ => 0x30,
    }
}

fn reply_op(kind: u32, a: u32) -> u8 {
    request_op(kind, a) | 0x80
}

fn reply_len(kind: u32, a: u32) -> usize {
    match kind {
        0 => match a {
            0 => 4,
            1 => 6,
            _ => 5,
        },
        1 => a as usize,
        _ => 32,
    }
}

/// Queue the events the driver pushes for one scenario.
fn queue(s: &mut Sim, kind: u32, event: u32, a: u32, want: u8, rlen: usize) {
    let chunked = kind == 1 && a > 255;
    let push_reply = |s: &mut Sim, short: bool| {
        if chunked {
            s.q.push(Ev::Reply(want, 255));
            let second = (a - 255) as usize;
            s.q.push(Ev::Reply(want, if short { second - 1 } else { second }));
        } else {
            s.q.push(Ev::Reply(want, if short { rlen.saturating_sub(1) } else { rlen }));
        }
    };
    match event {
        0 => push_reply(s, false),
        1 => push_reply(s, true),
        2 => s.q.push(Ev::Reply(0x93, 2)),
        3 => {
            s.q.push(Ev::Stray);
            push_reply(s, false);
        }
        4 => {
            s.q.push(Ev::Stray);
            s.q.push(Ev::Stray);
            push_reply(s, false);
        }
        5 => {}
        6 => {
            s.q.push(Ev::Reply(want ^ 0x0A, 4));
            push_reply(s, false);
        }
        _ => {
            s.q.push(Ev::Stray);
            s.q.push(Ev::Reply(0x93, 2));
        }
    }
}

/// Expected transcript line for one scenario, mirrored from the C driver.
fn model(kind: u32, lease: u32, event: u32, a: u32, b: u32, c: u32) -> String {
    if kind == 4 {
        return model_header(lease, event);
    }
    let mut s = Sim {
        lease: false,
        lease_err: 0,
        acq: 0,
        rel: 0,
        sn: 0,
        recv: 0,
        clock: 0,
        q: Vec::new(),
        state: 0,
        deadline: 0,
        last_len: 0,
    };
    if lease == 1 {
        s.lease_err = ENODEV;
    }
    if lease == 2 {
        s.lease = true;
    }
    let op = request_op(kind, a);
    let want = op | 0x80;
    let rlen = reply_len(kind, a);
    queue(&mut s, kind, event, a, want, rlen);
    let deadline: u64 = if c == 1 { 10 } else { 1000 };
    let opened = s.open().is_ok();
    let mut rc: i32 = -1;
    let mut errno: i32 = 0;
    let mut n: usize = 0;
    let mut out: Vec<u8> = Vec::new();
    if kind == 0 {
        if !opened {
            errno = EBADF;
        } else {
            s.submit(deadline);
            let cap = CAPS[(b as usize) % CAPS.len()];
            loop {
                match s.poll() {
                    None => s.clock += 100,
                    Some(k) => {
                        if k == want {
                            n = s.last_len.min(cap);   /* a short reply is copied */
                            out = (0..n).map(pat).collect();
                            rc = 0;
                            break;
                        }
                        if k == 0x93 || k == 0xFE {
                            break;
                        }
                    }
                }
            }
            s.close();
        }
    } else if kind == 1 {
        if a == 0 {
            rc = 0;                     /* nothing to fill: vacuous success */
            s.close();
        } else if !opened {
            errno = EBADF;
        } else {
            let mut remaining = a as usize;
            let mut done = false;
            while remaining > 0 && !done {
                let wantn = remaining.min(255);
                s.submit(deadline);
                loop {
                    match s.poll() {
                        None => s.clock += 100,
                        Some(k) => {
                            if k == want {
                                if s.last_len < wantn {
                                    errno = EIO;
                                    done = true;
                                } else {
                                    out.extend((0..wantn).map(pat));
                                    n += wantn;
                                    remaining -= wantn;
                                }
                                break;
                            }
                            if k == 0x93 || k == 0xFE {
                                done = true;
                                break;
                            }
                        }
                    }
                }
            }
            if !done && remaining == 0 {
                rc = 0;
            }
            s.close();
        }
    } else if kind == 2 {
        rc = if opened { 0 } else { -1 };
        errno = if lease == 1 {
            ENODEV
        } else if lease == 2 {
            EBUSY
        } else {
            0
        };
        s.close();
    } else {
        // hash_once: happy/ERROR/stray/deadline; a short $B0 is terminal (A2-1422).
        if !opened {
            errno = EBADF;
        } else {
            s.submit(deadline);
            loop {
                match s.poll() {
                    None => s.clock += 100,
                    Some(k) => {
                        if k == want {
                            if s.last_len >= 32 {   /* a short $B0 is terminal */
                                out = (0..32).map(pat).collect();
                                rc = 0;
                            }
                            break;
                        }
                        if k == 0x93 || k == 0xFE {
                            break;
                        }
                    }
                }
            }
            s.close();
        }
    }
    if kind == 2 {
        n = 0;                          /* open/close has no output */
    } else if rc != 0 {
        n = 0;                          /* the driver reports n only on 0 */
    } else if kind == 3 {
        n = 1;                          /* hash-ok sentinel */
    }
    let outf = if rc == 0 && kind != 2 { fnv32(&out) } else { 0 };
    format!(
        "{kind} {rc} {errno} {n} {} {} {} {} {} {}",
        s.state, s.sn, s.recv, s.acq, s.rel, outf
    )
}

const EPOCH: u32 = 2082844800;
const UMAX: u32 = 4102444800;
const TAB_SECS: [u64; 10] = [
    0,
    1,
    EPOCH as u64 - 1,
    EPOCH as u64,
    EPOCH as u64 + 1,
    1767225600 + EPOCH as u64,
    UMAX as u64 + EPOCH as u64,
    2147483647 + EPOCH as u64,
    0xFFFFFFFF,
    EPOCH as u64 + 86400,
];
const TAB_TZ: [i64; 7] = [0, 330, -480, 960, 961, -961, 1440];

/// The `cogs_time.h` differential: localtime (n=6 and n=5), TIME and the
/// choose precedence for one (seconds, tz) table row.
fn model_header(a: u32, b: u32) -> String {
    let si = (a as usize) % TAB_SECS.len();
    let ti = (b as usize) % TAB_TZ.len();
    let secs = TAB_SECS[si] as u32;
    let tz = TAB_TZ[ti];
    let loc_valid = si % 3 != 2;
    let mut lr: i32 = -1;
    let mut lo: u32 = 0;
    if loc_valid && secs >= EPOCH {
        let base = secs - EPOCH;
        let off = tz * 60;
        let u = if off >= 0 {
            if base < off as u32 {
                None
            } else {
                Some(base - off as u32)
            }
        } else {
            Some(base.wrapping_add((-off) as u32))
        };
        if let Some(u) = u {
            if u <= UMAX {
                lr = 0;
                lo = u;
            }
        }
    }
    let tm = secs.wrapping_sub(EPOCH);
    let (tr, to) = if tm == 0 || tm > UMAX { (-1, 0) } else { (0, tm) };
    let (cr, co) = if tr == 0 {
        (0, to)
    } else if lr == 0 {
        (0, lo)
    } else {
        (-1, 0)
    };
    format!("4 {lr} {lo} -1 0 {tr} {to} {cr} {co} 0")
}

fn run_case(case: &CaCase, mode: CaMut) -> Result<CaRun, String> {
    let exe_path = exe(mode)?;
    let mut input = String::new();
    let mut expected: Vec<String> = Vec::new();
    for i in &case.inputs {
        input.push_str(&format!("{} {} {} {} {} {}\n", i.kind, i.p0, i.p1, i.p2, i.p3, i.p4));
        expected.push(model(i.kind as u32, i.p0, i.p1, i.p2, i.p3, i.p4));
    }
    let sp = format!("{}-{}", std::process::id(), {
        static N: AtomicU64 = AtomicU64::new(0);
        N.fetch_add(1, Ordering::Relaxed)
    });
    let in_path = std::env::temp_dir().join(format!("a2-ephyra-ca-{sp}.in"));
    std::fs::write(&in_path, &input).map_err(|e| e.to_string())?;
    let fin = std::fs::File::open(&in_path).map_err(|e| e.to_string())?;
    // A2-1423: bounded watchdog -- a mutant that reintroduces the short
    // $B0 hang must die here, not block the suite (0 OOM, no hang).
    let timeout_ms: u64 = std::env::var("A2_CA_TIMEOUT_MS")
        .ok()
        .and_then(|v| v.parse().ok())
        .unwrap_or(5000);
    let mut child = Command::new(exe_path)
        .stdin(Stdio::from(fin))
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| format!("spawn driver: {e}"))?;
    let start = std::time::Instant::now();
    let status = loop {
        if let Some(st) = child.try_wait().map_err(|e| e.to_string())? {
            break st;
        }
        if start.elapsed().as_millis() as u64 > timeout_ms {
            let _ = child.kill();
            let _ = child.wait();
            let _ = std::fs::remove_file(&in_path);
            return Ok(CaRun { passed: false, failure_signature: Some("ca:timeout".into()), transcript_sha: String::new() });
        }
        std::thread::sleep(std::time::Duration::from_millis(5));
    };
    let mut stdout = String::new();
    {
        use std::io::Read;
        if let Some(mut o) = child.stdout.take() {
            o.read_to_string(&mut stdout).map_err(|e| e.to_string())?;
        }
    }
    let _ = std::fs::remove_file(&in_path);
    if !status.success() {
        return Ok(CaRun { passed: false, failure_signature: Some("ca:driver_crash".into()), transcript_sha: String::new() });
    }
    let actual: Vec<&str> = stdout.lines().collect();
    let mut failure: Option<String> = None;
    for i in 0..expected.len().max(actual.len()) {
        let e = expected.get(i).map(|s| s.as_str()).unwrap_or("");
        let a = actual.get(i).copied().unwrap_or("");
        if e != a {
            if std::env::var_os("A2_CA_DEBUG").is_some() {
                let inp_txt = input.lines().nth(i).unwrap_or("");
                eprintln!("CA MISMATCH line {i} ({inp_txt}): expected {e:?} actual {a:?}");
            }
            failure = Some(format!("ca:line{i}"));
            break;
        }
    }
    if failure.is_none() && actual.len() != expected.len() {
        failure = Some("ca:frame".into());
    }
    Ok(CaRun {
        passed: failure.is_none(),
        failure_signature: failure,
        transcript_sha: format!("{:08x}", fnv32(stdout.as_bytes())),
    })
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct CaRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

pub fn run_ca(case: &CaCase, mode: CaMut) -> Result<CaRun, String> {
    if !pins_ok() {
        return Err("cogs_aq_once_lease: source pins do not hold".into());
    }
    run_case(case, mode)
}

pub fn run_ca_clean(case: &CaCase, _mutate: bool) -> Result<CaRun, String> {
    run_case(case, CaMut::Clean)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = ca_witness_case();
        assert!(case.in_support());
        let r = run_ca(&case, CaMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = ca_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in CA_MUTATIONS {
            let r = run_ca(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            sigs.insert(r.failure_signature.expect("signature"));
        }
        assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
    }
}

const DRIVER_C: &str = r##"/* Host driver: the pinned A2-1413/A2-1415 cogs_aq_*_once() helpers on a
 * scripted fake FIFO, plus the A2-1361 cogs_time.h clock conversion.
 * One scenario per stdin line: kind lease event a b c
 * One transcript line per scenario:
 *   kind rc errno n state sent recv acq rel out
 * kind 0 = time_once (a = op 0 TIME/1 LOCALTIME/2 PREFS, b = cap, c = deadline)
 * kind 1 = random_once (a = len, c = deadline)
 * kind 2 = open/close (lease only)
 * kind 3 = hash_once (a = data len, c = deadline)
 * kind 4 = cogs_time.h differential (a = seconds index, b = tz index)
 */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cogs.h"
#include "cogs_time.h"

#define QMAX 8
#define SMAX 8
struct frame { unsigned char op; unsigned char payload[1100]; unsigned len; };
static struct fake {
    int lease; int lease_err; unsigned acq, rel, recv_n; unsigned long clock;
    struct frame q[QMAX]; int qh, qn; struct frame sent[SMAX]; int sn;
} F;
static struct cogs_aq AQ;

static int fx_acquire(void *ctx) {
    struct fake *f = (struct fake *)ctx;
    if (f->lease_err) { errno = f->lease_err; return -1; }
    if (f->lease) { errno = EBUSY; return -1; }
    f->lease = 1; ++f->acq; return 0;
}
static void fx_release(void *ctx) { struct fake *f = (struct fake *)ctx; f->lease = 0; ++f->rel; }
static int fx_send(void *ctx, const unsigned char *fr, unsigned len) {
    struct fake *f = (struct fake *)ctx; struct frame *s;
    if (!f->lease || f->sn >= SMAX) { errno = EBUSY; return -1; }
    s = &f->sent[f->sn]; s->op = fr[0];
    s->len = (unsigned)fr[1] | ((unsigned)fr[2] << 8);
    if (s->len > sizeof s->payload || len != 3 + s->len) { errno = EINVAL; return -1; }
    memcpy(s->payload, fr + 3, s->len); ++f->sn; return 0;
}
static int fx_recv(void *ctx, unsigned char *payload, unsigned cap, unsigned *len, unsigned char *op) {
    struct fake *f = (struct fake *)ctx; struct frame *r;
    if (!f->qn) return 0;
    r = &f->q[f->qh]; *op = r->op; *len = r->len;
    memcpy(payload, r->payload, r->len <= cap ? r->len : cap);
    f->qh = (f->qh + 1) % QMAX; --f->qn; ++f->recv_n; return 1;
}
static unsigned long fx_now(void *ctx) { return ((struct fake *)ctx)->clock; }
static const struct cogs_aq_xport XPORT = { fx_acquire, fx_release, fx_send, fx_recv, fx_now };

static unsigned char pat(unsigned i) { return (unsigned char)(i * 31u + 7u); }
static void push(unsigned char op, unsigned n) {
    struct frame *r;
    if (F.qn >= QMAX) return;
    r = &F.q[(F.qh + F.qn) % QMAX];
    r->op = op; r->len = n;
    for (unsigned i = 0; i < n; i++) r->payload[i] = pat(i);
    ++F.qn;
}
static void idle(void) { F.clock += 100; }
static uint32_t fnv(const unsigned char *p, unsigned n) {
    uint32_t h = 0x811c9dc5u;
    for (unsigned i = 0; i < n; i++) { h ^= p[i]; h *= 0x01000193u; }
    return h;
}

static const unsigned long T1904 = 2082844800UL;
static const unsigned long TAB_SECS[] = {
    0UL, 1UL, T1904 - 1UL, T1904, T1904 + 1UL,
    1767225600UL + T1904, 4102444800UL + T1904,
    2147483647UL + T1904, 0xFFFFFFFFUL, T1904 + 86400UL
};
static const int TAB_TZ[] = { 0, 330, -480, 960, 961, -961, 1440 };

static void reset(void) {
    memset(&F, 0, sizeof F);
    memset(&AQ, 0, sizeof AQ);
}

static unsigned request_op(unsigned kind, unsigned a) {
    if (kind == 0) return a == 0 ? 0x05 : (a == 1 ? 0x0F : 0x06);
    if (kind == 1) return 0x31;
    return 0x30;
}
static unsigned reply_len(unsigned kind, unsigned a) {
    if (kind == 0) return a == 0 ? 4 : (a == 1 ? 6 : 5);
    if (kind == 1) return a;
    return 32;
}

static void push_reply(unsigned kind, unsigned a, unsigned want, unsigned rlen, int short_reply) {
    if (kind == 1 && a > 255) {
        push((unsigned char)want, 255);
        unsigned second = a - 255;
        push((unsigned char)want, short_reply && second ? second - 1 : second);
    } else {
        push((unsigned char)want, short_reply && rlen ? rlen - 1 : rlen);
    }
}

static void queue_events(unsigned kind, unsigned event, unsigned a, unsigned want, unsigned rlen) {
    switch (event) {
    case 0: push_reply(kind, a, want, rlen, 0); break;
    case 1: push_reply(kind, a, want, rlen, 1); break;
    case 2: push(0x93, 2); break;
    case 3: push(0x91, 3); push_reply(kind, a, want, rlen, 0); break;
    case 4: push(0x91, 3); push(0x91, 2); push_reply(kind, a, want, rlen, 0); break;
    case 5: break;
    case 6: push((unsigned char)(want ^ 0x0A), 4); push_reply(kind, a, want, rlen, 0); break;
    default: push(0x91, 3); push(0x93, 2); break;
    }
}

int main(void) {
    char line[256];
    static unsigned char out[1200];
    static unsigned char md[32];

    while (fgets(line, sizeof line, stdin)) {
        unsigned kind, lease, event, a, b, c;
        if (sscanf(line, "%u %u %u %u %u %u", &kind, &lease, &event, &a, &b, &c) != 6)
            continue;
        reset();
        if (lease == 1) F.lease_err = ENODEV;
        if (lease == 2) F.lease = 1;

        if (kind == 4) {
            unsigned si = lease % (sizeof TAB_SECS / sizeof TAB_SECS[0]);
            unsigned ti = event % (sizeof TAB_TZ / sizeof TAB_TZ[0]);
            unsigned long secs = TAB_SECS[si];
            int tz = TAB_TZ[ti];
            unsigned char loc[6];
            loc[0] = (unsigned char)(si % 3 != 2);
            loc[1] = (unsigned char)(si % 2);
            loc[2] = (unsigned char)secs;
            loc[3] = (unsigned char)(secs >> 8);
            loc[4] = (unsigned char)(secs >> 16);
            loc[5] = (unsigned char)(secs >> 24);
            unsigned char tm[4];
            tm[0] = (unsigned char)(secs - T1904);
            tm[1] = (unsigned char)((secs - T1904) >> 8);
            tm[2] = (unsigned char)((secs - T1904) >> 16);
            tm[3] = (unsigned char)((secs - T1904) >> 24);
            unsigned long lo6 = 0, lo5 = 0, to = 0, co = 0;
            int lr6 = cogs_localtime_payload(loc, 6, tz, &lo6);
            int lr5 = cogs_localtime_payload(loc, 5, tz, &lo5);
            int tr = cogs_time_payload(tm, 4, &to);
            int cr = cogs_choose_time(tm, 4, loc, 6, tz, &co);
            printf("4 %d %lu %d %lu %d %lu %d %lu 0\n",
                   lr6, lr6 == 0 ? lo6 : 0UL, lr5, lr5 == 0 ? lo5 : 0UL,
                   tr, tr == 0 ? to : 0UL, cr, cr == 0 ? co : 0UL);
            continue;
        }

        unsigned op = request_op(kind, a);
        unsigned want = op | 0x80;
        unsigned rlen = reply_len(kind, a);
        queue_events(kind, event, a, want, rlen);

        errno = 0;
        int orc = cogs_aq_open(&AQ, &XPORT, &F);
        int rc = orc, errno_v = errno;
        unsigned n = 0;
        uint32_t outf = 0;
        unsigned deadline = c == 1 ? 10u : 1000u;

        if (kind == 0) {
            static const unsigned CAPS[] = { 0, 1, 2, 4, 6, 8 };
            unsigned cap = CAPS[b % 6];
            unsigned outlen = 0xDEADu;
            errno = 0;
            rc = cogs_aq_time_once(&AQ, (unsigned char)op, out, cap, &outlen, deadline, idle);
            errno_v = errno;
            if (rc == 0) { n = outlen; outf = fnv(out, n); }
        } else if (kind == 1) {
            errno = 0;
            rc = cogs_aq_random_once(&AQ, out, a, deadline, idle);
            errno_v = errno;
            if (rc == 0) { n = a; outf = fnv(out, n); }
        } else if (kind == 3) {
            static unsigned char data[1100];
            for (unsigned i = 0; i < a; i++) data[i] = pat(i);
            errno = 0;
            rc = cogs_aq_hash_once(&AQ, data, a, md, deadline, idle);
            errno_v = errno;
            if (rc == 0) { n = 1; outf = fnv(md, 32); }
        } else {
            cogs_aq_close(&AQ);
        }
        printf("%u %d %d %u %u %u %u %u %u %u\n", kind, rc, errno_v, n,
               (unsigned)AQ.state, (unsigned)F.sn, F.recv_n, F.acq, F.rel, outf);
    }
    return 0;
}
"##;

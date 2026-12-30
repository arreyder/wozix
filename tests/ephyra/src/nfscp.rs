//! ROCK-P2 `nfscp` slice (A2-1178): RFC 1094 NFSv2 / XDR client flows
//! against a deterministic in-process Rust UDP mock server (loopback,
//! ephemeral ports), differential against the real MAME-qualified
//! `apps/maux/nfscp.c` from the read-only A2-1156 worktree
//! (`$A2_NFSCP_C`; sibling `a2-1156/apps/maux/nfscp.c` default, the
//! in-repo `apps/maux/nfscp.c` merged-tree fallback).
//!
//! The mock implements the portmapper GETPORT, MOUNT v1 MNT and NFSv2
//! LOOKUP/GETATTR/READ/WRITE/CREATE/READDIR replies the client expects,
//! and can perturb one deterministic reply per case: truncation, stale
//! xid, NFS/accept status errors, MSG_DENIED, header-only packets,
//! oversized/short READ counts, malformed/cyclic READDIR lists and
//! dropped replies. A flow oracle mirrors the client's command paths
//! (`ls` READDIR, `cat`/`get` READ, `put` CREATE/WRITE with the EEXIST
//! fallback) and predicts rc, stdout and side effects exactly, so the
//! differential cannot pass vacuously: valid inputs must be rc=0 with
//! exact bytes, corrupted ones must fail closed with no hang and no
//! UBSan report.
//!
//! A2-1188 (client A2-1182 `a95bdbc`): READDIR is paginated per RFC
//! 1094 -- the mock returns at most `readdir_page` entries per reply and
//! the `value_follows=0` terminator is followed by the bool `eof` word;
//! the client carries the last entry's cookie into the next call and
//! stops on `eof=1`. The slice pins the whole failure surface: a
//! non-advancing cookie (`ReaddirCycle`), a page missing the `eof` word
//! (`ReaddirNoEof`), an entry missing its cookie (`ReaddirTrunc`) and
//! the 0x10000-page guard (`ReaddirCap`). Clean multi-page listings
//! must take exactly `ceil(entries/page)` READDIR RPCs (`pages_ok`), so
//! an `eof`-ignoring client cannot pass on a truncated first page.
//!
//! Named mutations patch a temp copy of the client: `Xid` drops the
//! reply-xid check (a stale reply is accepted), `Bounds` drops the READ
//! length check (a short data reply is copied past its payload) and
//! `NoEof` ignores the READDIR `eof` word (a multi-page listing stops
//! after the first page). All must fail and shrink to minimal witnesses.

use crate::case::{NfsCmd, NfsFault, NfsFlowCase, NfsProc};
use serde::{Deserialize, Serialize};
use std::collections::{BTreeMap, BTreeSet};
use std::io::Read as _;
use std::net::UdpSocket;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex, OnceLock};
use std::time::{Duration, Instant};

pub const NFS_TIMEOUT_MS: u64 = 8000;
/// The READDIR page-guard case answers ~65k RPCs (client guard = 0x10000
/// pages), so it gets its own watchdog.
pub const NFS_CAP_TIMEOUT_MS: u64 = 60000;
pub const NFSCP_IO: usize = 384;
pub const NFSCP_FH: usize = 32;

pub const NFSCP_REV: &str = "2e489bc35f6d2c09447928953b8b541601773f46";
fn nfscp_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: "apps/maux/nfscp.c", sha: "1926dbaafd677f8a16e180c68a8dfa98f4f8298286383eea291482df85d06c0c" },
    ]
}
pub fn nfscp_tree() -> Result<PathBuf, String> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_NFSCP_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1156")); }
    cands.push(root);
    crate::pin_tree::resolve_pinned_tree(&cands, NFSCP_REV, &nfscp_files())
}
pub fn nfscp_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    vec![
        ("apps/maux/nfscp.c sha", crate::sha256::sha256_hex(&std::fs::read(tree.join("apps/maux/nfscp.c")).unwrap_or_default()) == "1926dbaafd677f8a16e180c68a8dfa98f4f8298286383eea291482df85d06c0c"),
    ]
}
pub fn nfscp_c_path() -> Result<PathBuf, String> {
    if let Ok(p) = std::env::var("A2_NFSCP_C") {
        let p = PathBuf::from(p);
        if p.exists() { return Ok(p); }
        return Err(format!("A2_NFSCP_C={} does not exist", p.display()));
    }
    Ok(nfscp_tree()?.join("apps/maux/nfscp.c"))
}

/// One mutation of the client under test.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum NfsMut {
    Clean,
    /// `rpc_check` no longer compares the reply xid.
    Xid,
    /// `nfs_read` clamps a short count instead of failing closed.
    Bounds,
    /// `nfs_readdir` ignores the RFC 1094 `eof` word and stops after the
    /// first page (`*eof = 1`), so a multi-page listing is truncated.
    NoEof,
}

fn build_dir() -> PathBuf {
    crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-nfscp-{}", std::process::id())))
}

fn patch_source(text: &str, mode: NfsMut) -> Result<String, String> {
    match mode {
        NfsMut::Clean => Ok(text.to_string()),
        NfsMut::Xid => {
            let needle = "if (v != xid)\n        return 1;";
            if text.matches(needle).count() != 1 {
                return Err("xid mutation site not unique".into());
            }
            Ok(text.replace(needle, "if (0)\n        return 1;"))
        }
        NfsMut::Bounds => {
            let needle = "    if (count > plen - r.n) {\n        proto_why = \"short read data\";\n        errno = EIO;\n        return -1;\n    }";
            if text.matches(needle).count() != 1 {
                return Err("bounds mutation site not unique".into());
            }
            Ok(text.replace(needle, "    if (count > plen - r.n) {\n        count = plen - r.n;\n    }"))
        }
        NfsMut::NoEof => {
            let needle = "*eof = done != 0;";
            if text.matches(needle).count() != 1 {
                return Err("readdir eof mutation site not unique".into());
            }
            Ok(text.replace(needle, "*eof = 1;"))
        }
    }
}

fn build_exe(mode: NfsMut) -> Result<PathBuf, String> {
    let src = nfscp_c_path()?;
    let text = std::fs::read_to_string(&src).map_err(|e| format!("read {}: {e}", src.display()))?;
    let text = patch_source(&text, mode)?;
    let dir = build_dir();
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let tag = match mode {
        NfsMut::Clean => "clean",
        NfsMut::Xid => "xid",
        NfsMut::Bounds => "bounds",
        NfsMut::NoEof => "noeof",
    };
    let csrc = dir.join(format!("nfscp-{tag}.c"));
    std::fs::write(&csrc, text).map_err(|e| format!("write {}: {e}", csrc.display()))?;
    let exe = dir.join(format!("nfscp-{tag}"));
    let inc = src.parent().ok_or("source has no parent")?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let st = Command::new(&gcc)
        .args([
            "-std=gnu99",
            "-g",
            "-O1",
            "-Wall",
            "-Wextra",
            "-fsanitize=undefined",
            "-fno-sanitize-recover=all",
            "-DNFSCP_HOST",
        ])
        .arg("-I")
        .arg(inc)
        .arg(&csrc)
        .arg("-o")
        .arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!("gcc failed: {}", String::from_utf8_lossy(&st.stderr)));
    }
    Ok(exe)
}

fn exe(mode: NfsMut) -> Result<&'static PathBuf, String> {
    static CLEAN: OnceLock<Result<PathBuf, String>> = OnceLock::new();
    static XID: OnceLock<Result<PathBuf, String>> = OnceLock::new();
    static BOUNDS: OnceLock<Result<PathBuf, String>> = OnceLock::new();
    static NOEOF: OnceLock<Result<PathBuf, String>> = OnceLock::new();
    let cell = match mode {
        NfsMut::Clean => &CLEAN,
        NfsMut::Xid => &XID,
        NfsMut::Bounds => &BOUNDS,
        NfsMut::NoEof => &NOEOF,
    };
    cell.get_or_init(|| build_exe(mode)).as_ref().map_err(|e| e.clone())
}

// ---- wire helpers ------------------------------------------------------

fn push_u32(v: &mut Vec<u8>, x: u32) {
    v.extend_from_slice(&x.to_be_bytes());
}
fn push_opaque(v: &mut Vec<u8>, data: &[u8]) {
    push_u32(v, data.len() as u32);
    v.extend_from_slice(data);
    let pad = (4 - data.len() % 4) % 4;
    v.extend(std::iter::repeat(0u8).take(pad));
}
fn u32at(b: &[u8], n: &mut usize) -> Option<u32> {
    if *n + 4 > b.len() {
        return None;
    }
    let v = u32::from_be_bytes([b[*n], b[*n + 1], b[*n + 2], b[*n + 3]]);
    *n += 4;
    Some(v)
}
fn skip_opaque(b: &[u8], n: &mut usize) -> Option<()> {
    let _flavor = u32at(b, n)?;
    let len = u32at(b, n)? as usize;
    let pad = len.div_ceil(4) * 4;
    if *n + pad > b.len() {
        return None;
    }
    *n += pad;
    Some(())
}

struct Call<'a> {
    xid: u32,
    prog: u32,
    proc_: u32,
    args: &'a [u8],
}

fn parse_call(pkt: &[u8]) -> Option<Call<'_>> {
    let mut n = 0usize;
    let xid = u32at(pkt, &mut n)?;
    if u32at(pkt, &mut n)? != 0 {
        return None;
    }
    if u32at(pkt, &mut n)? != 2 {
        return None;
    }
    let prog = u32at(pkt, &mut n)?;
    let _vers = u32at(pkt, &mut n)?;
    let proc_ = u32at(pkt, &mut n)?;
    skip_opaque(pkt, &mut n)?; // cred
    skip_opaque(pkt, &mut n)?; // verifier
    Some(Call { xid, prog, proc_, args: &pkt[n..] })
}

fn fh_bytes(id: u32) -> [u8; NFSCP_FH] {
    let mut fh = [0xA5u8; NFSCP_FH];
    fh[..4].copy_from_slice(&id.to_be_bytes());
    fh
}
fn fh_id(fh: &[u8]) -> u32 {
    u32::from_be_bytes([fh[0], fh[1], fh[2], fh[3]])
}

fn fattr(type_: u32) -> Vec<u8> {
    let mut v = Vec::with_capacity(68);
    push_u32(&mut v, type_);
    v.extend(std::iter::repeat(0x41).take(64));
    v
}

// ---- mock server -------------------------------------------------------

#[derive(Clone, Debug)]
enum Ent {
    Dir(String),
    File(String),
}

struct ServerState {
    dirs: BTreeMap<String, Vec<String>>,
    files: BTreeMap<String, Vec<u8>>,
    fh: BTreeMap<u32, Ent>,
    fh_by_key: BTreeMap<String, u32>,
    next_fh: u32,
    fault: Option<NfsFault>,
    fired: BTreeSet<u8>,
    drops: BTreeMap<u8, u8>,
    /// READDIR entries per reply (0 = the whole directory), A2-1182.
    page: u8,
    /// One advancing entry per reply with `eof=0` forever (`ReaddirCap`).
    cap: bool,
    /// READDIR requests the mock has answered (pagination evidence).
    readdir_calls: usize,
}

impl ServerState {
    fn new(case: &NfsFlowCase) -> Self {
        let mut dirs: BTreeMap<String, Vec<String>> = BTreeMap::new();
        let mut files: BTreeMap<String, Vec<u8>> = BTreeMap::new();
        dirs.insert(String::new(), Vec::new());
        for blob in &case.files {
            let parts: Vec<&str> = blob.path.split('/').collect();
            if parts.len() == 1 {
                let name = parts[0].to_string();
                if !dirs.get("").unwrap().contains(&name) {
                    dirs.get_mut("").unwrap().push(name);
                }
            } else {
                let dir = parts[0].to_string();
                let name = parts[1].to_string();
                if !dirs.contains_key(&dir) {
                    dirs.insert(dir.clone(), Vec::new());
                }
                if !dirs.get("").unwrap().contains(&dir) {
                    dirs.get_mut("").unwrap().push(dir.clone());
                }
                if !dirs.get(&dir).unwrap().contains(&name) {
                    dirs.get_mut(&dir).unwrap().push(name);
                }
            }
            files.insert(blob.path.clone(), blob.data.clone());
        }
        let mut st = ServerState {
            dirs,
            files,
            fh: BTreeMap::new(),
            fh_by_key: BTreeMap::new(),
            next_fh: 1,
            fault: case.fault.clone(),
            fired: BTreeSet::new(),
            drops: BTreeMap::new(),
            page: case.readdir_page,
            cap: matches!(case.fault, Some(NfsFault::ReaddirCap)),
            readdir_calls: 0,
        };
        st.intern(Ent::Dir(String::new()));
        st
    }
    fn intern(&mut self, e: Ent) -> u32 {
        let key = match &e {
            Ent::Dir(p) => format!("D:{p}"),
            Ent::File(p) => format!("F:{p}"),
        };
        if let Some(id) = self.fh_by_key.get(&key) {
            return *id;
        }
        let id = self.next_fh;
        self.next_fh += 1;
        self.fh_by_key.insert(key, id);
        self.fh.insert(id, e);
        id
    }
    fn flush_drops(&mut self) -> Vec<(u8, u8)> {
        self.drops.iter().map(|(k, v)| (*k, *v)).collect()
    }
}

fn proc_code(proc: NfsProc) -> u8 {
    match proc {
        NfsProc::Mount => 0,
        NfsProc::Lookup => 1,
        NfsProc::Getattr => 2,
        NfsProc::Read => 3,
        NfsProc::Readdir => 4,
        NfsProc::Create => 5,
        NfsProc::Write => 6,
    }
}

/// What the fault policy says to do with this request.
enum Action {
    Normal,
    Drop,
    Stale,
    Trunc(u16),
    NfsStatus(u32),
    Accept(u32),
    Denied,
    Short,
    ReadCount(u32),
    Cycle,
    ReaddirTrunc,
    ReaddirNoEof,
}

fn take_action(state: &mut ServerState, proc: NfsProc) -> Action {
    let code = proc_code(proc);
    let Some(fault) = state.fault.clone() else { return Action::Normal };
    match fault {
        NfsFault::Drop { proc: p, times } if proc_code(p) == code => {
            let left = state.drops.entry(code).or_insert(times);
            if *left > 0 {
                *left -= 1;
                Action::Drop
            } else {
                Action::Normal
            }
        }
        NfsFault::MountErr { status } if proc == NfsProc::Mount => {
            if state.fired.insert(code) {
                Action::NfsStatus(status)
            } else {
                Action::Normal
            }
        }
        NfsFault::Stale { proc: p } if proc_code(p) == code => {
            if state.fired.insert(code) {
                Action::Stale
            } else {
                Action::Normal
            }
        }
        NfsFault::Trunc { proc: p, at } if proc_code(p) == code => {
            if state.fired.insert(code) {
                Action::Trunc(at)
            } else {
                Action::Normal
            }
        }
        NfsFault::NfsErr { proc: p, status } if proc_code(p) == code => {
            if state.fired.insert(code) {
                Action::NfsStatus(status)
            } else {
                Action::Normal
            }
        }
        NfsFault::AcceptErr { proc: p, status } if proc_code(p) == code => {
            if state.fired.insert(code) {
                Action::Accept(status)
            } else {
                Action::Normal
            }
        }
        NfsFault::Denied { proc: p } if proc_code(p) == code => {
            if state.fired.insert(code) {
                Action::Denied
            } else {
                Action::Normal
            }
        }
        NfsFault::Short { proc: p } if proc_code(p) == code => {
            if state.fired.insert(code) {
                Action::Short
            } else {
                Action::Normal
            }
        }
        NfsFault::ReadCount { count } if proc == NfsProc::Read => {
            if state.fired.insert(code) {
                Action::ReadCount(count)
            } else {
                Action::Normal
            }
        }
        NfsFault::ReaddirCycle if proc == NfsProc::Readdir => {
            if state.fired.insert(code) {
                Action::Cycle
            } else {
                Action::Normal
            }
        }
        NfsFault::ReaddirNoEof if proc == NfsProc::Readdir => {
            if state.fired.insert(code) {
                Action::ReaddirNoEof
            } else {
                Action::Normal
            }
        }
        NfsFault::ReaddirTrunc if proc == NfsProc::Readdir => {
            if state.fired.insert(code) {
                Action::ReaddirTrunc
            } else {
                Action::Normal
            }
        }
        _ => Action::Normal,
    }
}

fn reply_header(xid: u32, accept: u32, denied: bool) -> Vec<u8> {
    let mut v = Vec::new();
    push_u32(&mut v, xid);
    push_u32(&mut v, 1); // REPLY
    push_u32(&mut v, if denied { 1 } else { 0 });
    if !denied {
        push_u32(&mut v, 0); // verifier flavor
        push_u32(&mut v, 0); // verifier length
        push_u32(&mut v, accept);
    }
    v
}

fn stale_reply(state: &mut ServerState, proc: NfsProc, xid: u32, args: &[u8]) -> Option<Vec<u8>> {
    let mut v = reply_header(xid.wrapping_add(1), 0, false);
    match proc {
        NfsProc::Read => {
            let mut n = NFSCP_FH;
            let _off = u32at(args, &mut n)?;
            let count = u32at(args, &mut n)?.min(NFSCP_IO as u32).max(1);
            push_u32(&mut v, 0); // status
            v.extend(fattr(1));
            push_u32(&mut v, count);
            v.extend(std::iter::repeat(0xEEu8).take(count as usize));
            let pad = (count as usize).div_ceil(4) * 4 - count as usize;
            v.extend(std::iter::repeat(0u8).take(pad));
        }
        NfsProc::Lookup => {
            // A different (first) file's handle.
            let first = state.files.keys().next()?.clone();
            let id = state.intern(Ent::File(first));
            push_u32(&mut v, 0);
            v.extend_from_slice(&fh_bytes(id));
            v.extend(fattr(1));
        }
        NfsProc::Getattr => {
            push_u32(&mut v, 0);
            push_u32(&mut v, 1); // a file
            v.extend(std::iter::repeat(0x41).take(64));
        }
        NfsProc::Readdir => {
            push_u32(&mut v, 0);
            push_u32(&mut v, 0); // end of list (empty directory)
        }
        NfsProc::Create => {
            push_u32(&mut v, 0);
            push_u32(&mut v, 0); // no handle follows in this payload
        }
        NfsProc::Write => {
            push_u32(&mut v, 0);
            v.extend(fattr(1));
        }
        NfsProc::Mount => {
            let id = state.intern(Ent::Dir(String::new()));
            push_u32(&mut v, 0);
            v.extend_from_slice(&fh_bytes(id));
        }
    }
    Some(v)
}

fn normal_reply(state: &mut ServerState, proc: NfsProc, xid: u32, args: &[u8]) -> Option<Vec<u8>> {
    let mut v = reply_header(xid, 0, false);
    match proc {
        NfsProc::Mount => {
            let mut n = 0;
            let _dir = {
                let len = u32at(args, &mut n)? as usize;
                if n + len > args.len() {
                    return None;
                }
                let d = args[n..n + len].to_vec();
                n += len.div_ceil(4) * 4;
                d
            };
            let id = state.intern(Ent::Dir(String::new()));
            push_u32(&mut v, 0);
            v.extend_from_slice(&fh_bytes(id));
        }
        NfsProc::Lookup => {
            let mut n = 0;
            if n + NFSCP_FH > args.len() {
                return None;
            }
            let id = fh_id(&args[n..n + 4]);
            n += NFSCP_FH;
            let len = u32at(args, &mut n)? as usize;
            if n + len > args.len() {
                return None;
            }
            let name = String::from_utf8_lossy(&args[n..n + len]).to_string();
            let ent = state.fh.get(&id)?;
            let dir = match ent {
                Ent::Dir(p) => p.clone(),
                Ent::File(_) => return None,
            };
            let child = if dir.is_empty() { name } else { format!("{dir}/{name}") };
            let target = if state.dirs.contains_key(&child) {
                Ent::Dir(child.clone())
            } else if state.files.contains_key(&child) {
                Ent::File(child.clone())
            } else {
                push_u32(&mut v, 2); // ENOENT
                return Some(v);
            };
            let cid = state.intern(target.clone());
            push_u32(&mut v, 0);
            v.extend_from_slice(&fh_bytes(cid));
            let t = if matches!(target, Ent::Dir(_)) { 2 } else { 1 };
            v.extend(fattr(t));
        }
        NfsProc::Getattr => {
            let mut n = 0;
            let id = u32at(args, &mut n)?;
            let ent = state.fh.get(&id)?;
            let t = if matches!(ent, Ent::Dir(_)) { 2 } else { 1 };
            push_u32(&mut v, 0);
            push_u32(&mut v, t);
            v.extend(std::iter::repeat(0x41).take(64));
        }
        NfsProc::Read => {
            let mut n = 0;
            if n + NFSCP_FH > args.len() {
                return None;
            }
            let id = fh_id(&args[n..n + 4]);
            n += NFSCP_FH;
            let off = u32at(args, &mut n)? as usize;
            let count = u32at(args, &mut n)?.min(NFSCP_IO as u32) as usize;
            let ent = state.fh.get(&id)?;
            let data = match ent {
                Ent::File(p) => state.files.get(p).cloned().unwrap_or_default(),
                Ent::Dir(_) => {
                    push_u32(&mut v, 20); // EISDIR
                    return Some(v);
                }
            };
            let start = off.min(data.len());
            let end = (start + count).min(data.len());
            let chunk = &data[start..end];
            push_u32(&mut v, 0);
            v.extend(fattr(1));
            push_u32(&mut v, chunk.len() as u32);
            v.extend_from_slice(chunk);
            let pad = chunk.len().div_ceil(4) * 4 - chunk.len();
            v.extend(std::iter::repeat(0u8).take(pad));
        }
        NfsProc::Write => {
            let mut n = 0;
            if n + NFSCP_FH > args.len() {
                return None;
            }
            let id = fh_id(&args[n..n + 4]);
            n += NFSCP_FH;
            let off = u32at(args, &mut n)? as usize;
            let count = u32at(args, &mut n)? as usize;
            if n + count > args.len() {
                return None;
            }
            let data = args[n..n + count].to_vec();
            let path = match state.fh.get(&id)? {
                Ent::File(p) => p.clone(),
                Ent::Dir(_) => {
                    push_u32(&mut v, 21); // EISDIR
                    return Some(v);
                }
            };
            let entry = state.files.entry(path).or_default();
            if entry.len() < off + data.len() {
                entry.resize(off + data.len(), 0);
            }
            entry[off..off + data.len()].copy_from_slice(&data);
            push_u32(&mut v, 0);
            v.extend(fattr(1));
        }
        NfsProc::Create => {
            let mut n = 0;
            if n + NFSCP_FH > args.len() {
                return None;
            }
            let did = fh_id(&args[n..n + 4]);
            n += NFSCP_FH;
            let len = u32at(args, &mut n)? as usize;
            if n + len > args.len() {
                return None;
            }
            let name = String::from_utf8_lossy(&args[n..n + len]).to_string();
            let dir = match state.fh.get(&did)? {
                Ent::Dir(p) => p.clone(),
                Ent::File(_) => return None,
            };
            let path = if dir.is_empty() { name.clone() } else { format!("{dir}/{name}") };
            if state.files.contains_key(&path) {
                push_u32(&mut v, 17); // EEXIST
                return Some(v);
            }
            state.files.insert(path.clone(), Vec::new());
            if !state.dirs.get(&dir).map(|d| d.contains(&name)).unwrap_or(false) {
                state.dirs.entry(dir.clone()).or_default().push(name.clone());
            }
            let cid = state.intern(Ent::File(path));
            push_u32(&mut v, 0);
            v.extend_from_slice(&fh_bytes(cid));
            v.extend(fattr(1));
        }
        NfsProc::Readdir => {
            let mut n = 0;
            if n + NFSCP_FH > args.len() {
                return None;
            }
            let id = fh_id(&args[n..n + 4]);
            n += NFSCP_FH;
            let req_cookie = u32at(args, &mut n)?;
            let _count = u32at(args, &mut n)?;
            let ent = state.fh.get(&id)?;
            let dir = match ent {
                Ent::Dir(p) => p.clone(),
                Ent::File(_) => {
                    push_u32(&mut v, 20);
                    return Some(v);
                }
            };
            state.readdir_calls += 1;
            push_u32(&mut v, 0);
            if state.cap {
                // One advancing entry per reply with eof=0 forever: the
                // client's page guard must stop the stream (A2-1182
                // readdir-cap).
                push_u32(&mut v, 1);
                push_u32(&mut v, req_cookie.wrapping_add(1));
                push_opaque(&mut v, b"x");
                push_u32(&mut v, req_cookie.wrapping_add(1));
                push_u32(&mut v, 0);
                push_u32(&mut v, 0);
                return Some(v);
            }
            let names = state.dirs.get(&dir).cloned().unwrap_or_default();
            let start = (req_cookie as usize).min(names.len());
            let end = if state.page == 0 {
                names.len()
            } else {
                (start + state.page as usize).min(names.len())
            };
            for i in start..end {
                push_u32(&mut v, 1);
                push_u32(&mut v, (i + 1) as u32);
                push_opaque(&mut v, names[i].as_bytes());
                push_u32(&mut v, (i + 1) as u32);
            }
            push_u32(&mut v, 0);
            // RFC 1094 bool eof: the directory is done when this page
            // reached the end (A2-1182).
            push_u32(&mut v, if end >= names.len() { 1 } else { 0 });
        }
    }
    Some(v)
}

fn dir_req(state: &ServerState, args: &[u8]) -> Option<(String, u32)> {
    let mut n = 0usize;
    if args.len() < NFSCP_FH {
        return None;
    }
    let id = fh_id(&args[..4]);
    n += NFSCP_FH;
    let cookie = u32at(args, &mut n)?;
    match state.fh.get(&id)? {
        Ent::Dir(p) => {
            let first = state
                .dirs
                .get(p)
                .and_then(|d| d.first())
                .cloned()
                .unwrap_or_else(|| "A".into());
            Some((first, cookie))
        }
        Ent::File(_) => None,
    }
}

#[allow(clippy::type_complexity)]
fn handle_nfs(state: &mut ServerState, pkt: &[u8]) -> (Option<Vec<u8>>, Option<Vec<u8>>) {
    let Some(call) = parse_call(pkt) else { return (None, None) };
    let proc = match call.proc_ {
        1 => NfsProc::Getattr,
        4 => NfsProc::Lookup,
        6 => NfsProc::Read,
        8 => NfsProc::Write,
        9 => NfsProc::Create,
        16 => NfsProc::Readdir,
        _ => return (None, None),
    };
    let action = take_action(state, proc);
    match action {
        Action::Drop => (None, None),
        Action::Stale => match stale_reply(state, proc, call.xid, call.args) {
            Some(sr) => (Some(sr), normal_reply(state, proc, call.xid, call.args)),
            None => (None, None),
        },
        Action::Trunc(at) => match normal_reply(state, proc, call.xid, call.args) {
            Some(mut r) => {
                r.truncate((at as usize).min(r.len()));
                (Some(r), None)
            }
            None => (None, None),
        },
        Action::NfsStatus(status) => {
            let mut r = reply_header(call.xid, 0, false);
            push_u32(&mut r, status);
            // The rest of the payload is not needed: the client fails on status.
            (Some(r), None)
        }
        Action::Accept(status) => (Some(reply_header(call.xid, status, false)), None),
        Action::Denied => (Some(reply_header(call.xid, 0, true)), None),
        Action::Short => (Some(reply_header(call.xid, 0, false)), None),
        Action::ReadCount(count) => {
            let mut r = reply_header(call.xid, 0, false);
            push_u32(&mut r, 0);
            r.extend(fattr(1));
            push_u32(&mut r, count);
            let present = count.saturating_sub(1) as usize;
            r.extend(std::iter::repeat(0x5Au8).take(present));
            let pad = present.div_ceil(4) * 4 - present;
            r.extend(std::iter::repeat(0u8).take(pad));
            (Some(r), None)
        }
        Action::Cycle => {
            let (first, cookie) = dir_req(state, call.args).unwrap_or_else(|| ("A".into(), 0));
            let mut r = reply_header(call.xid, 0, false);
            push_u32(&mut r, 0);
            push_u32(&mut r, 1);
            push_u32(&mut r, cookie.wrapping_add(1));
            push_opaque(&mut r, first.as_bytes());
            push_u32(&mut r, cookie); // repeats the request cookie -> no progress
            push_u32(&mut r, 0);
            push_u32(&mut r, 0); // eof=0 promises another page
            (Some(r), None)
        }
        Action::ReaddirNoEof => {
            let (first, cookie) = dir_req(state, call.args).unwrap_or_else(|| ("A".into(), 0));
            let mut r = reply_header(call.xid, 0, false);
            push_u32(&mut r, 0);
            push_u32(&mut r, 1);
            push_u32(&mut r, cookie.wrapping_add(1));
            push_opaque(&mut r, first.as_bytes());
            push_u32(&mut r, cookie.wrapping_add(1));
            push_u32(&mut r, 0);
            // no RFC 1094 bool eof word (A2-1182 readdir-noeof)
            (Some(r), None)
        }
        Action::ReaddirTrunc => {
            let (first, _) = dir_req(state, call.args).unwrap_or_else(|| ("A".into(), 0));
            let mut r = reply_header(call.xid, 0, false);
            push_u32(&mut r, 0);
            push_u32(&mut r, 1);
            push_u32(&mut r, 7);
            push_opaque(&mut r, first.as_bytes());
            // missing cookie: truncated entry
            (Some(r), None)
        }
        Action::Normal => (normal_reply(state, proc, call.xid, call.args), None),
    }
}

fn serve(sock: UdpSocket, role: u8, state: Arc<Mutex<ServerState>>, stop: Arc<AtomicBool>, ports: (u16, u16)) {
    let _ = sock.set_read_timeout(Some(Duration::from_millis(50)));
    let mut buf = [0u8; 2048];
    while !stop.load(Ordering::Relaxed) {
        match sock.recv_from(&mut buf) {
            Ok((n, peer)) => {
                let pkt = &buf[..n];
                if std::env::var_os("A2E_NFSCP_DEBUG").is_some() {
                    let call = parse_call(pkt);
                    eprintln!(
                        "SRV role={role} n={n} call={:?}",
                        call.as_ref().map(|c| (c.xid, c.prog, c.proc_, c.args.len()))
                    );
                }
                let reply = match role {
                    0 => {
                        // portmapper GETPORT
                        parse_call(pkt).and_then(|call| {
                            if call.prog != 100000 || call.proc_ != 3 {
                                return None;
                            }
                            let mut m = 0usize;
                            let prog = u32at(call.args, &mut m)?;
                            let _vers = u32at(call.args, &mut m)?;
                            let mut r = reply_header(call.xid, 0, false);
                            let port = match prog {
                                100005 => ports.0 as u32,
                                100003 => ports.1 as u32,
                                _ => 0,
                            };
                            push_u32(&mut r, port);
                            Some(r)
                        })
                    }
                    1 => {
                        // mount
                        let mut st = state.lock().unwrap();
                        let call = parse_call(pkt);
                        call.and_then(|call| {
                            if call.prog != 100005 || call.proc_ != 1 {
                                return None;
                            }
                            let action = take_action(&mut st, NfsProc::Mount);
                            match action {
                                Action::Drop => None,
                                Action::Stale => stale_reply(&mut st, NfsProc::Mount, call.xid, call.args),
                                Action::Trunc(at) => {
                                    let mut r = normal_reply(&mut st, NfsProc::Mount, call.xid, call.args)?;
                                    r.truncate((at as usize).min(r.len()));
                                    Some(r)
                                }
                                Action::NfsStatus(status) => {
                                    let mut r = reply_header(call.xid, 0, false);
                                    push_u32(&mut r, status);
                                    Some(r)
                                }
                                Action::Accept(s) => Some(reply_header(call.xid, s, false)),
                                Action::Denied => Some(reply_header(call.xid, 0, true)),
                                Action::Short => Some(reply_header(call.xid, 0, false)),
                                _ => normal_reply(&mut st, NfsProc::Mount, call.xid, call.args),
                            }
                        })
                    }
                    _ => {
                        let mut st = state.lock().unwrap();
                        let (r, extra) = handle_nfs(&mut st, pkt);
                        if let Some(r) = r {
                            let _ = sock.send_to(&r, peer);
                        }
                        if let Some(x) = extra {
                            // Stale replies are followed immediately by the
                            // normal answer: the clean client skips one and
                            // accepts the other without a retransmit wait.
                            let _ = sock.send_to(&x, peer);
                        }
                        continue;
                    }
                };
                if let Some(r) = reply {
                    let _ = sock.send_to(&r, peer);
                }
            }
            Err(_) => continue,
        }
    }
}

struct Mock {
    stop: Arc<AtomicBool>,
    state: Arc<Mutex<ServerState>>,
    handles: Vec<std::thread::JoinHandle<()>>,
    pub pmap: u16,
    pub mount: u16,
    pub nfs: u16,
}

impl Mock {
    fn start(case: &NfsFlowCase) -> Result<Mock, String> {
        let state = Arc::new(Mutex::new(ServerState::new(case)));
        let stop = Arc::new(AtomicBool::new(false));
        let mut socks = Vec::new();
        for _ in 0..3 {
            let s = UdpSocket::bind("127.0.0.1:0").map_err(|e| format!("bind: {e}"))?;
            socks.push(s);
        }
        let pmap = socks[0].local_addr().map_err(|e| e.to_string())?.port();
        let mount = socks[1].local_addr().map_err(|e| e.to_string())?.port();
        let nfs = socks[2].local_addr().map_err(|e| e.to_string())?.port();
        let mut handles = Vec::new();
        for (i, sock) in socks.into_iter().enumerate() {
            let st = state.clone();
            let sp = stop.clone();
            handles.push(std::thread::spawn(move || serve(sock, i as u8, st, sp, (mount, nfs))));
        }
        Ok(Mock { stop, state, handles, pmap, mount, nfs })
    }
    fn stop(mut self) {
        self.stop.store(true, Ordering::Relaxed);
        for h in self.handles.drain(..) {
            let _ = h.join();
        }
    }
    fn put_content(&self, path: &str) -> Option<Vec<u8>> {
        self.state.lock().unwrap().files.get(path).cloned()
    }
    fn readdir_calls(&self) -> usize {
        self.state.lock().unwrap().readdir_calls
    }
}

// ---- flow oracle -------------------------------------------------------

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct NfsExpect {
    pub rc: i32,
    pub stdout: Vec<u8>,
    pub get_file: Option<Vec<u8>>,
    pub put_file: Option<Vec<u8>>,
}

fn path_lookups(path: &str, include_last: bool) -> Vec<String> {
    let parts: Vec<&str> = path.split('/').filter(|p| !p.is_empty()).collect();
    let n = if include_last { parts.len() } else { parts.len().saturating_sub(1) };
    parts[..n].iter().map(|s| s.to_string()).collect()
}

/// Whether the generated tree resolves `path` the way the command needs.
/// `Want::Parent` only requires the parent components (put may create the
/// final name).
fn path_resolves(case: &NfsFlowCase, path: &str, include_last: bool) -> bool {
    let parts: Vec<&str> = path.split('/').filter(|p| !p.is_empty()).collect();
    if parts.is_empty() {
        return !include_last; // `ls` of the root
    }
    let is_dir = |p: &str| case.files.iter().any(|f| f.path.starts_with(&format!("{p}/")));
    let is_file = |p: &str| case.files.iter().any(|f| f.path == p);
    let mut cur = String::new();
    for (i, comp) in parts.iter().enumerate() {
        let p = if cur.is_empty() { comp.to_string() } else { format!("{cur}/{comp}") };
        let last = i + 1 == parts.len();
        if last {
            if include_last {
                if !is_file(&p) {
                    return false;
                }
            }
        } else if !is_dir(&p) {
            return false;
        }
        cur = p;
    }
    true
}

struct FaultSim {
    fault: Option<NfsFault>,
    fired: BTreeSet<u8>,
}

impl FaultSim {
    fn new(fault: &Option<NfsFault>) -> Self {
        FaultSim { fault: fault.clone(), fired: BTreeSet::new() }
    }
    /// Clean-client outcome for this RPC: `Ok(())` reply accepted (normal or
    /// stale-skipped-then-normal), `Err(())` the client fails closed here.
    fn call(&mut self, proc: NfsProc) -> Result<(), ()> {
        let code = proc_code(proc);
        let Some(fault) = self.fault.clone() else { return Ok(()) };
        let fires = |f: &mut Self| f.fired.insert(code);
        match fault {
            NfsFault::Drop { proc: p, times } if proc_code(p) == code => {
                if times >= 3 {
                    Err(())
                } else {
                    Ok(())
                }
            }
            NfsFault::Trunc { proc: p, at } if proc_code(p) == code => {
                if fires(self) {
                    let _ = at;
                    Err(())
                } else {
                    Ok(())
                }
            }
            NfsFault::Stale { proc: p } if proc_code(p) == code => {
                // Clean client skips the stale reply, retransmits, gets a
                // normal reply; the operation succeeds.
                let _ = fires(self);
                Ok(())
            }
            NfsFault::NfsErr { proc: p, status } if proc_code(p) == code => {
                if fires(self) {
                    // EEXIST on CREATE falls back to LOOKUP (handled by caller).
                    let _ = status;
                    Err(())
                } else {
                    Ok(())
                }
            }
            NfsFault::AcceptErr { proc: p, .. } if proc_code(p) == code => {
                if fires(self) {
                    Err(())
                } else {
                    Ok(())
                }
            }
            NfsFault::Denied { proc: p } if proc_code(p) == code => {
                if fires(self) {
                    Err(())
                } else {
                    Ok(())
                }
            }
            NfsFault::Short { proc: p } if proc_code(p) == code => {
                if fires(self) {
                    Err(())
                } else {
                    Ok(())
                }
            }
            NfsFault::ReaddirCycle
            | NfsFault::ReaddirTrunc
            | NfsFault::ReaddirNoEof
            | NfsFault::ReaddirCap
                if proc == NfsProc::Readdir =>
            {
                if fires(self) {
                    Err(())
                } else {
                    Ok(())
                }
            }
            _ => Ok(()),
        }
    }
    fn read_count(&mut self) -> Option<u32> {
        match &self.fault {
            Some(NfsFault::ReadCount { count }) if self.fired.insert(proc_code(NfsProc::Read)) => {
                Some(*count)
            }
            _ => None,
        }
    }
    fn create_eexist(&mut self) -> bool {
        match &self.fault {
            Some(NfsFault::NfsErr { proc: NfsProc::Create, status: 17 })
                if self.fired.insert(proc_code(NfsProc::Create)) =>
            {
                true
            }
            _ => false,
        }
    }
}

/// Predicted clean-client rc/stdout/side effects for this case.
pub fn flow_expect(case: &NfsFlowCase) -> NfsExpect {
    let mut sim = FaultSim::new(&case.fault);
    let mut stdout: Vec<u8> = Vec::new();
    let mut local: Vec<u8> = Vec::new();
    let put_before = || {
        case.files
            .iter()
            .find(|f| f.path == case.path)
            .map(|f| f.data.clone())
            .unwrap_or_default()
    };
    let fail = |stdout: Vec<u8>, local: Vec<u8>| NfsExpect {
        rc: 1,
        stdout,
        get_file: if case.cmd == NfsCmd::Get { Some(local) } else { None },
        put_file: if case.cmd == NfsCmd::Put { Some(put_before()) } else { None },
    };
    let fail_partial = |stdout: Vec<u8>, local: Vec<u8>, put: Vec<u8>| NfsExpect {
        rc: 1,
        stdout,
        get_file: if case.cmd == NfsCmd::Get { Some(local) } else { None },
        put_file: if case.cmd == NfsCmd::Put { Some(put) } else { None },
    };
    let file = |path: &str| case.files.iter().find(|f| f.path == path).map(|f| f.data.clone());
    if matches!(case.fault, Some(NfsFault::MountErr { status }) if status != 0) {
        return fail(Vec::new(), Vec::new());
    }
    match case.cmd {
        NfsCmd::Ls => {
            if !path_resolves(case, &case.path, false) {
                return fail(stdout, local);
            }
            for _ in lookup_names(&case.path, true) {
                if sim.call(NfsProc::Lookup).is_err() {
                    return fail(stdout, local);
                }
            }
            if sim.call(NfsProc::Getattr).is_err() {
                return fail(stdout, local);
            }
            if matches!(case.fault, Some(NfsFault::ReaddirCap)) {
                // The page guard stops after 0x10000 pages; every page
                // writes its one advancing entry first (A2-1182
                // readdir-cap).
                let mut out = Vec::with_capacity(0x10001usize * 2);
                for _ in 0..=0x10000u32 {
                    out.extend_from_slice(b"x\n");
                }
                return fail(out, local);
            }
            if sim.call(NfsProc::Readdir).is_err() {
                // A page whose first entry is complete (non-advancing
                // cookie, missing eof word) is written before the failure;
                // a truncated entry (missing cookie) fails before any write.
                if matches!(
                    case.fault,
                    Some(NfsFault::ReaddirCycle) | Some(NfsFault::ReaddirNoEof)
                ) {
                    if let Some(first) = dir_entries(case, &case.path).first() {
                        stdout.extend_from_slice(first.as_bytes());
                        stdout.push(b'\n');
                    }
                }
                return fail(stdout, local);
            }
            for name in dir_entries(case, &case.path) {
                stdout.extend_from_slice(format!("{name}\n").as_bytes());
            }
            NfsExpect { rc: 0, stdout, get_file: None, put_file: None }
        }
        NfsCmd::Cat | NfsCmd::Get => {
            if !path_resolves(case, &case.path, true) {
                return fail(stdout, local);
            }
            for _ in lookup_names(&case.path, true) {
                if sim.call(NfsProc::Lookup).is_err() {
                    return fail(stdout, local);
                }
            }
            let Some(data) = file(&case.path) else { return fail(stdout, local) };
            let mut off = 0usize;
            loop {
                if sim.call(NfsProc::Read).is_err() {
                    return fail(stdout, local);
                }
                let (bytes, done) = if let Some(count) = sim.read_count() {
                    // The faulted READ declares `count` with count-1 payload
                    // bytes; the client's remaining-length check counts the
                    // XDR padding too, so only count % 4 == 1 fails closed.
                    // Accepted reads copy `count` bytes: 0x5A payload then
                    // padding zeros.
                    let present = count.saturating_sub(1) as usize;
                    let padded = present.div_ceil(4) * 4;
                    let clamped = (count as usize).min(NFSCP_IO);
                    if clamped > padded {
                        return fail(stdout, local);
                    }
                    let mut b = vec![0u8; clamped];
                    for (i, x) in b.iter_mut().enumerate() {
                        if i < present {
                            *x = 0x5A;
                        }
                    }
                    let done = clamped == 0;
                    (b, done)
                } else {
                    let n = data.len().saturating_sub(off).min(NFSCP_IO);
                    (data[off.min(data.len())..off.min(data.len()) + n].to_vec(), n == 0)
                };
                stdout.extend_from_slice(&bytes);
                local.extend_from_slice(&bytes);
                off += bytes.len();
                if done {
                    break;
                }
            }
            let out = if case.cmd == NfsCmd::Get { Some(local) } else { None };
            NfsExpect { rc: 0, stdout: if case.cmd == NfsCmd::Cat { stdout } else { Vec::new() }, get_file: out, put_file: None }
        }
        NfsCmd::Put => {
            if !path_resolves(case, &case.path, false) {
                return fail(stdout, local);
            }
            for _ in lookup_names(&case.path, false) {
                if sim.call(NfsProc::Lookup).is_err() {
                    return fail(stdout, local);
                }
            }
            let exists = file(&case.path).is_some();
            let eexist = matches!(
                case.fault,
                Some(NfsFault::NfsErr { proc: NfsProc::Create, status: 17 })
            );
            if eexist {
                sim.fired.insert(proc_code(NfsProc::Create));
                if !exists {
                    return fail(stdout, local);
                }
                // CREATE answered 17: the client falls back to LOOKUP.
                if sim.call(NfsProc::Lookup).is_err() {
                    return fail(stdout, local);
                }
            } else if sim.call(NfsProc::Create).is_err() {
                return fail(stdout, local);
            } else if exists {
                // The normal server answers 17 for an existing name; the
                // client falls back to LOOKUP (which the fault policy can
                // still perturb).
                if sim.call(NfsProc::Lookup).is_err() {
                    return fail(stdout, local);
                }
            }
            let mut content = if exists { file(&case.path).unwrap_or_default() } else { Vec::new() };
            // The server truncates nothing on CREATE; writes overwrite at offset.
            let mut off = 0usize;
            while off < case.local.len() {
                let n = (case.local.len() - off).min(NFSCP_IO);
                // A truncated WRITE reply still means the server processed
                // the payload before the datagram was cut: the effect lands.
                let trunc_here = matches!(
                    case.fault,
                    Some(NfsFault::Trunc { proc: NfsProc::Write, .. })
                ) && !sim.fired.contains(&proc_code(NfsProc::Write));
                if sim.call(NfsProc::Write).is_err() {
                    if trunc_here {
                        if content.len() < off + n {
                            content.resize(off + n, 0);
                        }
                        content[off..off + n].copy_from_slice(&case.local[off..off + n]);
                    }
                    return fail_partial(stdout, local, content);
                }
                if content.len() < off + n {
                    content.resize(off + n, 0);
                }
                content[off..off + n].copy_from_slice(&case.local[off..off + n]);
                off += n;
            }
            NfsExpect { rc: 0, stdout, get_file: None, put_file: Some(content) }
        }
    }
}

fn lookup_names(path: &str, include_last: bool) -> Vec<String> {
    path_lookups(path, include_last)
}

/// Entries a directory lists, in server order.
fn dir_entries(case: &NfsFlowCase, dir: &str) -> Vec<String> {
    let mut names: Vec<String> = Vec::new();
    for blob in &case.files {
        let parts: Vec<&str> = blob.path.split('/').collect();
        if parts.len() == 1 && dir.is_empty() {
            if !names.contains(&parts[0].to_string()) {
                names.push(parts[0].to_string());
            }
        } else if parts.len() == 2 {
            if dir.is_empty() {
                if !names.contains(&parts[0].to_string()) {
                    names.push(parts[0].to_string());
                }
            } else if parts[0] == dir {
                if !names.contains(&parts[1].to_string()) {
                    names.push(parts[1].to_string());
                }
            }
        }
    }
    names
}

// ---- runner ------------------------------------------------------------

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct NfsChecks {
    pub no_timeout: bool,
    pub no_sanitizer: bool,
    pub rc_ok: bool,
    pub stdout_ok: bool,
    pub effect_ok: bool,
    /// READDIR pagination proof: a clean multi-page listing must take
    /// exactly `ceil(entries / page)` READDIR RPCs (A2-1182).
    pub pages_ok: bool,
    pub replay_identical: bool,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct NfsResult {
    pub checks: NfsChecks,
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub rc: i32,
    pub rc_expected: i32,
    pub stdout_len: usize,
    /// READDIR RPCs the mock answered (pagination evidence, A2-1188).
    pub readdir_calls: usize,
}

struct RunOut {
    rc: i32,
    stdout: Vec<u8>,
    stderr: Vec<u8>,
    timed_out: bool,
}

fn run_client(
    exe: &Path,
    dir: &Path,
    args: &[String],
    pmap: Option<u16>,
    timeout_ms: u64,
) -> Result<RunOut, String> {
    let mut cmd = Command::new(exe);
    cmd.args(args)
        .current_dir(dir)
        .stdin(Stdio::null())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped());
    if let Some(p) = pmap {
        cmd.env("NFSCP_PMAP_PORT", p.to_string());
    }
    let mut child = cmd.spawn().map_err(|e| format!("spawn {}: {e}", exe.display()))?;
    let mut out_pipe = child.stdout.take().ok_or("no stdout pipe")?;
    let mut err_pipe = child.stderr.take().ok_or("no stderr pipe")?;
    let out_h = std::thread::spawn(move || {
        let mut v = Vec::new();
        let _ = out_pipe.read_to_end(&mut v);
        v
    });
    let err_h = std::thread::spawn(move || {
        let mut v = Vec::new();
        let _ = err_pipe.read_to_end(&mut v);
        v
    });
    let start = Instant::now();
    let status = loop {
        match child.try_wait().map_err(|e| format!("wait: {e}"))? {
            Some(st) => break Some(st),
            None => {
                if start.elapsed() > Duration::from_millis(timeout_ms) {
                    let _ = child.kill();
                    let _ = child.wait();
                    break None;
                }
                std::thread::sleep(Duration::from_millis(5));
            }
        }
    };
    let stdout = out_h.join().unwrap_or_default();
    let stderr = err_h.join().unwrap_or_default();
    match status {
        Some(st) => Ok(RunOut { rc: st.code().unwrap_or(-1), stdout, stderr, timed_out: false }),
        None => Ok(RunOut { rc: -99, stdout, stderr, timed_out: true }),
    }
}

fn sanitizer_hit(stderr: &[u8]) -> bool {
    let s = String::from_utf8_lossy(stderr);
    s.contains("runtime error") || s.contains("AddressSanitizer") || s.contains("UndefinedBehaviorSanitizer")
}

fn run_dir() -> PathBuf {
    use std::sync::atomic::AtomicU64;
    static SEQ: AtomicU64 = AtomicU64::new(0);
    build_dir().join(format!("case-{}-{}", std::process::id(), SEQ.fetch_add(1, Ordering::Relaxed)))
}

struct OneRun {
    out: RunOut,
    get_file: Vec<u8>,
    put_file: Vec<u8>,
    put_seen: bool,
    readdir_calls: usize,
}

fn one_run(exe: &Path, case: &NfsFlowCase, timeout_ms: u64) -> Result<OneRun, String> {
    let dir = run_dir();
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    std::fs::write(dir.join("local.bin"), &case.local).map_err(|e| format!("write local: {e}"))?;
    let mock = Mock::start(case)?;
    let mut args: Vec<String> = Vec::new();
    let pmap = if case.use_pmap {
        Some(mock.pmap)
    } else {
        args.push("-p".into());
        args.push(format!("{}:{}", mock.mount, mock.nfs));
        None
    };
    args.push("-t".into());
    args.push("1".into());
    args.push("127.0.0.1:/export".into());
    args.push(
        match case.cmd {
            NfsCmd::Ls => "ls",
            NfsCmd::Cat => "cat",
            NfsCmd::Get => "get",
            NfsCmd::Put => "put",
        }
        .into(),
    );
    match case.cmd {
        NfsCmd::Ls => {
            if !case.path.is_empty() {
                args.push(case.path.clone());
            }
        }
        NfsCmd::Cat => args.push(case.path.clone()),
        NfsCmd::Get => {
            args.push(case.path.clone());
            args.push("out.bin".into());
        }
        NfsCmd::Put => {
            args.push("local.bin".into());
            args.push(case.path.clone());
        }
    }
    let out = run_client(exe, &dir, &args, pmap, timeout_ms);
    if std::env::var_os("A2E_NFSCP_DEBUG").is_some() {
        if let Ok(o) = &out {
            eprintln!(
                "NFSCP args={args:?} rc={} stdout={} stderr={:?}",
                o.rc,
                o.stdout.len(),
                String::from_utf8_lossy(&o.stderr).trim()
            );
        } else {
            eprintln!("NFSCP args={args:?} err={}", out.as_ref().err().cloned().unwrap_or_default());
        }
    }
    let put_file = mock.put_content(&case.path);
    let readdir_calls = mock.readdir_calls();
    mock.stop();
    let get_file = std::fs::read(dir.join("out.bin")).unwrap_or_default();
    let _ = std::fs::remove_dir_all(&dir);
    let out = out?;
    Ok(OneRun { out, get_file, put_file: put_file.unwrap_or_default(), put_seen: true, readdir_calls })
}

/// Differential run: real `nfscp` against the mock server vs the flow oracle.
pub fn run_nfscp_flow(case: &NfsFlowCase, mode: NfsMut) -> Result<NfsResult, String> {
    run_nfscp_flow_timeout(case, mode, NFS_TIMEOUT_MS)
}

/// Number of READDIR RPCs a **clean** listing must take (`None` when the
/// case carries a fault: retransmits make the count fault-specific).
fn expected_clean_readdir_calls(case: &NfsFlowCase) -> Option<usize> {
    if case.cmd != NfsCmd::Ls || case.fault.is_some() {
        return None;
    }
    let n = dir_entries(case, &case.path).len();
    Some(if n == 0 || case.readdir_page == 0 {
        1
    } else {
        n.div_ceil(case.readdir_page as usize)
    })
}

/// `run_nfscp_flow` with an explicit per-run watchdog (the READDIR page
/// guard case answers ~65k RPCs, so it gets its own budget).
pub fn run_nfscp_flow_timeout(
    case: &NfsFlowCase,
    mode: NfsMut,
    timeout_ms: u64,
) -> Result<NfsResult, String> {
    if !case.in_support() {
        return Err("nfscp flow case out of support".into());
    }
    let exe = exe(mode)?;
    let expect = flow_expect(case);
    let a = one_run(exe, case, timeout_ms)?;
    let b = one_run(exe, case, timeout_ms)?;

    let replay_identical = a.out.rc == b.out.rc
        && a.out.stdout == b.out.stdout
        && a.get_file == b.get_file
        && a.put_file == b.put_file
        && a.out.timed_out == b.out.timed_out
        && a.readdir_calls == b.readdir_calls;
    let effect_ok = match case.cmd {
        NfsCmd::Get => a.get_file == expect.get_file.clone().unwrap_or_default(),
        NfsCmd::Put => a.put_seen && a.put_file == expect.put_file.clone().unwrap_or_default(),
        _ => true,
    };
    let pages_ok = match expected_clean_readdir_calls(case) {
        Some(k) => a.readdir_calls == k,
        None => true,
    };
    let checks = NfsChecks {
        no_timeout: !a.out.timed_out && !b.out.timed_out,
        no_sanitizer: !sanitizer_hit(&a.out.stderr) && !sanitizer_hit(&b.out.stderr),
        rc_ok: a.out.rc == expect.rc,
        stdout_ok: a.out.stdout == expect.stdout,
        effect_ok,
        pages_ok,
        replay_identical,
    };
    let order: [(&'static str, bool); 7] = [
        ("timeout", checks.no_timeout),
        ("sanitizer", checks.no_sanitizer),
        ("rc", checks.rc_ok),
        ("stdout", checks.stdout_ok),
        ("effect", checks.effect_ok),
        ("pages", checks.pages_ok),
        ("replay", checks.replay_identical),
    ];
    let sig = order.iter().find(|(_, ok)| !*ok).map(|(n, _)| format!("nfscp:{n}"));
    Ok(NfsResult {
        passed: sig.is_none(),
        failure_signature: sig,
        checks,
        rc: a.out.rc,
        rc_expected: expect.rc,
        stdout_len: a.out.stdout.len(),
        readdir_calls: a.readdir_calls,
    })
}

/// `find_failure` adapter: `mutate = true` selects the primary mutation
/// (A2-1188: the READDIR `eof` word is ignored, so a multi-page listing
/// stops after the first page; A2-1178's `Xid`/`Bounds` stay available
/// as named mutations).
pub fn run_nfscp_flow_clean(case: &NfsFlowCase, mutate: bool) -> Result<NfsResult, String> {
    run_nfscp_flow(case, if mutate { NfsMut::NoEof } else { NfsMut::Clean })
}

//! ROCK-P2 Slice 24 `a2minix_populate` (A2-1202): deterministic Minix v2
//! image staging, differential against the settled A2-1191
//! `a2minix populate` (read-only `a2-1191` worktree;
//! `$A2_A2MINIX_BIN`/`$A2_A2MINIX_SRC` override) with an independent
//! Rust Minix v2 reader as the oracle.
//!
//! One case is a bounded host tree (nested directories, regular files,
//! symlinks, permission bits including setuid/setgid/sticky, edge-case
//! names) plus the staging flags (`--dest`, `--mode`, `--exec-aux`,
//! `--aux`, `--uid`, `--mtime`). The runner stages the tree twice with
//! different host creation orders into two fresh images and checks:
//!
//!   * `count`   -- `populate -v` reports exactly the case's node count;
//!   * `tree`    -- the image's directory tree, kinds, sizes and contents
//!     equal the case (independent parser);
//!   * `meta`    -- modes, gid/aux, uid, mtime/ctime, nlinks equal the
//!     A2-1191 contract (host bits, `--mode` on files, the exec-aux
//!     mapping, fixed meta, fresh root 0755);
//!   * `order`   -- inode allocation follows the image-path sort
//!     (`ino == 2 + rank`, after any `--dest` chain), which is the
//!     determinism A2-1191 exists to guarantee;
//!   * `determinism` -- the two independently staged images are
//!     byte-identical (SHA-256);
//!   * `fsck`    -- `a2minix fsck` reports the image clean.
//!
//! Named mutations patch a temp copy of the Go source and rebuild:
//! `SortDropped` removes the path sort (walk order leaks into allocation)
//! and `ModeDropped` masks off setuid/setgid/sticky. `FreshClean` is the
//! unpatched source build used to prove the mutation toolchain path.

use crate::case::{AmnCase, AmnKind, AmnNode};
use serde::{Deserialize, Serialize};
use std::collections::{BTreeMap, BTreeSet};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::OnceLock;

pub const AMN_ZONES: u32 = 128;
pub const AMN_INODES: u16 = 64;
pub const AMN_BLOCK: usize = 1024;
pub const AMN_INODE_SIZE: usize = 64;
pub const AMN_DIRENT_SIZE: usize = 32;
pub const AMN_MAGIC: u16 = 0x2478;

/// The settled `a2minix` binary from the read-only A2-1191 worktree.
pub fn a2minix_bin() -> Result<PathBuf, String> {
    if let Ok(p) = std::env::var("A2_A2MINIX_BIN") {
        let p = PathBuf::from(p);
        if p.exists() {
            return Ok(p);
        }
        return Err(format!("A2_A2MINIX_BIN={} does not exist", p.display()));
    }
    let r = crate::driver::root();
    let mut cands = Vec::new();
    if let Some(parent) = r.parent() {
        cands.push(parent.join("a2-1191/build/tools/a2minix"));
        cands.push(parent.join("a2-1191/a2minix"));
    }
    for p in &cands {
        if p.exists() {
            return Ok(p.clone());
        }
    }
    // A2-2898: standalone fallback -- build the settled tool from
    // the pinned Go sources (dirty_cycle::dc_files at DC_REV).
    let src_dir = a2minix_src()?;
    let dir = crate::tmp::track_path(
        std::env::temp_dir().join(format!("a2-ephyra-a2minix-built-{}", std::process::id())),
    );
    let bin = dir.join("a2minix");
    if !bin.exists() {
        std::fs::create_dir_all(&dir).map_err(|e| e.to_string())?;
        let go = std::env::var("A2_GO").unwrap_or_else(|_| {
            std::env::var_os("HOME")
                .map(|h| PathBuf::from(h).join(".local/bin/go"))
                .filter(|p| p.exists())
                .map(|p| p.display().to_string())
                .unwrap_or_else(|| "go".to_string())
        });
        let st = std::process::Command::new(go)
            .arg("build")
            .arg("-o")
            .arg(&bin)
            .arg("./cmd/a2minix")
            .current_dir(&src_dir)
            .env("GOFLAGS", "-buildvcs=false")
            .env("GOPROXY", "off")
            .env("GOTOOLCHAIN", "local")
            .env("GOCACHE", dir.join("gocache"))
            .output()
            .map_err(|e| format!("spawn go build a2minix: {e}"))?;
        if !st.status.success() {
            return Err(format!(
                "go build a2minix failed: {}",
                String::from_utf8_lossy(&st.stderr)
            ));
        }
    }
    Ok(bin)
}

/// The settled A2-1191 source tree (for the mutation builds).
pub fn a2minix_src() -> Result<PathBuf, String> {
    if let Ok(p) = std::env::var("A2_A2MINIX_SRC") {
        let p = PathBuf::from(p);
        if p.join("cmd/a2minix").exists() {
            return Ok(p);
        }
        return Err(format!("A2_A2MINIX_SRC={} has no cmd/a2minix", p.display()));
    }
    let r = crate::driver::root();
    let mut cands = Vec::new();
    if let Some(parent) = r.parent() {
        cands.push(parent.join("a2-1191"));
    }
    for p in &cands {
        if p.join("cmd/a2minix").exists() {
            return Ok(p.clone());
        }
    }
    // A2-2898: standalone fallback -- materialize the pinned Go
    // sources from git objects (same pin set as dirty_cycle).
    crate::pin_tree::materialize_per_file(&r, &crate::dirty_cycle::dc_files())
        .map_err(|e| format!("a2minix source not found (tried {}); set A2_A2MINIX_SRC; {e}", cands.iter().map(|p| p.display().to_string()).collect::<Vec<_>>().join(", ")))
}

/// One mutation of the tool under test.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum AmnMut {
    /// The settled prebuilt binary.
    Clean,
    /// A fresh build of the unpatched source (mutation-toolchain control).
    FreshClean,
    /// `collectPopulate` no longer sorts by image path: the walk order
    /// leaks into inode/zone allocation.
    SortDropped,
    /// `hostMode` masks off setuid/setgid/sticky.
    ModeDropped,
    /// `populate` skips regular files whose name starts with `a` (a
    /// dropped file: the staged tree and the image diverge).
    FileDropped,
}

fn build_dir(mode: AmnMut) -> PathBuf {
    let tag = match mode {
        AmnMut::Clean => "clean",
        AmnMut::FreshClean => "fresh",
        AmnMut::SortDropped => "sort-dropped",
        AmnMut::ModeDropped => "mode-dropped",
        AmnMut::FileDropped => "file-dropped",
    };
    crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-a2minix-{}-{tag}", std::process::id())))
}

fn copy_tree(src: &Path, dst: &Path) -> Result<(), String> {
    std::fs::create_dir_all(dst).map_err(|e| format!("mkdir {}: {e}", dst.display()))?;
    for ent in std::fs::read_dir(src).map_err(|e| format!("read {}: {e}", src.display()))? {
        let ent = ent.map_err(|e| format!("read {}: {e}", src.display()))?;
        let ty = ent.file_type().map_err(|e| format!("type {:?}: {e}", ent.path()))?;
        let to = dst.join(ent.file_name());
        if ty.is_dir() {
            copy_tree(&ent.path(), &to)?;
        } else if ty.is_file() {
            std::fs::copy(ent.path(), &to).map_err(|e| format!("copy {:?}: {e}", ent.path()))?;
        }
    }
    Ok(())
}

fn patch_source(text: &str, mode: AmnMut) -> Result<String, String> {
    match mode {
        AmnMut::Clean | AmnMut::FreshClean => Ok(text.to_string()),
        AmnMut::SortDropped => {
            let needle = "sort.Slice(out, func(a, b int) bool { return out[a].rel < out[b].rel })";
            if text.matches(needle).count() != 1 {
                return Err(format!(
                    "sort mutation site not unique ({} hits)",
                    text.matches(needle).count()
                ));
            }
            Ok(text.replace(needle, "_ = sort.Slice"))
        }
        AmnMut::ModeDropped => {
            let needle = "return uint16(st.Mode & 0o7777)";
            if text.matches(needle).count() != 1 {
                return Err(format!(
                    "mode mutation site not unique ({} hits)",
                    text.matches(needle).count()
                ));
            }
            Ok(text.replace(needle, "return uint16(st.Mode & 0o777)"))
        }
        AmnMut::FileDropped => {
            let needle = "\t\tdefault: // 'f'\n";
            if text.matches(needle).count() != 1 {
                return Err(format!(
                    "file-drop mutation site not unique ({} hits)",
                    text.matches(needle).count()
                ));
            }
            Ok(text.replace(
                needle,
                "\t\tdefault: // 'f'\n\t\t\tif strings.HasPrefix(pathBase(n.rel), \"a\") {\n\t\t\t\tcontinue\n\t\t\t}\n",
            ))
        }
    }
}

fn build_exe(mode: AmnMut) -> Result<PathBuf, String> {
    let src = a2minix_src()?;
    let dir = build_dir(mode);
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    std::fs::copy(src.join("go.mod"), dir.join("go.mod"))
        .map_err(|e| format!("copy go.mod: {e}"))?;
    let _ = std::fs::copy(src.join("go.sum"), dir.join("go.sum"));
    copy_tree(&src.join("cmd"), &dir.join("cmd"))?;
    copy_tree(&src.join("internal/a2minix"), &dir.join("internal/a2minix"))?;
    copy_tree(&src.join("internal/prodos"), &dir.join("internal/prodos"))?;
    let pop = dir.join("internal/a2minix/populate.go");
    let text = std::fs::read_to_string(&pop).map_err(|e| format!("read populate.go: {e}"))?;
    let patched = patch_source(&text, mode)?;
    std::fs::write(&pop, patched).map_err(|e| format!("write populate.go: {e}"))?;
    let exe = dir.join("a2minix");
    let go = std::env::var("A2_GO").unwrap_or_else(|_| {
        std::env::var_os("HOME")
            .map(|h| PathBuf::from(h).join(".local/bin/go"))
            .filter(|p| p.exists())
            .map(|p| p.display().to_string())
            .unwrap_or_else(|| "go".to_string())
    });
    let st = Command::new(&go)
        .args(["build", "-o"])
        .arg(&exe)
        .arg("./cmd/a2minix")
        .current_dir(&dir)
        .env("GOCACHE", dir.join("gocache"))
        .env("GOFLAGS", "-mod=mod -buildvcs=false")
        .env("GOPROXY", "off")
        .env("GOTOOLCHAIN", "local")
        .output()
        .map_err(|e| format!("spawn go: {e}"))?;
    if !st.status.success() {
        return Err(format!(
            "go build failed: {}",
            String::from_utf8_lossy(&st.stderr)
        ));
    }
    Ok(exe)
}

fn exe(mode: AmnMut) -> Result<&'static PathBuf, String> {
    static CLEAN: OnceLock<Result<PathBuf, String>> = OnceLock::new();
    static FRESH: OnceLock<Result<PathBuf, String>> = OnceLock::new();
    static SORT: OnceLock<Result<PathBuf, String>> = OnceLock::new();
    static MODE: OnceLock<Result<PathBuf, String>> = OnceLock::new();
    static FILE: OnceLock<Result<PathBuf, String>> = OnceLock::new();
    let cell = match mode {
        AmnMut::Clean => &CLEAN,
        AmnMut::FreshClean => &FRESH,
        AmnMut::SortDropped => &SORT,
        AmnMut::ModeDropped => &MODE,
        AmnMut::FileDropped => &FILE,
    };
    cell.get_or_init(|| match mode {
        AmnMut::Clean => a2minix_bin(),
        _ => build_exe(mode),
    })
    .as_ref()
    .map_err(|e| e.clone())
}

// ---- host staging ----

fn stage_tree(root: &Path, case: &AmnCase, reverse: bool) -> Result<(), String> {
    std::fs::create_dir_all(root).map_err(|e| format!("mkdir {}: {e}", root.display()))?;
    let mut order: Vec<&AmnNode> = case.nodes.iter().collect();
    if reverse {
        order.reverse();
    }
    for n in order {
        let p = root.join(&n.path);
        match n.kind {
            AmnKind::Dir => {
                std::fs::create_dir_all(&p).map_err(|e| format!("mkdir {}: {e}", p.display()))?;
            }
            AmnKind::File => {
                if let Some(parent) = p.parent() {
                    std::fs::create_dir_all(parent)
                        .map_err(|e| format!("mkdir {}: {e}", parent.display()))?;
                }
                std::fs::write(&p, &n.data).map_err(|e| format!("write {}: {e}", p.display()))?;
            }
            AmnKind::Symlink => {
                if let Some(parent) = p.parent() {
                    std::fs::create_dir_all(parent)
                        .map_err(|e| format!("mkdir {}: {e}", parent.display()))?;
                }
                let _ = std::fs::remove_file(&p);
                std::os::unix::fs::symlink(&n.link, &p)
                    .map_err(|e| format!("symlink {}: {e}", p.display()))?;
            }
        }
    }
    // Modes after content so directories can be created first.
    for n in &case.nodes {
        if n.kind == AmnKind::Symlink {
            continue;
        }
        let p = root.join(&n.path);
        std::fs::set_permissions(
            &p,
            std::os::unix::fs::PermissionsExt::from_mode(n.mode as u32),
        )
        .map_err(|e| format!("chmod {}: {e}", p.display()))?;
    }
    Ok(())
}

// ---- the tool driver ----

struct RawRun {
    rc: i32,
    stdout: String,
    stderr: String,
}

fn run_tool(exe: &Path, args: &[String]) -> Result<RawRun, String> {
    let out = Command::new(exe)
        .args(args)
        .stdin(Stdio::null())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .output()
        .map_err(|e| format!("spawn a2minix: {e}"))?;
    Ok(RawRun {
        rc: out.status.code().unwrap_or(-1),
        stdout: String::from_utf8_lossy(&out.stdout).to_string(),
        stderr: String::from_utf8_lossy(&out.stderr).to_string(),
    })
}

fn mkfs(image: &Path) -> Result<(), String> {
    let exe = exe(AmnMut::Clean)?;
    let r = run_tool(
        exe,
        &[
            "mkfs".into(),
            "-2".into(),
            "-n".into(),
            "30".into(),
            "-i".into(),
            AMN_INODES.to_string(),
            "-z".into(),
            AMN_ZONES.to_string(),
            image.display().to_string(),
        ],
    )?;
    if r.rc != 0 {
        return Err(format!("mkfs rc={} stderr={}", r.rc, r.stderr));
    }
    Ok(())
}

fn populate_args(image: &Path, root: &Path, case: &AmnCase) -> Vec<String> {
    let mut args = vec!["populate".to_string(), "-v".to_string()];
    if !case.dest.is_empty() {
        args.push("--dest".into());
        args.push(case.dest.clone());
    }
    if let Some(m) = case.mode_override {
        args.push("--mode".into());
        args.push(format!("{m:o}"));
    }
    if let Some(a) = case.exec_aux {
        args.push("--exec-aux".into());
        args.push(format!("0x{a:04X}"));
    }
    if let Some(a) = case.aux {
        args.push("--aux".into());
        args.push(format!("0x{a:04X}"));
    }
    if case.uid != 0 {
        args.push("--uid".into());
        args.push(case.uid.to_string());
    }
    if case.mtime != 0 {
        args.push("--mtime".into());
        args.push(case.mtime.to_string());
    }
    args.push(image.display().to_string());
    args.push(root.display().to_string());
    args
}

fn sha256_file(path: &Path) -> Result<String, String> {
    let data = std::fs::read(path).map_err(|e| format!("read {}: {e}", path.display()))?;
    Ok(crate::sha256::sha256_hex(&data))
}

/// Parse the `populate: N node(s)` line.
fn parsed_count(stdout: &str) -> Option<usize> {
    stdout
        .lines()
        .rev()
        .find_map(|l| l.strip_prefix("populate: ")?.strip_suffix(" node(s)")?.parse().ok())
}

fn case_dir(tag: &str) -> PathBuf {
    static SEQ: AtomicU64 = AtomicU64::new(0);
    crate::tmp::track_path(std::env::temp_dir().join(format!(
        "a2-ephyra-amn-{tag}-{}-{}",
        std::process::id(),
        SEQ.fetch_add(1, Ordering::Relaxed)
    )))
}

// ---- the independent Minix v2 reader (oracle) ----

#[derive(Clone, Debug)]
struct FsInode {
    ino: u32,
    mode: u16,
    nlinks: u16,
    uid: u16,
    gid: u16,
    size: u32,
    atime: u32,
    mtime: u32,
    ctime: u32,
    data: Vec<u8>,
}

struct MinixImage {
    nodes: BTreeMap<String, FsInode>,
    imap: Vec<u8>,
    used_inodes: BTreeSet<u32>,
    used_zones: BTreeSet<u32>,
}

fn u16le(b: &[u8], off: usize) -> u16 {
    u16::from_le_bytes([b[off], b[off + 1]])
}
fn u32le(b: &[u8], off: usize) -> u32 {
    u32::from_le_bytes([b[off], b[off + 1], b[off + 2], b[off + 3]])
}

impl MinixImage {
    fn parse(bytes: &[u8]) -> Result<MinixImage, String> {
        if bytes.len() < 2 * AMN_BLOCK {
            return Err("image shorter than the superblock".into());
        }
        let sb = 1024;
        let ninodes = u16le(bytes, sb);
        let imap_blocks = u16le(bytes, sb + 4) as usize;
        let zmap_blocks = u16le(bytes, sb + 6) as usize;
        let firstdatazone = u16le(bytes, sb + 8);
        let magic = u16le(bytes, sb + 16);
        if magic != AMN_MAGIC {
            return Err(format!("bad magic {magic:#06x}"));
        }
        let imap_off = 2 * AMN_BLOCK;
        let zmap_off = imap_off + imap_blocks * AMN_BLOCK;
        let inode_off = zmap_off + zmap_blocks * AMN_BLOCK;
        if inode_off + ninodes as usize * AMN_INODE_SIZE > bytes.len() {
            return Err("inode table outside the image".into());
        }
        let mut img = MinixImage {
            nodes: BTreeMap::new(),
            imap: bytes[imap_off..imap_off + imap_blocks * AMN_BLOCK].to_vec(),
            used_inodes: BTreeSet::new(),
            used_zones: BTreeSet::new(),
        };
        let mut stack = vec![(1u32, "/".to_string(), 0usize)];
        let mut seen: BTreeSet<u32> = BTreeSet::new();
        while let Some((ino, path, depth)) = stack.pop() {
            if depth > 6 {
                return Err("directory depth > 6".into());
            }
            if !seen.insert(ino) {
                return Err(format!("directory cycle at inode {ino}"));
            }
            img.used_inodes.insert(ino);
            let mut inode = img.inode(bytes, inode_off, ino)?;
            if inode.mode & 0o170000 != 0o040000 {
                return Err(format!("inode {ino} at {path} is not a directory"));
            }
            inode.data = img.inode_data(bytes, inode_off, firstdatazone, &inode)?;
            if inode.data.len() % AMN_DIRENT_SIZE != 0 {
                return Err(format!("directory {path} has a partial entry"));
            }
            let mut children: Vec<(u32, String)> = Vec::new();
            let mut off = 0usize;
            while off + AMN_DIRENT_SIZE <= inode.data.len() {
                let e_ino = u16le(&inode.data, off) as u32;
                let name_bytes = &inode.data[off + 2..off + AMN_DIRENT_SIZE];
                let name_len = name_bytes.iter().position(|b| *b == 0).unwrap_or(name_bytes.len());
                let name = String::from_utf8_lossy(&name_bytes[..name_len]).to_string();
                off += AMN_DIRENT_SIZE;
                if e_ino == 0 || name == "." || name == ".." {
                    continue;
                }
                let child_path = if path == "/" {
                    format!("/{name}")
                } else {
                    format!("{path}/{name}")
                };
                img.used_inodes.insert(e_ino);
                let mut child = img.inode(bytes, inode_off, e_ino)?;
                if child.mode & 0o170000 == 0o040000 {
                    children.push((e_ino, child_path));
                } else {
                    child.data = img.inode_data(bytes, inode_off, firstdatazone, &child)?;
                    img.nodes.insert(child_path, child);
                }
            }
            img.nodes.insert(path.clone(), inode);
            for (e_ino, p) in children {
                stack.push((e_ino, p, depth + 1));
            }
        }
        Ok(img)
    }

    fn inode(&self, bytes: &[u8], inode_off: usize, ino: u32) -> Result<FsInode, String> {
        if ino == 0 {
            return Err("inode 0".into());
        }
        let off = inode_off + (ino as usize - 1) * AMN_INODE_SIZE;
        if off + AMN_INODE_SIZE > bytes.len() {
            return Err(format!("inode {ino} outside the table"));
        }
        Ok(FsInode {
            ino,
            mode: u16le(bytes, off),
            nlinks: u16le(bytes, off + 2),
            uid: u16le(bytes, off + 4),
            gid: u16le(bytes, off + 6),
            size: u32le(bytes, off + 8),
            atime: u32le(bytes, off + 12),
            mtime: u32le(bytes, off + 16),
            ctime: u32le(bytes, off + 20),
            data: Vec::new(),
        })
    }

    fn inode_data(
        &mut self,
        bytes: &[u8],
        inode_off: usize,
        firstdatazone: u16,
        ino: &FsInode,
    ) -> Result<Vec<u8>, String> {
        let off = inode_off + (ino.ino as usize - 1) * AMN_INODE_SIZE;
        let zones = &bytes[off + 24..off + 24 + 40];
        let size = ino.size as usize;
        let mut out = Vec::with_capacity(size.min(AMN_BLOCK * 8));
        let push_zone = |z: u32, out: &mut Vec<u8>, used: &mut BTreeSet<u32>| -> Result<(), String> {
            if z < firstdatazone as u32 || z as usize * AMN_BLOCK + AMN_BLOCK > bytes.len() {
                return Err(format!("zone {z} outside the image"));
            }
            used.insert(z);
            let take = (size - out.len()).min(AMN_BLOCK);
            out.extend_from_slice(&bytes[z as usize * AMN_BLOCK..z as usize * AMN_BLOCK + take]);
            Ok(())
        };
        for k in 0..7 {
            if out.len() >= size {
                break;
            }
            let z = u32le(zones, 4 * k);
            if z == 0 {
                break;
            }
            push_zone(z, &mut out, &mut self.used_zones)?;
        }
        if out.len() < size {
            let z = u32le(zones, 4 * 7);
            if z != 0 {
                let indirect = self.indirect_block(bytes, firstdatazone, z)?;
                for k in 0..(AMN_BLOCK / 4) {
                    if out.len() >= size {
                        break;
                    }
                    let zz = u32le(&indirect, 4 * k);
                    if zz == 0 {
                        break;
                    }
                    push_zone(zz, &mut out, &mut self.used_zones)?;
                }
            }
        }
        if out.len() < size {
            return Err(format!("inode {} needs indirect depth > 1", ino.ino));
        }
        Ok(out)
    }

    fn indirect_block(
        &mut self,
        bytes: &[u8],
        firstdatazone: u16,
        z: u32,
    ) -> Result<Vec<u8>, String> {
        if z < firstdatazone as u32 || z as usize * AMN_BLOCK + AMN_BLOCK > bytes.len() {
            return Err(format!("indirect zone {z} outside the image"));
        }
        self.used_zones.insert(z);
        Ok(bytes[z as usize * AMN_BLOCK..z as usize * AMN_BLOCK + AMN_BLOCK].to_vec())
    }
}

// ---- expectations and the runner ----

struct ExpNode {
    path: String,
    kind: AmnKind,
    mode: u16,
    gid: u16,
    uid: u16,
    mtime: u32,
    /// `None` for directories (their size is the directory payload).
    data: Option<Vec<u8>>,
    ino: u32,
    nlinks: u16,
}

fn expected_nodes(case: &AmnCase) -> Vec<ExpNode> {
    let mut out: Vec<ExpNode> = Vec::new();
    out.push(ExpNode {
        path: "/".into(),
        kind: AmnKind::Dir,
        mode: 0o755,
        gid: 0,
        uid: 0,
        mtime: 0,
        data: None,
        ino: 1,
        nlinks: 2,
    });
    let chain: Vec<String> = if case.dest.is_empty() {
        Vec::new()
    } else {
        let mut v = Vec::new();
        let mut acc = String::new();
        for part in case.dest.trim_start_matches('/').split('/') {
            acc.push('/');
            acc.push_str(part);
            v.push(acc.clone());
        }
        v
    };
    for (i, p) in chain.iter().enumerate() {
        out.push(ExpNode {
            path: p.clone(),
            kind: AmnKind::Dir,
            mode: 0o755,
            gid: 0,
            uid: 0,
            mtime: 0,
            data: None,
            ino: 2 + i as u32,
            nlinks: 2,
        });
    }
    let base = 2 + chain.len() as u32;
    for (rank, n) in case.sorted_nodes().iter().enumerate() {
        let path = if case.dest.is_empty() {
            format!("/{}", n.path)
        } else {
            format!("{}/{}", case.dest, n.path)
        };
        let (kind, mode, gid, data) = match n.kind {
            AmnKind::Dir => (AmnKind::Dir, n.mode, 0, None),
            AmnKind::File => (AmnKind::File, case.file_mode(n), case.aux_of(n), Some(n.data.clone())),
            AmnKind::Symlink => (AmnKind::Symlink, 0o777, 0, Some(n.link.clone().into_bytes())),
        };
        out.push(ExpNode {
            path,
            kind,
            mode,
            gid,
            uid: case.uid,
            mtime: case.mtime,
            data,
            ino: base + rank as u32,
            nlinks: 1,
        });
    }
    // Directory link counts: 2 + the number of child directories.
    for i in 0..out.len() {
        if out[i].kind != AmnKind::Dir {
            continue;
        }
        let parent = out[i].path.clone();
        let children = out
            .iter()
            .filter(|n| {
                n.kind == AmnKind::Dir
                    && n.path != parent
                    && match n.path.rfind('/') {
                        Some(0) => parent == "/",
                        Some(pos) => &n.path[..pos] == parent,
                        None => false,
                    }
            })
            .count();
        out[i].nlinks = 2 + children as u16;
    }
    out
}

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct AmnChecks {
    pub rc_ok: bool,
    pub count_ok: bool,
    pub tree_ok: bool,
    pub meta_ok: bool,
    pub order_ok: bool,
    pub determinism_ok: bool,
    pub fsck_ok: bool,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct AmnResult {
    pub checks: AmnChecks,
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub nodes: usize,
    pub image_sha256: String,
}

/// The deterministic-run differential: real tool vs the independent reader.
pub fn run_amn(case: &AmnCase, mode: AmnMut) -> Result<AmnResult, String> {
    if !case.in_support() {
        return Err("a2minix_populate case out of support".into());
    }
    let exe_path = exe(mode)?.clone();
    let dir = case_dir("run");
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let host_a = dir.join("host-a");
    let host_b = dir.join("host-b");
    stage_tree(&host_a, case, false)?;
    stage_tree(&host_b, case, true)?;
    let img_a = dir.join("a.img");
    let img_b = dir.join("b.img");
    mkfs(&img_a)?;
    mkfs(&img_b)?;
    let run_a = run_tool(&exe_path, &populate_args(&img_a, &host_a, case))?;
    let run_b = run_tool(&exe_path, &populate_args(&img_b, &host_b, case))?;

    let rc_ok = run_a.rc == 0 && run_b.rc == 0;
    let count_ok = parsed_count(&run_a.stdout) == Some(case.nodes.len());
    let sha_a = sha256_file(&img_a)?;
    let sha_b = sha256_file(&img_b)?;
    let determinism_ok = sha_a == sha_b;
    let mut tree_ok = true;
    let mut meta_ok = true;
    let mut order_ok = true;
    if rc_ok {
        let bytes = std::fs::read(&img_a).map_err(|e| format!("read image: {e}"))?;
        let img = MinixImage::parse(&bytes)?;
        let expected = expected_nodes(case);
        if img.nodes.len() != expected.len() {
            tree_ok = false;
        }
        for e in &expected {
            match img.nodes.get(&e.path) {
                Some(n) => {
                    let ty = n.mode & 0o170000;
                    let kind_ok = match e.kind {
                        AmnKind::Dir => ty == 0o040000,
                        AmnKind::File => ty == 0o100000,
                        AmnKind::Symlink => ty == 0o120000,
                    };
                    if !kind_ok {
                        tree_ok = false;
                    }
                    if let Some(want) = &e.data {
                        if n.data != *want || n.size as usize != want.len() {
                            tree_ok = false;
                        }
                    }
                    if n.mode & 0o7777 != e.mode & 0o7777
                        || n.gid != e.gid
                        || n.uid != e.uid
                        || n.mtime != e.mtime
                        || n.ctime != e.mtime
                        || n.atime != 0
                        || n.nlinks != e.nlinks
                    {
                        meta_ok = false;
                    }
                    if n.ino != e.ino {
                        order_ok = false;
                    }
                }
                None => tree_ok = false,
            }
        }
        for ino in img.used_inodes.iter() {
            let idx = *ino as usize;
            if idx / 8 >= img.imap.len() || img.imap[idx / 8] & (1 << (idx % 8)) == 0 {
                order_ok = false;
            }
        }
        if img.used_zones.is_empty() {
            order_ok = false;
        }
    } else {
        tree_ok = false;
        meta_ok = false;
        order_ok = false;
    }
    let fsck = run_tool(&exe_path, &["fsck".into(), img_a.display().to_string()])?;
    let fsck_ok = fsck.rc == 0 && fsck.stdout.contains("clean");
    let checks = AmnChecks {
        rc_ok,
        count_ok,
        tree_ok,
        meta_ok,
        order_ok,
        determinism_ok,
        fsck_ok,
    };
    let order: [(&'static str, bool); 7] = [
        ("rc", checks.rc_ok),
        ("count", checks.count_ok),
        ("tree", checks.tree_ok),
        ("meta", checks.meta_ok),
        ("order", checks.order_ok),
        ("determinism", checks.determinism_ok),
        ("fsck", checks.fsck_ok),
    ];
    let sig = order.iter().find(|(_, ok)| !*ok).map(|(n, _)| format!("amn:{n}"));
    let nodes = parsed_count(&run_a.stdout).unwrap_or(0);
    let _ = std::fs::remove_dir_all(&dir);
    Ok(AmnResult {
        checks,
        passed: sig.is_none(),
        failure_signature: sig,
        nodes,
        image_sha256: sha_a,
    })
}

/// `find_failure` adapter: `mutate = true` selects the primary mutation
/// (the path sort dropped, so walk order leaks into allocation).
pub fn run_amn_clean(case: &AmnCase, mutate: bool) -> Result<AmnResult, String> {
    run_amn(case, if mutate { AmnMut::SortDropped } else { AmnMut::Clean })
}

/// A raw populate invocation, for refusal pins (exit code + stderr + the
/// image must be untouched).
#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct AmnRawRun {
    pub rc: i32,
    pub stdout: String,
    pub stderr: String,
    pub sha_before: String,
    pub sha_after: String,
}

pub fn run_amn_raw(case: &AmnCase, mode: AmnMut) -> Result<AmnRawRun, String> {
    let exe_path = exe(mode)?.clone();
    let dir = case_dir("raw");
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let host = dir.join("host");
    stage_tree(&host, case, false)?;
    let img = dir.join("r.img");
    mkfs(&img)?;
    let sha_before = sha256_file(&img)?;
    let run = run_tool(&exe_path, &populate_args(&img, &host, case))?;
    let sha_after = sha256_file(&img)?;
    let _ = std::fs::remove_dir_all(&dir);
    Ok(AmnRawRun {
        rc: run.rc,
        stdout: run.stdout,
        stderr: run.stderr,
        sha_before,
        sha_after,
    })
}

// ---- A2-1212: per-file staging differential (Slice 26 `a2minix_diff`) ----
//
// The same host tree is staged two ways: the settled single-pass
// `populate`, and per-file `mkdir`/`put`/`ln` operations in the same
// path-sorted order. The two images must describe the same tree -- every
// path, type, mode, uid/gid and payload -- and `a2minix diff` must report
// no difference. Both images are staged without `--mtime` (the per-file
// operations cannot set it), so the tool-level diff is a valid oracle.

#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct AmnDiffChecks {
    pub paths_ok: bool,
    pub meta_ok: bool,
    pub content_ok: bool,
    pub diff_ok: bool,
    pub fsck_ok: bool,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct AmnDiffResult {
    pub checks: AmnDiffChecks,
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub replay_ok: bool,
    pub batch_sha256: String,
    pub incremental_sha256: String,
}

fn run_op(exe: &Path, args: &[String]) -> Result<(), String> {
    let r = run_tool(exe, args)?;
    if r.rc != 0 {
        return Err(format!("{:?}: rc={} stderr={}", args, r.rc, r.stderr));
    }
    Ok(())
}

/// Stage the case per-file, in the same image-path order `populate` sorts
/// to, with the same effective modes and aux values.
fn stage_incremental(exe: &Path, image: &Path, host: &Path, case: &AmnCase) -> Result<(), String> {
    let img = image.display().to_string();
    if !case.dest.is_empty() {
        let mut acc = String::new();
        for part in case.dest.trim_start_matches('/').split('/') {
            acc.push('/');
            acc.push_str(part);
            run_op(exe, &["mkdir".into(), img.clone(), acc.clone(), "--mode".into(), "755".into()])?;
        }
    }
    for n in case.sorted_nodes() {
        let p = if case.dest.is_empty() {
            format!("/{}", n.path)
        } else {
            format!("{}/{}", case.dest, n.path)
        };
        match n.kind {
            AmnKind::Dir => {
                run_op(
                    exe,
                    &["mkdir".into(), img.clone(), p.clone(), "--mode".into(), format!("{:o}", n.mode)],
                )?;
                if case.uid != 0 {
                    run_op(exe, &["chown".into(), img.clone(), p, case.uid.to_string(), "0".into()])?;
                }
            }
            AmnKind::File => {
                let f = host.join(&n.path).display().to_string();
                let mut args = vec![
                    "put".into(),
                    img.clone(),
                    f,
                    p.clone(),
                    "--mode".into(),
                    format!("{:o}", case.file_mode(n)),
                    "--gid".into(),
                    case.aux_of(n).to_string(),
                ];
                if case.uid != 0 {
                    args.push("--uid".into());
                    args.push(case.uid.to_string());
                }
                run_op(exe, &args)?;
            }
            AmnKind::Symlink => {
                run_op(exe, &["ln".into(), "-s".into(), img.clone(), n.link.clone(), p.clone()])?;
                if case.uid != 0 {
                    run_op(exe, &["chown".into(), img.clone(), p, case.uid.to_string(), "0".into()])?;
                }
            }
        }
    }
    Ok(())
}

fn read_tree(path: &Path) -> Result<MinixImage, String> {
    let bytes = std::fs::read(path).map_err(|e| format!("read {}: {e}", path.display()))?;
    MinixImage::parse(&bytes)
}

fn tree_kind(mode: u16) -> u16 {
    mode & 0o170000
}

/// `populate` flags without `--mtime` (the per-file path cannot set it).
fn populate_args_no_mtime(image: &Path, root: &Path, case: &AmnCase) -> Vec<String> {
    let mut args = populate_args(image, root, case);
    if case.mtime != 0 {
        let m = case.mtime.to_string();
        if let Some(pos) = args.iter().rposition(|a| *a == m) {
            args.remove(pos);
        }
        if let Some(pos) = args.iter().rposition(|a| a == "--mtime") {
            args.remove(pos);
        }
    }
    args
}

/// One differential: batch image vs per-file image.
fn diff_once(case: &AmnCase, mode: AmnMut) -> Result<AmnDiffResult, String> {
    let exe_path = exe(mode)?.clone();
    let clean = exe(AmnMut::Clean)?.clone();
    let dir = case_dir("diff");
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let host = dir.join("host");
    stage_tree(&host, case, false)?;
    let batch = dir.join("batch.img");
    let inc = dir.join("inc.img");
    mkfs(&batch)?;
    mkfs(&inc)?;
    run_op(&exe_path, &populate_args_no_mtime(&batch, &host, case))?;
    stage_incremental(&exe_path, &inc, &host, case)?;

    let batch_sha = sha256_file(&batch)?;
    let inc_sha = sha256_file(&inc)?;
    let (ta, tb) = (read_tree(&batch)?, read_tree(&inc)?);
    let mut paths_ok = ta.nodes.len() == tb.nodes.len();
    let mut meta_ok = true;
    let mut content_ok = true;
    for (path, a) in &ta.nodes {
        match tb.nodes.get(path) {
            Some(b) => {
                if tree_kind(a.mode) != tree_kind(b.mode) {
                    paths_ok = false;
                }
                if a.mode & 0o7777 != b.mode & 0o7777
                    || a.uid != b.uid
                    || a.gid != b.gid
                    || a.nlinks != b.nlinks
                {
                    meta_ok = false;
                }
                if tree_kind(a.mode) != 0o040000 && a.size != b.size {
                    meta_ok = false;
                }
                if a.data != b.data {
                    content_ok = false;
                }
            }
            None => paths_ok = false,
        }
    }
    let diff = run_tool(&clean, &["diff".into(), batch.display().to_string(), inc.display().to_string()])?;
    let diff_ok = diff.rc == 0;
    let f1 = run_tool(&clean, &["fsck".into(), batch.display().to_string()])?;
    let f2 = run_tool(&clean, &["fsck".into(), inc.display().to_string()])?;
    let fsck_ok =
        f1.rc == 0 && f2.rc == 0 && f1.stdout.contains("clean") && f2.stdout.contains("clean");
    let checks = AmnDiffChecks { paths_ok, meta_ok, content_ok, diff_ok, fsck_ok };
    let _ = std::fs::remove_dir_all(&dir);
    Ok(AmnDiffResult {
        checks,
        passed: true,
        failure_signature: None,
        replay_ok: false,
        batch_sha256: batch_sha,
        incremental_sha256: inc_sha,
    })
}

/// The differential run: the checks above plus a second staging whose
/// batch image must be byte-identical (2x determinism).
pub fn run_amn_diff(case: &AmnCase, mode: AmnMut) -> Result<AmnDiffResult, String> {
    if !case.in_support() {
        return Err("a2minix_diff case out of support".into());
    }
    let a = diff_once(case, mode)?;
    let b = diff_once(case, mode)?;
    let replay_ok = a.checks == b.checks
        && a.batch_sha256 == b.batch_sha256
        && a.incremental_sha256 == b.incremental_sha256;
    let checks = a.checks.clone();
    let order: [(&'static str, bool); 6] = [
        ("paths", checks.paths_ok),
        ("meta", checks.meta_ok),
        ("content", checks.content_ok),
        ("diff", checks.diff_ok),
        ("fsck", checks.fsck_ok),
        ("replay", replay_ok),
    ];
    let sig = order.iter().find(|(_, ok)| !*ok).map(|(n, _)| format!("adm:{n}"));
    Ok(AmnDiffResult {
        checks,
        passed: sig.is_none(),
        failure_signature: sig,
        replay_ok,
        batch_sha256: a.batch_sha256,
        incremental_sha256: a.incremental_sha256,
    })
}

/// `find_failure` adapter: `mutate = true` selects the dropped-file
/// mutation (the batch image misses files the per-file image has).
pub fn run_amn_diff_clean(case: &AmnCase, mutate: bool) -> Result<AmnDiffResult, String> {
    run_amn_diff(case, if mutate { AmnMut::FileDropped } else { AmnMut::Clean })
}
